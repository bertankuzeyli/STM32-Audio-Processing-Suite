#!/usr/bin/env python3
"""
panel.py - ANC tuning panel (opens with one command).

    python3 Panel/panel.py                 # opens the browser: http://127.0.0.1:8765
    python3 Panel/panel.py --no-browser    # server only
    python3 Panel/panel.py --port 9000

Two modes:
  Simulation : change a parameter -> the same code that is flashed to the board
               runs on the host -> the result is plotted.
  Hardware   : connect to the board over the serial port, send parameters and
               read them back. The audio output is OFF by default; connecting
               never switches anything on.

Dependencies: Python 3 standard library + pyserial (hardware mode) + gcc (simulation mode).
"""
import argparse
import json
import re
import sys
import threading
import time
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import safety                        # noqa: E402
import sim_engine                    # noqa: E402
from board_link import BoardError, BoardLink, list_ports   # noqa: E402
from parameters import (FAIL_NAMES, PARAMETERS, SCENARIO, SELFTEST_PARAMETERS, SHAT_NAMES, STATE_NAMES,   # noqa: E402
                        defaults, scenario_defaults, selftest_defaults, validate)

WEB = HERE / "web"
PRESETS = HERE / "presets"
BOARD = BoardLink()
ALLOWED_COMMANDS = {"OUT 0", "OUT 1", "START", "STOP", "SELFTEST", "DEFAULTS", "RSTAT", "STAT", "PING"}
CONTENT_TYPES = {".html": "text/html; charset=utf-8", ".js": "application/javascript; charset=utf-8",
                 ".css": "text/css; charset=utf-8", ".svg": "image/svg+xml", ".json": "application/json; charset=utf-8"}


def safe_name(name):
    name = re.sub(r"[^0-9A-Za-z _\-]", "", str(name)).strip()[:60]
    return name or "preset"


