#!/usr/bin/env python3
"""
safety.py - safety assessment of a parameter set.

The rules come from the stability analysis of this loop (delayed LMS theory plus
simulation sweeps) and from CPU-load measurements on the board. The result is a
list of warnings, the estimates shown in the panel and the slider limits.

Level:  "danger"   most likely unstable / does not work
        "warning"  close to a limit, or a loss of performance
        "info"     good to know
"""
import math

from parameters import ELECTRONIC_DELAY, FS_NOMINAL, PARAMETERS, TX_FIFO

# Processing-time model fitted to board measurements (CACHE=2, -O2):
#   ANC block cycles ~ 3178 + 563.5 * sec_len + 1270.6 * anc_len   (Measurements/data/board_cpu_sweep.json)
#   budget: 368640 cycles / block (550 MHz, 47743 Hz, 32 samples)
CPU_C0, CPU_SEC, CPU_ANC, CPU_BUDGET = 3178.0, 563.5, 1270.6, 368640.0
# Calibration block ~ 3279 + 669.6 * sec_len
CAL_C0, CAL_SEC = 3279.0, 669.6


def cpu_percent(sec_len, anc_len):
    run = (CPU_C0 + CPU_SEC * sec_len + CPU_ANC * anc_len) / CPU_BUDGET * 100.0
    cal = (CAL_C0 + CAL_SEC * sec_len) / CPU_BUDGET * 100.0
    return max(run, cal)


def step_limit(anc_len, delay):
    """
    Stability limit of ANC_STEP_SIZE (low frequency = worst case).

    Delayed LMS:  a < 2 sin(pi / (2(2D+1))),  a = mu * lam_max / (norm * P)
    At low frequency lam_max ~ L * P and norm = L + D   ->  mu < a_max (L + D) / L
    Floquet correction: when adaptation is faster than the tone period the limit
    drops to ~0.65 of that (confirmed within +-6% by simulation, 80 Hz, L = 4..256).
    """
    D = max(1.0, float(delay))
    L = max(1.0, float(anc_len))
    a_max = 2.0 * math.sin(math.pi / (2.0 * (2.0 * D + 1.0)))
    return 0.65 * a_max * (L + D) / L


def calibration_convergence(sec_step, calib_dur, gear_decay, sec_len):
    """
    Ratio of S_hat to the true path at the end of calibration ~ 1 - exp(-N),
      N = integral(step) / sec_len,  integral = step * duration * atan(sqrt(g)) / sqrt(g)
    """
    g = max(0.0, float(gear_decay))
    f = 1.0 if g < 1e-9 else math.atan(math.sqrt(g)) / math.sqrt(g)
    n = float(sec_step) * float(calib_dur) * f / max(1.0, float(sec_len))
    return n, 1.0 - math.exp(-n)


def leakage_ceiling_db(f, L, D_total, mu, gamma, norm):
    """Largest tone suppression that the leakage allows."""
    if gamma >= 1.0 or mu <= 0:
        return float("inf")
    w = 2 * math.pi * f / FS_NOMINAL
    m = (L - 1) / 2.0
    # phase of the simulated path: pure delay + 3 taps (0.6, 0.3, 0.1)
    re = sum(h * math.cos(-w * (D_total + j)) for j, h in enumerate((0.6, 0.3, 0.1)))
    im = sum(h * math.sin(-w * (D_total + j)) for j, h in enumerate((0.6, 0.3, 0.1)))
    arg_S = math.atan2(im, re)
    psi = (math.pi - arg_S) + w * m          # arg( -1/S * e^{j w m} )
    sn = math.sin(w * L) / math.sin(w) if math.sin(w) != 0 else L
    lc, ls = (L + sn) / 2.0, (L - sn) / 2.0
    delta = (1.0 - gamma) * norm / (gamma * mu)
    rc, rs = delta / (lc + delta), delta / (ls + delta)
    resid2 = (math.cos(psi) ** 2) * rc ** 2 + (math.sin(psi) ** 2) * rs ** 2
    return -10.0 * math.log10(resid2 + 1e-300)


