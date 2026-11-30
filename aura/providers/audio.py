"""Pure-stdlib audio synthesis: WAV rendering, animalese speech and vocal song rendering.

No numpy, no external models - everything runs offline in milliseconds, which is
why the demo works with zero API keys while real providers can be plugged in later.
"""

from __future__ import annotations

import io
import math
import random
import re
import struct
import wave

SR = 22050
_A4 = 440.0

VOWEL_HARMONICS = {
    "a": ((1, 1.0), (2, 0.55), (3, 0.28), (4, 0.12)),
    "e": ((1, 1.0), (2, 0.60), (3, 0.35), (4, 0.18), (5, 0.08)),
    "o": ((1, 1.0), (2, 0.75), (3, 0.50), (4, 0.30)),
    "u": ((1, 1.0), (2, 0.80), (3, 0.60), (4, 0.35)),
}

_VOWEL_RE = re.compile(
    r"[bcdfghjklmnpqrstvwxzđ]*[aeiouyàáảãạăằắẳẵặâầấẩẫậèéẻẽẹêềếểễệ"
    r"ìíỉĩịòóỏõọôồốổỗộơờớởỡợùúủũụưừứửữựỳýỷỹỵ]+[bcdfghjklmnpqrstvwxzđ]*"
)


def note_freq(midi: float) -> float:
    return _A4 * (2.0 ** ((midi - 69) / 12.0))


def _adsr(samples: list, sr: int = SR, attack: float = 0.02, release: float = 0.08) -> list:
    n = len(samples)
    if n == 0:
        return samples
    a = min(max(1, int(attack * sr)), max(1, n // 3))
    r = min(max(1, int(release * sr)), max(1, n // 3))
    out = list(samples)
    for i in range(min(a, n)):
        out[i] *= i / a
    for i in range(min(r, n)):
        out[n - 1 - i] *= i / r
    return out


def tone(
    freq: float,
    dur: float,
    amp: float = 0.5,
    harmonics: tuple = ((1, 1.0), (2, 0.45), (3, 0.22), (4, 0.12)),
    vibrato_hz: float = 5.5,
    vibrato_depth: float = 0.012,
    sr: int = SR,
) -> list:
    """Render one harmonic tone with vibrato and an ADSR-ish envelope."""
    n = max(1, int(dur * sr))
    out = [0.0] * n
    w1 = 2 * math.pi * vibrato_hz / sr
    for i in range(n):
        f = freq * (1.0 + vibrato_depth * math.sin(w1 * i))
        s = 0.0
        for k, a in harmonics:
            s += a * math.sin(2 * math.pi * f * k * i / sr)
        out[i] = s * amp
    return _adsr(out, sr)


def sine(freq: float, dur: float, amp: float = 0.2, sr: int = SR) -> list:
    n = max(1, int(dur * sr))
    w = 2 * math.pi * freq / sr
    return [amp * math.sin(w * i) for i in range(n)]


def mix(tracks: list) -> list:
    if not tracks:
        return []
    n = max(len(t) for t in tracks)
    out = [0.0] * n
    for track in tracks:
        for i, x in enumerate(track):
            out[i] += x
    peak = max(1e-9, max(abs(x) for x in out))
    if peak > 0.95:
        out = [x * 0.95 / peak for x in out]
    return out


def to_wav(samples: list, sr: int = SR) -> bytes:
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(sr)
        frames = bytearray()
        for x in samples:
            v = max(-1.0, min(1.0, x))
            frames += struct.pack("<h", int(v * 32767))
        w.writeframes(bytes(frames))
    return buf.getvalue()


def envelope_of(samples: list, sr: int = SR, frames: int = 48) -> list:
    """RMS loudness envelope used by the dashboard for lip-sync."""
    if not samples:
        return [0.0] * frames
    chunk = max(1, len(samples) // frames)
    env = []
    for i in range(0, len(samples), chunk):
        seg = samples[i : i + chunk]
        rms = math.sqrt(sum(x * x for x in seg) / max(1, len(seg)))
        env.append(min(1.0, rms * 2.4))
    while len(env) < frames:
        env.append(0.0)
    return env[:frames]


def syllables(text: str) -> list:
    found = _VOWEL_RE.findall(text.lower())
    if not found:
        found = re.findall(r"\w+", text.lower())
    return found[:64] or ["la"]


def speak_samples(
    text: str,
    base_pitch: float = 215.0,
    speed: float = 1.0,
    seed: int = 7,
) -> list:
    """Animalese-style speech: every syllable becomes a pitched blip."""
    rnd = random.Random(seed)
    speed = max(0.5, speed)
    out: list = []
    for syl in syllables(text):
        semis = rnd.uniform(-4.0, 7.0)
        f = base_pitch * (2.0 ** (semis / 12.0))
        dur = (0.05 + 0.02 * rnd.random()) / speed
        out.extend(
            tone(
                f,
                dur,
                amp=0.40,
                harmonics=((1, 1.0), (2, 0.5), (3, 0.22)),
                vibrato_hz=9.0,
                vibrato_depth=0.02,
            )
        )
        out.extend([0.0] * int(SR * 0.02))
    if not out:
        out = tone(base_pitch, 0.1, amp=0.3)
    return out


def render_song(melody: dict, voice: dict | None = None) -> tuple:
    """Render a melody dict into (wav_bytes, envelope, duration_seconds).

    Lead voice sings each note with vowel timbre; a soft pad follows the chords.
    """
    voice = voice or {}
    spb = 60.0 / max(30.0, float(melody.get("bpm", 120)))
    amp = float(voice.get("amp", 0.5))

    lead: list = []
    for note in melody["notes"]:
        f = note_freq(note["midi"])
        dur = max(0.08, float(note["beats"]) * spb * 0.95)
        harm = VOWEL_HARMONICS.get(note.get("vowel", "a"), VOWEL_HARMONICS["a"])
        lead.extend(tone(f, dur, amp=amp, harmonics=harm, vibrato_hz=5.5, vibrato_depth=0.018))
        lead.extend([0.0] * int(SR * 0.015))

    pad_total = len(lead)
    chords = melody.get("chords") or []
    n_ch = max(1, len(chords))
    per = max(1, pad_total // n_ch)
    pad: list = []
    for i in range(n_ch):
        chord = chords[i % len(chords)]["midi"] if chords else [57, 61, 64]
        seg = [0.0] * per
        for m in chord:
            seg = [a + b for a, b in zip(seg, sine(note_freq(m), per / SR, amp=0.08))]
        pad.extend(seg)
    if len(pad) < pad_total:
        pad.extend([0.0] * (pad_total - len(pad)))

    mixed = mix([pad[:pad_total], lead])
    return to_wav(mixed), envelope_of(mixed), len(mixed) / SR
