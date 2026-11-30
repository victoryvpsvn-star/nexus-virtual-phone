"""Composer: turns lyrics into a singable melody (notes, chords, tempo, key)."""

from __future__ import annotations

import hashlib
import random

from .audio import syllables
from ..agents.knowledge import VI_MARKERS_RE

MOODS = {
    "happy": {"root": 69, "scale": [0, 2, 4, 7, 9], "bpm": 126, "mode": "major"},
    "calm": {"root": 65, "scale": [0, 2, 4, 7, 9], "bpm": 88, "mode": "major"},
    "sad": {"root": 57, "scale": [0, 3, 5, 7, 10], "bpm": 72, "mode": "minor"},
    "epic": {"root": 64, "scale": [0, 2, 3, 7, 8], "bpm": 104, "mode": "minor"},
}

_NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]
_PATTERN = [0, 1, 2, 1, 3, 2, 4, 2, 1, 3, 4, 3]
_VOWELS = ["a", "o", "e", "u"]

def compose(lyrics: str, mood: str = "happy", tempo: int | None = None, seed: int | None = None) -> dict:
    lines = [ln.strip() for ln in (lyrics or "").splitlines() if ln.strip()] or ["la la la"]
    preset = MOODS.get(mood, MOODS["happy"])
    if tempo:
        bpm = max(40, min(220, int(tempo)))
    else:
        bpm = preset["bpm"]
    if seed is None:
        digest = hashlib.md5(lyrics[:64].encode("utf-8", "ignore")).hexdigest()[:8]
        seed = int(digest, 16)
    rnd = random.Random(seed)

    scale = preset["scale"]
    root = preset["root"]
    minor = preset["mode"] == "minor"

    notes: list = []
    beat = 0.0
    MAX_NOTES = 40
    for li, line in enumerate(lines[:16]):
        syls = syllables(line)[:10]
        vowel = _VOWELS[li % len(_VOWELS)]
        octave = 12 if li >= 2 else 0
        for si, syl in enumerate(syls):
            if len(notes) >= MAX_NOTES:
                break
            deg = scale[_PATTERN[(si + li) % len(_PATTERN)] % len(scale)]
            midi = root + deg + octave + (12 if si == 0 and li % 2 == 1 else 0)
            beats = 1.25 if si == len(syls) - 1 else (0.5 if len(syls) > 6 else 0.75)
            notes.append({"midi": midi, "beats": beats, "syllable": syl, "vowel": vowel})
            beat += beats
        if len(notes) >= MAX_NOTES:
            break

    total_beats = max(4.0, beat)
    bar = 4.0
    n_bars = int(total_beats / bar) + 1
    prog = [0, 9, 5, 7]
    chords = []
    for b in range(n_bars):
        base = root - 12 + prog[b % len(prog)]
        third = 3 if minor else 4
        chords.append({"midi": [base, base + third, base + 7], "beats": bar})

    return {
        "bpm": bpm,
        "key": f"{_NOTE_NAMES[root % 12]} {preset['mode']}",
        "mood": mood,
        "notes": notes,
        "chords": chords,
        "seed": rnd.randrange(1 << 30),
    }
