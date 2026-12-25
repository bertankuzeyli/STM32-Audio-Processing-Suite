#!/usr/bin/env python3
"""
parameters.py - single source of truth of the panel: the parameter table.

Fields of a parameter:
  name     name in the firmware (used by SET/GET)
  macro    the #define in anc_config.h that holds the default
  label    name shown in the UI
  desc     what it does (short)
  type     "f" (float) | "u" (unsigned integer)
  live     True: applied immediately, False: applied on the next START
  default
  hard     [min, max]  range accepted by the firmware (same as the table in anc_core.c)
  slider   [min, max]  range covered by the slider
  scale    "linear" | "log" | "oneminus" (log scale of 1-x; used for the leakage)
  safe     [min, max]  outside this range the panel warns (from the stability analysis)
  unit

Limits that depend on other parameters (e.g. the step size) are computed in safety.py.
"""

FS_NOMINAL = 48000
FS_MEASURED = 47743.06      # measured on the board: 550 MHz / 368640 cycles * 32
BLOCK = 32
TX_FIFO = 64                # TX FIFO pre-fill in the simulation (samples)
ELECTRONIC_DELAY = 128      # from the FIFO depth and TX phase measured on the board (samples)

PARAMETERS = [
    # ------------------------------------------------------------------ ANC
    dict(name="anc_step", macro="ANC_STEP_SIZE", group="ANC", label="Step size (μ)",
         desc="Normalised NLMS step. Larger: converges faster, but diverges above the limit.",
         type="f", live=True, default=0.02, hard=[0.0, 1.0], slider=[0.001, 0.2], scale="log",
         safe=[0.005, 0.027], unit=""),
    dict(name="anc_leak", macro="ANC_LEAKAGE", group="ANC", label="Leakage (γ)",
         desc="W is multiplied by this on every sample. Close to 1: deep suppression; smaller: robust but weak.",
         type="f", live=True, default=0.99999, hard=[0.9, 1.0], slider=[0.999, 1.0], scale="oneminus",
         safe=[0.99995, 0.999999], unit=""),
    dict(name="anc_len", macro="ANC_FILTER_LENGTH", group="ANC", label="Control filter length (L)",
         desc="Number of W taps. Longer: better at low frequency, but a tighter step limit and more CPU load.",
         type="u", live=False, default=32, hard=[1, 256], slider=[4, 256], scale="log",
         safe=[16, 64], unit="taps"),
    dict(name="holdoff", macro="ANC_ADAPT_HOLDOFF", group="ANC", label="Adaptation hold-off",
         desc="W is not updated for this many samples when ANC starts. Default = Ŝ window + 3000. 0 = no hold-off (cold-start burst).",
         type="u", live=False, default=3320, hard=[0, 480000], slider=[0, 24000], scale="linear",
         safe=[3192, 24000], unit="samples"),
    dict(name="out_limit", macro="ANC_OUTPUT_LIMIT", group="ANC", label="Output limit",
         desc="Largest amplitude sent to the loudspeaker (full scale = 1). Start small on real hardware.",
         type="f", live=True, default=0.95, hard=[0.0, 1.0], slider=[0.0, 1.0], scale="linear",
         safe=[0.02, 0.95], unit="FS"),
    dict(name="coeff_clamp", macro="ANC_COEFF_CLAMP", group="ANC", label="Coefficient clamp",
         desc="Safety limit of the W coefficients. Not an operating point.",
         type="f", live=True, default=2.0, hard=[0.01, 100.0], slider=[0.05, 8.0], scale="log",
         safe=[0.1, 2.0], unit=""),
    dict(name="soft_start", macro="ANC_SOFT_START", group="ANC", label="Soft start",
         desc="Time over which the output limit opens from 0 to its full value.",
         type="u", live=False, default=72000, hard=[1, 4800000], slider=[1, 240000], scale="linear",
         safe=[4800, 240000], unit="samples"),
    dict(name="power_beta", macro="POWER_BETA", group="ANC", label="Power estimate rate (β)",
         desc="Smoothing factor of the x′ power. Time constant = 1/β samples.",
         type="f", live=True, default=0.001, hard=[1e-5, 0.5], slider=[1e-4, 0.1], scale="log",
         safe=[1e-4, 0.1], unit=""),
    dict(name="power_eps", macro="POWER_EPS", group="ANC", label="Division guard (ε)",
         desc="Constant added to the NLMS denominator. Limits the step when the signal is very weak.",
         type="f", live=True, default=1e-9, hard=[0.0, 1.0], slider=[1e-12, 1e-2], scale="log",
         safe=[1e-12, 1e-2], unit=""),
    # ---------------------------------------------------------- CALIBRATION
    dict(name="sec_len", macro="SEC_PATH_LENGTH", group="Calibration", label="Secondary path window",
         desc="Number of Ŝ taps. Must cover the whole loop delay (electronic + acoustic) and its tail.",
         type="u", live=False, default=320, hard=[16, 384], slider=[64, 384], scale="linear",
         safe=[160, 384], unit="taps"),
    dict(name="sec_step", macro="SEC_PATH_STEP", group="Calibration", label="Calibration step",
         desc="NLMS step while learning Ŝ. If too small, Ŝ is under-learned.",
         type="f", live=False, default=0.02, hard=[0.0, 1.0], slider=[0.002, 0.5], scale="log",
         safe=[0.02, 0.2], unit=""),
    dict(name="calib_vol", macro="CALIB_NOISE_VOL", group="Calibration", label="Calibration noise",
         desc="Amplitude of the white noise played during calibration. Must dominate the ambient noise.",
         type="f", live=False, default=0.5, hard=[0.0, 1.0], slider=[0.0, 1.0], scale="linear",
         safe=[0.25, 0.9], unit="FS"),
    dict(name="calib_dur", macro="CALIB_DURATION", group="Calibration", label="Calibration duration",
         desc="Time during which Ŝ is learned.",
         type="u", live=False, default=256000, hard=[3200, 4800000], slider=[16000, 480000], scale="linear",
         safe=[96000, 480000], unit="samples"),
    dict(name="gear_decay", macro="CALIB_GEAR_DECAY", group="Calibration", label="Gear shifting",
         desc="At the end of calibration the step has shrunk to 1/(1+this). If too large, Ŝ stays incomplete.",
         type="f", live=False, default=50.0, hard=[0.0, 1000.0], slider=[0.0, 200.0], scale="linear",
         safe=[5.0, 60.0], unit=""),
    dict(name="mic_gain", macro="MIC_SOFTWARE_GAIN", group="Calibration", label="Microphone gain",
         desc="Software gain. Thanks to NLMS it does not affect convergence, only the scale.",
         type="f", live=False, default=4.0, hard=[0.01, 64.0], slider=[0.25, 16.0], scale="log",
         safe=[0.25, 8.0], unit="×"),
    dict(name="sec_min_e", macro="SEC_PATH_MIN_ENERGY", group="Calibration", label="Calibration energy threshold",
         desc="ANC does not start if ‖Ŝ‖² is below this. The peak checks in the firmware are the stricter test.",
         type="f", live=False, default=1e-6, hard=[0.0, 1000.0], slider=[1e-9, 1.0], scale="log",
         safe=[1e-9, 1.0], unit=""),
    dict(name="warmup", macro="WARMUP_SAMPLES", group="Calibration", label="Warm-up",
         desc="Silent wait until the DC filter settles.",
         type="u", live=False, default=48000, hard=[0, 960000], slider=[0, 240000], scale="linear",
         safe=[24000, 240000], unit="samples"),
]

