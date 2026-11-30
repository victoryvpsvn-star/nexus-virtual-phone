import base64

from aura import AGENT_COUNT, APP_NAME, __version__


def test_health(client):
    data = client.get("/api/health").json()
    assert data["status"] == "ok"
    assert data["app"] == APP_NAME
    assert data["version"] == __version__
    assert data["agents"] == AGENT_COUNT == 20


def test_agents_listing(client):
    data = client.get("/api/agents").json()
    assert data["count"] == 20
    names = {a["name"] for a in data["agents"]}
    assert {"Director", "Chat", "Singer", "Tester"} <= names
    for agent in data["agents"]:
        assert agent["kinds"] and agent["role"]


def test_personas_endpoint(client):
    data = client.get("/api/personas").json()
    assert len(data["personas"]) == 12
    detail = client.get("/api/personas/nova").json()
    assert detail["id"] == "nova"
    assert client.get("/api/personas/nope").status_code == 404


def test_chat_endpoint_full_payload(client):
    resp = client.post("/api/chat", json={"text": "Hello AURA, who are you?"})
    assert resp.status_code == 200
    data = resp.json()
    assert data["reply"]
    assert data["emotion"]["emotion"]
    assert data["trace"] and len(data["trace"]) >= 8
    assert data["tts_provider"]
    assert base64.b64decode(data["audio_b64"])[:4] == b"RIFF"
    assert "expression" in data and "motion" in data


def test_chat_requires_text(client):
    assert client.post("/api/chat", json={"text": ""}).status_code == 422


def test_sing_endpoint(client):
    resp = client.post("/api/sing", json={"theme": "aurora lights", "mood": "happy"})
    assert resp.status_code == 200
    data = resp.json()
    assert data["lyrics"].strip()
    assert data["duration"] > 1
    assert data["review"]["verdict"] == "pass"
    assert base64.b64decode(data["audio_b64"])[:4] == b"RIFF"


def test_sing_requires_input(client):
    assert client.post("/api/sing", json={}).status_code == 400


def test_tts_endpoint(client):
    resp = client.post("/api/tts", json={"text": "voice test"})
    assert resp.status_code == 200
    data = resp.json()
    assert base64.b64decode(data["audio_b64"])[:4] == b"RIFF"


def test_listen_and_translate(client):
    data = client.post("/api/listen", json={"transcript": "hello there"}).json()
    assert data["text"] == "hello there"
    data = client.post("/api/translate", json={"text": "thank you", "target": "vi"}).json()
    assert data["translated"] is True
    assert data["text"] == "cảm ơn"


def test_assign_unknown_kind_returns_400(client):
    resp = client.post("/api/assign", json={"kind": "teleport", "payload": {}})
    assert resp.status_code == 400
    assert "write_lyrics" in resp.json()["detail"]


def test_assign_valid_kind(client):
    resp = client.post("/api/assign", json={"kind": "feel", "payload": {"text": "so happy!"}})
    assert resp.status_code == 200
    assert resp.json()["result"]["emotion"] in ("joy", "excited")


def test_memory_roundtrip(client):
    resp = client.post("/api/memory", json={"key": "fav:color", "value": "neon violet"})
    assert resp.status_code == 200
    data = client.get("/api/memory?limit=10").json()
    assert data["stats"]["facts"] >= 1
    assert any(f["key"] == "fav:color" for f in data["facts"])


def test_config_roundtrip_and_masking(client):
    resp = client.post("/api/config", json={"llm_provider": "openai", "llm_api_key": "sk-secret"})
    assert resp.status_code == 200
    cfg = client.get("/api/config").json()
    assert cfg["llm_provider"] == "openai"
    assert cfg["llm_api_key"] == "***set***"
    client.post("/api/config", json={"llm_provider": "offline", "llm_api_key": ""})


def test_events_and_stats(client):
    client.post("/api/chat", json={"text": "hello again"})
    events = client.get("/api/events?limit=50").json()["events"]
    topics = {e["topic"] for e in events}
    assert "task.done" in topics
    stats = client.get("/api/stats").json()
    assert stats["agents"] == 20


def test_dashboard_is_served(client):
    resp = client.get("/")
    assert resp.status_code == 200
    assert "AURA" in resp.text
    assert client.get("/assets/js/app.js").status_code == 200


def test_websocket_stream(client):
    with client.websocket_connect("/ws") as ws:
        hello = ws.receive_json()
        assert hello["topic"] == "hello"
        assert len(hello["agents"]) == 20
