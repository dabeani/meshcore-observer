"""Runs the integration in a real Home Assistant against the portal's mock server.

    uv venv -p 3.14 /tmp/ha && uv pip install -p /tmp/ha/bin/python pytest-homeassistant-custom-component
    /tmp/ha/bin/python -m pytest homeassistant/tests
"""

import os
import socket
import subprocess
import sys
import time

import pytest

HERE = os.path.dirname(__file__)
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "homeassistant"))   # custom_components


_node = {}


def pytest_configure(config):
    """Starts the mock node here, because the test kit blocks sockets later on."""
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    _node["proc"] = subprocess.Popen([sys.executable, os.path.join(ROOT, "scripts", "webconfig_mock_server.py"), "--port", str(port)],
                                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    _node["host"] = f"127.0.0.1:{port}"
    for _ in range(100):
        try:
            socket.create_connection(("127.0.0.1", port), .2).close()
            return
        except OSError:
            time.sleep(.1)
    raise RuntimeError("the mock server did not start")


def pytest_unconfigure(config):
    if "proc" in _node:
        _node["proc"].terminate()


@pytest.fixture(autouse=True)
def _enable(enable_custom_integrations, socket_enabled):
    yield


@pytest.fixture
def mock_server():
    """host:port of the mock node"""
    return _node["host"]
