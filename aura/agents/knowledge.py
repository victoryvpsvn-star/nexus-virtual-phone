"""Knowledge crew: Moderator, Translator, Researcher and Listener agents."""

from __future__ import annotations

import base64
import re

from .base import BaseAgent

BANNED_PATTERNS = (
    r"\bstupid\b", r"\bidiot\b", r"\bdumb\b", r"\bloser\b", r"\bhate you\b",
    r"\bngu\b", r"đồ ngốc", r"\bkhùng\b", r"vô dụng", r"\bđồ chó\b",
)

VI_MARKERS_RE = re.compile(
    r"[ăâđêôơưàáảãạấầẩẫậắằẳẵặèéẻẽẹếềểễệìíỉĩịòóỏõọốồổỗộớờởỡợùúủũụứừửữựỳýỷỹỵ]", re.IGNORECASE
)
VI_COMMON = {"tôi", "bạn", "là", "không", "của", "được", "đã", "sẽ", "một", "những", "chào", "cảm", "ơn"}

PHRASEBOOK = {
    "hello": "xin chào",
    "hi": "chào",
    "thank you": "cảm ơn",
    "thanks": "cảm ơn",
    "how are you": "bạn khỏe không",
    "good morning": "chào buổi sáng",
    "good night": "chúc ngủ ngon",
    "i love you": "tôi yêu bạn",
    "sing a song": "hát một bài",
    "what is your name": "bạn tên là gì",
    "my name is": "tên tôi là",
    "nice to meet you": "rất vui được gặp bạn",
    "see you later": "hẹn gặp lại",
    "yes": "có",
    "no": "không",
    "i am happy": "tôi đang vui",
    "you are cute": "bạn dễ thương",
    "let's sing": "cùng hát nào",
    "welcome": "chào mừng",
    "sorry": "xin lỗi",
}


class ModeratorAgent(BaseAgent):
    name = "Moderator"
    role = "knowledge"
    description = "Safety gate: masks rude language before anything reaches the stage."
    capabilities = ("moderate", "safety", "filter", "clean")
    kinds = ("moderate",)

    def handle(self, task, crew) -> dict:
        text = str(task.payload.get("text", ""))
        violations = []
        masked = text
        for pattern in BANNED_PATTERNS:
            matches = re.findall(pattern, text, flags=re.IGNORECASE)
            if matches:
                violations.append(pattern)
                masked = re.sub(pattern, "***", masked, flags=re.IGNORECASE)
        return {"text": masked, "flagged": bool(violations), "violations": violations}


class TranslatorAgent(BaseAgent):
    name = "Translator"
    role = "knowledge"
    description = "EN/VI bridge: detects language and translates a curated phrasebook offline."
    capabilities = ("translate", "language", "vi", "en")
    kinds = ("translate",)

    @staticmethod
    def detect(text: str) -> str:
        if VI_MARKERS_RE.search(text):
            return "vi"
        tokens = {t.lower() for t in re.findall(r"\w+", text, re.UNICODE)}
        if len(tokens & VI_COMMON) >= 2:
            return "vi"
        return "en"

    def handle(self, task, crew) -> dict:
        text = str(task.payload.get("text", "")).strip()
        target = str(task.payload.get("target", "vi")).lower()
        detected = self.detect(text)
        low = text.lower().rstrip(".,!?;:\"'… ")
        if detected == target:
            return {"detected": detected, "target": target, "text": text, "translated": False}
        translated = PHRASEBOOK.get(low)
        if translated is None:
            for en, vi in PHRASEBOOK.items():
                if len(en) > 8 and en in low:
                    translated = vi if target == "vi" else en
                    break
        if translated is None:
            return {
                "detected": detected,
                "target": target,
                "text": text,
                "translated": False,
                "note": "phrase not in offline phrasebook; configure an LLM provider for full translation",
            }
        return {"detected": detected, "target": target, "text": translated, "translated": True}


KB = (
    ("aura project what is", "AURA is an open-source AI VTuber platform: it chats, speaks, sings and remembers, run by a crew of 20 agents."),
    ("agents crew how many", "AURA runs exactly 20 agents: a Director plans the show and the rest handle chat, emotion, memory, music, stage and QA."),
    ("singing sing how", "The Singer agent renders real WAV audio offline: the Composer writes notes, then a vocal synth sings every syllable with vibrato."),
    ("tts speak voice", "By default AURA speaks animalese offline; with the optional edge-tts package it uses Microsoft neural voices."),
    ("persona models how many", "AURA ships 12 persona models, from Nova the gamer gremlin to Seraphine the elegant vocalist; each has its own voice and style."),
    ("dashboard where", "Run 'python -m aura serve' and open http://localhost:8000 - the dashboard has Live chat, Studio, Crew, Memory and Settings."),
    ("memory database", "Memory is stored in SQLite under AURA_DATA_DIR; the Memory agent recalls facts by keyword relevance."),
    ("license", "AURA is MIT licensed - free to use, modify and share."),
)


class ResearcherAgent(BaseAgent):
    name = "Researcher"
    role = "knowledge"
    description = "Answers questions from a local knowledge base; pluggable for web/RAG search."
    capabilities = ("research", "search", "knowledge", "facts")
    kinds = ("research",)

    def handle(self, task, crew) -> dict:
        query = str(task.payload.get("query", "")).lower()
        tokens = set(re.findall(r"\w+", query, re.UNICODE))
        scored = []
        for keys, text in KB:
            overlap = len(tokens & set(keys.split()))
            if overlap:
                scored.append((overlap, text))
        scored.sort(reverse=True)
        snippets = [text for _s, text in scored[:3]]
        return {"snippets": snippets, "source": "local-kb"}


class ListenerAgent(BaseAgent):
    name = "Listener"
    role = "knowledge"
    description = "Turns audio into text: passthrough offline, Whisper hook when available."
    capabilities = ("listen", "asr", "transcribe", "audio")
    kinds = ("listen",)

    def handle(self, task, crew) -> dict:
        transcript = str(task.payload.get("transcript", "")).strip()
        audio_b64 = task.payload.get("audio_b64")
        if audio_b64 and not transcript:
            transcript = self._whisper(audio_b64)
        return {"text": transcript, "provider": "offline-passthrough"}

    @staticmethod
    def _whisper(audio_b64: str) -> str:
        try:
            import faster_whisper  # type: ignore

            model = faster_whisper.WhisperModel("base")
            import io as _io
            import wave as _wave

            raw = base64.b64decode(audio_b64)
            buf = _io.BytesIO(raw)
            with _wave.open(buf, "rb") as wav:
                pass
            buf.seek(0)
            segments, _info = model.transcribe(buf, language=None)
            return " ".join(s.text for s in segments).strip()
        except Exception:
            return ""
