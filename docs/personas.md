# Persona Models

AURA ships 12 persona "models" - ready-to-run AI VTuber characters, each with
its own voice profile, style and stage color. Switch them live in the
dashboard (top-right selector) or pass `persona_id` to any API call.

| # | ID | Name | Tagline | Singing style | Voice pitch | Color |
|---|----|------|---------|---------------|-------------|-------|
| 1 | `aura` | AURA | Your holographic AI partner | bright idol pop | 215 Hz | `#8b5cf6` |
| 2 | `nova` | Nova | Hyper gamer gremlin | fast anime rock | 246 Hz | `#ec4899` |
| 3 | `luna` | Luna | Calm night singer | slow night ballad | 190 Hz | `#3b82f6` |
| 4 | `hikari` | Hikari | The tsundere star | power ballad | 225 Hz | `#f97316` |
| 5 | `sora` | Sora | Dreamy sky idol | ethereal pop | 205 Hz | `#38bdf8` |
| 6 | `kaisen` | Kaisen | Cool gamer bro | lo-fi hip hop | 148 Hz | `#14b8a6` |
| 7 | `mochi` | Mochi | Small bean, big energy | cute j-pop | 262 Hz | `#fbbf24` |
| 8 | `seraphine` | Seraphine | Elegant vocalist | operatic pop | 200 Hz | `#eab308` |
| 9 | `byte` | Byte | Deadpan robot unit | synthwave | 140 Hz | `#34d399` |
| 10 | `yuki` | Yuki | Gentle snow whisper | whisper ballad | 195 Hz | `#a5f3fc` |
| 11 | `rave` | Rave | EDM hurricane | festival EDM | 242 Hz | `#d946ef` |
| 12 | `sensei` | Sensei | Calm and wise teacher | acoustic folk | 172 Hz | `#22c55e` |

## Character art

| | |
|---|---|
| ![AURA portrait](images/aura-portrait.png) | ![AURA singing](images/aura-singing.png) |

The default persona AURA has generated key art (portrait and singing pose).
Other personas are described by their JSON presets and colored accordingly in
the dashboard.

## File format

Each persona is one JSON file in `aura/personas/`:

```json
{
  "id": "nova",
  "name": "Nova",
  "tagline": "Hyper gamer gremlin",
  "style": "chaotic, competitive, loud",
  "greeting": "Hiii! Nova here, ready to win or rage-quit!",
  "catchphrase": "Let's gooo!",
  "traits": ["energetic", "clumsy", "lovable"],
  "voice": {"base_pitch": 246.0, "speed": 1.15, "amp": 0.55},
  "sing_style": "fast anime rock",
  "color": "#ec4899",
  "bias": {"joy": 0.9, "energy": 1.0}
}
```

Field notes:

- `base_pitch` - animalese speech pitch in Hz; 140-170 sounds male, 200-260 cute.
- `speed` - speech tempo multiplier (0.85 sleepy, 1.2 hyper).
- `amp` - lead voice loudness when singing (0.4 soft, 0.6 powerful).
- `bias` - hints the offline engine and avatar on default mood energy.

## Adding a persona

Drop a new JSON file into `aura/personas/`, restart the server and the model
appears automatically in `GET /api/personas` and the dashboard selector.
