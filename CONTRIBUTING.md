# Contributing to AURA

Thanks for your interest in improving AURA. Contributions of every size are welcome.

## How to set up a development environment

```bash
git clone https://github.com/victoryvpsvn-star/terax-ai.git
cd terax-ai
python -m venv .venv && source .venv/bin/activate
pip install -r requirements.txt
pytest -q            # everything must stay green
python -m aura selftest   # the 20-agent show must pass
```

## Ground rules

1. Every new agent must subclass `aura.agents.base.BaseAgent`, declare its
   `kinds` and `capabilities`, and be registered in `aura/agents/__init__.py`.
2. Offline-first: features must work with zero API keys. Wrap paid providers
   behind graceful fallbacks and emit a `provider.fallback` event on the bus.
3. Tests: add or extend tests in `tests/` for any behavioral change.
4. No secrets in code. Configuration belongs in `.env` (never committed).
5. Keep the dashboard dependency-free: plain HTML/CSS/JS only.

## Pull requests

- One logical change per PR.
- Describe what changed and why.
- Make sure `pytest -q` and `python -m aura selftest` pass locally.

## Areas that need love

- Real Live2D / VRM rendering in the dashboard stage.
- More persona presets (we ship 12, the sky is the limit).
- Additional singing backends (DiffSinger, RVC, so-vits-svc adapters).
- Whisper-based ASR for the Listener agent.
