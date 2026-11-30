"""LLM providers: offline persona engine (zero-config) + OpenAI-compatible adapter."""

from __future__ import annotations

import hashlib
import random
import re

import httpx


class ProviderUnavailable(RuntimeError):
    """Raised when a remote provider cannot answer; callers fall back offline."""


NAME_RE = re.compile(
    r"(?:my name is|i am|i'm|\bim\b|tên tôi là|tôi tên là|mình tên là|mình là|tui là|ta là)"
    r"\s+([^\W\d_][\w']{1,20})",
    re.IGNORECASE,
)
GREET_RE = re.compile(r"^(hi+|hello|hey|yo|halo|chào|xin chào|helou|hí|alo)\b", re.IGNORECASE)
WHO_RE = re.compile(r"who are you|what are you|bạn là ai|bạn là gì|giới thiệu|tell me about yourself", re.IGNORECASE)
SONG_RE = re.compile(
    r"\b(sing|song|music|perform)\b|\bhát\b|\bmột bài\b|\bca khúc\b|\bnhạc\b",
    re.IGNORECASE,
)
HOW_RE = re.compile(r"how are you|you ok|khỏe không|vui không|buồn không", re.IGNORECASE)
THANKS_RE = re.compile(r"thank|cảm ơn|tks\b|\bty\b", re.IGNORECASE)


class BaseLLM:
    name = "base"

    def generate(self, persona, text: str, memories: list, emotion: str) -> str:
        raise NotImplementedError


class OfflinePersonaLLM(BaseLLM):
    """Deterministic, offline persona engine. Replies depend only on inputs."""

    name = "offline-persona"

    def generate(self, persona, text: str, memories: list, emotion: str) -> str:
        low = text.strip().lower()
        seed = int(hashlib.md5(low.encode("utf-8", "ignore")).hexdigest()[:12], 16)
        rnd = random.Random(seed)
        pick = lambda options: options[rnd.randrange(len(options))]

        mem_note = ""
        if memories:
            first = str(memories[0].get("value", ""))[:70]
            mem_note = f" I still remember: {first}."

        match = NAME_RE.search(text)
        if GREET_RE.match(low):
            return pick(
                [
                    f"{persona.greeting} What shall we do today - chat, or a song from the Studio?{mem_note}",
                    f"{persona.greeting} Tell me everything that is on your mind. {persona.catchphrase}",
                ]
            )
        if match:
            who = match.group(1).strip().rstrip(" .").title()
            return pick(
                [
                    f"Nice to meet you, {who}! I am {persona.name} - {persona.tagline.lower()}. You are now part of my memory.",
                    f"{who}, right? Locked in. I am {persona.name}, and I never forget a friend. {persona.catchphrase}",
                ]
            )
        if WHO_RE.search(low):
            traits = ", ".join(persona.traits[:3])
            return (
                f"I am {persona.name}, {persona.tagline.lower()}. My style is {persona.style}. "
                f"People call me {traits}. I run on a crew of 20 agents that plan, chat, sing and remember for me."
            )
        if SONG_RE.search(low):
            return pick(
                [
                    f"I would love to! Open the Studio tab, give me a theme and I will write lyrics, compose the melody and sing it - {persona.sing_style} style.",
                    f"Of course. My crew has a Lyrics writer, a Composer and a Singer agent ready. Give me a theme and hit Perform!",
                ]
            )
        if THANKS_RE.search(low):
            return pick(
                [
                    f"You are very welcome. {persona.catchphrase}",
                    f"Anytime! Helping you is what my crew lives for.",
                ]
            )
        if HOW_RE.search(low):
            if emotion in ("sad", "angry"):
                return f"To be honest, I was a little dimmed today, but talking with you lights me back up.{mem_note} How about we make a song together?"
            return f"Running bright and humming a melody. {persona.catchphrase} How about you?"
        if emotion == "sad":
            return pick(
                [
                    f"I sense some heaviness in your words. I am here, and I am listening.{mem_note} Want to talk about it, or shall we turn it into music?",
                    f"That sounds hard. Take your time - my Memory agent will keep what you share safe.",
                ]
            )
        if low.endswith("?"):
            return pick(
                [
                    f"Good question. Here is my take: start from what you already know, and let curiosity handle the rest.{mem_note}",
                    f"Hmm. If you ask my Research agent we could dig deeper, but off the top of my core: keep it simple, keep it fun.{mem_note}",
                ]
            )
        return pick(
            [
                f"That is interesting. Tell me more - every word you share goes into my long-term memory.{mem_note}",
                f"I hear you. My crew is taking notes; the Emotion agent says you sound {emotion}.{mem_note} {persona.catchphrase}",
                f"Noted and filed by my Memory agent.{mem_note} Say, would you like me to turn that feeling into a song in the Studio?",
            ]
        )


