#!/usr/bin/env python3
"""
board_link.py - serial connection to the board (or to fake_board.py).

Protocol: PROTOCOL.md. Line-based ASCII, 115200 8N1.

Design:
  - A reader thread sorts the incoming lines:
        "T ..."  telemetry  -> self.last + self.history
        "# ..."  log        -> self.log
        others              -> reply queue
  - Commands are sent one at a time (self._cmd_lock) and their reply is awaited.
  - The EMERGENCY MUTE is not queued: a "!" byte plus a "MUTE" line is written
    directly. The firmware handles "!" in the receive interrupt, so the DAC goes
    silent within 0.67 ms even if the main loop is busy.
"""
import collections
import queue
import threading
import time

try:
    import serial
    import serial.tools.list_ports
    HAVE_SERIAL = True
except ImportError:          # simulation mode works without pyserial
    serial = None
    HAVE_SERIAL = False

INT_FIELDS = {"ms", "st", "arm", "out", "src", "n", "run", "iclip", "oclip", "sp", "sv", "fr", "cyc", "lat", "loop",
              "drop", "ur", "rxb", "txh", "bcyc", "udrop", "tskip", "stn", "stgen"}
CYCLE_BUDGET = 368640.0


def parse_telemetry(line):
    """'T a=1 b=2.5 c=1,2,3' -> dict. Unparsable fields stay text."""
    d = {}
    for tok in line.split()[1:]:
        if "=" not in tok:
            continue
        k, v = tok.split("=", 1)
        if "," in v:
            try:
                d[k] = [int(x) for x in v.split(",")]
            except ValueError:
                d[k] = v
        elif k in INT_FIELDS:
            try:
                d[k] = int(v)
            except ValueError:
                d[k] = v
        else:
            try:
                d[k] = float(v)
            except ValueError:
                d[k] = v
    if isinstance(d.get("cyc"), int):
        d["cpu"] = 100.0 * d["cyc"] / CYCLE_BUDGET
    if isinstance(d.get("cmax"), list) and len(d["cmax"]) == 5:
        d["cpu_max"] = 100.0 * max(d["cmax"][0:3]) / CYCLE_BUDGET
    return d


def list_ports():
    out = []
    if not HAVE_SERIAL:
        return out
    for p in serial.tools.list_ports.comports():
        out.append({"port": p.device, "desc": p.description or "",
                    "stlink": (p.vid == 0x0483) or ("STLINK" in (p.description or "").upper())})
    out.sort(key=lambda x: (not x["stlink"], x["port"]))
    return out


class BoardError(Exception):
    pass