class Handler(BaseHTTPRequestHandler):
    server_version = "ANCPanel/1.0"

    def log_message(self, *a):          # quiet
        pass

    # ---------------------------------------------------------------- helpers
    def _json(self, data, code=200):
        body = json.dumps(data, ensure_ascii=False, allow_nan=False, default=lambda o: None).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _error(self, message, code=400):
        self._json({"ok": False, "error": str(message)}, code)

    def _body(self):
        n = int(self.headers.get("Content-Length") or 0)
        if n <= 0:
            return {}
        try:
            return json.loads(self.rfile.read(n).decode("utf-8"))
        except Exception:
            return {}

    @staticmethod
    def _clean(o):
        """NaN/inf -> None (not valid in JSON)."""
        if isinstance(o, float):
            return o if o == o and abs(o) != float("inf") else None
        if isinstance(o, dict):
            return {k: Handler._clean(v) for k, v in o.items()}
        if isinstance(o, (list, tuple)):
            return [Handler._clean(v) for v in o]
        return o

    # ---------------------------------------------------------------- GET
    def do_GET(self):
        u = urlparse(self.path)
        path, q = u.path, parse_qs(u.query)
        try:
            if path == "/api/meta":
                return self._json({
                    "parameters": PARAMETERS, "selftest": SELFTEST_PARAMETERS, "scenario": SCENARIO,
                    "defaults": {"params": defaults(), "selftest": selftest_defaults(), "scenario": scenario_defaults()},
                    "state_names": STATE_NAMES, "shat_names": SHAT_NAMES, "fail_names": FAIL_NAMES,
                    "sweep_frequencies": sim_engine.SWEEP_FREQUENCIES,
                })
            if path == "/api/hw/ports":
                return self._json({"ports": list_ports()})
            if path == "/api/hw/status":
                d = BOARD.status()
                if BOARD.connected:
                    ps = {k: v["staged"] for k, v in BOARD.param.items()}
                    d["safety"] = safety.evaluate(ps, "board", None, BOARD.last)
                return self._json(self._clean(d))
            if path == "/api/presets":
                PRESETS.mkdir(exist_ok=True)
                return self._json({"files": sorted(p.stem for p in PRESETS.glob("*.json"))})
            if path == "/api/presets/load":
                name = safe_name(q.get("name", [""])[0])
                f = PRESETS / f"{name}.json"
                if not f.exists():
                    return self._error("Preset not found", 404)
                return self._json({"ok": True, "name": name, "data": json.loads(f.read_text(encoding="utf-8"))})
            # --- static files ---
            if path in ("/", "/index.html"):
                path = "/index.html"
            f = (WEB / path.lstrip("/")).resolve()
            if WEB.resolve() not in f.parents or not f.is_file():
                return self._error("Not found", 404)
            body = f.read_bytes()
            self.send_response(200)
            self.send_header("Content-Type", CONTENT_TYPES.get(f.suffix, "application/octet-stream"))
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)
        except BrokenPipeError:
            pass
        except Exception as e:
            self._error(e, 500)

    # ---------------------------------------------------------------- POST
    def do_POST(self):
        path = urlparse(self.path).path
        g = self._body()
        try:
            if path == "/api/safety":
                return self._json(self._clean(safety.evaluate(
                    g.get("params") or {}, g.get("mode", "sim"), g.get("scenario"), BOARD.last if g.get("mode") == "board" else None)))

            if path == "/api/sim/run":
                p, s = self._validated(g.get("params") or {}), g.get("scenario") or {}
                t0 = time.time()
                r = sim_engine.full_run(p, s)
                return self._json(self._clean({"ok": True, "time": time.time() - t0, "result": r,
                                               "safety": safety.evaluate(p, "sim", s)}))

            if path == "/api/sim/sweep":
                p, s = self._validated(g.get("params") or {}), g.get("scenario") or {}
                t0 = time.time()
                r = sim_engine.frequency_sweep(p, s, g.get("frequencies"))
                return self._json(self._clean({"ok": True, "time": time.time() - t0, "points": r}))

            if path == "/api/presets/save":
                name = safe_name(g.get("name"))
                PRESETS.mkdir(exist_ok=True)
                data = {"version": 1, "saved": time.strftime("%Y-%m-%d %H:%M:%S"),
                        "params": g.get("params") or {}, "scenario": g.get("scenario") or {}, "selftest": g.get("selftest") or {}}
                (PRESETS / f"{name}.json").write_text(json.dumps(data, indent=1, ensure_ascii=False) + "\n", encoding="utf-8")
                return self._json({"ok": True, "name": name, "file": str(PRESETS / f"{name}.json")})

            # ------------------------------ hardware ------------------------------
            if path == "/api/hw/connect":
                port = g.get("port")
                if not port:
                    return self._error("No port given")
                version = BOARD.connect(port)
                return self._json(self._clean({"ok": True, "version": version, "param": BOARD.param}))

            if path == "/api/hw/disconnect":
                BOARD.disconnect()
                return self._json({"ok": True})

            if path == "/api/hw/mute":         # EMERGENCY: send first, talk later
                ok = BOARD.mute()
                return self._json({"ok": ok, "error": None if ok else "The board did not answer 'OK MUTE' (the byte was sent)"})

            if path == "/api/hw/set":
                name = g.get("name")
                valid, v, error = validate(name, g.get("value"))
                if not valid:
                    return self._error(error)
                staged, active, live = BOARD.set(name, v)
                return self._json({"ok": True, "name": name, "sent": v, "staged": staged, "active": active, "live": live})

            if path == "/api/hw/set_all":
                result, errors = {}, {}
                for name, value in (g.get("params") or {}).items():
                    valid, v, error = validate(name, value)
                    if not valid:
                        errors[name] = error
                        continue
                    try:
                        staged, active, _ = BOARD.set(name, v)
                        result[name] = {"staged": staged, "active": active}
                    except BoardError as e:
                        errors[name] = str(e)
                return self._json({"ok": True, "result": result, "errors": errors})

            if path == "/api/hw/read":
                return self._json(self._clean({"ok": True, "param": BOARD.read_params()}))

            if path == "/api/hw/command":
                k = str(g.get("command", "")).strip().upper()
                if k not in ALLOWED_COMMANDS:
                    return self._error(f"Command not allowed: {k}")
                y = BOARD.command(k, ("OK", "ERR", "PONG"), 2.0) if k != "STAT" else "OK STAT"
                if k == "STAT":
                    BOARD.write(b"STAT\n")
                if k == "DEFAULTS":
                    BOARD.read_params()
                return self._json({"ok": not y.startswith("ERR"), "reply": y, "error": y if y.startswith("ERR") else None})

            if path == "/api/hw/dump":
                kind = str(g.get("kind", "S")).upper()
                if kind not in ("S", "W"):
                    return self._error("kind must be S or W")
                return self._json({"ok": True, "kind": kind, "coeffs": BOARD.dump(kind)})

            return self._error("Unknown endpoint", 404)
        except BoardError as e:
            self._error(e, 409)
        except BrokenPipeError:
            pass
        except Exception as e:
            self._error(e, 500)

    @staticmethod
    def _validated(params):
        out = {}
        for name, value in params.items():
            ok, v, error = validate(name, value)
            if not ok:
                raise ValueError(error)
            out[name] = v
        return out


def main():
    ap = argparse.ArgumentParser(description="ANC tuning panel")
    ap.add_argument("--port", type=int, default=8765, help="HTTP port (default 8765)")
    ap.add_argument("--address", default="127.0.0.1", help="listen address (default: this computer only)")
    ap.add_argument("--no-browser", action="store_true", help="do not open the browser")
    a = ap.parse_args()

    print("Compiling the simulation engine...", end=" ", flush=True)
    try:
        sim_engine.build()
        print("done.")
    except Exception as e:
        print(f"\nWARNING: {e}\nSimulation mode will not work; hardware mode is still available.")

    try:
        server = ThreadingHTTPServer((a.address, a.port), Handler)
    except OSError as e:
        print(f"ERROR: could not open {a.address}:{a.port} ({e}). Try another port: --port 9000")
        return 1
    url = f"http://{a.address}:{a.port}/"
    print(f"ANC panel running: {url}\nPress Ctrl+C to stop.")
    if not a.no_browser:
        threading.Timer(0.4, lambda: webbrowser.open(url)).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nShutting down...")
    finally:
        BOARD.disconnect()
        server.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
