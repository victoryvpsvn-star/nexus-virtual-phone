# The 20 Agents

AURA is run by exactly 20 agents. The Director plans the show, and every task
kind is auto-assigned to the highest-scoring agent by the orchestrator.

## Scoring

- `100` points: the task kind is in the agent's `kinds` (hard match).
- `40` points: the task kind is in the agent's `capabilities` (soft match).
- Ties are broken by workload: the agent with fewer finished tasks wins.

Every task execution publishes `task.assigned` and `task.done` (or `task.error`)
events on the bus with the agent name, kind and duration in milliseconds.

## Roster

| # | Agent | Department | Task kinds | What it does |
|---|-------|------------|------------|--------------|
| 1 | Director | director | `plan` | Decomposes intents into pipelines and routes each step to the best agent. |
| 2 | Chat | conversation | `chat` | Builds context-aware replies through the LLM provider (offline engine or OpenAI-compatible). |
| 3 | Persona | conversation | `stylize` | Keeps every reply in character: tone, catchphrases, length limits. |
| 4 | Emotion | conversation | `feel` | Detects emotion and intensity in English and Vietnamese (joy, excited, sad, angry, neutral). |
| 5 | Memory | conversation | `remember`, `recall` | Stores facts and recalls them by keyword relevance (SQLite-backed). |
| 6 | Moderator | knowledge | `moderate` | Masks rude language before anything reaches the stage. |
| 7 | Translator | knowledge | `translate` | EN/VI language detection plus an offline phrasebook. |
| 8 | Researcher | knowledge | `research` | Answers from a local knowledge base; ready for web/RAG adapters. |
| 9 | Listener | knowledge | `listen` | Audio to text: passthrough offline, Whisper hook when available. |
| 10 | Lyrics | music | `write_lyrics` | Writes mood-matched lyrics in EN or VI, or polishes lyrics you provide. |
| 11 | Composer | music | `compose` | Turns lyrics into melody: key, tempo, notes and chord progression. |
| 12 | Singer | music | `sing` | Performs the melody with the offline vocal synthesizer (real WAV audio). |
| 13 | Voice | music | `speak` | Speech synthesis: offline animalese per persona pitch, edge-tts upgrade path. |
| 14 | Animator | stage | `animate` | Drives the hologram: expression, hue and aura from the current emotion. |
| 15 | Motion | stage | `motion` | Choreography: bounce, sway and gestures synced to the audio envelope. |
| 16 | Scheduler | stage | `schedule` | Show calendar: remembers stream times and upcoming events. |
| 17 | Analytics | stage | `analytics` | Show reports: task counts, latency and bus traffic across the crew. |
| 18 | Coder | dev | `plugin` | Generates plugin agent templates so the crew can grow itself. |
| 19 | Reviewer | dev | `review` | QA gate: scores outputs for safety, length and completeness. |
| 20 | Tester | dev | `selfcheck` | Live checks over bus, memory, voice, song and LLM readiness. |

## Pipelines

Chat (`Crew.chat`) executes:

```
moderate -> recall -> feel -> chat -> stylize -> speak -> animate -> motion
```

Song (`Crew.perform`) executes:

```
moderate -> write_lyrics -> compose -> sing -> review -> animate
```

Both pipelines append a trace entry per step (`agent`, `kind`, `ms`, `summary`)
which the dashboard renders as live chips, and both store what happened in
long-term memory.

## Adding an agent

1. Create a class in `aura/agents/` that subclasses `BaseAgent` and declares
   `kinds` and `capabilities`.
2. Register it in `aura/agents/__init__.py`.
3. Route tasks to it from a pipeline or call it directly:
   `crew.assign("my_kind", {...})`.

The Coder agent can also generate a plugin template for you:

```bash
curl -X POST localhost:8000/api/assign \
  -H 'Content-Type: application/json' \
  -d '{"kind": "plugin", "payload": {"name": "Echo", "kind": "echo"}}'
```
