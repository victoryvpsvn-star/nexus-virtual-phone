"""Persistent memory: conversation history and key/value facts, backed by SQLite."""

from __future__ import annotations

import re
import sqlite3
import threading
import time
from pathlib import Path

_SCHEMA = """
CREATE TABLE IF NOT EXISTS facts (
    key   TEXT PRIMARY KEY,
    value TEXT NOT NULL,
    ts    REAL NOT NULL
);
CREATE TABLE IF NOT EXISTS messages (
    id      INTEGER PRIMARY KEY AUTOINCREMENT,
    role    TEXT NOT NULL,
    content TEXT NOT NULL,
    persona TEXT DEFAULT '',
    ts      REAL NOT NULL
);
"""

_TOKEN_RE = re.compile(r"[a-z0-9àáảãạăằắẳẵặâầấẩẫậèéẻẽẹêềếểễệìíỉĩịòóỏõọôồốổỗộơờớởỡợùúủũụưừứửữựỳýỷỹđ]+")


class MemoryStore:
    """Short-term (messages) and long-term (facts) memory with keyword recall."""

    def __init__(self, path: str | Path) -> None:
        path = Path(path)
        path.parent.mkdir(parents=True, exist_ok=True)
        self.path = str(path)
        self._lock = threading.Lock()
        self._conn = sqlite3.connect(self.path, check_same_thread=False)
        self._conn.executescript(_SCHEMA)
        self._conn.commit()

    @staticmethod
    def _tokens(text: str) -> set:
        return set(_TOKEN_RE.findall(text.lower()))

    def remember(self, key: str, value: str) -> None:
        with self._lock:
            self._conn.execute(
                "INSERT INTO facts(key, value, ts) VALUES(?, ?, ?) "
                "ON CONFLICT(key) DO UPDATE SET value=excluded.value, ts=excluded.ts",
                (key, value, time.time()),
            )
            self._conn.commit()

    def facts(self, limit: int = 100) -> list:
        with self._lock:
            rows = self._conn.execute(
                "SELECT key, value, ts FROM facts ORDER BY ts DESC LIMIT ?", (limit,)
            ).fetchall()
        return [{"key": k, "value": v, "ts": ts} for k, v, ts in rows]

    def recall(self, query: str, limit: int = 5) -> list:
        """Return the most relevant facts for a query (keyword overlap scoring)."""
        tokens = self._tokens(query)
        with self._lock:
            rows = self._conn.execute(
                "SELECT key, value, ts FROM facts ORDER BY ts DESC LIMIT 500"
            ).fetchall()
        scored = []
        for key, value, ts in rows:
            overlap = len(tokens & self._tokens(f"{key} {value}"))
            if overlap:
                scored.append((overlap, ts, key, value))
        scored.sort(reverse=True)
        if scored:
            return [
                {"key": k, "value": v, "score": s} for s, _ts, k, v in scored[:limit]
            ]
        return [{"key": k, "value": v, "score": 0} for _ts, k, v in [
            (r[2], r[0], r[1]) for r in rows[:limit]
        ]]

    def add_message(self, role: str, content: str, persona: str = "") -> None:
        with self._lock:
            self._conn.execute(
                "INSERT INTO messages(role, content, persona, ts) VALUES(?, ?, ?, ?)",
                (role, content, persona, time.time()),
            )
            self._conn.commit()

    def recent(self, limit: int = 20) -> list:
        with self._lock:
            rows = self._conn.execute(
                "SELECT role, content, persona, ts FROM messages ORDER BY id DESC LIMIT ?",
                (limit,),
            ).fetchall()
        return [
            {"role": r, "content": c, "persona": p, "ts": ts}
            for r, c, p, ts in reversed(rows)
        ]

    def stats(self) -> dict:
        with self._lock:
            facts = self._conn.execute("SELECT COUNT(*) FROM facts").fetchone()[0]
            messages = self._conn.execute("SELECT COUNT(*) FROM messages").fetchone()[0]
        return {"facts": facts, "messages": messages}

    def close(self) -> None:
        with self._lock:
            self._conn.close()
