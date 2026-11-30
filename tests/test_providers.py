import base64
import math

from aura.providers.audio import (
    SR,
    envelope_of,
    note_freq,
    render_song,
    sine,
    syllables,
    to_wav,
    tone,
)
from aura.providers.llm import OfflinePersonaLLM, OpenAICompatLLM, ProviderUnavailable, SafeLLM
from aura.providers.music import MOODS, compose
from aura.core.persona import load_personas

PERSONAS = load_personas()
AURA = PERSONAS["aura"]


def test_note_freq_reference_a4():
    assert math.isclose(note_freq(69), 440.0, rel_tol=1e-9)
    assert math.isclose(note_freq(81), 880.0, rel_tol=1e-6)


def test_tone_and_sine_shapes():
    t = tone(440.0, 0.1, amp=0.5)
    assert len(t) == int(0.1 * SR)
    s = sine(440.0, 0.05, amp=0.2)
    assert len(s) == int(0.05 * SR)


def test_to_wav_produces_valid_header():
    wav = to_wav(tone(440.0, 0.05))
    assert wav[:4] == b"RIFF"
    assert wav[8:12] == b"WAVE"
    assert len(wav) > 44


def test_envelope_length():
    env = envelope_of(tone(440.0, 0.5))
    assert len(env) == 48
    assert all(0.0 <= v <= 1.0 for v in env)


def test_syllables_en_and_vi():
    chunks = syllables("hello world")
    assert chunks
    assert all(any(v in c for v in "aeiouy") for c in chunks), "every chunk needs a vowel"
    assert len(chunks) <= 6
    vi = syllables("xin chào bạn")
    assert len(vi) >= 2
    assert syllables("!!!") == ["la"]
    assert syllables("") == ["la"]


def test_compose_basic_shape():
    melody = compose("neon rain is falling tonight", mood="epic", tempo=100)
    assert melody["bpm"] == 100
    assert melody["mood"] == "epic"
    assert melody["notes"]
    assert melody["chords"]
    for note in melody["notes"]:
        assert 40 <= note["midi"] <= 100
        assert note["beats"] > 0
        assert note["vowel"] in ("a", "o", "e", "u")


def test_compose_caps_song_length():
    long_lyrics = "\n".join(f"line number {i} with many syllables inside" for i in range(20))
    melody = compose(long_lyrics, mood="happy")
    assert len(melody["notes"]) <= 40


def test_compose_moods_differ():
    moods = {name: MOODS[name]["bpm"] for name in MOODS}
    assert moods["sad"] < moods["happy"]


def test_render_song_real_wav():
    melody = compose("la la la la la la", mood="happy")
    wav, env, duration = render_song(melody, AURA.voice)
    assert wav[:4] == b"RIFF"
    assert 1.0 < duration < 30.0
    assert len(env) == 48
    assert base64.b64encode(wav)


def test_offline_llm_is_deterministic():
    llm = OfflinePersonaLLM()
    a = llm.generate(AURA, "who are you", [], "neutral")
    b = llm.generate(AURA, "who are you", [], "neutral")
    assert a == b
    assert "AURA" in a


def test_offline_llm_reacts_to_memory_and_emotion():
    llm = OfflinePersonaLLM()
    sad = llm.generate(AURA, "today is hard", [], "sad")
    assert "listening" in sad or "hard" in sad or "music" in sad
    mem = llm.generate(AURA, "what about last time", [{"key": "k", "value": "loved neon lights"}], "neutral")
    assert "neon lights" in mem


def test_safe_llm_falls_back_on_provider_error(crew):
    class Broken:
        name = "broken"

        def generate(self, *args, **kwargs):
            raise ProviderUnavailable("api down")

    fallback_seen = []

    class Spy(OfflinePersonaLLM):
        def generate(self, *args, **kwargs):
            fallback_seen.append(True)
            return super().generate(*args, **kwargs)

    safe = SafeLLM(Broken(), Spy(), crew.bus)
    reply = safe.generate(AURA, "hello", [], "neutral")
    assert reply
    assert fallback_seen


def test_openai_llm_raises_clean_error():
    llm = OpenAICompatLLM("http://127.0.0.1:1/v1", "test-model", "bad-key", timeout=2.0)
    try:
        llm.generate(AURA, "hi", [], "neutral")
    except ProviderUnavailable:
        pass
    else:
        raise AssertionError("ProviderUnavailable expected")