# Scenario of the on-chip virtual loop (SELFTEST): firmware parameters
SELFTEST_PARAMETERS = [
    dict(name="st_hz", group="Virtual loop", label="Tone frequency", desc="Disturbing tone in the on-chip virtual loop.",
         type="f", live=False, default=200.0, hard=[10.0, 8000.0], slider=[40.0, 4000.0], scale="log",
         safe=[40.0, 4000.0], unit="Hz"),
    dict(name="st_amp", group="Virtual loop", label="Tone amplitude", desc="Amplitude of the tone at the microphone.",
         type="f", live=False, default=0.2, hard=[0.0, 0.9], slider=[0.0, 0.9], scale="linear",
         safe=[0.0, 0.9], unit="FS"),
    dict(name="st_noise", group="Virtual loop", label="Broadband floor", desc="Noise floor that cannot be cancelled.",
         type="f", live=False, default=0.004, hard=[0.0, 0.5], slider=[0.0, 0.05], scale="linear",
         safe=[0.0, 0.5], unit="FS"),
    dict(name="st_delay", group="Virtual loop", label="Acoustic delay", desc="Virtual loudspeaker→microphone delay.",
         type="u", live=False, default=80, hard=[32, 300], slider=[32, 300], scale="linear",
         safe=[32, 300], unit="samples"),
]

