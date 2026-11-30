"""The 20-agent selftest show: boots the crew, then runs a scripted performance."""

from __future__ import annotations

import base64
import os
import tempfile
from pathlib import Path

from . import APP_NAME, __version__
from .config import Settings
from .core.orchestrator import Crew

LINE = "-" * 64


def _print_agent_table(crew: Crew) -> None:
    print(f"  {'AGENT':<12}{'ROLE':<15}{'KINDS'}")
    for agent in crew.registry.agents:
        kinds = ", ".join(agent.kinds) or "-"
        print(f"  {agent.name:<12}{agent.role:<15}{kinds}")


def _print_trace(trace: list) -> None:
    for step in trace:
        print(f"    {step['step']:>2}. {step['agent']:<12} [{step['kind']:<12}]"
              f" {step['summary']:<44} {step['ms']:>7.1f} ms")


def run() -> int:
    if os.getenv("AURA_DATA_DIR"):
        settings = Settings.from_env()
    else:
        settings = Settings(data_dir=Path(tempfile.mkdtemp(prefix="aura-selftest-")))
    settings.ensure_data_dir()

    print(LINE)
    print(f"  {APP_NAME} v{__version__} - 20-agent selftest show")
    print(LINE)

    ok = True

    print("\n[1/5] BOOTING THE CREW")
    crew = Crew(settings)
    print(f"  {len(crew.registry.agents)} agents registered, persona library: {len(crew.personas)}")
    _print_agent_table(crew)

    print("\n[2/5] SELF-CHECK (Tester agent)")
    report = crew.assign("selfcheck", {})
    for check in report["checks"]:
        mark = "PASS" if check["ok"] else "FAIL"
        print(f"  [{mark}] {check['name']:<20}{check['detail']}")
        ok = ok and check["ok"]

    print("\n[3/5] CHAT PIPELINE (8 agents, auto-assigned)")
    result = crew.chat("Hello AURA! My name is Vinh and I love neon lights. Who are you?")
    _print_trace(result["trace"])
    print(f"\n  {result['persona']['name']}> {result['reply']}")
    print(
        f"  emotion={result['emotion']['emotion']} flagged={result['flagged']} "
        f"speech={result['duration']:.1f}s"
    )

    print("\n[4/5] SONG PIPELINE (Lyrics -> Composer -> Singer -> Reviewer)")
    song = crew.perform(theme="neon city nights", mood="epic")
    _print_trace(song["trace"])
    print(f"\n  key={song['melody']['key']} bpm={song['melody']['bpm']} duration={song['duration']:.1f}s")
    print(f"  review: {song['review']['verdict']} ({song['review']['score']}/100)")
    print("  lyrics preview:")
    for line in song["lyrics"].splitlines()[:4]:
        print(f"    | {line}")
    wav = base64.b64decode(song["audio_b64"])
    if wav[:4] != b"RIFF":
        ok = False
        print("  [FAIL] song audio is not a valid WAV")
    else:
        demo = settings.data_dir / "demo_song.wav"
        demo.write_bytes(wav)
        print(f"  demo song saved to {demo}")

    print("\n[5/5] ANALYTICS")
    summary = crew.assign("analytics", {})["summary"]
    print(f"  tasks executed: {summary['tasks_done']}, avg latency: {summary['avg_ms']} ms")
    print(f"  memory: {summary['memory']}")

    print(LINE)
    if ok:
        print("  RESULT: ALL SYSTEMS GO - the 20-agent crew is show-ready.")
        print(LINE)
        return 0
    print("  RESULT: FAILURES DETECTED - see the FAILED checks above.")
    print(LINE)
    return 1


if __name__ == "__main__":
    raise SystemExit(run())
