#!/usr/bin/env python3
"""
test_panel.py - automated acceptance tests of the panel and the firmware protocol.

    python3 tests/test_panel.py                       # simulation + fake STM32
    python3 tests/test_panel.py --board /dev/ttyACM0  # additionally the REAL board (output stays off)

Every test goes through the panel's HTTP interface, i.e. the same path the browser
uses. The panel is started with the command a user runs (python3 Panel/panel.py).
"""
import argparse
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from common import PANEL_DIR, PANEL_PYTHON, request, start_panel
from parameters import PARAMETERS, SELFTEST_PARAMETERS, defaults, scenario_defaults

PASSED, FAILED = [], []


def check(name, condition, detail=""):
    (PASSED if condition else FAILED).append(name)
    print(f"  [{'PASS' if condition else 'FAIL'}] {name}" + (f"  —  {detail}" if detail else ""))
    return condition


def close(a, b, tol=1e-6):
    return abs(a - b) <= tol * max(1.0, abs(a), abs(b))


# ---------------------------------------------------------------------- simulation
def test_simulation(url):
    print("\n== Simulation mode ==")
    P, S = defaults(), scenario_defaults()
    k, r = request(url, "/api/sim/run", {"params": P, "scenario": S})
    b0 = r["result"]["supp_db"]
    check("200 Hz suppression with default parameters is 28.36 dB", k == 200 and abs(b0 - 28.3633183) < 1e-4, f"{b0:.6f} dB")
    k, r = request(url, "/api/sim/run", {"params": {**P, "anc_step": 0.005}, "scenario": S})
    b1 = r["result"]["supp_db"]
    check("changing the step size changes the suppression", abs(b1 - b0) > 1.0, f"0.02 → {b0:.2f} dB; 0.005 → {b1:.2f} dB")
    k, r = request(url, "/api/safety", {"params": {**P, "anc_step": 0.08}, "scenario": S, "mode": "sim"})
    dang = [u for u in r["warnings"] if u["level"] == "danger" and u["param"] == "anc_step"]
    check("a step size outside the safe range raises 'danger'", len(dang) == 1, dang[0]["message"] if dang else "no warning")
    k, r = request(url, "/api/safety", {"params": P, "scenario": S, "mode": "sim"})
    check("no 'danger' with the default values", r["summary"]["danger"] == 0, f"warnings: {r['summary']['warning']}")
    k, r = request(url, "/api/safety", {"params": {**P, "anc_len": 128}, "scenario": S, "mode": "sim"})
    check("128 taps + default step raises 'danger' (tighter step limit)", any(u["level"] == "danger" for u in r["warnings"]), f"limit {r['estimate']['step_limit']:.4f}")
    k, r = request(url, "/api/sim/run", {"params": {**P, "anc_step": 5.0}, "scenario": S})
    check("a value outside the hard range is rejected (step = 5)", k != 200 and r.get("ok") is False, r.get("error", ""))
    name = "automatic_test_preset"
    k, r = request(url, "/api/presets/save", {"name": name, "params": {**P, "anc_step": 0.0123}, "scenario": S})
    k2, r2 = request(url, f"/api/presets/load?name={name}")
    check("presets are saved to a file and loaded back", k == 200 and k2 == 200 and r2["data"]["params"]["anc_step"] == 0.0123, name + ".json")
    try:
        os.remove(PANEL_DIR / "presets" / f"{name}.json")
    except OSError:
        pass


