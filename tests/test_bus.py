from aura.core.bus import EventBus


def test_publish_and_subscribe():
    bus = EventBus()
    seen = []
    off = bus.subscribe(seen.append)
    event = bus.publish("test.topic", value=42)
    assert seen == [event]
    assert event["topic"] == "test.topic"
    assert event["value"] == 42
    assert "ts" in event
    off()


def test_unsubscribe_stops_delivery():
    bus = EventBus()
    seen = []
    off = bus.subscribe(seen.append)
    off()
    bus.publish("test.topic")
    assert seen == []


def test_history_is_bounded():
    bus = EventBus(history=5)
    for i in range(10):
        bus.publish("tick", i=i)
    assert len(bus.history) == 5
    assert bus.history[0]["i"] == 5


def test_broken_listener_never_crashes_publish():
    bus = EventBus()
    seen = []

    def broken(event):
        raise RuntimeError("boom")

    bus.subscribe(broken)
    bus.subscribe(seen.append)
    bus.publish("safe")
    assert len(seen) == 1


def test_stats_counts_topics():
    bus = EventBus()
    bus.publish("a")
    bus.publish("a")
    bus.publish("b")
    stats = bus.stats()
    assert stats["events"] == 3
    assert stats["topics"] == {"a": 2, "b": 1}
