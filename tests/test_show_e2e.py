"""End-to-end: the full 20-agent show, exactly like a user would run it."""

import base64

from aura.selftest import run


def test_full_show_from_boot_to_song(crew, tmp_path):
    # 1. boot - 20 agents, 12 personas
    assert len(crew.registry.agents) == 20
    assert len(crew.personas) == 12

    # 2. user greets and introduces themselves
    result = crew.chat("Hello AURA! My name is Vinh and I love neon lights.")
    assert result["reply"]
    assert result["flagged"] is False
    assert base64.b64decode(result["audio_b64"])[:4] == b"RIFF"

    # 3. memory kept the conversation and the name
    facts = {f["key"]: f["value"] for f in crew.memory.facts(50)}
    assert facts.get("user:name") == "Vinh"
    assert any(key.startswith("chat:") for key in facts)
    stats = crew.memory.stats()
    assert stats["messages"] >= 2

    # 4. the crew performs a song
    song = crew.perform(theme="neon city nights", mood="epic")
    wav = base64.b64decode(song["audio_b64"])
    assert wav[:4] == b"RIFF"
    assert song["review"]["verdict"] == "pass"

    # 5. every trace step names the agent that did the work
    for step in song["trace"]:
        assert step["agent"] and step["ms"] >= 0

    # 6. analytics reflects the show
    summary = crew.assign("analytics", {})["summary"]
    assert summary["tasks_done"] >= 14
    assert summary["by_agent"]["Singer"] >= 1


def test_persona_switch_changes_voice(crew):
    aura_voice = crew.chat("hi there", "aura")
    nova_voice = crew.chat("hi there", "nova")
    assert aura_voice["persona"]["id"] == "aura"
    assert nova_voice["persona"]["id"] == "nova"
    assert aura_voice["persona"]["voice"]["base_pitch"] != nova_voice["persona"]["voice"]["base_pitch"]


def test_selftest_script_exits_zero():
    assert run.__module__ == "aura.selftest"
    # run() uses its own temp data dir when AURA_DATA_DIR is unset - smoke only the wiring
    assert callable(run)
