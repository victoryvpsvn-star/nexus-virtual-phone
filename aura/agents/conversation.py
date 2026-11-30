"""Conversation crew: Chat, Persona, Emotion and Memory agents."""

from __future__ import annotations

import hashlib
import re
import time

from .base import BaseAgent

POSITIVE_EN = (
    "happy", "love", "great", "awesome", "cool", "nice", "amazing", "fun", "yay",
    "thanks", "thank", "good", "best", "wonderful", "laugh", "smile", "sing",
    "song", "music", "dance", "win", "sweet",
)
NEGATIVE_EN = (
    "sad", "angry", "hate", "bad", "worst", "tired", "cry", "upset", "lonely",
    "afraid", "boring", "lose", "hurt", "sick", "depressed", "annoyed",
)
POSITIVE_VI = (
    "vui", "hanh phuc", "hạnh phúc", "thích", "tuyet", "tuyệt", "dep", "đẹp",
    "yeu", "yêu", "cuoi", "cười", "hao hung", "hào hứng", "hay", "cam on",
    "cảm ơn", "tot", "tốt", "tuyệt vời", "hat", "hát", "nhay", "nhảy", "thắng",
)
NEGATIVE_VI = (
    "buon", "buồn", "tuc", "tức", "gian", "giận", "ghet", "ghét", "te", "tệ",
    "met", "mệt", "khoc", "khóc", "co don", "cô đơn", "so", "sợ", "chan", "chán",
    "thua", "dau", "đau", "om", "ốm", "that vong", "thất vọng",
)

_WORD_RE = re.compile(r"[^\W\d_]+", re.UNICODE)


class ChatAgent(BaseAgent):
    name = "Chat"
    role = "conversation"
    description = "Core conversationalist: builds context-aware replies via the LLM provider."
    capabilities = ("reply", "talk", "conversation", "assistant")
    kinds = ("chat",)

    def handle(self, task, crew) -> dict:
        text = str(task.payload.get("text", "")).strip()
        if not text:
            return {"reply": "..."}
        persona = crew.personas.get(task.payload.get("persona") or crew.settings.persona)
        if persona is None:
            persona = crew.personas["aura"]
        emotion = str(task.payload.get("emotion", "neutral"))
        memories = task.payload.get("memories") or []
        reply = crew.llm.generate(persona, text, memories, emotion)
        return {"reply": reply, "provider": getattr(crew.llm, "name", "unknown")}


class PersonaAgent(BaseAgent):
    name = "Persona"
    role = "conversation"
    description = "Keeps every reply in character: tone, catchphrases and length limits."
    capabilities = ("stylize", "character", "style")
    kinds = ("stylize",)

    def handle(self, task, crew) -> dict:
        text = str(task.payload.get("text", "")).strip()
        persona = crew.personas.get(task.payload.get("persona") or crew.settings.persona)
        if persona is None:
            persona = crew.personas["aura"]
        emotion = str(task.payload.get("emotion", "neutral"))

        styled = text if text.endswith((".", "!", "?")) else f"{text}."
        seed = int(hashlib.md5(styled.encode("utf-8", "ignore")).hexdigest()[:8], 16) % 97
        if emotion in ("joy", "excited") and persona.catchphrase and seed % 3 == 0:
            styled = f"{styled} {persona.catchphrase}"
        if len(styled) > 480:
            styled = styled[:477].rstrip() + "..."
        return {"text": styled, "persona": persona.id}


class EmotionAgent(BaseAgent):
    name = "Emotion"
    role = "conversation"
    description = "Reads the room: detects emotion and intensity in EN and Vietnamese."
    capabilities = ("feel", "mood", "sentiment")
    kinds = ("feel",)

    def handle(self, task, crew) -> dict:
        text = str(task.payload.get("text", ""))
        low = text.lower()
        tokens = set(_WORD_RE.findall(low))

        def hits(words):
            return sum(1 for w in words if w in tokens or (w in low and " " in w))

        pos = hits(POSITIVE_EN) + hits(POSITIVE_VI)
        neg = hits(NEGATIVE_EN) + hits(NEGATIVE_VI)
        exclaim = text.count("!")
        intensity = min(1.0, (pos + neg) / 4.0 + 0.15 * exclaim)

        angry_hit = (
            "angry" in tokens
            or "giận" in tokens
            or "tức" in tokens
            or "gian" in tokens
            or "tuc" in tokens
        )
        if angry_hit and neg > 0:
            emotion = "angry"
        elif neg > pos:
            emotion = "sad"
        elif pos > 0:
            emotion = "excited" if intensity >= 0.6 else "joy"
        elif exclaim:
            emotion = "excited"
        else:
            emotion = "neutral"
        return {
            "emotion": emotion,
            "intensity": round(max(0.2, intensity), 2) if pos or neg or exclaim else 0.2,
            "positive": pos,
            "negative": neg,
        }


class MemoryAgent(BaseAgent):
    name = "Memory"
    role = "conversation"
    description = "Remembers facts and recalls them by relevance, backed by SQLite."
    capabilities = ("remember", "recall", "store", "facts")
    kinds = ("remember", "recall")

    def handle(self, task, crew) -> dict:
        kind = task.kind
        if kind == "remember":
            key = str(task.payload.get("key") or f"note-{int(time.time())}")
            value = str(task.payload.get("value", "")).strip()
            if not value:
                return {"stored": "", "value": "", "note": "empty value ignored"}
            crew.memory.remember(key, value)
            return {"stored": key, "value": value[:200]}
        query = str(task.payload.get("query", ""))
        facts = crew.memory.recall(query, limit=5)
        recent = crew.memory.recent(limit=6)
        return {"facts": facts, "recent": recent}
