"""Singing engine: offline vocal synthesizer, with a Suno-style API adapter."""

from __future__ import annotations

import base64

from .audio import render_song


class SingingEngine:
    def __init__(self, settings) -> None:
        self.settings = settings

    def render(self, melody: dict, persona=None) -> dict:
        if self.settings.sing_provider == "suno" and self.settings.suno_api_key:
            result = self._suno(melody)
            if result is not None:
                return result

        voice = persona.voice if persona else {}
        wav, env, duration = render_song(melody, voice)
        return {
            "audio_b64": base64.b64encode(wav).decode("ascii"),
            "mime": "audio/wav",
            "envelope": env,
            "duration": round(duration, 3),
            "provider": "offline-synth",
        }

    def _suno(self, melody: dict) -> dict | None:
        """Adapter for a Suno-style HTTP API. Shape only: plug in your real endpoint.

        Any failure silently falls back to the offline synthesizer so the show
        always goes on.
        """
        try:
            import httpx

            with httpx.Client(timeout=60.0) as client:
                resp = client.post(
                    "https://api.suno.dev/v1/songs",
                    headers={"Authorization": f"Bearer {self.settings.suno_api_key}"},
                    json={
                        "bpm": melody.get("bpm"),
                        "title": melody.get("key", "AURA song"),
                        "style": melody.get("mood", "pop"),
                    },
                )
            resp.raise_for_status()
            data = resp.json()
            url = data.get("audio_url")
            if not url:
                return None
            with httpx.Client(timeout=120.0) as client:
                audio_resp = client.get(url)
            audio_resp.raise_for_status()
            audio = audio_resp.content
            if not audio:
                return None
            return {
                "audio_b64": base64.b64encode(audio).decode("ascii"),
                "mime": data.get("mime", "audio/mpeg"),
                "envelope": [0.5] * 32,
                "duration": float(data.get("duration", 0) or 0),
                "provider": "suno",
            }
        except Exception:
            return None
