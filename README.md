<div align="center">

<img src="docs/images/aura-banner.png" alt="AURA banner" width="880" />

# AURA

**The open-source AI VTuber platform - speaks, sings, remembers, and runs a 20-agent crew.**

*Nen tang AI VTuber mo: biet noi, biet hat, nho ban be, va tu dieu hanh do ngu 20 agent. [Xem phien ban tieng Viet](README.vi.md)*

[![CI](https://github.com/victoryvpsvn-star/terax-ai/actions/workflows/ci.yml/badge.svg)](https://github.com/victoryvpsvn-star/terax-ai/actions/workflows/ci.yml)
![License](https://img.shields.io/badge/license-MIT-8b5cf6.svg)
![Python](https://img.shields.io/badge/python-3.10%2B-22d3ee.svg)
![Agents](https://img.shields.io/badge/agents-20-ec4899.svg)
![Personas](https://img.shields.io/badge/models-12-fbbf24.svg)

</div>

---

## What is AURA

AURA is an AI VTuber in the spirit of Neuro-sama: a holographic idol with a
crew of exactly **20 agents** that plan, chat, feel, remember, compose and
sing - orchestrated automatically, without any hard-coded routing. It ships
with **12 persona models**, an offline speech synth, an offline singing
synth that produces real WAV audio, and a neon hologram dashboard. The demo
works with **zero API keys**; plug in OpenAI-compatible LLMs, edge-tts or a
Suno-style singing API whenever you want.

| | |
|---|---|
| ![AURA portrait](docs/images/aura-portrait.png) | ![AURA singing](docs/images/aura-singing.png) |

## Screenshots

| Live Show | Singing Studio | The Crew |
|-----------|----------------|----------|
| ![Live](docs/images/screenshot-live.png) | ![Studio](docs/images/screenshot-studio.png) | ![Crew](docs/images/screenshot-crew.png) |

## Features

- **20 auto-assigned agents** - a Director plans the show; Moderator, Memory,
  Emotion, Lyrics, Composer, Singer, Animator, Reviewer... each claim tasks by
  capability scoring, live-visible on the dashboard.
- **Speaks** - offline "animalese" synth per persona pitch, with an optional
  edge-tts neural voice adapter.
- **Sings** - lyrics agent, composer agent and a vocal synthesizer that
  render real WAV audio with vowel timbres, vibrato and chord pads.
- **12 persona models** - from Nova the gamer gremlin to Seraphine the
  operatic vocalist; each with its own voice, style and color.
- **Remembers** - SQLite long-term memory with keyword recall; teaches itself
  your name, favorite things and past conversations.
- **Bilingual** - English + Vietnamese UI, docs, lyrics and translation.
- **Observable** - every task publishes events; WebSocket drives live agent
  cards, trace chips and lip-sync.
- **Zero-config demo, pro-ready config** - offline by default; OpenAI-compatible
  LLMs, edge-tts and Suno-style APIs plug in via `.env` or runtime Settings.

## Quickstart

```bash
git clone https://github.com/victoryvpsvn-star/terax-ai.git
cd terax-ai
pip install -r requirements.txt
python -m aura serve
```

Open **http://localhost:8000** - the Live Show starts immediately. No keys,
no downloads, no build step.

Docker users:

```bash
docker compose up -d        # then open http://localhost:8000
```

## CLI

```bash
python -m aura selftest                          # full 20-agent show with checks
python -m aura chat --persona nova               # terminal chat
python -m aura sing --theme "neon city nights" --mood epic --out demo.wav
python -m aura agents                            # print the crew roster
```

## The crew

| # | Agent | Kind | Role |
|---|-------|------|------|
| 1 | Director | `plan` | Plans the show, routes every step |
| 2 | Chat | `chat` | Core conversation via LLM provider |
| 3 | Persona | `stylize` | Keeps replies in character |
| 4 | Emotion | `feel` | EN/VI emotion + intensity detection |
| 5 | Memory | `remember` `recall` | SQLite long-term memory |
| 6 | Moderator | `moderate` | Masks unsafe language |
| 7 | Translator | `translate` | EN/VI bridge |
| 8 | Researcher | `research` | Local knowledge base |
| 9 | Listener | `listen` | ASR passthrough + Whisper hook |
| 10 | Lyrics | `write_lyrics` | Writes EN/VI lyrics |
| 11 | Composer | `compose` | Key, tempo, notes, chords |
| 12 | Singer | `sing` | Offline vocal synth |
| 13 | Voice | `speak` | Speech synthesis |
| 14 | Animator | `animate` | Expression, hue, aura |
| 15 | Motion | `motion` | Bounce, sway, gestures |
| 16 | Scheduler | `schedule` | Stream calendar |
| 17 | Analytics | `analytics` | Crew reports |
| 18 | Coder | `plugin` | Generates plugin templates |
| 19 | Reviewer | `review` | QA scoring gate |
| 20 | Tester | `selfcheck` | Live self-diagnostics |

Details in [docs/agents.md](docs/agents.md).

## How a song is made

```mermaid
flowchart LR
    A[Your theme] --> B[Lyrics agent]
    B --> C[Composer agent]
    C --> D[Singer agent]
    D --> E[Real WAV audio]
    B --> F[Reviewer agent]
    D --> F
```

The Composer maps mood to scale and tempo (happy = A major pentatonic 126 bpm,
epic = E minor 104 bpm...), the Singer renders each syllable as a vowel-shaped
harmonic stack with vibrato over a chord pad, and the Reviewer scores the
result. Deep dive: [docs/singing.md](docs/singing.md).

## Dashboard tour

| Tab | What happens there |
|-----|--------------------|
| Live | Chat with any persona; avatar rings react to emotion, waveform follows the voice; full agent trace under every reply. |
| Studio | Theme, mood, tempo -> lyrics, melody and a real WAV you can play and download; pipeline chips light up per agent. |
| Crew | All 20 agents live: status, workload and current task via WebSocket. |
| Memory | Teach AURA facts and browse long-term memory. |
| Settings | Switch LLM/TTS providers at runtime; keys stay in RAM, never stored. |

## Configuration

Copy `.env.example` to `.env`:

| Variable | Default | Meaning |
|----------|---------|---------|
| `AURA_DATA_DIR` | `~/.aura` | Memory DB + generated audio location |
| `AURA_LLM_PROVIDER` | `offline` | `offline` or `openai` (any OpenAI-compatible endpoint) |
| `AURA_LLM_BASE_URL` | `https://api.openai.com/v1` | Also works with Ollama / LM Studio / vLLM |
| `AURA_LLM_MODEL` | `gpt-4o-mini` | Model name |
| `AURA_LLM_API_KEY` | - | Required only for `openai` |
| `AURA_TTS_PROVIDER` | `offline` | `offline` (animalese) or `edge` (needs `pip install edge-tts`) |
| `AURA_SING_PROVIDER` | `offline` | `offline` (vocal synth) or `suno` (your Suno-style API) |

Everything can also be changed live via the Settings tab or `POST /api/config`.

## API

REST + WebSocket - full reference in [docs/api.md](docs/api.md):

```bash
curl -s -X POST localhost:8000/api/chat \
  -H 'Content-Type: application/json' \
  -d '{"text": "Hello AURA! Who are you?", "persona_id": "nova"}'
```

## Project structure

```
aura/            core (bus, memory, orchestrator, personas) + 20 agents + providers + FastAPI server
dashboard/       zero-build neon hologram UI (HTML/CSS/JS)
docs/            architecture, agents, singing, personas, api + character art
tests/           60+ tests: bus, memory, agents, providers, API, end-to-end show
scripts/         selftest runner
.github/         CI workflow (pytest + selftest on 3.10/3.11/3.12)
```

## Testing

```bash
pytest -q                    # 60+ tests
python -m aura selftest      # the 20-agent live show: 6 checks + chat + song
```

The CI pipeline runs both on every push and pull request.

## Roadmap

- [ ] Live2D / VRM model rendering in the stage
- [ ] Whisper ASR wired into the Listener agent by default
- [ ] DiffSinger / RVC singing adapters
- [ ] Twitch / YouTube chat ingestion and TTS overlay
- [ ] More persona models and generated key art per persona

## Contributing

PRs are welcome - see [CONTRIBUTING.md](CONTRIBUTING.md). Keep the demo
offline-first and every new agent tested.

## License

[MIT](LICENSE) - free to use, modify and share. AURA is an original open-source
project inspired by the AI VTuber movement; it is not affiliated with any
commercial VTuber.