# Simulation scenario (simulation mode only; not firmware parameters)
SCENARIO = [
    dict(name="tone_hz", label="Tone frequency", desc="Frequency of the noise to cancel.",
         type="f", default=200.0, slider=[40.0, 4000.0], scale="log", unit="Hz"),
    dict(name="tone_amp", label="Tone amplitude", desc="Amplitude of the noise at the microphone (full scale = 1).",
         type="f", default=0.2, slider=[0.0, 0.9], scale="linear", unit="FS"),
    dict(name="bb_amp", label="Broadband floor", desc="Noise floor that cannot be cancelled.",
         type="f", default=0.004, slider=[0.0, 0.05], scale="linear", unit="FS"),
    dict(name="delay", label="Acoustic + DAC delay", desc="64 samples of TX FIFO are added to this (128 on the real board).",
         type="f", default=80.0, slider=[32.0, 300.0], scale="linear", unit="samples"),
    dict(name="secs", label="Simulated time", desc="Total time; suppression is measured over the last second.",
         type="f", default=10.0, slider=[5.0, 30.0], scale="linear", unit="s"),
    dict(name="nb_bw", label="Narrowband width", desc="0: pure tone. >0: narrowband noise of this bandwidth.",
         type="f", default=0.0, slider=[0.0, 50.0], scale="linear", unit="Hz"),
    dict(name="h2", label="2nd harmonic", desc="Amplitude of the 2nd harmonic relative to the tone.",
         type="f", default=0.0, slider=[0.0, 1.0], scale="linear", unit="×"),
    dict(name="spk_f0", label="Loudspeaker resonance", desc="0: ideal loudspeaker. >0: 2nd-order high-pass at this frequency.",
         type="f", default=0.0, slider=[0.0, 500.0], scale="linear", unit="Hz"),
    dict(name="rev_level", label="Room reverb level", desc="Reverb energy / direct path energy (RT60 = 0.3 s).",
         type="f", default=0.0, slider=[0.0, 1.0], scale="linear", unit="×"),
    dict(name="chg_gain", label="Path gain change", desc="After calibration (t = 8.2 s) the real path gain is multiplied by this.",
         type="f", default=1.0, slider=[0.25, 4.0], scale="log", unit="×"),
    dict(name="chg_delay", label="Path delay change", desc="Delay added to the real path after calibration (t = 8.2 s).",
         type="f", default=0.0, slider=[-16.0, 16.0], scale="linear", unit="samples"),
]

STATE_NAMES = {0: "WARM-UP", 1: "CALIBRATION", 2: "ANC ON", 3: "FAILED", 4: "STOPPED"}
SHAT_NAMES = {0: "None", 1: "Learning", 2: "Valid", 3: "Failed", 4: "Peak at window end (failed)"}
# Reason for the firmware's FAILED state (telemetry "fr=", ANC_FAIL_* in anc_config.h)
FAIL_NAMES = {0: "", 1: "Ŝ too weak: sound did not reach the microphone", 2: "no distinct peak in Ŝ",
              3: "Ŝ peak at the end of the window", 4: "repeated block loss", 5: "divergence: output pinned to its limit"}


def defaults():
    return {p["name"]: p["default"] for p in PARAMETERS}


def selftest_defaults():
    return {p["name"]: p["default"] for p in SELFTEST_PARAMETERS}


def scenario_defaults():
    return {p["name"]: p["default"] for p in SCENARIO}


def find(name):
    for p in PARAMETERS + SELFTEST_PARAMETERS:
        if p["name"] == name:
            return p
    return None


def validate(name, value):
    """(is_valid, normalised_value, error_text). Values outside the hard range are REJECTED."""
    p = find(name)
    if p is None:
        return False, None, f"unknown parameter: {name}"
    try:
        v = float(value)
    except (TypeError, ValueError):
        return False, None, f"{name}: not a number"
    if v != v:
        return False, None, f"{name}: NaN"
    lo, hi = p["hard"]
    if v < lo or v > hi:
        return False, None, f"{name}: must be between {lo} and {hi}"
    if p["type"] == "u":
        v = int(round(v))
    return True, v, ""
