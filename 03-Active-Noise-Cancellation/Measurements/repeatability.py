#!/usr/bin/env python3
"""
repeatability.py - shows that the results in README.md can be reproduced.

    python3 Measurements/repeatability.py host
        No hardware. Runs the firmware's own anc_core.c on the host several times
        per frequency. The repeats must be bit-identical and match expected_host.json.
        Also re-creates the archived board run of 13 Nov 2026 from the current sources.

    python3 Measurements/repeatability.py board --port /dev/ttyACM0
        Real board, SILENT. Repeats the on-chip virtual loop (SELFTEST) and reports
        mean / standard deviation / spread of suppression and processing time.

    python3 Measurements/repeatability.py acoustic --port /dev/ttyACM0 --i-accept-sound
        Real loudspeaker + microphone, MAKES SOUND. Needs an external steady tone.
        1) repeats the calibration and compares the learned secondary paths,
        2) freezes W and switches the anti-noise off/on several times; the
           suppression is the difference of the MEASURED microphone levels.

board/acoustic write the raw telemetry and the summary to Measurements/results/.
Exit code 0 = all checks passed, 1 = a check failed, 2 = could not run.

Results from Panel/fake_board.py are refused unless --allow-fake is given, and are
marked as fake: they only test this script.
"""
import argparse
import cmath
import hashlib
import json
import math
import statistics
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "Panel"))

import sim_engine                                                          # noqa: E402
from board_link import BoardError, BoardLink                               # noqa: E402
from parameters import FAIL_NAMES, FS_MEASURED, defaults, scenario_defaults   # noqa: E402

EXPECTED = HERE / "expected_host.json"
RESULTS = HERE / "results"
CYCLE_BUDGET = 368640
FREQUENCIES = [60, 80, 120, 200, 400, 800, 1500, 3000]
FAILED = []


def check(name, ok, detail=""):
    print(f"  [{'PASS' if ok else 'FAIL'}] {name}" + (f"  -  {detail}" if detail else ""))
    if not ok:
        FAILED.append(name)
    return ok


def stats(v):
    return {"n": len(v), "mean": statistics.fmean(v), "std": statistics.stdev(v) if len(v) > 1 else 0.0,
            "min": min(v), "max": max(v)}


def show(name, s, unit, digits=2):
    print(f"  {name:<28} mean {s['mean']:.{digits}f} {unit}   std {s['std']:.{digits}f}   min {s['min']:.{digits}f}   max {s['max']:.{digits}f}   (n = {s['n']})")


# ====================================================================== host
def host(a):
    print(f"Host simulation of Core/Src/anc_core.c: {len(FREQUENCIES)} frequencies x {a.n} runs")
    sim_engine.build()
    jobs = [(f, i) for f in FREQUENCIES for i in range(a.n)]

    def one(job):
        s = scenario_defaults(); s["tone_hz"] = float(job[0])
        r = sim_engine.run(defaults(), s, {"emit_taps": 1})
        return job[0], hashlib.sha256(json.dumps(r, sort_keys=True).encode()).hexdigest(), r

    with ThreadPoolExecutor(8) as ex:
        out = list(ex.map(one, jobs))
    table = {}
    print("\n     f (Hz)   suppression (dB)   worst start-up (dB)   ||S_hat||^2   peak tap   identical runs")
    for f in FREQUENCIES:
        rs = [(h, r) for g, h, r in out if g == f]
        same = len({h for h, _ in rs}) == 1
        r = rs[0][1]
        table[str(f)] = {"supp_db": r["supp_db"], "peak_gain_db": r["peak_gain_db"], "s_energy": r["s_energy"], "peak_tap": r["peak_tap"]}
        print(f"     {f:>6}   {r['supp_db']:>16.4f}   {r['peak_gain_db']:>19.2f}   {r['s_energy']:>11.6f}   {r['peak_tap']:>8}   {len(rs)}/{len(rs) if same else '?'}")
        if not same:
            FAILED.append(f"{f} Hz not identical")
    print()
    check("all repeats are bit-identical (every output value, incl. all W and S_hat taps)", not FAILED)

    if a.update:
        EXPECTED.write_text(json.dumps({"note": "Host simulation with default parameters. Written by: repeatability.py host --update", "results": table}, indent=1) + "\n")
        print(f"  wrote {EXPECTED.name}")
    else:
        exp = json.loads(EXPECTED.read_text())["results"]
        worst = max(abs(table[f]["supp_db"] - exp[f]["supp_db"]) for f in exp)
        check("suppression matches expected_host.json within 0.05 dB", worst <= 0.05, f"largest difference {worst:.6f} dB")

    # The archived board runs used the defaults of 13 Nov 2026 and no x_hat high-pass filter.
    p = {**defaults(), "sec_len": 192, "calib_dur": 128000, "holdoff": 0}
    r = sim_engine.run(p, {**scenario_defaults(), "secs": 11000 * 32 / 48000}, defines=("-DANC_REF_HPF=0",))
    ref = json.loads((HERE / "data" / "board_selftest_final.json").read_text())
    print("\n  Archived board run (13 Nov 2026) re-created with the current sources and the settings of that day:")
    print(f"    suppression   board {ref['stref']} dB      host {r['supp_db']:.4f} dB")
    print(f"    ||S_hat||^2   board {ref['s_energy']}    host {r['s_energy']:.6f}")
    print(f"    peak tap      board {ref['s_peak']}        host {r['peak_tap']}")
    check("host re-creates the archived board measurement",
          abs(r["supp_db"] - float(ref["stref"])) <= 0.01 and abs(r["s_energy"] - float(ref["s_energy"])) <= 1e-4 and r["peak_tap"] == int(ref["s_peak"]))


