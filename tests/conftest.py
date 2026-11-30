import pytest

from aura.config import Settings
from aura.core.orchestrator import Crew
from aura.server.app import create_app
from fastapi.testclient import TestClient


@pytest.fixture()
def settings(tmp_path):
    return Settings(data_dir=tmp_path / "aura-data")


@pytest.fixture()
def crew(settings):
    return Crew(settings)


@pytest.fixture()
def app(crew):
    return create_app(crew)


@pytest.fixture()
def client(app):
    return TestClient(app)