def evaluate(params, mode="sim", scenario=None, status=None):
    """
    params   : {name: value}
    mode     : "sim" | "board"
    scenario : simulation scenario (mode == "sim")
    status   : last telemetry of the board (mode == "board")
    """
    P = {p["name"]: params.get(p["name"], p["default"]) for p in PARAMETERS}
    W = []

    def add(level, name, message):
        W.append({"level": level, "param": name, "message": message})

    L, S = int(P["anc_len"]), int(P["sec_len"])

    # ---- expected total delay (peak tap) ----
    measured = None
    if mode == "board" and status and int(status.get("sv", 0)) in (2, 4):
        measured = float(status.get("sp", 0))
    if measured is not None:
        peak, peak_source = measured, "measured"
    elif mode == "sim" and scenario is not None:
        peak, peak_source = float(scenario.get("delay", 80)) + TX_FIFO, "scenario"
    else:
        # 128 electronic + ~37 (10 cm of air + DAC + microphone)
        peak, peak_source = ELECTRONIC_DELAY + 37.0, "estimate"

    # ---- 1) step size ----
    lim = step_limit(L, peak)
    mu = float(P["anc_step"])
    if mu >= lim:
        add("danger", "anc_step", f"Step size {mu:.4g} is above the stability limit ({lim:.3f}): diverges for low-frequency noise.")
    elif mu >= 0.7 * lim:
        add("warning", "anc_step", f"Step size {mu:.4g} is close to the stability limit ({lim:.3f}): {100*mu/lim:.0f}% of it.")
    elif mu < 0.004 and mu > 0:
        add("info", "anc_step", "Very small step size: slow convergence, and the leakage limits the suppression.")
    elif mu == 0:
        add("info", "anc_step", "Step size 0: adaptation is off, no suppression.")

    # ---- 2) secondary path window ----
    if peak >= S - 4:
        add("danger", "sec_len", f"The expected delay ({peak:.0f} samples, {peak_source}) lies outside the window ({S}): Ŝ cannot be learned.")
    elif peak >= S - 40:
        add("warning", "sec_len", f"The delay ({peak:.0f} samples, {peak_source}) is close to the end of the window: only {S - peak:.0f} taps remain for the tail of the path.")

    # ---- 3) calibration convergence ----
    n_tau, ratio = calibration_convergence(P["sec_step"], P["calib_dur"], P["gear_decay"], S)
    if ratio < 0.80:
        add("danger", "calib_dur", f"Insufficient calibration: Ŝ reaches only {100*ratio:.0f}% of the true path (duration × step too small). The gain margin is used up.")
    elif ratio < 0.92:
        add("warning", "calib_dur", f"Incomplete calibration: Ŝ reaches ~{100*ratio:.0f}% of the true path. Increase the duration or step, or reduce gear shifting.")

    # ---- 4) CPU load ----
    cpu = cpu_percent(S, L)
    if cpu >= 95:
        add("danger", "anc_len", f"Estimated CPU load {cpu:.0f}%: the block does not fit in 0.67 ms, blocks will be dropped.")
    elif cpu >= 80:
        add("warning", "anc_len", f"Estimated CPU load {cpu:.0f}%: little headroom.")

    # ---- 5) leakage ----
    g = float(P["anc_leak"])
    if g < 0.9999:
        add("warning", "anc_leak", "Very strong leakage: suppression drops to a few dB.")
    if g >= 1.0 and int(P["holdoff"]) == 0:
        add("warning", "anc_leak", "No leakage and no hold-off: corrupted start-up coefficients are never cleared.")

    # ---- 6) cold start ----
    if int(P["holdoff"]) == 0:
        add("warning", "holdoff", "Hold-off 0: W hits the clamp in the first ANC block and the noise increases for ~1.5 s.")
    elif int(P["holdoff"]) < S:
        add("info", "holdoff", f"The hold-off is shorter than the Ŝ window ({S}): adaptation starts before the x′ line is full.")

    # ---- 7) calibration noise ----
    cv = float(P["calib_vol"])
    if cv < 0.1:
        add("warning", "calib_vol", "Weak calibration noise: ambient noise can corrupt Ŝ. Fine only if the microphone still hears it clearly above the ambient level.")
    if mode == "board" and cv > 0.3:
        add("warning", "calib_vol", f"White noise with an amplitude of {cv:.2f} will be played during calibration: LOUD.")

    # ---- 8) others ----
    if float(P["sec_step"]) < 0.01:
        add("warning", "sec_step", "Small calibration step: Ŝ is under-learned.")
    if float(P["coeff_clamp"]) < 0.1:
        add("warning", "coeff_clamp", "Low coefficient clamp: may not allow the coefficients needed at low frequency.")
    if float(P["coeff_clamp"]) > 4.0 and int(P["holdoff"]) == 0:
        add("warning", "coeff_clamp", "High coefficient clamp and no hold-off: larger corrupted start-up coefficients.")
    if float(P["mic_gain"]) > 8.0 and int(P["holdoff"]) == 0:
        add("warning", "mic_gain", "High microphone gain and no hold-off: no suppression at 800 Hz (simulation).")
    if float(P["out_limit"]) <= 0:
        add("info", "out_limit", "Output limit 0: no signal reaches the loudspeaker.")
    if mode == "board" and float(P["out_limit"]) > 0.5:
        add("info", "out_limit", "For the first hardware runs start with an output limit of 0.1-0.2.")

    estimate = {
        "step_limit": lim, "peak_tap": peak, "peak_source": peak_source,
        "calib_ntau": n_tau, "shat_ratio": ratio, "cpu_pct": cpu,
        "norm_len": L + peak,
    }

    # ---- specific to the simulation scenario ----
    if mode == "sim" and scenario is not None:
        f = float(scenario.get("tone_hz", 200.0))
        ceil = leakage_ceiling_db(f, L, peak, max(mu, 1e-9), g, L + peak)
        estimate["leak_ceiling_db"] = None if math.isinf(ceil) else ceil
        if not math.isinf(ceil) and ceil < 15:
            add("info", "anc_leak", f"At {f:.0f} Hz the leakage limits the tone suppression to ~{ceil:.0f} dB (L = {L}).")
        need = float(scenario.get("tone_amp", 0.2))
        if need > float(P["out_limit"]) > 0:
            add("warning", "out_limit", f"Cancelling the noise needs an amplitude of ~{need:.2f}; output limit {P['out_limit']:.2f}: the output clips.")
        nb = float(scenario.get("nb_bw", 0) or 0)
        if nb > 0:
            tau = peak / FS_NOMINAL
            lim_db = -10 * math.log10(max(1e-12, 1 - math.exp(-2 * math.pi * nb * tau)))
            add("info", "sec_len", f"Noise with {nb:.0f} Hz bandwidth and a delay of {peak:.0f} samples can be reduced by at most ~{lim_db:.0f} dB.")
        cd = float(scenario.get("chg_delay", 0) or 0)
        if abs(cd) >= 2:
            add("warning", "sec_len", f"The delay shifts by {cd:+.0f} samples after calibration: the tolerance is only ±1-4 samples.")
        cg = float(scenario.get("chg_gain", 1) or 1)
        if cg > 1.3 or cg < 0.7:
            add("warning", "sec_len", f"Path gain ×{cg:.2f} after calibration: the tolerance at low frequency is ±15-40%.")

    # ---- specific to the board telemetry ----
    if mode == "board" and status:
        d = status
        if int(d.get("drop", 0)) > 0 or int(d.get("ur", 0)) > 0:
            add("danger", "sec_len", f"Blocks were lost since boot (drop = {d.get('drop')}, underrun = {d.get('ur')}). If this happened during ANC the firmware recalibrates.")
        sv = int(d.get("sv", 0))
        if sv == 3:
            add("danger", "calib_vol", "Calibration failed: the loudspeaker signal does not reach the microphone.")
        elif sv == 4:
            add("warning", "sec_len", "The Ŝ peak is at the end of the window: increase sec_len.")
        if int(d.get("oclip", 0)) > 0 and int(d.get("st", 4)) == 2 and float(d.get("olim", 0)) >= 0.999 * float(P["out_limit"]):
            add("warning", "out_limit", "The output hits its limit (clipping).")
        if int(d.get("iclip", 0)) > 0:
            add("warning", "mic_gain", "The microphone input reaches full scale (ADC clipping).")
        wm = float(d.get("wm", 0))
        if wm >= 0.98 * float(P["coeff_clamp"]) and int(d.get("st", 4)) == 2:
            add("danger", "coeff_clamp", "The W coefficients stick to the clamp: the loop is diverging.")

    # ---- slider limits ----
    limits = {p["name"]: {"safe": list(p["safe"])} for p in PARAMETERS}
    limits["anc_step"] = {"safe": [0.005, round(0.7 * lim, 5)], "danger": round(lim, 5)}
    anc_max_cpu = max(1.0, (0.80 * CPU_BUDGET - CPU_C0 - CPU_SEC * S) / CPU_ANC)
    limits["anc_len"] = {"safe": [16, int(min(64, anc_max_cpu))], "danger": int((0.95 * CPU_BUDGET - CPU_C0 - CPU_SEC * S) / CPU_ANC)}
    limits["sec_len"] = {"safe": [int(min(384, peak + 40)), 384]}

    order = {"danger": 0, "warning": 1, "info": 2}
    W.sort(key=lambda u: order[u["level"]])
    return {"warnings": W, "estimate": estimate, "limits": limits,
            "summary": {"danger": sum(u["level"] == "danger" for u in W),
                        "warning": sum(u["level"] == "warning" for u in W)}}


if __name__ == "__main__":
    import json
    from parameters import defaults, scenario_defaults
    print(json.dumps(evaluate(defaults(), "sim", scenario_defaults()), indent=1, ensure_ascii=False))