# ====================================================================== board helpers
class Session:
    """Connection + raw telemetry log. Always mutes the board on exit."""

    def __init__(self, a, kind):
        self.a, self.kind, self.rows, self.board = a, kind, [], BoardLink()
        self.board.on_telemetry = self.rows.append

    def __enter__(self):
        v = self.board.connect(self.a.port)
        self.version, self.fake = v, "FAKE=1" in v
        print(v)
        if self.fake and not self.a.allow_fake:
            self.board.disconnect()
            raise BoardError("This is the fake board (FAKE=1), not a measurement. Use --allow-fake to test the script.")
        if self.fake:
            print("*** FAKE BOARD: the numbers below are made up, they are NOT measurements ***")
        return self

    def __exit__(self, *exc):
        try:
            if not self.board.mute():
                print("WARNING: the board did not confirm the mute. Check the loudspeaker!")
        except Exception as e:
            print(f"WARNING: could not send the mute command ({e}). Cut the power of the loudspeaker!")
        self.board.disconnect()

    def cmd(self, c):
        y = self.board.command(c, ("OK", "ERR"), 2.0)
        if y.startswith("ERR"):
            raise BoardError(y)

    def fresh(self, timeout=3.0):
        """Wait for the next telemetry line."""
        n, end = len(self.rows), time.time() + timeout
        while time.time() < end:
            if len(self.rows) > n:
                return self.rows[-1]
            time.sleep(0.02)
        raise BoardError("no telemetry")

    def wait(self, condition, timeout, what):
        end = time.time() + timeout
        while time.time() < end:
            t = self.fresh()
            if t.get("st") == 3:
                raise BoardError(f"the engine went to FAILED: {FAIL_NAMES.get(t.get('fr'), t.get('fr'))}")
            if condition(t):
                return t
        raise BoardError(f"timeout while waiting for {what}")

    def save(self, summary):
        RESULTS.mkdir(exist_ok=True)
        name = f"{'FAKE_' if self.fake else ''}{self.kind}_{time.strftime('%Y-%m-%d_%H%M%S')}"
        doc = {"kind": self.kind, "fake": self.fake, "firmware": self.version, "time": time.strftime("%Y-%m-%d %H:%M:%S"),
               "note": self.a.note, **summary}
        (RESULTS / f"{name}.json").write_text(json.dumps(doc, indent=1) + "\n")
        with open(RESULTS / f"{name}.telemetry.jsonl", "w") as f:
            for r in self.rows:
                f.write(json.dumps(r) + "\n")
        print(f"\n  saved: Measurements/results/{name}.json (+ .telemetry.jsonl)")


