"""Thread-safe publish/subscribe event bus shared by every agent and the dashboard."""

from __future__ import annotations

import threading
import time
from collections import deque
from typing import Callable

Listener = Callable[[dict], None]


class EventBus:
    """Publishes events to in-process listeners and keeps a bounded history.

    Events are plain dicts shaped like ``{"topic": str, "ts": float, ...data}``.
    Listeners must never raise: exceptions inside a listener are swallowed so a
    broken subscriber can never take the crew down.
    """

    def __init__(self, history: int = 500) -> None:
        self._listeners: list[Listener] = []
        self._lock = threading.Lock()
        self._history: deque = deque(maxlen=history)

    def subscribe(self, listener: Listener) -> Callable[[], None]:
        with self._lock:
            self._listeners.append(listener)

        def unsubscribe() -> None:
            self.unsubscribe(listener)

        return unsubscribe

    def unsubscribe(self, listener: Listener) -> None:
        with self._lock:
            if listener in self._listeners:
                self._listeners.remove(listener)

    def publish(self, topic: str, **data) -> dict:
        event = {"topic": topic, "ts": time.time(), **data}
        self._history.append(dict(event))
        with self._lock:
            listeners = list(self._listeners)
        for listener in listeners:
            try:
                listener(event)
            except Exception:
                pass
        return event

    @property
    def history(self) -> list:
        with self._lock:
            return list(self._history)

    def stats(self) -> dict:
        with self._lock:
            history = list(self._history)
            listeners = len(self._listeners)
        topics: dict[str, int] = {}
        for event in history:
            topics[event["topic"]] = topics.get(event["topic"], 0) + 1
        return {"events": len(history), "topics": topics, "listeners": listeners}
