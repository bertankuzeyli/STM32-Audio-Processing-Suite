"""Shared test helpers: start the panel with ONE command, find a free port, HTTP requests."""
import json
import os
import shutil
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

PANEL_DIR = Path(__file__).resolve().parent.parent
# The panel is started with the system python3, like a user would (pyserial is
# installed there). Override with PANEL_PYTHON.
PANEL_PYTHON = os.environ.get("PANEL_PYTHON") or shutil.which("python3") or sys.executable


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def start_panel(port=None):
    port = port or free_port()
    # Exactly the command a user runs (only the browser is not opened):
    p = subprocess.Popen([PANEL_PYTHON, str(PANEL_DIR / "panel.py"), "--no-browser", "--port", str(port)],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    url = f"http://127.0.0.1:{port}"
    for _ in range(100):
        try:
            urllib.request.urlopen(url + "/api/meta", timeout=0.5).read()
            return p, url
        except Exception:
            if p.poll() is not None:
                raise RuntimeError("the panel did not start:\n" + p.stdout.read())
            time.sleep(0.1)
    p.kill()
    raise RuntimeError("panel start timeout")


def request(url, path, body=None, timeout=60):
    data = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request(url + path, data=data, headers={"Content-Type": "application/json"} if data else {})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, json.loads(r.read().decode())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode() or "{}")
