"""Stage crew: Animator, Motion, Scheduler and Analytics agents."""

from __future__ import annotations

import time

from .base import BaseAgent

HUES = {"joy": 45, "excited": 320, "sad": 220, "angry": 0, "calm": 180, "neutral": 265}
EYES = {"joy": "sparkle", "excited": "sparkle", "sad": "teary", "angry": "angry"}
TILTS = {"joy": 4, "excited": 6, "sad": -3, "angry": -6, "calm": 0, "neutral": 2}


class AnimatorAgent(BaseAgent):
    name = "Animator"
    role = "stage"
    description = "Drives the hologram: expression, hue and aura from the current emotion."
    capabilities = ("animate", "expression", "face", "avatar")
    kinds = ("animate",)

    def handle(self, task, crew) -> dict:
        emotion = str(task.payload.get("emotion", "neutral"))
        intensity = float(task.payload.get("intensity", 0.5) or 0.5)
        expression = {
            "hue": HUES.get(emotion, 265),
            "tilt": TILTS.get(emotion, 0),
            "aura": round(0.35 + 0.65 * max(0.0, min(1.0, intensity)), 2),
            "eye": EYES.get(emotion, "normal"),
        }
        return {"expression": expression}


class MotionAgent(BaseAgent):
    name = "Motion"
    role = "stage"
    description = "Choreography: bounce, sway and gestures synced to the audio envelope."
    capabilities = ("motion", "dance", "gesture", "move")
    kinds = ("motion",)

    def handle(self, task, crew) -> dict:
        emotion = str(task.payload.get("emotion", "neutral"))
        envelope = task.payload.get("envelope") or []
        level = sum(envelope) / len(envelope) if envelope else 0.0
        types = {"excited": "bounce", "joy": "sway", "sad": "sway-slow", "angry": "pulse"}
        gestures = {"joy": "wave", "excited": "heart", "sad": "none", "angry": "fist"}
        motion = {
            "type": types.get(emotion, "idle"),
            "bpm": round(70 + 60 * level, 1),
            "gesture": gestures.get(emotion, "none"),
        }
        return {"motion": motion}


class SchedulerAgent(BaseAgent):
    name = "Scheduler"
    role = "stage"
    description = "Show calendar: remembers stream times and upcoming events."
    capabilities = ("schedule", "calendar", "remind", "events")
    kinds = ("schedule",)

    def handle(self, task, crew) -> dict:
        action = str(task.payload.get("action", "list")).lower()
        if action == "add":
            title = str(task.payload.get("title", "stream")).strip()
            when = str(task.payload.get("when", "tbd")).strip()
            key = f"schedule:{int(time.time() * 1000)}"
            crew.memory.remember(key, f"{title} @ {when}")
            return {"stored": key, "title": title, "when": when}
        events = [
            {"key": f["key"], "value": f["value"]}
            for f in crew.memory.facts(limit=200)
            if f["key"].startswith("schedule:")
        ]
        return {"events": events[:20]}


class AnalyticsAgent(BaseAgent):
    name = "Analytics"
    role = "stage"
    description = "Show reports: task counts, latency and bus traffic across the crew."
    capabilities = ("analytics", "stats", "report", "metrics")
    kinds = ("analytics",)

    def handle(self, task, crew) -> dict:
        by_agent: dict = {}
        total_ms = 0.0
        done = 0
        for event in crew.bus.history:
            if event["topic"] == "task.done":
                agent = event.get("agent", "?")
                by_agent[agent] = by_agent.get(agent, 0) + 1
                total_ms += float(event.get("ms", 0) or 0)
                done += 1
        avg_ms = round(total_ms / done, 1) if done else 0.0
        return {
            "summary": {
                "tasks_done": done,
                "avg_ms": avg_ms,
                "by_agent": by_agent,
                "bus": crew.bus.stats(),
                "memory": crew.memory.stats(),
            }
        }
