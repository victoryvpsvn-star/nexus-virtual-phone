from aura.core.persona import get_persona, load_personas


def test_twelve_personas_ship_with_aura():
    personas = load_personas()
    assert len(personas) == 12
    expected = {
        "aura", "nova", "luna", "hikari", "sora", "kaisen",
        "mochi", "seraphine", "byte", "yuki", "rave", "sensei",
    }
    assert set(personas.keys()) == expected


def test_every_persona_has_voice_and_style():
    personas = load_personas()
    for pid, persona in personas.items():
        assert persona.voice.get("base_pitch", 0) > 100, pid
        assert persona.greeting, pid
        assert persona.catchphrase, pid
        assert len(persona.traits) >= 3, pid
        assert persona.color.startswith("#"), pid


def test_get_persona_falls_back_to_aura():
    personas = load_personas()
    assert get_persona(personas, "does-not-exist").id == "aura"
    assert get_persona(personas, None).id == "aura"
    assert get_persona(personas, "nova").id == "nova"


def test_personas_have_distinct_pitches():
    personas = load_personas()
    pitches = {p.id: p.voice["base_pitch"] for p in personas.values()}
    assert len(set(pitches.values())) >= 10, "personas should sound distinct"
    assert pitches["byte"] < pitches["mochi"]
