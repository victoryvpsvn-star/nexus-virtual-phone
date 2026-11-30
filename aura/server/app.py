"""FastAPI server: REST + WebSocket API for the crew, serving the dashboard."""

from __future__ import annotations

import asyncio
from pathlib import Path

from fastapi import FastAPI, HTTPException, WebSocket, WebSocketDisconnect
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel, Field

from .. import AGENT_COUNT, APP_NAME, __version__
from ..agents.base import UnknownTaskError
from ..core.orchestrator import Crew
from ..core.persona import get_persona
from ..config import Settings

DASHBOARD_DIR = Path(__file__).resolve().parents[2] / "dashboard"


class ChatIn(BaseModel):
    text: str = Field(min_length=1, max_length=2000)
    persona_id: str = "aura"


class SingIn(BaseModel):
    lyrics: str | None = Field(default=None, max_length=4000)
    theme: str = Field(default="", max_length=200)
    mood: str = "happy"
    tempo: int | None = Field(default=None, ge=40, le=220)
    persona_id: str = "aura"


class TTSIn(BaseModel):
    text: str = Field(min_length=1, max_length=2000)
    persona_id: str = "aura"


class ListenIn(BaseModel):
    transcript: str = ""
    audio_b64: str | None = None


class TranslateIn(BaseModel):
    text: str = Field(min_length=1, max_length=2000)
    target: str = "vi"


class AssignIn(BaseModel):
    kind: str = Field(min_length=1, max_length=60)
    payload: dict = Field(default_factory=dict)


class MemoryIn(BaseModel):
    key: str = Field(min_length=1, max_length=120)
    value: str = Field(min_length=1, max_length=2000)


class ConfigIn(BaseModel):
    persona: str | None = None
    llm_provider: str | None = None
    llm_base_url: str | None = None
    llm_model: str | None = None
    llm_api_key: str | None = None
    tts_provider: str | None = None
    tts_voice: str | None = None
    sing_provider: str | None = None
    suno_api_key: str | None = None


def create_app(crew: Crew | None = None) -> FastAPI:
    app = FastAPI(title=APP_NAME, version=__version__, lifespan=None)

    if crew is None:
        crew = Crew(Settings.from_env())
    app.state.crew = crew

    def known_kinds() -> list:
        return sorted({kind for agent in crew.registry.agents for kind in agent.kinds})

    @app.get("/api/health")
    def health():
        return {
            "status": "ok",
            "app": APP_NAME,
            "version": __version__,
            "agents": AGENT_COUNT,
            "persona": crew.settings.persona,
        }

    @app.get("/api/agents")
    def agents():
        return {"agents": crew.crew_report(), "count": len(crew.registry.agents)}

    @app.get("/api/personas")
    def personas():
        return {"personas": [p.public() for p in crew.personas.values()]}

    @app.get("/api/personas/{persona_id}")
    def persona_detail(persona_id: str):
        if persona_id not in crew.personas:
            raise HTTPException(status_code=404, detail="persona not found")
        return crew.personas[persona_id].public()

    @app.post("/api/chat")
    def chat(body: ChatIn):
        try:
            return crew.chat(body.text, body.persona_id)
        except Exception as exc:  # pragma: no cover - defensive
            raise HTTPException(status_code=500, detail=str(exc)[:300]) from exc

    @app.post("/api/sing")
    def sing(body: SingIn):
        if not body.lyrics and not body.theme:
            raise HTTPException(status_code=400, detail="provide 'lyrics' or 'theme'")
        try:
            return crew.perform(
                theme=body.theme,
                lyrics=body.lyrics,
                mood=body.mood,
                tempo=body.tempo,
                persona_id=body.persona_id,
            )
        except HTTPException:
            raise
        except Exception as exc:  # pragma: no cover - defensive
            raise HTTPException(status_code=500, detail=str(exc)[:300]) from exc

    @app.post("/api/tts")
    def tts(body: TTSIn):
        persona = get_persona(crew.personas, body.persona_id)
        return crew.tts.speak(body.text, persona)

    @app.post("/api/listen")
    def listen(body: ListenIn):
        return crew.assign("listen", {"transcript": body.transcript, "audio_b64": body.audio_b64})

    @app.post("/api/translate")
    def translate(body: TranslateIn):
        return crew.assign("translate", {"text": body.text, "target": body.target})

    @app.post("/api/assign")
    def assign(body: AssignIn):
        """Route any raw task kind to the crew - handy for testing every agent."""
        try:
            return {"kind": body.kind, "result": crew.assign(body.kind, body.payload)}
        except UnknownTaskError as exc:
            raise HTTPException(status_code=400, detail=str(exc)) from exc
        except Exception as exc:
            raise HTTPException(status_code=500, detail=str(exc)[:300]) from exc

    @app.get("/api/memory")
    def memory(limit: int = 50):
        limit = max(1, min(limit, 200))
        return {
            "facts": crew.memory.facts(limit=limit),
            "messages": crew.memory.recent(limit=limit),
            "stats": crew.memory.stats(),
        }

    @app.post("/api/memory")
    def memory_add(body: MemoryIn):
        crew.memory.remember(body.key, body.value)
        return {"stored": body.key, "value": body.value[:200]}

    @app.get("/api/events")
    def events(limit: int = 100):
        limit = max(1, min(limit, 500))
        return {"events": crew.bus.history[-limit:]}

    @app.get("/api/stats")
    def stats():
        return crew.stats()

    @app.post("/api/config")
    def config(body: ConfigIn):
        updates = {k: v for k, v in body.model_dump().items() if v is not None}
        crew.reconfigure(updates)
        return {"ok": True, "settings": crew.settings.safe_view()}

    @app.get("/api/config")
    def config_get():
        return crew.settings.safe_view()

    @app.websocket("/ws")
    async def ws_endpoint(ws: WebSocket):
        await ws.accept()
        loop = asyncio.get_running_loop()
        queue: asyncio.Queue = asyncio.Queue(maxsize=256)

        def _put(event: dict) -> None:
            if not queue.full():
                queue.put_nowait(event)

        def on_event(event: dict) -> None:
            try:
                loop.call_soon_threadsafe(_put, event)
            except RuntimeError:
                pass

        crew.bus.subscribe(on_event)
        recv = asyncio.ensure_future(ws.receive_text())
        send = asyncio.ensure_future(queue.get())
        try:
            await ws.send_json({"topic": "hello", "agents": crew.crew_report()})
            while True:
                done, _pending = await asyncio.wait(
                    {recv, send}, return_when=asyncio.FIRST_COMPLETED
                )
                if recv in done:
                    try:
                        recv.result()
                    except Exception:
                        break
                    recv = asyncio.ensure_future(ws.receive_text())
                if send in done:
                    await ws.send_json(send.result())
                    send = asyncio.ensure_future(queue.get())
        except Exception:
            pass
        finally:
            recv.cancel()
            send.cancel()
            crew.bus.unsubscribe(on_event)
            try:
                await ws.close()
            except Exception:
                pass

    if DASHBOARD_DIR.exists():
        app.mount("/", StaticFiles(directory=str(DASHBOARD_DIR), html=True), name="dashboard")

    return app


app = create_app()
