# Singing Engine

AURA sings real, playable audio offline - no GPU, no downloads, no keys.

## Pipeline

```mermaid
flowchart LR
    A[Theme or lyrics] --> B[Lyrics agent]
    B --> C[Composer agent]
    C --> D[Singer agent]
    D --> E[WAV audio + envelope]
    C -.-> F[Reviewer agent]
    B --> F
```

1. **Lyrics agent** - takes your lyrics or writes mood-matched verses in
   English or Vietnamese (theme language is auto-detected by diacritics).
2. **Composer agent** - maps the mood to a scale and tempo, walks a melodic
   pattern across the lyrics' syllables, and lays down a I - vi - IV - V chord
   progression (minor triads for sad/epic moods).
3. **Singer agent** - renders the melody: each note is a harmonic stack with
   vowel-shaped timbre, vibrato and an attack/release envelope, over a soft
   chord pad. Output is mono 22.05 kHz 16-bit WAV plus a 48-frame RMS envelope
   the dashboard uses for lip-sync.
4. **Reviewer agent** - QA gate: checks safety and structure, returns a score
   and verdict.

## Mood presets

| Mood | Root | Scale | Default BPM |
|------|------|-------|-------------|
| happy | A4 | major pentatonic | 126 |
| calm | F4 | major pentatonic | 88 |
| sad | A3 | minor pentatonic | 72 |
| epic | E4 | minor (Hirajoshi-like) | 104 |

Songs are capped at 40 notes so a performance stays short and snappy (usually
8-15 seconds).

## Vowel timbres

Each line of lyrics cycles through vowels `a`, `o`, `e`, `u`; every vowel has
its own harmonic recipe (how much 2nd, 3rd, 4th... harmonic shines through),
which is what makes the synth sound "vocal" rather than like a beep track.

## Personas change the voice

The persona's `voice.amp` scales the lead voice loudness. `base_pitch` does
not tune the melody (the composer owns the notes) but drives the animalese
speech synth, so each of the 12 models sounds distinct when talking.

## Plugging a real singing API

Set `AURA_SING_PROVIDER=suno` and `AURA_SUNO_API_KEY=...` to enable the
Suno-style adapter in `aura/providers/sing.py`. It is intentionally shaped as
a template: point it at your real endpoint and every failure still falls back
to the offline synth. Local engines such as DiffSinger, RVC or so-vits-svc can
be added the same way - keep the return contract:

```python
{
    "audio_b64": "<base64>",
    "mime": "audio/wav",
    "envelope": [0.0 .. 1.0, ...],   # ~48 frames for lip-sync
    "duration": 12.5,
    "provider": "your-engine",
}
```

## Try it from the terminal

```bash
python -m aura sing --theme "neon city nights" --mood epic --out demo.wav
```