# ---------------------------------------------------------------------- board (fake or real)
def test_board(url, port, real):
    print(f"\n== Hardware mode: {'REAL BOARD' if real else 'fake STM32'} ({port}) ==")
    k, r = request(url, "/api/hw/connect", {"port": port})
    if not check("the panel connects to the board", k == 200 and r.get("ok"), r.get("version", r.get("error", ""))[:110]):
        return
    param = r["param"]
    time.sleep(0.4)
    k, d = request(url, "/api/hw/status")
    check("after connecting the output is OFF and the engine stopped (nothing was switched on)", d["last"].get("out") == 0 and d["last"].get("arm") == 0,
          f"out={d['last'].get('out')} arm={d['last'].get('arm')} st={d['last'].get('st')}")

    # parameter table: do panel and board agree?
    diff = []
    for p in PARAMETERS + SELFTEST_PARAMETERS:
        kp = param.get(p["name"])
        if kp is None:
            diff.append(p["name"] + " missing"); continue
        if not (close(kp["min"], p["hard"][0]) and close(kp["max"], p["hard"][1]) and close(kp["default"], p["default"]) and kp["type"] == p["type"] and kp["live"] == bool(p.get("live"))):
            diff.append(f"{p['name']}: board {kp['min']}..{kp['max']} default {kp['default']} / panel {p['hard']} default {p['default']}")
    check(f"the parameter table matches the board ({len(param)} parameters: range, default, type, live)", not diff and len(param) == len(PARAMETERS) + len(SELFTEST_PARAMETERS), "; ".join(diff[:3]))

    # send -> read back
    request(url, "/api/hw/command", {"command": "STOP"})
    trials = [("anc_step", 0.0137), ("anc_leak", 0.999995), ("out_limit", 0.123), ("coeff_clamp", 1.5), ("anc_len", 48),
              ("sec_len", 256), ("holdoff", 3192), ("calib_vol", 0.11), ("sec_step", 0.033), ("st_hz", 315.0)]
    good, det = True, []
    for name, v in trials:
        k, r = request(url, "/api/hw/set", {"name": name, "value": v})
        ok = k == 200 and close(r["staged"], v, 1e-6) and close(r["active"], v, 1e-6)
        good &= ok; det.append(f"{name}={r.get('staged', r.get('error'))}")
    check(f"send a parameter → read it back ({len(trials)} parameters, float and integer)", good, " ".join(det))
    k, r = request(url, "/api/hw/read", {})
    check("bulk read-back (INFO) returns the values that were sent", all(close(r["param"][name]["staged"], v, 1e-6) for name, v in trials))

    k, r = request(url, "/api/hw/set", {"name": "anc_step", "value": 7})
    check("an out-of-range value is rejected (panel side)", k != 200, r.get("error", ""))
    k, r = request(url, "/api/hw/set", {"name": "no_such_parameter", "value": 1})
    check("an unknown parameter is rejected", k != 200, r.get("error", ""))
    k, r = request(url, "/api/hw/command", {"command": "START"})
    check("START is rejected while the output is off", r.get("ok") is False and "OUTOFF" in str(r.get("error", r.get("reply", ""))), str(r.get("error", r.get("reply"))))

    # back to the defaults
    k, r = request(url, "/api/hw/command", {"command": "DEFAULTS"})
    k, r = request(url, "/api/hw/read", {})
    check("DEFAULTS is applied on the board", all(close(r["param"][p["name"]]["staged"], p["default"]) for p in PARAMETERS))

    # telemetry
    time.sleep(0.6)
    k, d = request(url, "/api/hw/status")
    s = d["last"]
    check("telemetry is flowing (microphone level, Ŝ status, clipping, CPU load)", d["telemetry_age"] is not None and d["telemetry_age"] < 1.0 and all(x in s for x in ("mic", "sv", "iclip", "oclip", "cpu", "drop")),
          f"mic={s.get('mic')} dBFS sv={s.get('sv')} iclip={s.get('iclip')} oclip={s.get('oclip')} cpu={s.get('cpu', 0):.1f}% drop={s.get('drop')}")

    # virtual loop (output stays off) + live / restart distinction while running
    k, r = request(url, "/api/hw/command", {"command": "SELFTEST"})
    time.sleep(1.6)
    k, d = request(url, "/api/hw/status"); s = d["last"]
    check("the virtual loop starts and the output stays OFF", r.get("ok") and s.get("arm") == 1 and s.get("src") == 1 and s.get("out") == 0, f"st={s.get('st')} out={s.get('out')}")
    k, r1 = request(url, "/api/hw/set", {"name": "anc_step", "value": 0.015})
    k, r2 = request(url, "/api/hw/set", {"name": "anc_len", "value": 64})
    check("while running: a live parameter applies at once, a restart parameter waits", close(r1["active"], 0.015, 1e-6) and close(r2["staged"], 64) and close(r2["active"], 32),
          f"anc_step active={r1.get('active')}; anc_len staged={r2.get('staged')} active={r2.get('active')}")
    k, r = request(url, "/api/hw/command", {"command": "OUT 1"})
    check("the output cannot be opened while the virtual loop runs", r.get("ok") is False, str(r.get("error", r.get("reply"))))

    # EMERGENCY MUTE
    t0 = time.time()
    k, r = request(url, "/api/hw/mute", {})
    dt = time.time() - t0
    time.sleep(0.5)
    k, d = request(url, "/api/hw/status"); s = d["last"]
    check("EMERGENCY mute: the board confirms, output off, engine stopped", r.get("ok") and s.get("out") == 0 and s.get("arm") == 0 and s.get("st") == 4, f"reply {dt*1000:.0f} ms; out={s.get('out')} arm={s.get('arm')} st={s.get('st')}")

    if real:
        test_real_board(url)
    else:
        # the real start sequence can be tried on the fake board (no sound)
        request(url, "/api/hw/command", {"command": "DEFAULTS"})
        for name, v in (("warmup", 9600), ("calib_dur", 9600)):
            request(url, "/api/hw/set", {"name": name, "value": v})
        request(url, "/api/hw/command", {"command": "OUT 1"})
        k, r = request(url, "/api/hw/command", {"command": "START"})
        time.sleep(1.4)
        k, d = request(url, "/api/hw/status"); s = d["last"]
        check("with the output on: START → warm-up → calibration → ANC", r.get("ok") and s.get("st") == 2 and s.get("sv") == 2, f"st={s.get('st')} sv={s.get('sv')} suppression={s.get('supp')}")
        k, r = request(url, "/api/hw/dump", {"kind": "S"})
        check("the Ŝ coefficients can be read from the board", k == 200 and len(r["coeffs"]) == 320, f"{len(r.get('coeffs', []))} coefficients")
        k, r = request(url, "/api/hw/mute", {})
        time.sleep(0.4)
        k, d = request(url, "/api/hw/status")
        check("EMERGENCY mute closes the output while ANC runs", d["last"].get("out") == 0 and d["last"].get("st") == 4, f"out={d['last'].get('out')} st={d['last'].get('st')}")
    request(url, "/api/hw/command", {"command": "DEFAULTS"})
    request(url, "/api/hw/disconnect", {})


