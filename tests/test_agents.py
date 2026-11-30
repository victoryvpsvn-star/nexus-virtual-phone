import base64

import pytest

from aura.agents.base import UnknownTaskError
from aura.providers.music import compose


def _payload(kind):
    payloads = {
        "plan": {"intent": "chat"},
        "chat": {"text": "hello there friend", "persona": "aura", "emotion": "joy", "memories": []},
        "stylize": {"text": "hello there friend", "persona": "aura", "emotion": "joy"},
        "feel": {"text": "i am so happy and awesome today!"},
        "remember": {"key": "test:key", "value": "test value"},
        "recall": {"query": "test value"},
        "moderate": {"text": "you are stupid"},
        "translate": {"text": "hello", "target": "vi"},
        "research": {"query": "how does singing work"},
        "listen": {"transcript": "captured words"},
        "write_lyrics": {"theme": "neon rain"},
        "compose": {"lyrics": "la la la la la la", "mood": "happy"},
        "sing": {"melody": compose("la la la la la la", mood="happy"), "persona": "aura"},
        "speak": {"text": "aura speaking check", "persona": "aura"},
        "animate": {"emotion": "joy", "intensity": 0.8},
        "motion": {"emotion": "joy", "envelope": [0.5, 0.2, 0.1]},
        "schedule": {"action": "add", "title": "debut stream", "when": "friday 20:00"},
        "analytics": {},
        "plugin": {"name": "Echo"},
        "review": {"text": "line one\nline two\nline three\nline four", "kind": "lyrics"},
        "selfcheck": {},
    }
    return payloads[kind]


EXPECTED_AGENT = {
    "plan": "Director", "chat": "Chat", "stylize": "Persona", "feel": "Emotion",
    "remember": "Memory", "recall": "Memory", "moderate": "Moderator",
    "translate": "Translator", "research": "Researcher", "listen": "Listener",
    "write_lyrics": "Lyrics", "compose": "Composer", "sing": "Singer",
    "speak": "Voice", "animate": "Animator", "motion": "Motion",
    "schedule": "Scheduler", "analytics": "Analytics", "plugin": "Coder",
    "review": "Reviewer", "selfcheck": "Tester",
}

EXPECTED_KEYS = {
    "plan": ("plan",), "chat": ("reply",), "stylize": ("text",),
    "feel": ("emotion",), "remember": ("stored",), "recall": ("facts",),
    "moderate": ("flagged",), "translate": ("translated",),
    "research": ("snippets",), "listen": ("text",), "write_lyrics": ("lyrics",),
    "compose": ("melody",), "sing": ("audio_b64",), "speak": ("audio_b64",),
    "animate": ("expression",), "motion": ("motion",), "schedule": ("stored",),
    "analytics": ("summary",), "plugin": ("template",), "review": ("verdict",),
    "selfcheck": ("checks", "passed"),
}


def test_all_twenty_kinds_route_and_answer(crew):
    for kind in EXPECTED_AGENT:
        result = crew.assign(kind, _payload(kind))
        assert isinstance(result, dict), kind
        for key in EXPECTED_KEYS[kind]:
            assert key in result, f"{kind} must return {key}"


def test_every_kind_is_claimed_by_the_right_agent(crew):
    from aura.agents.base import Task

    for kind, agent_name in EXPECTED_AGENT.items():
        task = Task(kind=kind, payload={})
        assert crew.registry.pick(task) is not None
        assert crew.registry.pick(task).name == agent_name


def test_sing_and_speak_return_real_wav(crew):
    for kind in ("sing", "speak"):
        result = crew.assign(kind, _payload(kind))
        raw = base64.b64decode(result["audio_b64"])
        assert raw[:4] == b"RIFF", f"{kind} audio must be WAV"
        assert result["duration"] > 0


def test_unknown_kind_raises(crew):
    with pytest.raises(UnknownTaskError):
        crew.assign("teleport", {"x": 1})


def test_tester_agent_selfcheck_all_pass(crew):
    report = crew.assign("selfcheck", {})
    assert report["passed"] is True
    assert len(report["checks"]) == 6
    assert all(c["ok"] for c in report["checks"])
