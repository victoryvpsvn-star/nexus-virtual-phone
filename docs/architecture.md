# Architecture

AURA is a single Python process with a zero-build dashboard. Everything runs
offline by default; paid providers are optional adapters.

```mermaid
flowchart LR
    subgraph Client
        UI[Dashboard - HTML/CSS/JS]
    end
    subgraph Server["FastAPI server"]
        REST[REST API]
        WS[WebSocket /ws]
        CREW[Crew orchestrator]
        REG[Registry - 20 agents]
        BUS[EventBus]
        MEM[(SQLite memory)]
    end
    subgraph Providers
        LLM[LLM: offline engine / OpenAI-compatible]
        TTS[TTS: animalese / edge-tts]
        SING[Singing: vocal synth / Suno adapter]
    end

    UI -->|POST /api/chat| REST
    UI <-->|live agent events| WS
    REST --> CREW
    CREW --> REG
    CREW --> BUS
    CREW --> MEM
    CREW --> LLM
    CREW --> TTS
    CREW --> SING
    BUS --> WS
```

## Modules

| Path | Responsibility |
|------|----------------|
| `aura/core/orchestrator.py` | `Crew`: task routing, chat and song pipelines, reconfiguration. |
| `aura/core/bus.py` | Thread-safe pub/sub event bus with bounded history. |
| `aura/core/memory.py` | SQLite short-term (messages) and long-term (facts) memory with keyword recall. |
| `aura/core/persona.py` | 12 persona presets and their voice parameters. |
| `aura/agents/` | The 20 crew agents (base class + departments). |
| `aura/providers/llm.py` | Offline persona engine, OpenAI-compatible adapter, safe fallback wrapper. |
| `aura/providers/tts.py` | Offline animalese speech + edge-tts adapter. |
| `aura/providers/sing.py` | Offline vocal synthesizer + Suno-style adapter. |
| `aura/providers/music.py` | Composer: mood to scale, lyrics to melody, chord progression. |
| `aura/providers/audio.py` | Pure-stdlib DSP: WAV writing, harmonics, vibrato, envelopes. |
| `aura/server/app.py` | FastAPI routes, WebSocket bridge, static dashboard mounting. |
| `aura/cli.py` | `serve`, `selftest`, `chat`, `sing`, `agents` commands. |
| `dashboard/` | Dependency-free neon hologram UI. |

## Design principles

1. **Offline-first.** The demo works with zero API keys. `SafeLLM` wraps the
   remote provider and silently falls back to the offline persona engine,
   publishing an `llm.fallback` event on the bus.
2. **Auto-assignment.** Nothing is hard-wired: pipelines are lists of task
   kinds and the registry scores every agent for every task. Agents can be
   added, removed or re-routed without touching the pipelines.
3. **Observable.** Every task publishes events; the dashboard subscribes over
   WebSocket and lights up agent cards in real time. `/api/events` exposes the
   full history for debugging.
4. **Traceable.** Both pipelines return a `trace` array (step, agent, kind,
   duration, summary) so every reply can be explained step by step.
5. **Graceful degradation.** TTS and singing engines fall back to the offline
   synth whenever a remote adapter is missing or fails. The show must go on.

## Data flow: a chat turn

1. `POST /api/chat` -> `Crew.chat(text, persona_id)`.
2. Director-grade steps run in order: moderate, recall, feel, chat, stylize.
3. The masked, styled reply is stored in memory together with the user input.
4. Voice, Animator and Motion agents produce audio, expression and motion.
5. The response carries reply + audio + envelope + expression + trace; the
   dashboard plays the audio, drives lip-sync and updates the crew view over
   the WebSocket.
