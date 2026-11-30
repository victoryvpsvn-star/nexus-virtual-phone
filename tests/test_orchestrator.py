import base64

from aura.agents.base import UnknownTaskError


def test_chat_pipeline_steps(crew):
    result = crew.chat("Hello AURA! My name is Vinh. Who are you?")
    kinds = [step["kind"] for step in result["trace"]]
    assert kinds == ["moderate", "recall", "feel", "chat", "stylize", "speak", "animate", "motion"]
    agents = [step["agent"] for step in result["trace"]]
    assert len(set(agents)) >= 7, "chat pipeline should involve many distinct agents"
    assert result["reply"]
    assert base64.b64decode(result["audio_b64"])[:4] == b"RIFF"


def test_chat_remembers_the_name(crew):
    crew.chat("Hi! My name is Linh")
    facts = {f["key"]: f["value"] for f in crew.memory.facts(50)}
    assert facts.get("user:name") == "Linh"


def test_chat_flags_rude_input(crew):
    result = crew.chat("you are so stupid my friend")
    assert result["flagged"] is True
    assert "stupid" not in result["reply"].lower()


def test_perform_pipeline_steps(crew):
    song = crew.perform(theme="neon city nights", mood="epic")
    kinds = [step["kind"] for step in song["trace"]]
    assert kinds == ["moderate", "write_lyrics", "compose", "sing", "review", "animate"]
    assert song["review"]["verdict"] == "pass"
    assert base64.b64decode(song["audio_b64"])[:4] == b"RIFF"
    assert song["duration"] > 3
    assert len(song["melody"]["notes"]) >= 8


def test_perform_accepts_custom_lyrics(crew):
    lyrics = "sao dem nay sang qua\nnhu anh trong mat em\nla la la la la\nhoi nao quen di dau"
    song = crew.perform(lyrics=lyrics, mood="calm")
    assert song["lyrics"] == lyrics
    assert song["melody"]["bpm"] == 88


def test_task_stats_increment(crew):
    before = {a.name: a.tasks_done for a in crew.registry.agents}
    crew.assign("feel", {"text": "good vibes"})
    after = {a.name: a.tasks_done for a in crew.registry.agents}
    assert after["Emotion"] == before["Emotion"] + 1


def test_plan_uses_song_pipeline_for_sing_intent(crew):
    assert "compose" in crew.plan("sing")["plan"]
    assert "chat" in crew.plan("chat")["plan"]


def test_perform_gates_flagged_content(crew):
    rude = "you are stupid\nla la la la\nla la la la\nla la la la"
    song = crew.perform(lyrics=rude, mood="happy")
    assert song["flagged"] is True
    assert "stupid" not in song["lyrics"].lower()
    assert song["review"]["verdict"] == "pass"


def test_unknown_task_lists_known_kinds(crew):
    try:
        crew.assign("not-a-kind", {})
    except UnknownTaskError as exc:
        assert "write_lyrics" in str(exc)
    else:
        raise AssertionError("UnknownTaskError expected")
