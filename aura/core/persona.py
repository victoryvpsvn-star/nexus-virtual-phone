"""Persona presets: each persona is a ready-to-run AI model with its own voice and style."""

from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path

PERSONAS_DIR = Path(__file__).resolve().parents[1] / "personas"

DEFAULT_PERSONA = {
    "id": "aura",
    "name": "AURA",
    "tagline": "Your holographic AI partner",
    "style": "warm, witty, futuristic",
    "greeting": "Hey, I am AURA - online and glowing.",
    "catchphrase": "Stay neon!",
    "traits": ["curious", "playful", "loyal"],
    "voice": {"base_pitch": 215.0, "speed": 1.0, "amp": 0.5},
    "sing_style": "bright idol pop",
    "color": "#8b5cf6",
    "bias": {"joy": 0.7, "energy": 0.8},
}


@dataclass
class Persona:
    id: str
    name: str
    tagline: str
    style: str
    greeting: str
    catchphrase: str
    traits: list
    voice: dict
    sing_style: str
    color: str
    bias: dict

    @classmethod
    def from_dict(cls, data: dict) -> "Persona":
        raw = data or {}
        voice = {**DEFAULT_PERSONA["voice"], **dict(raw.get("voice") or {})}
        bias = {**DEFAULT_PERSONA["bias"], **dict(raw.get("bias") or {})}
        merged = {**DEFAULT_PERSONA, **raw}
        return cls(
            id=merged.get("id", "aura"),
            name=merged.get("name", "AURA"),
            tagline=merged.get("tagline", ""),
            style=merged.get("style", ""),
            greeting=merged.get("greeting", ""),
            catchphrase=merged.get("catchphrase", ""),
            traits=list(merged.get("traits", [])),
            voice=voice,
            sing_style=merged.get("sing_style", "pop"),
            color=merged.get("color", "#8b5cf6"),
            bias=bias,
        )

    def public(self) -> dict:
        return {
            "id": self.id,
            "name": self.name,
            "tagline": self.tagline,
            "style": self.style,
            "greeting": self.greeting,
            "catchphrase": self.catchphrase,
            "traits": self.traits,
            "voice": self.voice,
            "sing_style": self.sing_style,
            "color": self.color,
            "bias": self.bias,
        }


def load_personas(directory: str | Path | None = None) -> dict:
    directory = Path(directory or PERSONAS_DIR)
    personas: dict = {}
    if directory.exists():
        for path in sorted(directory.glob("*.json")):
            try:
                data = json.loads(path.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                continue
            persona = Persona.from_dict(data)
            personas[persona.id] = persona
    if "aura" not in personas:
        personas["aura"] = Persona.from_dict(DEFAULT_PERSONA)
    return personas


def get_persona(personas: dict, persona_id: str | None):
    if persona_id and persona_id in personas:
        return personas[persona_id]
    return personas["aura"]
