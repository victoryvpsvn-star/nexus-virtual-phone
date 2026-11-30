"""Command line interface: serve, selftest, chat, sing, agents."""

from __future__ import annotations

import argparse
import base64
import sys

from . import APP_NAME, __version__


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="aura",
        description=f"{APP_NAME} v{__version__} - AI VTuber & 20-agent orchestration platform",
    )
    sub = parser.add_subparsers(dest="command")

    serve = sub.add_parser("serve", help="run the dashboard + API server")
    serve.add_argument("--host", default=None)
    serve.add_argument("--port", type=int, default=None)

    sub.add_parser("selftest", help="run the full 20-agent selftest show")

    chat = sub.add_parser("chat", help="chat with AURA in the terminal")
    chat.add_argument("--persona", default=None, help="persona id (aura, nova, luna...)")

    sing = sub.add_parser("sing", help="write lyrics, compose and sing offline")
    sing.add_argument("--theme", default="", help="song theme")
    sing.add_argument("--lyrics", default="", help="exact lyrics (multi-line string)")
    sing.add_argument("--mood", default="happy", choices=["happy", "calm", "sad", "epic"])
    sing.add_argument("--tempo", type=int, default=None)
    sing.add_argument("--persona", default=None)
    sing.add_argument("--out", default="aura-song.wav", help="output wav path")

    sub.add_parser("agents", help="list the 20 agents and their capabilities")
    return parser


def main(argv=None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)

    if args.command == "serve":
        from .config import Settings

        settings = Settings.from_env()
        host = args.host or settings.host
        port = args.port or settings.port
        import uvicorn

        uvicorn.run("aura.server.app:app", host=host, port=port, log_level="info")
        return 0

    if args.command == "selftest":
        from .selftest import run

        return run()

    if args.command == "chat":
        from .config import Settings
        from .core.orchestrator import Crew

        crew = Crew(Settings.from_env())
        persona_id = args.persona or crew.settings.persona
        persona = crew.personas.get(persona_id, crew.personas["aura"])
        print(f"{APP_NAME} v{__version__} - chatting with {persona.name}. Type 'exit' to quit.")
        while True:
            try:
                text = input("you> ").strip()
            except (EOFError, KeyboardInterrupt):
                print()
                return 0
            if not text:
                continue
            if text.lower() in ("exit", "quit", "q"):
                return 0
            result = crew.chat(text, persona.id)
            print(f"{persona.name.lower()}> {result['reply']}")
            print(
                f"   [emotion={result['emotion']['emotion']} "
                f"steps={len(result['trace'])} speech={result['duration']:.1f}s]"
            )

    if args.command == "sing":
        from .config import Settings
        from .core.orchestrator import Crew
        from pathlib import Path

        crew = Crew(Settings.from_env())
        persona_id = args.persona or crew.settings.persona
        result = crew.perform(
            theme=args.theme,
            lyrics=args.lyrics or None,
            mood=args.mood,
            tempo=args.tempo,
            persona_id=persona_id,
        )
        out = Path(args.out)
        out.write_bytes(base64.b64decode(result["audio_b64"]))
        print(f"song written to {out} ({result['duration']:.1f}s, {result['sing_provider']})")
        print("lyrics:")
        print(result["lyrics"])
        verdict = result["review"]["verdict"]
        print(f"review: {verdict} ({result['review']['score']}/100)")
        return 0 if verdict == "pass" else 1

    if args.command == "agents":
        from .config import Settings
        from .core.orchestrator import Crew

        crew = Crew(Settings.from_env())
        print(f"{APP_NAME} crew - 20 agents")
        for agent in crew.registry.agents:
            kinds = ", ".join(agent.kinds) or "-"
            print(f"  {agent.name:<12} {agent.role:<14} kinds: {kinds}")
        return 0

    parser.print_help()
    return 0


if __name__ == "__main__":
    sys.exit(main())
