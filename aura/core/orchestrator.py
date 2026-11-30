"""The Crew: 20 agents, one Director, automatic task assignment by capability scoring."""

from __future__ import annotations

import time

from .bus import EventBus
from .memory import MemoryStore
from .persona import get_persona, load_personas
from ..agents import ALL_AGENT_CLASSES
from ..agents.base import Task, UnknownTaskError
from ..config import RECONFIGURABLE, Settings
from ..providers.llm import NAME_RE, build_llm
from ..providers.sing import SingingEngine
from ..providers.tts import TTSEngine


class Registry:
    """Indexes agents and picks the best-fit one for every task."""

    def __init__(self, agents) -> None:
        self.agents = list(agents)

    def pick(self, task: Task):
        best = None
        best_score = 0
        for agent in self.agents:
            score = agent.match_score(task)
            if score <= 0:
                continue
            if (
                best is None
                or score > best_score
                or (score == best_score and agent.tasks_done < best.tasks_done)
            ):
                best, best_score = agent, score
        return best


def _summary(kind: str, result: dict) -> str:
    if not isinstance(result, dict):
        return "done"
    def reply_preview():
        text = str(result.get("reply", ""))
        return text[:46] + "..." if len(text) > 46 else text

    mapping = {
        "plan": lambda: " -> ".join(result.get("plan", []))[:60],
        "moderate": lambda: "flagged" if result.get("flagged") else "clean",
        "recall": lambda: f"{len(result.get('facts', []))} memories found",
        "feel": lambda: f"{result.get('emotion')} ({result.get('intensity')})",
        "chat": reply_preview,
        "stylize": lambda: f"in character as {result.get('persona', '?')}",
        "speak": lambda: f"{result.get('duration', 0):.1f}s speech via {result.get('provider')}",
        "remember": lambda: f"stored {result.get('stored', '')}",
        "animate": lambda: f"eye={result.get('expression', {}).get('eye', '?')} hue={result.get('expression', {}).get('hue', '?')}",
        "motion": lambda: str(result.get("motion", {}).get("type", "idle")),
        "write_lyrics": lambda: f"{len(result.get('lyrics', '').splitlines())} lines",
        "compose": lambda: f"{result.get('bpm')} bpm, {result.get('key')}, {result.get('notes')} notes",
        "sing": lambda: f"{result.get('duration', 0):.1f}s of song via {result.get('provider')}",
        "listen": lambda: result.get("provider", ""),
        "research": lambda: f"{len(result.get('snippets', []))} snippets",
        "translate": lambda: f"{result.get('detected')} -> {result.get('target')}",
        "schedule": lambda: f"{len(result.get('events', []))} events" if "events" in result else f"stored {result.get('stored', '')}",
        "analytics": lambda: f"{result.get('summary', {}).get('tasks_done', 0)} tasks done",
        "plugin": lambda: f"template for {result.get('class')}",
        "review": lambda: f"{result.get('verdict')} ({result.get('score')}/100)",
        "selfcheck": lambda: "all checks passed" if result.get("passed") else "checks failed",
    }
    builder = mapping.get(kind)
    try:
        return builder() if builder else "done"
    except Exception:
        return "done"


