"""Runtime configuration for AURA. Everything can be set via environment variables."""

from __future__ import annotations

import os
from dataclasses import dataclass, field, replace
from pathlib import Path

RECONFIGURABLE = (
    "persona",
    "llm_provider",
    "llm_base_url",
    "llm_model",
    "llm_api_key",
    "tts_provider",
    "tts_voice",
    "sing_provider",
    "suno_api_key",
)


def _env(key: str, default: str = "") -> str:
    value = os.getenv(key, default)
    return value.strip() if isinstance(value, str) else default


def _env_int(key: str, default: int) -> int:
    try:
        return int(_env(key, str(default)) or default)
    except ValueError:
        return default


@dataclass
class Settings:
    """All runtime knobs for the crew, the providers and the server."""

    persona: str = "aura"
    llm_provider: str = "offline"
    llm_base_url: str = "https://api.openai.com/v1"
    llm_model: str = "gpt-4o-mini"
    llm_api_key: str = ""
    tts_provider: str = "offline"
    tts_voice: str = "en-US-AriaNeural"
    sing_provider: str = "offline"
    suno_api_key: str = ""
    host: str = "127.0.0.1"
    port: int = 8000
    data_dir: Path = field(
        default_factory=lambda: Path(
            os.getenv("AURA_DATA_DIR", str(Path.home() / ".aura"))
        ).expanduser()
    )

    @classmethod
    def from_env(cls) -> "Settings":
        return cls(
            persona=_env("AURA_PERSONA", "aura") or "aura",
            llm_provider=_env("AURA_LLM_PROVIDER", "offline"),
            llm_base_url=_env("AURA_LLM_BASE_URL", "https://api.openai.com/v1"),
            llm_model=_env("AURA_LLM_MODEL", "gpt-4o-mini"),
            llm_api_key=_env("AURA_LLM_API_KEY"),
            tts_provider=_env("AURA_TTS_PROVIDER", "offline"),
            tts_voice=_env("AURA_TTS_VOICE", "en-US-AriaNeural"),
            sing_provider=_env("AURA_SING_PROVIDER", "offline"),
            suno_api_key=_env("AURA_SUNO_API_KEY"),
            host=_env("AURA_HOST", "127.0.0.1"),
            port=_env_int("AURA_PORT", 8000),
        )

    def ensure_data_dir(self) -> Path:
        self.data_dir.mkdir(parents=True, exist_ok=True)
        return self.data_dir

    def copy(self) -> "Settings":
        return replace(self)

    def safe_view(self) -> dict:
        """Settings snapshot safe to expose over the API (secrets masked)."""
        data = vars(self).copy()
        data["data_dir"] = str(self.data_dir)
        for key in ("llm_api_key", "suno_api_key"):
            if data.get(key):
                data[key] = "***set***"
        return data
