"""Speech engine: offline animalese synth by default, edge-tts adapter when available."""

from __future__ import annotations

import base64
import hashlib

from .audio import SR, envelope_of, speak_samples, to_wav


class TTSEngine:
    def __init__(self, settings) -> None:
        self.settings = settings

    def speak(self, text: str, persona=None) -> dict:
        pitch = persona.voice.get("base_pitch", 215.0) if persona else 215.0
        speed = persona.voice.get("speed", 1.0) if persona else 1.0

        if self.settings.tts_provider == "edge":
            result = self._edge(text)
            if result is not None:
                return result

        key = f"{persona.id if persona else 'default'}:{text}"
        seed = int(hashlib.md5(key.encode("utf-8", "ignore")).hexdigest()[:12], 16)
        samples = speak_samples(text, base_pitch=pitch, speed=speed, seed=seed)
        wav = to_wav(samples)
        return {
            "audio_b64": base64.b64encode(wav).decode("ascii"),
            "mime": "audio/wav",
            "envelope": envelope_of(samples),
            "duration": round(len(samples) / SR, 3),
            "provider": "offline-animalese",
        }

    def _edge(self, text: str) -> dict | None:
        """Microsoft Edge neural voices. Requires the optional `edge-tts` package + internet."""
        try:
            import asyncio
            import os
            import tempfile

            import edge_tts
        except Exception:
            return None
        try:
            async def _run() -> str:
                out = tempfile.NamedTemporaryFile(suffix=".mp3", delete=False)
                out.close()
                communicate = edge_tts.Communicate(text, self.settings.tts_voice)
                await communicate.save(out.name)
                return out.name

            path = asyncio.run(_run())
            try:
                with open(path, "rb") as fh:
                    raw = fh.read()
            finally:
                os.unlink(path)
            if not raw:
                return None
            return {
                "audio_b64": base64.b64encode(raw).decode("ascii"),
                "mime": "audio/mpeg",
                "envelope": [0.5] * 32,
                "duration": round(max(1.0, len(text) * 0.06), 3),
                "provider": "edge-tts",
            }
        except Exception:
            return None