class Crew:
    """Wires the event bus, memory, personas, providers and all 20 agents together."""

    def __init__(self, settings: Settings | None = None) -> None:
        self.settings = settings or Settings.from_env()
        self.settings.ensure_data_dir()
        self.bus = EventBus()
        self.memory = MemoryStore(self.settings.data_dir / "memory.db")
        self.personas = load_personas()
        self.registry = Registry([cls() for cls in ALL_AGENT_CLASSES])
        self._build_engines()

    def _build_engines(self) -> None:
        self.llm = build_llm(self.settings, self.bus)
        self.tts = TTSEngine(self.settings)
        self.singer = SingingEngine(self.settings)

    def reconfigure(self, updates: dict) -> None:
        for key, value in (updates or {}).items():
            if key in RECONFIGURABLE and value is not None:
                setattr(self.settings, key, str(value))
        self._build_engines()
        self.bus.publish("crew.reconfigured", keys=list((updates or {}).keys()))

    def _run_task(self, kind: str, payload: dict | None = None) -> Task:
        task = Task(kind=kind, payload=dict(payload or {}))
        agent = self.registry.pick(task)
        if agent is None:
            raise UnknownTaskError(
                f"no agent claims task kind '{kind}'. Known kinds: "
                + ", ".join(sorted({k for a in self.registry.agents for k in a.kinds}))
            )
        task.assigned = agent.name
        agent.status = "working"
        self.bus.publish("task.assigned", task_id=task.id, agent=agent.name, kind=kind)
        started = time.time()
        try:
            result = agent.handle(task, self)
            task.result = result if isinstance(result, dict) else {"value": result}
            task.status = "done"
        except Exception as exc:
            task.status = "error"
            task.error = str(exc)[:300]
            self.bus.publish(
                "task.error", task_id=task.id, agent=agent.name, kind=kind, error=task.error
            )
            raise
        finally:
            task.ms = round((time.time() - started) * 1000, 2)
            agent.status = "idle"
        agent.tasks_done += 1
        agent.last_task = kind
        self.bus.publish("task.done", task_id=task.id, agent=agent.name, kind=kind, ms=task.ms)
        return task

    def assign(self, kind: str, payload: dict | None = None) -> dict:
        """Public entry: route one task to the best agent and return its result."""
        return self._run_task(kind, payload).result

    def _step(self, kind: str, payload: dict | None, trace: list) -> dict:
        task = self._run_task(kind, payload)
        trace.append(
            {
                "step": len(trace) + 1,
                "kind": kind,
                "agent": task.assigned,
                "ms": task.ms,
                "summary": _summary(kind, task.result or {}),
            }
        )
        return task.result or {}

    def _execute(self, plan, payloads: dict, trace: list) -> dict:
        out = {}
        for kind in plan:
            if kind in payloads:
                out[kind] = self._step(kind, payloads[kind], trace)
        return out

    def plan(self, intent: str) -> dict:
        return self.assign("plan", {"intent": intent})

    def chat(self, text: str, persona_id: str | None = None) -> dict:
        """Full conversation show: 8 steps routed automatically across the crew."""
        persona = get_persona(self.personas, persona_id or self.settings.persona)
        trace: list = []
        results = self._execute(
            ("moderate", "recall", "feel"),
            {
                "moderate": {"text": text},
                "recall": {"query": text},
                "feel": {"text": text},
            },
            trace,
        )
        moderated = results["moderate"]
        clean = moderated["text"]
        flagged = moderated["flagged"]
        emotion = results["feel"]
        facts = results["recall"]["facts"]

        chat_result = self._step(
            "chat",
            {"text": clean, "emotion": emotion["emotion"], "memories": facts, "persona": persona.id},
            trace,
        )
        styled_result = self._step(
            "stylize",
            {"text": chat_result["reply"], "persona": persona.id, "emotion": emotion["emotion"]},
            trace,
        )
        reply = styled_result["text"]
        if flagged:
            reply = f"{persona.greeting} Let's keep our stage friendly - I can't respond to that one."

        match = NAME_RE.search(text or "")
        if match:
            self.memory.remember("user:name", match.group(1).strip().rstrip(" .").title())
        self.memory.add_message("user", text, persona.id)
        self.memory.add_message("aura", reply, persona.id)
        self.memory.remember(
            f"chat:{int(time.time() * 1000)}",
            f"User said: {text[:120]} | {persona.name} replied: {reply[:120]}",
        )

        speak = self._step("speak", {"text": reply, "persona": persona.id}, trace)
        expression = self._step(
            "animate",
            {"emotion": emotion["emotion"], "intensity": emotion["intensity"], "persona": persona.id},
            trace,
        )["expression"]
        motion = self._step(
            "motion", {"emotion": emotion["emotion"], "envelope": speak["envelope"]}, trace
        )["motion"]

        return {
            "reply": reply,
            "emotion": emotion,
            "flagged": flagged,
            "persona": persona.public(),
            "audio_b64": speak["audio_b64"],
            "mime": speak["mime"],
            "envelope": speak["envelope"],
            "duration": speak["duration"],
            "tts_provider": speak["provider"],
            "expression": expression,
            "motion": motion,
            "trace": trace,
        }

    def perform(
        self,
        theme: str = "",
        lyrics: str | None = None,
        mood: str = "happy",
        tempo: int | None = None,
        persona_id: str | None = None,
    ) -> dict:
        """Full music show: lyrics, composition, vocals and QA in one pipeline."""
        persona = get_persona(self.personas, persona_id or self.settings.persona)
        trace: list = []
        moderated = self._step("moderate", {"text": theme or lyrics or ""}, trace)
        flagged = bool(moderated.get("flagged"))
        if flagged:
            lyrics = None
            theme = "a friendly song about friendship and light"
        lyrics_result = self._step(
            "write_lyrics", {"theme": theme, "lyrics": lyrics, "mood": mood, "persona": persona.id}, trace
        )
        lyrics_text = lyrics_result["lyrics"]
        compose_result = self._step(
            "compose", {"lyrics": lyrics_text, "mood": mood, "tempo": tempo}, trace
        )
        melody = compose_result["melody"]
        sing = self._step("sing", {"melody": melody, "persona": persona.id}, trace)
        review = self._step("review", {"text": lyrics_text, "kind": "lyrics"}, trace)
        expression = self._step(
            "animate", {"emotion": "excited", "intensity": 0.85, "persona": persona.id}, trace
        )["expression"]
        self.memory.remember(
            f"song:{int(time.time())}",
            f"{persona.name} performed '{theme or 'custom lyrics'}' ({mood}, {compose_result['bpm']} bpm)",
        )

        return {
            "lyrics": lyrics_text,
            "melody": melody,
            "audio_b64": sing["audio_b64"],
            "mime": sing["mime"],
            "envelope": sing["envelope"],
            "duration": sing["duration"],
            "sing_provider": sing["provider"],
            "review": review,
            "expression": expression,
            "flagged": flagged,
            "persona": persona.public(),
            "trace": trace,
        }

    def crew_report(self) -> list:
        return [agent.info() for agent in self.registry.agents]

    def stats(self) -> dict:
        return {
            "agents": len(self.registry.agents),
            "bus": self.bus.stats(),
            "memory": self.memory.stats(),
        }