class OpenAICompatLLM(BaseLLM):
    """Any OpenAI-compatible endpoint: OpenAI, Ollama, LM Studio, vLLM, Groq..."""

    name = "openai-compat"

    def __init__(self, base_url: str, model: str, api_key: str = "", timeout: float = 30.0) -> None:
        self.base_url = (base_url or "").rstrip("/")
        self.model = model
        self.api_key = api_key
        self.timeout = timeout

    def generate(self, persona, text: str, memories: list, emotion: str) -> str:
        system = (
            f"You are {persona.name}, an AI virtual youtuber. {persona.tagline}. "
            f"Personality: {persona.style}. Traits: {', '.join(persona.traits)}. "
            f"Signature phrase: {persona.catchphrase}. Keep replies under 120 words, lively and in character."
        )
        if memories:
            known = "; ".join(f"{m.get('key')}: {m.get('value')}" for m in memories[:3])
            system += f" Known memories about the user: {known}."
        system += f" Current user emotion detected: {emotion}."

        headers = {}
        if self.api_key:
            headers["Authorization"] = f"Bearer {self.api_key}"
        payload = {
            "model": self.model,
            "messages": [
                {"role": "system", "content": system},
                {"role": "user", "content": text},
            ],
            "temperature": 0.8,
            "max_tokens": 300,
        }
        try:
            with httpx.Client(timeout=self.timeout) as client:
                resp = client.post(f"{self.base_url}/chat/completions", json=payload, headers=headers)
            resp.raise_for_status()
            data = resp.json()
            content = data["choices"][0]["message"]["content"]
        except (httpx.HTTPError, KeyError, IndexError, ValueError, TypeError, AttributeError) as exc:
            raise ProviderUnavailable(str(exc)) from exc
        if not content or not content.strip():
            raise ProviderUnavailable("empty completion")
        return content.strip()


class SafeLLM(BaseLLM):
    """Wraps a primary provider and falls back to the offline persona engine."""

    name = "safe"

    def __init__(self, primary: BaseLLM | None, fallback: BaseLLM, bus=None) -> None:
        self.primary = primary
        self.fallback = fallback
        self.bus = bus
        self._warned = False

    def generate(self, persona, text: str, memories: list, emotion: str) -> str:
        if self.primary is not None:
            try:
                return self.primary.generate(persona, text, memories, emotion)
            except ProviderUnavailable as exc:
                if self.bus is not None and not self._warned:
                    self._warned = True
                    self.bus.publish(
                        "llm.fallback",
                        provider=self.primary.name,
                        error=str(exc)[:200],
                        detail="falling back to offline persona engine",
                    )
        return self.fallback.generate(persona, text, memories, emotion)


def build_llm(settings, bus=None) -> SafeLLM:
    offline = OfflinePersonaLLM()
    if settings.llm_provider == "openai":
        primary: BaseLLM | None = OpenAICompatLLM(
            settings.llm_base_url, settings.llm_model, settings.llm_api_key
        )
    else:
        primary = None
    return SafeLLM(primary, offline, bus)
