#!/usr/bin/env python3
"""
board_selftest.py - one virtual-loop run on the real board, with timing data.

The audio output stays OFF: the DAC is muted in SELFTEST mode. This is the script
that produced data/board_selftest_*.json. For repeated runs with statistics use
repeatability.py.

    python3 board_selftest.py [--flash file.bin] [--port /dev/ttyACM0] [--out result.json]
                              [--set name=value ...] [--secs 25]
"""
import argparse
import json
import subprocess
import sys
import time

import serial

BUDGET = 368640  # cycles per block (measured: 550 MHz / 47743 Hz * 32)


def kv(line):
    d = {}
    for tok in line.split()[1:]:
        if "=" in tok:
            k, v = tok.split("=", 1)
            d[k] = v
    return d


class Board:
    def __init__(self, port):
        self.s = serial.Serial(port, 115200, timeout=0.1)
        self.buf = b""

    def lines(self, dur):
        t0 = time.time(); out = []
        while time.time() - t0 < dur:
            self.buf += self.s.read(4096)
            while b"\n" in self.buf:
                line, self.buf = self.buf.split(b"\n", 1)
                out.append(line.decode("latin1", "replace").strip())
        return out

    def cmd(self, c, wait=0.35):
        self.s.write((c + "\n").encode()); self.s.flush()
        return [x for x in self.lines(wait) if x and not x.startswith("T ")]

    def close(self):
        self.s.close()


def measure(port, sets, secs):
    b = Board(port)
    b.lines(0.3)
    ver = b.cmd("VER")
    res = {"ver": ver[-1] if ver else None, "sets": sets}
    b.cmd("STOP"); b.cmd("DEFAULTS")
    for k, v in sets.items():
        res.setdefault("set_replies", []).append(b.cmd(f"SET {k} {v}"))
    b.cmd("TELE 250"); b.cmd("RSTAT")
    rep = b.cmd("SELFTEST", 0.1)
    rows, logs = [], list(rep)
    t0 = time.time(); done_at = None
    while time.time() - t0 < secs:
        for x in b.lines(0.25):
            if x.startswith("T "):
                r = kv(x); rows.append(r)
                if r.get("stref", "nan") != "nan" and done_at is None:
                    done_at = time.time()
            elif x:
                logs.append(x)
        if done_at and time.time() - done_at > 1.5:
            break
    b.cmd("STOP"); b.cmd("TELE 200")
    b.close()
    last = rows[-1] if rows else {}
    cmax = [int(x) for x in last.get("cmax", "0,0,0,0,0").split(",")]
    res.update({
        "logs": logs,
        "elapsed_s": round(time.time() - t0, 2),
        "n": int(last.get("n", 0)),
        "stref": last.get("stref"), "stwin": last.get("stwin"),
        "s_energy": last.get("se"), "s_peak": last.get("sp"),
        "cyc_max": {"idle": cmax[0], "calib": cmax[1], "run": cmax[2], "failed": cmax[3], "stopped": cmax[4]},
        "cpu_pct": {"idle": 100 * cmax[0] / BUDGET, "calib": 100 * cmax[1] / BUDGET, "run": 100 * cmax[2] / BUDGET},
        "us": {"idle": cmax[0] / 550.0, "calib": cmax[1] / 550.0, "run": cmax[2] / 550.0},
        "drop": int(last.get("drop", -1)), "ur": int(last.get("ur", -1)),
        "lat_max": int(last.get("lat", 0)), "loop_max": int(last.get("loop", 0)),
        "fifo": last.get("ff"), "eps": last.get("eps"), "bcyc": last.get("bcyc"),
        "rxb": last.get("rxb"), "txh": last.get("txh"), "stgen": last.get("stgen"),
        "udrop": last.get("udrop"), "tskip": last.get("tskip"),
        "trace": [{k: r.get(k) for k in ("n", "st", "cyc", "drop", "ur", "supp", "w2", "stwin", "stref")} for r in rows],
    })
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--flash", help="flash this .bin first (back up the board before: make backup)")
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--out"); ap.add_argument("--set", action="append", default=[])
    ap.add_argument("--secs", type=float, default=25)
    a = ap.parse_args()
    if a.flash:
        r = subprocess.run(["st-flash", "--reset", "write", a.flash, "0x08000000"], capture_output=True, text=True)
        ok = "Flash written and verified" in (r.stdout + r.stderr)
        print("flash:", a.flash, "->", "OK" if ok else "ERROR")
        if not ok:
            print((r.stdout + r.stderr)[-1500:]); sys.exit(1)
        time.sleep(1.5)
    res = measure(a.port, dict(x.split("=", 1) for x in a.set), a.secs)
    print(json.dumps({k: v for k, v in res.items() if k not in ("trace", "logs")}, indent=1))
    if a.out:
        with open(a.out, "w") as f:
            json.dump(res, f, indent=1)


if __name__ == "__main__":
    main()