# ====================================================================== board
def board(a):
    exp = json.loads(EXPECTED.read_text())["results"]["200"]
    with Session(a, "board") as s:
        runs = []
        for i in range(a.n):
            s.cmd("STOP"); s.cmd("DEFAULTS"); s.cmd("RSTAT")
            d0 = s.fresh()
            s.cmd("SELFTEST")
            t = s.wait(lambda t: t.get("src") == 1 and t.get("st") == 2 and isinstance(t.get("stref"), float) and t["stref"] == t["stref"], 25, "the reference window")
            taps = {k: s.board.dump(k) for k in ("S", "W")}
            runs.append({"stref_db": t["stref"], "s_energy": t["se"], "peak_tap": t["sp"], "calib_cycles": t["cmax"][1], "anc_cycles": t["cmax"][2],
                         "drop": t["drop"] - d0["drop"], "underrun": t["ur"] - d0["ur"], "output": t["out"],
                         "s_hash": hashlib.sha256(repr(taps["S"]).encode()).hexdigest()[:16]})
            r = runs[-1]
            print(f"  run {i+1}/{a.n}: {r['stref_db']:.2f} dB   ||S_hat||^2 {r['s_energy']}   peak {r['peak_tap']}   "
                  f"calib {r['calib_cycles']/550:.1f} us   ANC {r['anc_cycles']/550:.1f} us   lost {r['drop']+r['underrun']}")
        S = {k: stats([r[k] for r in runs]) for k in ("stref_db", "calib_cycles", "anc_cycles")}
        print()
        show("suppression", S["stref_db"], "dB", 3)
        show("longest calibration block", S["calib_cycles"], "cycles", 0)
        show("longest ANC block", S["anc_cycles"], "cycles", 0)
        print()
        check("the suppression is the same in every run (spread <= 0.05 dB)", S["stref_db"]["max"] - S["stref_db"]["min"] <= 0.05)
        check(f"it matches the host simulation ({exp['supp_db']:.2f} dB +- 0.05)", all(abs(r["stref_db"] - exp["supp_db"]) <= 0.05 for r in runs))
        check("the learned S_hat is identical in every run", len({r["s_hash"] for r in runs}) == 1)
        check("every block fits in the real-time budget", max(S["calib_cycles"]["max"], S["anc_cycles"]["max"]) < CYCLE_BUDGET,
              f"worst {100*max(S['calib_cycles']['max'], S['anc_cycles']['max'])/CYCLE_BUDGET:.1f}%")
        check("no block lost, no FIFO underrun", all(r["drop"] == 0 and r["underrun"] == 0 for r in runs))
        check("the audio output stayed off", all(r["output"] == 0 for r in runs))
        s.save({"runs": runs, "stats": S, "failed_checks": FAILED})


# ====================================================================== acoustic
def band_response(taps, lo=150.0, hi=3000.0, n=120):
    """Frequency response of an FIR at n log-spaced frequencies."""
    fs = [lo * (hi / lo) ** (i / (n - 1)) for i in range(n)]
    return [sum(h * cmath.exp(-2j * math.pi * f / FS_MEASURED * k) for k, h in enumerate(taps)) for f in fs]


def model_error_db(A, B):
    """Relative difference of two responses: 10 log10(sum|A-B|^2 / sum|B|^2)."""
    num, den = sum(abs(x - y) ** 2 for x, y in zip(A, B)), sum(abs(y) ** 2 for y in B)
    return 10 * math.log10(max(num, 1e-30) / max(den, 1e-30))


def level(s, seconds, skip):
    """Power average of the measured microphone level (dBFS)."""
    s.fresh()
    time.sleep(skip)
    n = len(s.rows)
    time.sleep(seconds)
    rows = s.rows[n:]
    if any(r.get("st") != 2 for r in rows) or not rows:
        raise BoardError("ANC stopped during the measurement")
    return 10 * math.log10(statistics.fmean([10 ** (r["mic"] / 10) for r in rows])), rows


