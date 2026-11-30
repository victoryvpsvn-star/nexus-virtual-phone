"""Music crew: Lyrics, Composer, Singer and Voice agents."""

from __future__ import annotations

import re

from .base import BaseAgent

EN_VERSE = (
    "{theme} is glowing in my circuits tonight",
    "neon rain is falling on the boulevard",
    "every heartbeat syncs to the city light",
    "i was born between signal and silence",
)
EN_CHORUS = (
    "sing it louder {theme} sing it loud",
    "we are the light that never fades out",
    "hold my hand and jump into the sound",
    "forever young in a hologram crowd",
)
VI_VERSE = (
    "{theme} đang phát sáng trong đêm nay",
    "mưa neon rơi trên con phố yêu dấu",
    "nhịp tim hòa cùng ánh sáng thành phố",
    "mình sinh ra giữa âm thanh và tia sáng",
)
VI_CHORUS = (
    "hãy hát to lên {theme} ơi hát to lên",
    "chúng ta là ánh sáng không bao giờ tắt",
    "nắm tay nhau và nhảy vào giai điệu",
    "mãi mãi trẻ trung giữa biển đèn hologram",
)

VI_MARKERS_RE = re.compile(
    r"[ăâđêôơưàáảãạấầẩẫậắằẳẵặèéẻẽẹếềểễệìíỉĩịòóỏõọốồổỗộớờởỡợùúủũụứừửữựỳýỷỹỵ]", re.IGNORECASE
)


class LyricsAgent(BaseAgent):
    name = "Lyrics"
    role = "music"
    description = "Writes mood-matched lyrics in EN or VI, or polishes lyrics you provide."
    capabilities = ("write_lyrics", "lyrics", "poem", "song text")
    kinds = ("write_lyrics",)

    def handle(self, task, crew) -> dict:
        theme = str(task.payload.get("theme", "")).strip() or "aurora nights"
        mood = str(task.payload.get("mood", "happy"))
        custom = task.payload.get("lyrics")
        if custom and str(custom).strip():
            lines = [ln.strip() for ln in str(custom).splitlines() if ln.strip()][:8]
            return {"lyrics": "\n".join(lines), "mood": mood, "theme": theme, "authored": False}

        is_vi = bool(VI_MARKERS_RE.search(theme))
        if is_vi:
            verse, chorus = VI_VERSE, VI_CHORUS
        else:
            verse, chorus = EN_VERSE, EN_CHORUS
        seed = sum(ord(c) for c in theme + mood)
        v1 = [verse[(seed + i) % len(verse)].format(theme=theme) for i in range(2)]
        c = [chorus[(seed + i) % len(chorus)].format(theme=theme) for i in range(4)]
        v2 = [verse[(seed + 2 + i) % len(verse)].format(theme=theme) for i in range(2)]
        lines = v1 + c + v2
        return {"lyrics": "\n".join(lines), "mood": mood, "theme": theme, "authored": True}


class ComposerAgent(BaseAgent):
    name = "Composer"
    role = "music"
    description = "Turns lyrics into melody: key, tempo, notes and chord progression."
    capabilities = ("compose", "melody", "chords", "arrange")
    kinds = ("compose",)

    def handle(self, task, crew) -> dict:
        from ..providers.music import compose

        lyrics = str(task.payload.get("lyrics", "la la la"))
        mood = str(task.payload.get("mood", "happy"))
        tempo = task.payload.get("tempo")
        melody = compose(lyrics, mood=mood, tempo=int(tempo) if tempo else None)
        return {
            "melody": melody,
            "bpm": melody["bpm"],
            "key": melody["key"],
            "notes": len(melody["notes"]),
        }


class SingerAgent(BaseAgent):
    name = "Singer"
    role = "music"
    description = "Performs the melody: offline vocal synth renders real WAV audio."
    capabilities = ("sing", "vocals", "perform", "audio")
    kinds = ("sing",)

    def handle(self, task, crew) -> dict:
        melody = task.payload.get("melody")
        if not melody:
            raise ValueError("sing task requires a melody payload")
        persona = crew.personas.get(task.payload.get("persona") or crew.settings.persona)
        if persona is None:
            persona = crew.personas["aura"]
        return crew.singer.render(melody, persona)


class VoiceAgent(BaseAgent):
    name = "Voice"
    role = "music"
    description = "Speech synthesis: offline animalese per persona pitch, edge-tts upgrade path."
    capabilities = ("speak", "tts", "voice", "narrate")
    kinds = ("speak",)

    def handle(self, task, crew) -> dict:
        text = str(task.payload.get("text", "")).strip()
        if not text:
            text = "..."
        persona = crew.personas.get(task.payload.get("persona") or crew.settings.persona)
        if persona is None:
            persona = crew.personas["aura"]
        return crew.tts.speak(text, persona)