def test_real_board(url):
    """Real board: processing time + suppression in the virtual loop. Audio output OFF."""
    print("  -- virtual loop on the real board: 0.67 ms budget and suppression (takes ≈11 s) --")
    request(url, "/api/hw/command", {"command": "DEFAULTS"})
    request(url, "/api/hw/command", {"command": "RSTAT"})
    k, d0 = request(url, "/api/hw/status")
    drop0, ur0 = d0["last"].get("drop", 0), d0["last"].get("ur", 0)
    request(url, "/api/hw/command", {"command": "SELFTEST"})
    s, always_off = {}, True
    t0 = time.time()
    while time.time() - t0 < 16:
        time.sleep(0.4)
        k, d = request(url, "/api/hw/status"); s = d["last"]
        always_off &= (s.get("out") == 0)
        if isinstance(s.get("stref"), (int, float)):
            break
    cmax = s.get("cmax", [0] * 5)
    check("the block fits in the 0.67 ms budget (calibration and ANC)", 0 < max(cmax[1], cmax[2]) < 368640,
          f"calibration {cmax[1]} cycles = {cmax[1]/550:.0f} µs ({100*cmax[1]/368640:.0f}%); ANC {cmax[2]} cycles = {cmax[2]/550:.0f} µs ({100*cmax[2]/368640:.0f}%); budget 368640 cycles = 670 µs")
    check("no block dropped / no FIFO underrun during the test", s.get("drop", -1) == drop0 and s.get("ur", -1) == ur0, f"drop {drop0}→{s.get('drop')}  ur {ur0}→{s.get('ur')}  FIFO {s.get('ff')}")
    check("suppression on the board equals the host simulation (28.36 dB)", isinstance(s.get("stref"), (int, float)) and abs(s["stref"] - 28.36) < 0.05, f"board: {s.get('stref')} dB")
    check("the audio output stayed OFF during the test", always_off)
    k, r = request(url, "/api/hw/dump", {"kind": "S"})
    ks = r.get("coeffs", [])
    peak = max(range(len(ks)), key=lambda i: abs(ks[i])) if ks else -1
    check("Ŝ can be read from the board; peak at tap 144", len(ks) == 320 and peak == 144, f"{len(ks)} coefficients, peak tap {peak}, value {ks[peak] if ks else None}")
    request(url, "/api/hw/mute", {})


# ---------------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--board", help="serial port of the real board (e.g. /dev/ttyACM0)")
    ap.add_argument("--board-only", action="store_true")
    a = ap.parse_args()
    proc, url = start_panel()
    print(f"Panel started: {PANEL_PYTHON} Panel/panel.py  →  {url}")
    fake = None
    try:
        if not a.board_only:
            test_simulation(url)
            with tempfile.TemporaryDirectory() as tmp:
                path_file = os.path.join(tmp, "port")
                fake = subprocess.Popen([PANEL_PYTHON, str(PANEL_DIR / "fake_board.py"), "--path-file", path_file], stdout=subprocess.DEVNULL)
                for _ in range(100):
                    if os.path.exists(path_file) and open(path_file).read().strip():
                        break
                    time.sleep(0.05)
                test_board(url, open(path_file).read().strip(), real=False)
        if a.board:
            test_board(url, a.board, real=True)
    finally:
        if fake:
            fake.terminate()
        proc.terminate()
    print(f"\nRESULT: {len(PASSED)} passed, {len(FAILED)} failed" + (": " + "; ".join(FAILED) if FAILED else ""))
    return 1 if FAILED else 0


if __name__ == "__main__":
    sys.exit(main())
