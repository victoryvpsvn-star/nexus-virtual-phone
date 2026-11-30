# HTTP API

Base URL: `http://localhost:8000`. The dashboard is served from `/` and the
WebSocket stream lives at `/ws`.

| Method | Path | Purpose |
|--------|------|---------|
| GET | `/api/health` | Status, version, agent count. |
| GET | `/api/agents` | All 20 agents with live status and task counts. |
| GET | `/api/personas` | The 12 persona models. |
| GET | `/api/personas/{id}` | One persona. 404 when unknown. |
| POST | `/api/chat` | Full conversation show (reply + audio + trace). |
| POST | `/api/sing` | Full song pipeline (lyrics + melody + audio + review). |
| POST | `/api/tts` | Text to speech only. |
| POST | `/api/listen` | Transcript passthrough / Whisper hook. |
| POST | `/api/translate` | EN/VI phrasebook translation. |
| POST | `/api/assign` | Route any raw task kind to the crew (great for testing). |
| GET/POST | `/api/memory` | Read or add long-term facts. |
| GET | `/api/events` | Recent event-bus history. |
| GET | `/api/stats` | Aggregate crew statistics. |
| GET/POST | `/api/config` | View or change provider settings at runtime (keys masked). |

## Examples

### Chat

```bash
curl -s -X POST localhost:8000/api/chat \
  -H 'Content-Type: application/json' \
  -d '{"text": "Hello AURA! Who are you?", "persona_id": "nova"}'
```

Response (trimmed):

```json
{
  "reply": "Hiii! Nova here...",
  "emotion": {"emotion": "joy", "intensity": 0.4},
  "audio_b64": "UklGRiQAAABXQVZF...",
  "mime": "audio/wav",
  "duration": 3.2,
  "tts_provider": "offline-animalese",
  "expression": {"hue": 320, "tilt": 6, "aura": 0.6, "eye": "sparkle"},
  "motion": {"type": "bounce", "bpm": 96.5, "gesture": "heart"},
  "trace": [
    {"step": 1, "kind": "moderate", "agent": "Moderator", "ms": 0.3, "summary": "clean"},
    {"step": 2, "kind": "recall", "agent": "Memory", "ms": 0.1, "summary": "2 memories found"}
  ]
}
```

### Sing

```bash
curl -s -X POST localhost:8000/api/sing \
  -H 'Content-Type: application/json' \
  -d '{"theme": "neon city nights", "mood": "epic", "tempo": 120}'
```

Response carries `lyrics`, `melody` (bpm, key, notes, chords), `audio_b64`,
`mime`, `duration`, `envelope`, `sing_provider`, `flagged`, the `review`
verdict and the full agent `trace`.

### Direct agent routing

```bash
curl -s -X POST localhost:8000/api/assign \
  -H 'Content-Type: application/json' \
  -d '{"kind": "translate", "payload": {"text": "thank you", "target": "vi"}}'
```

## WebSocket events

Connect to `ws://localhost:8000/ws`. First frame:

```json
{"topic": "hello", "agents": [ ... 20 agent snapshots ... ]}
```

Then every crew event arrives as it happens:

| topic | Meaning |
|-------|---------|
| `task.assigned` | A task was routed to an agent. |
| `task.done` | The agent finished (includes ms and kind). |
| `task.error` | The agent raised; the crew logs and continues. |
| `llm.fallback` | Remote LLM failed; offline engine took over. |
| `crew.reconfigured` | Settings changed via `/api/config`. |

## Notes

- Audio fields are base64; decode and wrap in a `data:<mime>;base64,` URI to play.
- `/api/config` never persists keys to disk - use `.env` for that.
- Errors use FastAPI's `{"detail": "..."}` shape with 400/404/422/500 codes.