def acoustic(a):
    preset = json.loads(Path(a.preset).read_text())["params"]
    if not a.i_accept_sound:
        raise BoardError("This test plays white noise and anti-noise through the loudspeaker. Add --i-accept-sound to run it.")
    if (preset["calib_vol"] > 0.1 or preset["out_limit"] > 0.2) and not a.allow_loud:
        raise BoardError(f"Loud preset (calib_vol {preset['calib_vol']}, out_limit {preset['out_limit']}). Add --allow-loud if this is intended.")
    with Session(a, "acoustic") as s:
        s.cmd("STOP"); s.cmd("DEFAULTS")
        for k, v in preset.items():
            s.board.set(k, int(v) if k in ("anc_len", "sec_len", "soft_start", "warmup", "calib_dur", "holdoff") else float(v))
        d0 = s.fresh()
        t_calib = (preset["warmup"] + preset["calib_dur"]) / FS_MEASURED

        # ---------- 1) repeated calibration ----------
        print(f"\n1) {a.calibrations} calibrations ({t_calib:.1f} s each). Do not move anything.")
        cal, resp = [], []
        for i in range(a.calibrations):
            s.cmd("OUT 1"); s.cmd("START")
            t = s.wait(lambda t: t.get("st") == 2, t_calib + 10, "the end of the calibration")
            taps = s.board.dump("S")
            resp.append(band_response(taps))
            err = model_error_db(resp[i], resp[0]) if i else None
            cal.append({"s_energy": t["se"], "peak_tap": t["sp"], "error_vs_first_db": err, "taps": taps})
            print(f"  calibration {i+1}: ||S_hat||^2 {t['se']}   peak tap {t['sp']}" + (f"   difference to the first {err:.1f} dB" if i else "   (reference)"))
            if i < a.calibrations - 1:
                s.cmd("STOP")

        # ---------- 2) A/B with frozen W ----------
        print(f"\n2) ANC converges for {a.settle:.0f} s, then W is frozen; {a.cycles} x (anti-noise off {a.seconds:.0f} s, on {a.seconds:.0f} s)")
        time.sleep(a.settle)
        s.board.set("anc_leak", 1.0); s.board.set("anc_step", 0.0)     # freeze W
        ab = []
        for i in range(a.cycles):
            s.board.set("out_limit", 0.0)
            off, _ = level(s, a.seconds, 0.6)
            s.board.set("out_limit", float(preset["out_limit"]))
            on, rows = level(s, a.seconds, 0.6)
            ab.append({"off_db": off, "on_db": on, "suppression_db": off - on, "out_clip": sum(r["oclip"] for r in rows), "in_clip": sum(r["iclip"] for r in rows)})
            print(f"  cycle {i+1}: off {off:7.2f} dBFS   on {on:7.2f} dBFS   suppression {off-on:6.2f} dB")
        d1 = s.fresh()

        S = {"suppression_db": stats([x["suppression_db"] for x in ab]), "off_db": stats([x["off_db"] for x in ab])}
        lost = d1["drop"] - d0["drop"] + d1["ur"] - d0["ur"]
        print()
        show("suppression", S["suppression_db"], "dB"); show("level without anti-noise", S["off_db"], "dBFS")
        print()
        if a.calibrations > 1:
            worst = max(c["error_vs_first_db"] for c in cal[1:])
            check("calibrations agree within -30 dB (150-3000 Hz)", worst <= -30, f"worst {worst:.1f} dB")
        check("the noise source was steady (std of the level without anti-noise <= 1 dB)", S["off_db"]["std"] <= 1.0)
        check("ANC reduces the noise in every cycle", S["suppression_db"]["min"] > 0)
        check("the suppression repeats (std <= 1 dB)", S["suppression_db"]["std"] <= 1.0)
        check("no block lost, no FIFO underrun", lost == 0)
        s.save({"preset": preset, "calibrations": cal, "ab_cycles": ab, "stats": S, "lost_blocks": lost, "failed_checks": FAILED})


# ====================================================================== main
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="mode", required=True)
    h = sub.add_parser("host", help="no hardware")
    h.add_argument("-n", type=int, default=5, help="runs per frequency (default 5)")
    h.add_argument("--update", action="store_true", help="rewrite expected_host.json (after an intended algorithm change)")
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--port", default="/dev/ttyACM0")
    common.add_argument("--note", default="", help="free text stored with the result (distances, volume, room ...)")
    common.add_argument("--allow-fake", action="store_true", help="accept Panel/fake_board.py (script test only)")
    b = sub.add_parser("board", parents=[common], help="real board, silent")
    b.add_argument("-n", type=int, default=5, help="number of selftest runs (default 5, ~11 s each)")
    c = sub.add_parser("acoustic", parents=[common], help="real loudspeaker and microphone, MAKES SOUND")
    c.add_argument("--i-accept-sound", action="store_true")
    c.add_argument("--allow-loud", action="store_true")
    c.add_argument("--preset", default=str(HERE.parent / "Panel" / "presets" / "hardware_400hz.json"))
    c.add_argument("--calibrations", type=int, default=3)
    c.add_argument("--cycles", type=int, default=5)
    c.add_argument("--seconds", type=float, default=4.0, help="length of each off/on section")
    c.add_argument("--settle", type=float, default=6.0, help="convergence time before W is frozen")
    a = ap.parse_args()
    if getattr(a, "n", 1) < 1 or getattr(a, "calibrations", 1) < 1 or getattr(a, "cycles", 1) < 1:
        ap.error("counts must be at least 1")
    try:
        {"host": host, "board": board, "acoustic": acoustic}[a.mode](a)
    except (BoardError, RuntimeError, OSError) as e:
        print(f"ERROR: {e}")
        return 2
    except KeyboardInterrupt:
        print("\nInterrupted.")
        return 2
    print(f"\nRESULT: {'all checks passed' if not FAILED else 'FAILED: ' + '; '.join(FAILED)}")
    return 1 if FAILED else 0


if __name__ == "__main__":
    sys.exit(main())
