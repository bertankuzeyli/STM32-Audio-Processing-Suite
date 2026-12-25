#!/usr/bin/env python3
"""
fake_board.py - small program that imitates the board (over a virtual serial port).

Lets you test the panel, the protocol and the measurement scripts WITHOUT
hardware. It opens a pseudo-terminal and prints its path; the panel connects to
that path like to a real serial port.

    python3 fake_board.py                 # prints the path, stop with Ctrl+C
    python3 fake_board.py --path-file /tmp/fake_port.txt

It implements the protocol and the parameter table (incl. hard ranges) of
Core/Src/anc_cmd.c. It does NOT process audio: the state machine follows the
clock and the telemetry values are made up. Its VER line contains FAKE=1.
Numbers obtained from it are NOT measurements.
"""
import argparse
import math
import os
import pty
import select
import struct
import sys
import time
import tty

from parameters import PARAMETERS, SELFTEST_PARAMETERS

FS = 48000
VERSION = ("VER anc-panel-fw 1.0 proto=1 fs=48000 blk=32 secmax=384 ancmax=256 clk=550000000 "
           "icache=1 dcache=1 ccr0=40200 dwt_nolar=1 dwt_lar=1 dwt_lsr=0 FAKE=1")


class FakeBoard:
    def __init__(self):
        self.table = PARAMETERS + SELFTEST_PARAMETERS
        self.staged = {p["name"]: p["default"] for p in self.table}
        self.active = dict(self.staged)
        self.out = 0
        self.arm = 0
        self.src = 0
        self.st = 4
        self.t_start = None
        self.tele_ms = 200
        self.t_tele = time.time()
        self.t0 = time.time()
        self.output = []          # lines to send
        self.sv = 0
        self.mute_count = 0

    # --- formatting: same as fmt_val in the firmware ---
    def _fmt(self, p, v):
        return str(int(round(v))) if p["type"] == "u" else f"{float(v):.9g}"

    def _find(self, name):
        for p in self.table:
            if p["name"] == name:
                return p
        return None

    def send(self, s):
        self.output.append(s + "\n")

    def mute(self):
        self.out, self.arm, self.st = 0, 0, 4
        self.mute_count += 1

    def line(self, s):
        s = s.replace("!", "").strip()
        if not s:
            return
        a = s.split()
        c = a[0].upper()
        if c == "PING":
            self.send("PONG")
        elif c == "VER":
            self.send(VERSION)
        elif c == "INFO":
            for p in self.table:
                self.send(f"PAR {p['name']} {p['type']} {'L' if p.get('live') else 'R'} {self._fmt(p, p['hard'][0])} "
                          f"{self._fmt(p, p['hard'][1])} {self._fmt(p, p['default'])} {self._fmt(p, self.staged[p['name']])} {self._fmt(p, self.active[p['name']])}")
            self.send("END INFO")
        elif c == "GET":
            if len(a) < 2:
                self.send("ERR SYNTAX GET <name|*>")
            elif a[1] == "*":
                for p in self.table:
                    self.send(f"VAL {p['name']} {self._fmt(p, self.staged[p['name']])} {self._fmt(p, self.active[p['name']])}")
                self.send("END GET")
            else:
                p = self._find(a[1])
                self.send(f"VAL {p['name']} {self._fmt(p, self.staged[p['name']])} {self._fmt(p, self.active[p['name']])}" if p else f"ERR UNKNOWN {a[1]}")
        elif c == "SET":
            if len(a) < 3:
                self.send("ERR SYNTAX SET <name> <value>"); return
            p = self._find(a[1])
            if not p:
                self.send(f"ERR UNKNOWN {a[1]}"); return
            try:
                v = float(a[2])
            except ValueError:
                self.send(f"ERR SYNTAX {a[1]} not a number"); return
            if v != v or v < p["hard"][0] or v > p["hard"][1]:
                self.send(f"ERR RANGE {p['name']} {self._fmt(p, p['hard'][0])} {self._fmt(p, p['hard'][1])}"); return
            # the firmware stores float32: imitate the same rounding
            v = int(round(v)) if p["type"] == "u" else struct.unpack("f", struct.pack("f", v))[0]
            self.staged[p["name"]] = v
            if p.get("live") or not self.arm:
                self.active[p["name"]] = v
            self.send(f"OK SET {p['name']} {self._fmt(p, v)} {'L' if p.get('live') else 'R'}")
        elif c == "OUT":
            if len(a) < 2:
                self.send("ERR SYNTAX OUT <0|1>"); return
            if a[1] == "1":
                if self.arm and self.src == 1:
                    self.send("ERR BUSY output stays off during the selftest"); return
                self.out = 1
            else:
                self.out = 0
                if self.src == 0:
                    self.arm, self.st = 0, 4
            self.send(f"OK OUT {self.out}")
        elif c == "START":
            if not self.out:
                self.send("ERR OUTOFF send OUT 1 first"); return
            self._start(0); self.send("OK START")
        elif c == "SELFTEST":
            self.out = 0
            self._start(1); self.send("OK SELFTEST")
        elif c == "STOP":
            self.arm, self.st = 0, 4; self.send("OK STOP")
        elif c == "MUTE":
            self.mute(); self.send("OK MUTE")
        elif c == "TELE":
            try:
                ms = int(a[1])
            except (IndexError, ValueError):
                self.send("ERR SYNTAX TELE <ms>"); return
            if ms != 0 and not (50 <= ms <= 5000):
                self.send("ERR RANGE tele 50 5000"); return
            self.tele_ms = ms; self.send(f"OK TELE {ms}")
        elif c == "STAT":
            self.telemetry()
        elif c == "RSTAT":
            self.send("OK RSTAT")
        elif c == "DEFAULTS":
            self.staged = {p["name"]: p["default"] for p in self.table}
            if not self.arm:
                self.active = dict(self.staged)
            self.send("OK DEFAULTS")
        elif c == "DUMP":
            if len(a) < 2 or a[1].upper() not in ("S", "W"):
                self.send("ERR SYNTAX DUMP <S|W>"); return
            k = a[1].upper()
            n = int(self.active["sec_len"] if k == "S" else self.active["anc_len"])
            v = [0.0] * n
            if k == "S" and self.sv == 2:
                for j, h in enumerate((2.31, 1.15, 0.38)):
                    if 144 + j < n:
                        v[144 + j] = h
            if k == "W" and self.st == 2:
                v = [0.02 * math.cos(0.0262 * i + 0.6) for i in range(n)]
            self.send(f"DATA {k} {n}")
            for i in range(0, n, 8):
                self.send(f"D {i} " + " ".join(f"{x:.7g}" for x in v[i:i + 8]))
            self.send("END DATA")
        else:
            self.send(f"ERR CMD {c}")

    def _start(self, src):
        self.active = dict(self.staged)
        self.src, self.arm, self.st, self.sv = src, 1, 0, 0
        self.t_start = time.time()
        self.send("# >>> STATE: IDLE (warm-up) <<<")

    def _advance(self):
        if not self.arm:
            return 0.0, 0.0
        t = time.time() - self.t_start
        tw = self.active["warmup"] / FS
        tc = tw + self.active["calib_dur"] / FS
        previous = self.st
        if t < tw:
            self.st = 0
        elif t < tc:
            self.st = 1
        else:
            self.st = 2
            self.sv = 2
        if self.st != previous:
            self.send({1: "# >>> STATE: CALIBRATION (learning the secondary path) <<<",
                       2: "# >>> STATE: RUNNING (ANC ACTIVE) <<<"}.get(self.st, "#"))
            if self.st == 2:
                self.send("# === CALIBRATION RESULT ===")
                self.send("#   ||S_hat||^2 : 6.82456779")
                self.send("#   Peak tap    : 144  (3.00 ms delay)")
        return t, max(0.0, t - tc)

    def telemetry(self):
        t, trun = self._advance()
        ms = int((time.time() - self.t0) * 1000)
        n = int(t * FS) if self.arm else 0
        # made up, but consistent
        supp, dist, err, mic, w2, olim, opk = 0.0, -200.0, -200.0, -60.0 + 2 * math.sin(time.time()), 0.0, 0.0, 0.0
        cyc = 12300
        if self.st == 2:
            progress = 1 - math.exp(-trun / 0.8)
            # output limit 0 = nothing leaves the loudspeaker = no suppression
            target = 28.36 if self.active["out_limit"] > 0 else 0.0
            supp = target * progress
            dist, err = -5.0, -5.0 - supp
            mic, w2 = err, 0.0467 * progress
            olim = self.active["out_limit"] * min(1.0, trun * FS / max(1, self.active["soft_start"]))
            opk = min(olim, 0.19)
            cyc = 224000
        elif self.st == 1:
            mic, cyc = -0.3, 218000
        elif self.st == 0:
            mic, cyc = -5.0, 12000
        s = (f"T ms={ms} st={self.st} arm={self.arm} out={self.out} src={self.src} n={n} run={int(trun * FS)} "
             f"mic={mic:.1f} pk=0.0603 iclip=0 err={err:.1f} dist={dist:.1f} supp={supp:.1f} oclip=0 opk={opk:.4f} "
             f"olim={olim:.4f} w2={w2:.6g} wm={0.117 if self.st == 2 else 0:.5f} xp={5.1 if self.st == 2 else 0:.5g} "
             f"nl={self.active['anc_len'] + (144 if self.sv == 2 else 0):.0f} se={6.82457 if self.sv == 2 else 0:.6g} "
             f"sp={144 if self.sv == 2 else 0} sv={1 if self.st == 1 else self.sv} fr=0 cyc={cyc} cmax=12000,218000,224000,0,12900 "
             f"lat=250000 loop=255000 drop=0 ur=0 ff=64,64,64 rxb={int(ms * 1.492)} txh={int(ms * 1.492)} "
             f"eps=339484,339444,339696 bcyc=368640 udrop=0 tskip=0")
        if self.src == 1 and self.arm:
            s += f" stn={n} stref={'28.36' if n >= 480000 else 'nan'} stwin={supp:.2f} stgen=9525"
        self.send(s)

    def tick(self):
        if self.tele_ms and (time.time() - self.t_tele) * 1000 >= self.tele_ms:
            self.t_tele = time.time()
            self.telemetry()


