
from aura.core.memory import MemoryStore


def test_remember_and_recall(tmp_path):
    store = MemoryStore(tmp_path / "mem.db")
    store.remember("user:name", "Vinh")
    hits = store.recall("who is Vinh")
    assert hits and hits[0]["key"] == "user:name"
    assert hits[0]["score"] >= 1


def test_recall_scores_relevance(tmp_path):
    store = MemoryStore(tmp_path / "mem.db")
    store.remember("fav:color", "neon violet")
    store.remember("fav:food", "pho bo")
    hits = store.recall("what food do i like")
    assert hits[0]["key"] == "fav:food"


def test_recall_falls_back_to_recent(tmp_path):
    store = MemoryStore(tmp_path / "mem.db")
    store.remember("a", "alpha")
    store.remember("b", "beta")
    hits = store.recall("zzzz-no-match")
    assert len(hits) <= 2


def test_messages_recent_order(tmp_path):
    store = MemoryStore(tmp_path / "mem.db")
    store.add_message("user", "first", "aura")
    store.add_message("aura", "second", "aura")
    recent = store.recent(10)
    assert [m["content"] for m in recent] == ["first", "second"]
    assert recent[0]["role"] == "user"


def test_remember_overwrites_key(tmp_path):
    store = MemoryStore(tmp_path / "mem.db")
    store.remember("k", "v1")
    store.remember("k", "v2")
    hits = store.recall("k")
    assert hits[0]["value"] == "v2"


def test_stats(tmp_path):
    store = MemoryStore(tmp_path / "mem.db")
    store.remember("k", "v")
    store.add_message("user", "hello")
    stats = store.stats()
    assert stats["facts"] == 1
    assert stats["messages"] == 1
