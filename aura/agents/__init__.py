"""The AURA crew: exactly 20 agents. New agents must be registered here."""

from .base import BaseAgent, AgentError, Task, UnknownTaskError
from .director import DirectorAgent
from .conversation import ChatAgent, EmotionAgent, MemoryAgent, PersonaAgent
from .knowledge import ListenerAgent, ModeratorAgent, ResearcherAgent, TranslatorAgent
from .music import ComposerAgent, LyricsAgent, SingerAgent, VoiceAgent
from .stage import AnalyticsAgent, AnimatorAgent, MotionAgent, SchedulerAgent
from .dev import CoderAgent, ReviewerAgent, TesterAgent

ALL_AGENT_CLASSES = [
    DirectorAgent,
    ChatAgent,
    PersonaAgent,
    EmotionAgent,
    MemoryAgent,
    ModeratorAgent,
    TranslatorAgent,
    ResearcherAgent,
    ListenerAgent,
    LyricsAgent,
    ComposerAgent,
    SingerAgent,
    VoiceAgent,
    AnimatorAgent,
    MotionAgent,
    SchedulerAgent,
    AnalyticsAgent,
    CoderAgent,
    ReviewerAgent,
    TesterAgent,
]

assert len(ALL_AGENT_CLASSES) == 20, "the crew must have exactly 20 agents"

__all__ = [
    "BaseAgent",
    "AgentError",
    "Task",
    "UnknownTaskError",
    "ALL_AGENT_CLASSES",
]
