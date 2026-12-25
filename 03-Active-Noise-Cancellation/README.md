# Active Noise Cancellation on the STM32H723 (single microphone, IMC + NLMS)

Real-time feedback ANC on a NUCLEO-H723ZG. One I2S microphone, one loudspeaker, no reference microphone.
The firmware learns the loudspeaker → microphone path with white noise and then cancels narrowband noise at the microphone.

**Measured on the bench (23 Nov 2026): a 400 Hz tone at −38.3 dBFS is reduced by 17–18 dB, down to 2.6 dB above the room
noise floor.** Convergence takes 0.2–0.3 s.

![ANC Tuning Panel — simulation mode](docs/images/panel_simulation.png)

*Browser tuning panel running the firmware's `anc_core.c` engine in simulation mode (simulated data; real bench photos are tracked in [Hardware](#hardware)).*

- [Results](#results)
- [Repeat the tests](#repeat-the-tests)
- [Known limits](#known-limits)
- [How it works](#how-it-works)
- [Hardware](#hardware)
- [Build, flash, run](#build-flash-run)
- [Parameters](#parameters)

---

## Results

Three kinds of evidence are kept apart here, because they do not prove the same thing:

| | Where the numbers come from | Raw data in this repo |
|---|---|---|
| **A. Acoustic** | Real loudspeaker, microphone and room | **No.** Session notes only |
| **B. On the board** | Real MCU, real I2S timing, simulated acoustics, loudspeaker muted | Yes, `Measurements/data/` |
| **C. Host simulation** | The same `anc_core.c` compiled on a PC | Yes, reproducible in 2 s |

### A. Acoustic measurements

Setup of 23 Nov 2026: current firmware, preset [`hardware_400hz`](Panel/presets/hardware_400hz.json), tone of about 400 Hz
from an external source, levels in dBFS after the microphone gain of 4.

| Quantity | Measured |
|---|---|
| Level at the microphone, ANC off | −38.3 dBFS |
| Level at the microphone, ANC on | −55.9 dBFS |
| Room noise floor | −58.5 dBFS |
| **Suppression** | **17–18 dB** for every step size from 0.004 to 0.012 and every leakage from 0.99999 to 0.999999 |
| Convergence | 0.2–0.3 s |
| Output peak | 0.001 of full scale, no clipping |
| 60 s of ANC in a quiet room | Stable. Loud external bangs clipped the output, and the loop recovered |

The result is limited by the room noise, not by the filter: the residual is only 2.6 dB above the noise floor. The filter
coefficients read from the board predict a deeper notch (−52 dB at 396 Hz) and also the price of it: **+8.5 dB at 305 Hz**.

Properties of the real loudspeaker → microphone path:

| Quantity | Measured | Consequence |
|---|---|---|
| Peak tap | 161 (3.4 ms, of which 128 samples are electronic delay) | The window must be longer than the 192 taps used first |
| Reflections | −36 dB at taps 230–380 | `sec_len` = 384; with 320 the model error is 30–70 % at 150–1000 Hz |
| Loudspeaker/amplifier clipping | above a drive of ~0.058 | `calib_vol` = 0.02; the default 0.5 makes Ŝ 15 dB too small |

Repeatability in the same session:

| Test | Result |
|---|---|
| Two calibrations back to back | Agree to **−52.8 dB** over 150–3000 Hz |
| Peak ratio of Ŝ | ~180 (the firmware requires 25) |
| Drift after half an hour | +0.25 dB gain, 0.02 samples of delay, phase error ≤ 5° |

An earlier session (19 Nov 2026, older firmware, other placement, peak tap 196) used an A/B test with frozen W and the
anti-noise switched off and on: 15.7 dB with step 0.01 and about 18–19 dB with step 0.02.

> **Limits of this evidence.** The raw captures of these sessions were not archived; the values come from the notes written
> during the measurements. The acoustic test in `Measurements/repeatability.py` was written so that the next session leaves
> raw data behind.

| ANC off / on | Panel during a real run |
|---|---|
| ![ANC off and on](docs/images/08_anc_off_on.jpg) | ![Panel during a real run](docs/images/07_panel_live_anc.jpg) |

*Placeholders for the next bench session.*

### B. Measurements on the board

13 Nov 2026, NUCLEO-H723ZG at 550 MHz. In `SELFTEST` mode the firmware replaces the microphone with a virtual acoustic path,
so the result can be compared with the PC. The filters had the defaults of that day (192/32 taps); that is why the
suppression is 24.65 dB and not the 28.36 dB of today's defaults.

**Does the board compute the same as the PC?** Yes:

| | Board | PC (current sources, settings of that day) |
|---|---|---|
| Suppression at 200 Hz | 24.65 dB | 24.6495 dB |
| ‖Ŝ‖² | 6.59485 | 6.594846 |
| Peak tap | 144 | 144 |

**Does it repeat?** Four separate board runs with the caches on:

| Run | Suppression | Longest calibration block | Longest ANC block | Lost blocks |
|---|---|---|---|---|
| `board_selftest_cache2.json` | 24.65 dB | 131 860 cycles | 152 139 cycles | 0 |
| `board_selftest_final.json` | 24.65 dB | 131 855 | 152 120 | 0 |
| `board_acceptance_2026-11-13.txt` | 24.65 dB | 131 653 | 152 100 | 0 |
| `board_cpu_sweep.json` (first row) | not recorded | 131 842 | 152 029 | 0 |
| **Spread** | **0.00 dB** | **0.16 %** | **0.07 %** | |

**Does it run in real time?** Budget: 368 640 cycles = 670 µs per block of 32 samples (measured sample rate 47 743 Hz).

| CPU caches | Calibration (typical) | ANC (typical) | Result |
|---|---|---|---|
| Off | 108.5 % | 130.9 % | Too slow, blocks are lost |
| Instruction cache | 97.0 % | 110.7 % | Too slow, blocks are lost |
| **Instruction + data cache** (default) | **32.7 %** | **38.7 %** | **0 lost blocks** |

Worst block time for longer filters, caches on:

| Ŝ taps (`sec_len`) | W taps (`anc_len`) | Calibration | ANC | |
|---|---|---|---|---|
| 192 | 32 | 35.8 % | 41.2 % | |
| 192 | 64 | 35.7 % | 52.3 % | |
| 192 | 128 | 35.7 % | 74.5 % | |
| 192 | 256 | 35.7 % | 119.2 % | Blocks lost |
| 256 | 32 | 47.4 % | 51.0 % | |
| **320** | **32** | **59.1 %** | **60.5 %** | Current default |
| 320 | 64 | 59.1 % | 71.7 % | |
| 384 | 32 | 70.7 % | 70.2 % | |
| 384 | 128 | 70.7 % | 104.0 % | Blocks lost |
| 384 | 256 | 70.9 % | 148.5 % | Blocks lost |

The `hardware_400hz` preset (384/64) was not part of this sweep. A linear fit of the table gives about 82 % for it.

The acceptance test on the board passed 19 of 19 checks, including the emergency mute (confirmed after 100 ms over the
serial line; the DAC itself goes silent within one block).

**Not recorded:** the self-test with the final firmware on the board. Expected value: 28.36 dB.

### C. Host simulation

Current sources with default parameters. Five runs per frequency gave bit-identical output.

| Tone (Hz) | 60 | 80 | 120 | 200 | 400 | 800 | 1500 | 3000 |
|---|---|---|---|---|---|---|---|---|
| Suppression (dB) | 8.68 | 12.71 | 22.62 | 28.36 | 33.50 | 35.00 | 34.85 | 34.17 |

The simulated path is ideal (three taps, no reflections, no clipping). Real rooms give less; see section A.

---

## Repeat the tests

```bash
# No hardware, ~2 s: 8 frequencies x 5 runs, bit-identical?  Also re-creates the board run of 13 Nov.
python3 Measurements/repeatability.py host

# Panel, protocol and safety logic against a fake board, ~15 s
python3 Panel/tests/test_panel.py

# Real board, SILENT, ~1 min: 5 self-tests, mean / standard deviation / spread
python3 Measurements/repeatability.py board --port /dev/ttyACM0 -n 5

# Real loudspeaker and microphone, MAKES SOUND, ~2 min: 3 calibrations + 5 ANC off/on cycles
python3 Measurements/repeatability.py acoustic --port /dev/ttyACM0 --i-accept-sound
```

Requirements: Python 3, `gcc`, and `pyserial` for the board. Every script prints PASS/FAIL and returns a non-zero exit code
if a check fails. The board modes save the raw telemetry to `Measurements/results/`.
Details and the format of the raw data: [Measurements/README.md](Measurements/README.md).

The host and fake-board tests pass with the code in this folder. The acoustic mode has only been tested against the fake
board so far.

---

## Known limits

- **Narrowband noise only.** A feedback system can only cancel what it can predict over the loop delay (3.4 ms here).
  Tones and hum work; speech and broadband noise do not.
- **One point in space.** The noise is reduced at the microphone. Other positions were not measured.
- **Some frequencies get louder.** Next to the cancelled tone the level rises (+8.5 dB at 305 Hz in the example above).
- **Only tones near 400 Hz were measured acoustically.** All other frequencies are simulation results.
- **No calibrated sound level meter was used.** All levels are relative to the digital full scale of the microphone.
- **The path must not change.** Moving the loudspeaker or microphone requires a new calibration (`START`).
- **Calibrate in a quiet room.** Noise during calibration damages Ŝ exactly at the noise frequency.
- **The compiled defaults are not made for a small loudspeaker.** `calib_vol` = 0.5 is loud and made the test loudspeaker
  clip. Start with the `hardware_400hz` preset.

---

## How it works

```
noise d(n)
    │
    ▼
   (+) ──► mic ──► e(n) ──┬──► (+) ──► DC blocker ──┬──► W ──► limiter ──┬──► TX FIFO ──► DAC ──► loudspeaker
    ▲                     │     ▲ −                 │    ▲               │ y(n)                        │
    │                     │     └──────── Ŝ ◄───────┼────┼───────────────┘                             │
    │                     │                         ▼    │                                             │
    │                     │                         Ŝ    │ update                                      │
    │                     │                         ▼    │                                             │
    │                     └──────────────────────► NLMS ─┘                                             │
    │                                                                                                  │
    └─────────────────────────────── real acoustic path S ◄────────────────────────────────────────────┘
```

- **Noise estimate:** `x̂(n)` = DC blocker applied to `e(n) − (Ŝ * y)(n)`
- **Filtered reference:** `x′(n) = (Ŝ * x̂)(n)`
- **NLMS update:** `W ← γ · (W − μ · e(n) · x′ / P)`, with leakage `γ` and `P` = average power of `x′` × normalisation length

There is only one microphone, so the reference signal is computed: subtracting the loudspeaker's own share
(`Ŝ * y`) from the microphone signal leaves an estimate of the noise, `x̂`. This is Internal Model Control (IMC).

| State | Duration (defaults) | What happens |
|---|---|---|
| WARM-UP | 1 s | Silence; the DC filter settles |
| CALIBRATION | 5.4 s | White noise; NLMS learns Ŝ together with its true delay |
| ANC | until stopped | The output limit opens over 1.5 s, W adapts |
| FAILED | – | Output muted, reason reported (`fr=`) |
| STOPPED | – | State after power-on; waits for `START` |

Protection in the firmware:

- The output is **off after power-on**; `OUT 1` and `START` are both required.
- ANC does not start with a bad Ŝ (too weak, no distinct peak, or peak at the end of the window).
- A lost block mutes the output and restarts the calibration, at most three times in a row.
- An output that sticks to its limit counts as divergence and is muted.
- The DC blocker in front of W removes a fault seen on the real board: W drifted to its limit at 0 Hz, 1.8 s after the start.
- A single `!` byte on the serial line mutes the DAC from the interrupt, even if the main loop hangs.

**What changed since the March 2026 version:** that version detected the noise frequency with an FFT and synthesised a sine
as the reference. It never reached a useful suppression. It had the wrong sign in the LMS update, an integer overflow in
the output scaling and a leakage that erased the filter within 4 ms. The FFT stage is gone; the details are in the header of
[`anc_core.c`](Core/Src/anc_core.c).

---

## Hardware

| Part | Used |
|---|---|
| Board | NUCLEO-H723ZG (STM32H723ZG, 550 MHz) |
| Microphone | I2S MEMS microphone, 24 bit |
| Output | I2S DAC module → active loudspeaker (model not noted for the November sessions; Logitech Z323 in March) |
| Noise source | 19 Nov: phone playing a steady tone. 23 Nov: external ~400 Hz tone, source not noted |

| Signal | Pin | | Signal | Pin |
|---|---|---|---|---|
| Mic WS (I2S1) | PA4 | | DAC WS (I2S3) | PA15 |
| Mic CK (I2S1) | PA5 | | DAC CK (I2S3) | PC10 |
| Mic SD (I2S1) | PA6 | | DAC SD (I2S3) | PB2 |
| Serial TX/RX (USART3, ST-Link) | PD8 / PD9 | | DAC MCLK (I2S3) | PC7 |

| Bench overview | Board and wiring |
|---|---|
| ![Bench overview](docs/images/01_bench_overview.jpg) | ![Board and wiring](docs/images/02_board_wiring.jpg) |
| **Microphone** | **DAC and amplifier** |
| ![Microphone](docs/images/03_microphone.jpg) | ![DAC and amplifier](docs/images/04_dac_amplifier.jpg) |
| **Loudspeaker to microphone distance** | **Noise source** |
| ![Distance](docs/images/05_speaker_mic_distance.jpg) | ![Noise source](docs/images/06_noise_source.jpg) |

*Placeholders. To add a real photo, overwrite the file with the same name; see [docs/images](docs/images/README.md).*

---

## Build, flash, run

**STM32CubeIDE:** *File → Open Projects from File System* → select this folder → *Build*.

Both build configurations link `printf` with float support (`-u _printf_float`); without it the telemetry and parameter
values would be empty. *Debug* compiles with `-O2` like the Makefile, because unoptimised code may not fit in the 670 µs
block budget. For line-by-line debugging you can set `-O0` temporarily, but do not trust the audio then. *Release* uses `-Os`.
All timings in this README were measured with the `-O2` Makefile build, so check `cmax` and `drop` in the telemetry after
building with other settings.

**Command line** (`arm-none-eabi-gcc`, `make`, `stlink`):

```bash
make            # build/anc_panel.elf, .bin, .hex
make backup     # read the current firmware of the board first (required by 'make flash')
make flash
make restore    # write the backup back
```

Then start the panel:

```bash
python3 Panel/panel.py
```

It runs the simulation without hardware, and tunes the board over the ST-Link serial port.
See [Panel/README.md](Panel/README.md) for the first run with a loudspeaker.

```
03-Active-Noise-Cancellation/
├── Core/            firmware: anc_core.c (engine), anc_cmd.c (serial), anc_selftest.c (virtual loop), main.c
├── Test/            minimal host simulation (Test/run.sh)
├── Panel/           browser panel, simulation, fake board, tests, serial protocol
├── Measurements/    raw data, repeatability scripts
├── docs/images/     photos
└── Drivers/ Middlewares/ USB_DEVICE/    ST libraries
```

---

## Parameters

All of them can be changed over the serial line without recompiling. The full list with ranges is in
[`Panel/parameters.py`](Panel/parameters.py); the defaults are in [`anc_config.h`](Core/Inc/anc_config.h).

| Parameter | Default | `hardware_400hz` | Meaning |
|---|---|---|---|
| `anc_len` | 32 | 64 | Taps of the control filter W |
| `anc_step` | 0.02 | 0.007 | NLMS step size μ. Too large diverges |
| `anc_leak` | 0.99999 | 0.999995 | Leakage γ per sample |
| `out_limit` | 0.95 | 0.07 | Largest output amplitude |
| `sec_len` | 320 | 384 | Taps of the path model Ŝ |
| `sec_step` | 0.02 | 0.1 | Calibration step size |
| `calib_vol` | 0.5 | 0.02 | Amplitude of the calibration noise |
| `calib_dur` | 256 000 | 144 000 | Calibration time in samples |
| `holdoff` | 3320 | 3400 | Samples before W starts to adapt |

The preset is only valid for the loudspeaker, volume setting and microphone position it was measured with.
