"""Agent framework: every crew member subclasses BaseAgent and owns task kinds."""

from __future__ import annotations

import itertools
import time
from dataclasses import dataclass, field

_ids = itertools.count(1)


@dataclass
class Task:
    """A unit of work routed to the best-fit agent by the orchestrator."""

    kind: str
    payload: dict = field(default_factory=dict)
    id: int = field(default_factory=lambda: next(_ids))
    status: str = "queued"
    assigned: str | None = None
    result: dict | None = None
    error: str | None = None
    created: float = field(default_factory=time.time)
    ms: float = 0.0


class AgentError(Exception):
    pass


class UnknownTaskError(Exception):
    """Raised when no agent claims a task kind."""


class BaseAgent:
    """Base class for all 20 crew agents.

    Class attributes:
        name:         unique display name (also shown in the dashboard).
        role:         department, e.g. "director", "music", "stage".
        description:  one-line human summary.
        capabilities: soft skills, used for scoring partial matches.
        kinds:        exact task kinds this agent handles (hard match, score 100).
    """

    name = "BaseAgent"
    role = "worker"
    description = "Base agent."
    capabilities: tuple = ()
    kinds: tuple = ()

    def __init__(self) -> None:
        self.status = "idle"
        self.tasks_done = 0
        self.last_task = ""

    def match_score(self, task: Task) -> int:
        if task.kind in self.kinds:
            return 100
        if task.kind in self.capabilities:
            return 40
        return 0

    def handle(self, task: Task, crew) -> dict:
        raise NotImplementedError

    def info(self) -> dict:
        return {
            "name": self.name,
            "role": self.role,
            "description": self.description,
            "capabilities": list(self.capabilities),
            "kinds": list(self.kinds),
            "status": self.status,
            "tasks_done": self.tasks_done,
            "last_task": self.last_task,
        }