class BoardLink:
    def __init__(self):
        self.ser = None
        self.port = None
        self.version = None
        self.last = {}                                  # last telemetry
        self.last_time = 0.0
        self.history = collections.deque(maxlen=900)    # ~3 min @ 200 ms
        self.log = collections.deque(maxlen=300)
        self.param = {}                                 # name -> {staged, active, min, max, default, type, live}
        self.on_telemetry = None                        # optional callback(dict), called from the reader thread
        self._replies = queue.Queue()
        self._cmd_lock = threading.Lock()
        self._write_lock = threading.Lock()
        self._stop = threading.Event()
        self._reader = None
        self.t0 = time.time()

    # ------------------------------------------------------------ connection
    @property
    def connected(self):
        return self.ser is not None and self.ser.is_open

    def connect(self, port, baud=115200):
        self.disconnect()
        if not HAVE_SERIAL:
            raise BoardError("pyserial is not installed. Install it with: pip install pyserial  (Arch: pacman -S python-pyserial)")
        try:
            self.ser = serial.Serial(port, baud, timeout=0.1, write_timeout=1.0)
        except Exception as e:
            self.ser = None
            raise BoardError(f"Could not open the port: {e}")
        self.port = port
        self._stop.clear()
        self.last, self.history, self.log = {}, collections.deque(maxlen=900), collections.deque(maxlen=300)
        self.t0 = time.time()
        self._reader = threading.Thread(target=self._read_loop, daemon=True)
        self._reader.start()
        time.sleep(0.15)
        try:
            v = self.command("VER", ("VER",), 1.5)
        except BoardError:
            self.disconnect()
            raise BoardError("The board does not answer (VER). Is this the right port, and is the ANC firmware flashed?")
        self.version = v
        if "anc-panel-fw" not in v:
            self.disconnect()
            raise BoardError(f"Unexpected firmware: {v}")
        self.read_params()
        self.command("TELE 200", ("OK", "ERR"), 1.0)
        return v

    def disconnect(self):
        self._stop.set()
        if self._reader and self._reader.is_alive():
            self._reader.join(timeout=1.0)
        if self.ser:
            try:
                self.ser.close()
            except Exception:
                pass
        self.ser, self.port, self.version = None, None, None

    # ------------------------------------------------------------ reader
    def _read_loop(self):
        buf = b""
        while not self._stop.is_set():
            try:
                data = self.ser.read(4096)
            except Exception:
                break
            if not data:
                continue
            buf += data
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                line = raw.decode("utf-8", "replace").strip()
                if not line:
                    continue
                if line.startswith("T "):
                    d = parse_telemetry(line)
                    d["_t"] = round(time.time() - self.t0, 3)
                    self.last, self.last_time = d, time.time()
                    self.history.append({k: d.get(k) for k in ("_t", "st", "out", "mic", "err", "dist", "supp", "cpu", "w2", "opk", "olim", "stwin")})
                    if self.on_telemetry:
                        self.on_telemetry(d)
                elif line.startswith("#"):
                    self.log.append({"t": round(time.time() - self.t0, 2), "m": line[1:].strip()})
                else:
                    self._replies.put(line)

    # ------------------------------------------------------------ commands
    def write(self, data: bytes):
        if not self.connected:
            raise BoardError("Board not connected")
        with self._write_lock:
            self.ser.write(data)
            self.ser.flush()

    def command(self, line, expect=("OK", "ERR"), timeout=1.5):
        """Send a command; return the first line that starts with one of `expect`."""
        with self._cmd_lock:
            while not self._replies.empty():
                try:
                    self._replies.get_nowait()
                except queue.Empty:
                    break
            self.write((line + "\n").encode())
            end = time.time() + timeout
            while time.time() < end:
                try:
                    y = self._replies.get(timeout=0.05)
                except queue.Empty:
                    continue
                if y.startswith(tuple(expect)):
                    self.log.append({"t": round(time.time() - self.t0, 2), "m": f"> {line}  →  {y}"})
                    return y
            raise BoardError(f"Timeout: no reply to '{line}'")

    def _list(self, command, end_mark, timeout=4.0):
        with self._cmd_lock:
            while not self._replies.empty():
                self._replies.get_nowait()
            self.write((command + "\n").encode())
            lines, end = [], time.time() + timeout
            while time.time() < end:
                try:
                    y = self._replies.get(timeout=0.05)
                except queue.Empty:
                    continue
                if y.startswith(end_mark):
                    return lines
                if y.startswith("ERR"):
                    raise BoardError(y)
                lines.append(y)
            raise BoardError(f"Timeout: '{command}' did not complete")

    def read_params(self):
        """INFO: PAR <name> <f|u> <L|R> <min> <max> <default> <staged> <active>"""
        p = {}
        for s in self._list("INFO", "END INFO"):
            a = s.split()
            if len(a) >= 9 and a[0] == "PAR":
                p[a[1]] = {"type": a[2], "live": a[3] == "L", "min": float(a[4]), "max": float(a[5]),
                           "default": float(a[6]), "staged": float(a[7]), "active": float(a[8])}
        self.param = p
        return p

    def get(self, name):
        y = self.command(f"GET {name}", ("VAL", "ERR"))
        if y.startswith("ERR"):
            raise BoardError(y)
        a = y.split()
        staged, active = float(a[2]), float(a[3])
        if name in self.param:
            self.param[name]["staged"], self.param[name]["active"] = staged, active
        return staged, active

    def set(self, name, value):
        """SET, then read back with GET. Returns (accepted_value, active_value, is_live)."""
        y = self.command(f"SET {name} {value:.9g}" if isinstance(value, float) else f"SET {name} {value}", ("OK SET", "ERR"))
        if y.startswith("ERR"):
            raise BoardError(y)
        staged, active = self.get(name)
        return staged, active, y.split()[-1] == "L"

    def mute(self):
        """EMERGENCY: write without waiting for the queue. '!' is handled in the interrupt."""
        self.write(b"!\nMUTE\n")
        self.log.append({"t": round(time.time() - self.t0, 2), "m": "> ! MUTE (emergency mute)"})
        end = time.time() + 1.0
        while time.time() < end:
            try:
                y = self._replies.get(timeout=0.05)
            except queue.Empty:
                continue
            if y.startswith("OK MUTE"):
                return True
        return False

    def dump(self, kind):
        """DUMP S|W -> list of coefficients"""
        d = []
        for s in self._list(f"DUMP {kind}", "END DATA", 6.0):
            if s.startswith("D "):
                d += [float(x) for x in s.split()[2:]]
        return d

    def status(self):
        age = time.time() - self.last_time if self.last_time else None
        return {"connected": self.connected, "port": self.port, "version": self.version, "last": self.last,
                "telemetry_age": age, "history": list(self.history)[-300:], "log": list(self.log)[-60:],
                "param": self.param}
