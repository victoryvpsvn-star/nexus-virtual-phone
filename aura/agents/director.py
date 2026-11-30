"""Director agent: decomposes intents into multi-agent pipelines."""

from __future__ import annotations

from .base import BaseAgent


class DirectorAgent(BaseAgent):
    name = "Director"
    role = "director"
    description = "Plans every show: breaks intents into steps and routes each step to the best agent."
    capabilities = ("plan", "assign", "route", "orchestrate")
    kinds = ("plan",)

    CHAT_PLAN = ("moderate", "recall", "feel", "chat", "stylize", "speak", "animate", "motion")
    SONG_PLAN = ("moderate", "write_lyrics", "compose", "sing", "review", "animate")

    def handle(self, task, crew) -> dict:
        intent = str(task.payload.get("intent", "chat")).lower()
        if intent in ("song", "sing", "perform", "music"):
            plan = list(self.SONG_PLAN)
        else:
            plan = list(self.CHAT_PLAN)
        return {
            "intent": intent,
            "plan": plan,
            "crew_size": len(crew.registry.agents),
            "note": "each step is auto-assigned to the highest-scoring agent",
        }