def main():
    ap = argparse.ArgumentParser(description="Fake STM32 (virtual serial port)")
    ap.add_argument("--path-file", help="write the path of the virtual port to this file")
    a = ap.parse_args()

    master, slave = pty.openpty()
    tty.setraw(slave)
    path = os.ttyname(slave)
    print(f"Fake STM32 ready. Virtual serial port: {path}", flush=True)
    if a.path_file:
        with open(a.path_file, "w") as f:
            f.write(path)

    board = FakeBoard()
    board.send("HELLO anc-panel-fw 1.0 proto=1")
    buf = b""
    try:
        while True:
            r, _, _ = select.select([master], [], [], 0.02)
            if r:
                try:
                    data = os.read(master, 1024)
                except OSError:
                    data = b""
                if b"!" in data:
                    board.mute()             # on the real board: in the receive interrupt
                buf += data
                while b"\n" in buf or b"\r" in buf:
                    i = min(x for x in (buf.find(b"\n"), buf.find(b"\r")) if x >= 0)
                    line, buf = buf[:i], buf[i + 1:]
                    board.line(line.decode("utf-8", "replace"))
            board.tick()
            if board.output:
                try:
                    os.write(master, "".join(board.output).encode())
                except OSError:
                    pass
                board.output = []
    except KeyboardInterrupt:
        print("\nFake STM32 stopped.")


if __name__ == "__main__":
    sys.exit(main())
