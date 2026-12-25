#!/usr/bin/env python3
"""
sim_engine.py - simulation mode of the panel.

Core/Src/anc_core.c (the SAME file that is flashed to the board) is compiled on
the host and run against the acoustic model in sim/sim_lab.c. Parameters are
passed at run time, so nothing has to be recompiled when they change.
"""
import hashlib
import json
import os
import subprocess
import threading
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from parameters import PARAMETERS, SCENARIO

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent                      # firmware project (Core/, Test/)
SOURCE = HERE / "sim" / "sim_lab.c"
CACHE = HERE / ".cache"
_lock = threading.Lock()

PARAM_NAMES = {p["name"] for p in PARAMETERS}
SCENARIO_NAMES = {p["name"] for p in SCENARIO}
PATH_CHANGE_TIME = 8.2     # s, ~1.9 s after ANC starts: chg_gain / chg_delay are applied here


def build(defines=()):
    """sim_lab.c + firmware core -> one binary. Rebuilt only when a source file or a define changes."""
    core = ROOT / "Core" / "Src" / "anc_core.c"
    dsp = ROOT / "Core" / "Src" / "anc_dsp_utils.c"
    inc = ROOT / "Core" / "Inc"
    stubs = ROOT / "Test" / "stubs"
    h = hashlib.sha256()
    for f in (SOURCE, core, dsp, inc / "anc_config.h", inc / "anc_core.h", inc / "anc_dsp_utils.h"):
        h.update(f.read_bytes())
    h.update(repr(tuple(defines)).encode())
    exe = CACHE / ("panel_sim_" + h.hexdigest()[:16])
    with _lock:
        if exe.exists():
            return exe
        CACHE.mkdir(exist_ok=True)
        tmp = str(exe) + ".tmp"
        cmd = ["gcc", "-O2", "-std=c11", "-no-pie", "-w", "-DPANEL_CORE", *defines,
               "-I", str(stubs), "-I", str(inc),
               f'-DCORE_C="{core}"', f'-DDSP_C="{dsp}"', str(SOURCE), "-lm", "-o", tmp]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError("Could not compile the simulation:\n" + r.stderr[-2000:])
        os.replace(tmp, exe)
        return exe


def _arguments(params, scenario, extra=None):
    a = []
    for k, v in (params or {}).items():
        if k in PARAM_NAMES:
            a.append(f"P.{k}={v}")
    s = dict(scenario or {})
    cg, cd = float(s.pop("chg_gain", 1.0) or 1.0), float(s.pop("chg_delay", 0.0) or 0.0)
    rev = float(s.pop("rev_level", 0.0) or 0.0)
    for k, v in s.items():
        if k in SCENARIO_NAMES:
            a.append(f"{k}={v}")
    if rev > 0:
        a += ["rev_rt60=0.3", f"rev_level={rev}"]
    if cg != 1.0 or cd != 0.0:
        a += [f"chg_t={PATH_CHANGE_TIME}", f"chg_gain={cg}", f"chg_delay={cd}"]
    for k, v in (extra or {}).items():
        a.append(f"{k}={v}")
    return a


def run(params, scenario, extra=None, timeout=120, defines=()):
    exe = build(defines)
    r = subprocess.run([str(exe)] + _arguments(params, scenario, extra), capture_output=True, text=True, timeout=timeout)
    if r.returncode != 0:
        raise RuntimeError("Simulation error: " + (r.stderr.strip()[-500:] or f"exit code {r.returncode}"))
    return json.loads(r.stdout)


def full_run(params, scenario):
    """One run: time trace + spectrum + coefficients."""
    return run(params, scenario, {"emit_taps": 1, "emit_psd": 1, "trace_dt": 0.05})


SWEEP_FREQUENCIES = [60, 80, 100, 120, 150, 200, 250, 300, 400, 500, 600, 800, 1000, 1200, 1500, 2000, 3000]


def frequency_sweep(params, scenario, frequencies=None):
    frequencies = frequencies or SWEEP_FREQUENCIES

    def one(f):
        s = dict(scenario or {})
        s["tone_hz"] = f
        r = run(params, s, {"trace_dt": 0.25})
        return {"f": f, "supp_db": r["supp_db"], "tone_supp_db": r.get("tone_supp_db"),
                "peak_gain_db": r["peak_gain_db"], "clip_frac": r["clip_frac"], "state": r["state"]}

    with ThreadPoolExecutor(min(16, os.cpu_count() or 4)) as ex:
        return list(ex.map(one, frequencies))


if __name__ == "__main__":
    from parameters import defaults, scenario_defaults
    r = run(defaults(), scenario_defaults())
    print("suppression with default parameters:", r["supp_db"], "dB  (expected 28.36)")
