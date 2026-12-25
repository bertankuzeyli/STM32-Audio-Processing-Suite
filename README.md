# STM32 Audio Processing Suite

[![CI](https://github.com/bertankuzeyli/STM32-Audio-Processing-Suite/actions/workflows/ci.yml/badge.svg)](https://github.com/bertankuzeyli/STM32-Audio-Processing-Suite/actions/workflows/ci.yml)
[![STM32H723ZG](https://img.shields.io/badge/MCU-STM32H723ZG%20(550%20MHz)-03234B.svg)](https://www.st.com/en/microcontrollers-microprocessors/stm32h7-series.html)
[![Release](https://img.shields.io/github/v/release/bertankuzeyli/STM32-Audio-Processing-Suite?display_name=tag)](https://github.com/bertankuzeyli/STM32-Audio-Processing-Suite/releases)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

Real-time embedded audio DSP projects for **STM32H7** microcontrollers (Cortex-M7 @ 550 MHz): **single-microphone Active Noise Cancellation (IMC + normalized FxLMS)** with an interactive browser tuning panel, a **256-point real-time FFT spectrum analyzer**, and an **ultra-low-latency I2S audio gain booster (AGC)**.

<p align="center">
  <img src="03-Active-Noise-Cancellation/docs/images/panel_simulation.png" alt="ANC Tuning Panel running the exact STM32 firmware DSP core in simulation mode" width="900">
  <br>
  <em>Project 03 browser tuning &amp; simulation panel running the firmware's exact <code>anc_core.c</code> engine on PC (simulated data shown; see measured bench results below).</em>
</p>

---

## Projects at a Glance

| Project | Sample Rate | Core DSP / Technique | Key Measured Result | Docs |
|---|---|---|---|---|
| **[01 — Audio Gain Booster](01-Audio-Gain-Booster/README.md)** | 48 kHz / 24-bit | EMA DC removal + Automatic Gain Control (up to 10×) + ping-pong DMA | ~166 µs block latency (8 samples/block), optional USB CDC streaming | [README](01-Audio-Gain-Booster/README.md) |
| **[02 — Real-Time FFT Analyzer](02-Real-Time-FFT-Analyzer/README.md)** | 32 kHz / 24-bit | Hamming window + 256-pt CMSIS-DSP FFT + Bass/Mid/High bands | 125 Hz/bin resolution, live ITM/SWV telemetry (ports 1–5) | [README](02-Real-Time-FFT-Analyzer/README.md) |
| **[03 — Active Noise Cancellation](03-Active-Noise-Cancellation/README.md)** | 48 kHz / 24-bit | Single-mic feedback ANC (**IMC + normalized FxLMS**) + browser tuning panel | **17–18 dB** bench suppression @ 400 Hz; **24.65 dB** bit-exact MCU vs PC virtual loop; **38.7%** CPU load (I/D-Cache on, 0 lost blocks) | [README](03-Active-Noise-Cancellation/README.md) |

---

## Try Project 03 in 30 Seconds (No STM32 Hardware Required)

Project 03 compiles the exact same `Core/Src/anc_core.c` firmware engine natively on your PC so you can run the interactive tuning panel or verify bit-exact repeatability without a board (requires Python 3, `gcc`, and `pyserial`):

```bash
git clone https://github.com/bertankuzeyli/STM32-Audio-Processing-Suite.git
cd STM32-Audio-Processing-Suite/03-Active-Noise-Cancellation

# 1. Launch the interactive browser simulation & tuning panel (http://127.0.0.1:8765)
python3 Panel/panel.py

# 2. Reproduce the bit-exact host sweep (8 frequencies x 5 runs) + archived board run (~2 s)
python3 Measurements/repeatability.py host

# 3. Run all 24 automated panel & fake-board protocol acceptance tests (~15 s)
python3 Panel/tests/test_panel.py
```

---

## Repository Structure

```text
STM32-Audio-Processing-Suite/
├── 01-Audio-Gain-Booster/         # Ultra-low-latency I2S digital amplifier + AGC
├── 02-Real-Time-FFT-Analyzer/     # 256-point CMSIS-DSP spectrum analyzer + ITM telemetry
├── 03-Active-Noise-Cancellation/  # Single-mic IMC + NLMS ANC firmware, browser panel & test suite
├── LICENSE                        # MIT License
└── CONTRIBUTING.md                # Contribution & test verification guide
```

---

## Project 01 — Audio Gain Booster

A real-time audio amplifier that captures 24-bit I2S microphone input, removes DC offset, and applies automatic gain control before outputting to an I2S DAC.

- **Ultra-low latency:** 8 samples per block (~166 µs at 48 kHz)
- **DC offset removal:** Exponential moving average high-pass filter
- **Automatic Gain Control (AGC):** Up to 10× gain with peak limiting
- **Zero-gap streaming:** Ping-pong circular DMA buffering
- **Optional PC monitoring:** USB CDC streaming

[Read full documentation →](01-Audio-Gain-Booster/README.md)

---

## Project 02 — Real-Time FFT Analyzer

A real-time audio spectrum analyzer computing 256-point FFTs with ARM CMSIS-DSP and streaming frequency-band metrics over ITM/SWV.

- **256-point hardware-optimized FFT** using ARM CMSIS-DSP (`125 Hz/bin` at 32 kHz)
- **Configurable frequency bands:** Bass (`0–1000 Hz`), Mid (`1000–4000 Hz`), High (`4000–10000 Hz`)
- **Signal conditioning:** High-pass DC removal (`HPF_ALPHA = 0.996`) + Hamming windowing
- **Live debugger telemetry:** Peak, RMS, and band energy via ITM stimulus ports 1–5

[Read full documentation →](02-Real-Time-FFT-Analyzer/README.md)

---

## Project 03 — Active Noise Cancellation (ANC)

A single-microphone feedback ANC system on NUCLEO-H723ZG. The firmware identifies the loudspeaker → microphone secondary path (`Ŝ`) using white noise, subtracts the loudspeaker's own contribution from the microphone signal (**Internal Model Control**), and cancels narrowband noise with a **normalized FxLMS** adaptive filter.

### Measured Results
- **Real acoustic bench (23 Nov 2026):** **17–18 dB** suppression of a ~400 Hz tone (−38.3 dBFS → −55.9 dBFS, down to 2.6 dB above the room noise floor; session notes, raw captures not archived)
- **On-chip virtual loop vs. PC host:** **24.65 dB** on the STM32H723 vs. **24.6495 dB** on PC — **0.00 dB spread** across 4 board runs
- **Hard real-time profiling:** Turning on I-Cache + D-Cache drops typical ANC CPU load from **130.9%** (blocks lost) to **38.7%** (**0 lost blocks**, 670 µs budget per 32-sample block at 192/32 taps)

### Key Features
- **Single microphone (IMC + NLMS):** No reference microphone and no FFT frequency lock needed
- **Firmware safety guards:** Output off at boot, calibration quality check (`Ŝ` peak ratio & energy), divergence guard, DC blocker preventing 0 Hz drift, and interrupt-driven `!` emergency mute
- **Browser tuning panel:** Live serial telemetry, parameter updates without recompiling, safety limit checks, and PC simulation
- **Automated verification:** Bit-exact host repeatability suite and 24 fake-board/panel acceptance tests run in CI

### Known Limits
Narrowband noise only (tones/hum, not broadband/speech), at the microphone position only. Adjacent frequencies can experience waterbed amplification (e.g. +8.5 dB at 305 Hz next to a 396 Hz notch). Only tones near 400 Hz have been measured acoustically so far.

[Read full documentation →](03-Active-Noise-Cancellation/README.md)

---

## Hardware & Software Requirements

### Microcontroller & Board
- **NUCLEO-H723ZG** (STM32H723ZG, Arm Cortex-M7 @ 550 MHz, 1 MB Flash, 564 KB RAM, hardware FPU, DTCM RAM)

### Peripherals Used
| Peripheral | Role |
|---|---|
| `I2S1` | Audio input — 24-bit MEMS Microphone RX |
| `I2S3` | Audio output — 24-bit DAC TX |
| `DMA1` | Circular ping-pong buffer management |
| `USB FS/HS` | Virtual COM port (optional, Project 01) |
| `ITM/SWV` | Real-time telemetry to debugger (Project 02) |
| `USART3` | ST-Link virtual serial command & telemetry interface (Project 03) |

### External Audio Components
- **I2S MEMS Microphone (24-bit):** INMP441, ICS-43434, or SPH0645
- **I2S DAC / Amp Module:** PCM5102A, UDA1334A, or MAX98357A
- **Debugger:** On-board ST-LINK/V3 (required for SWV/ITM and serial telemetry)

### Software Tools
- **STM32CubeIDE** v1.12.0+ (tested on v1.19.0) or **`arm-none-eabi-gcc` + `make` + `stlink`** (Makefile provided in Project 03)
- **Python 3** + `pyserial` + `gcc` (for Project 03 browser tuning panel and host repeatability tests)

---

## Building & Flashing

1. **STM32CubeIDE:** `File → Open Projects from File System` → select the subproject folder → `Project → Build All` (`Ctrl+B`) → `Run → Debug` (`F11`).
2. **Command line (Project 03):**
   ```bash
   cd 03-Active-Noise-Cancellation
   make          # builds build/anc_panel.elf, .bin, .hex
   make backup   # saves current flash image before flashing
   make flash
   ```
3. **Monitoring:**
   - **Project 02:** Enable Serial Wire Viewer (SWV) at 550 MHz and open ITM Stimulus Ports 1–5.
   - **Project 03:** Run `python3 03-Active-Noise-Cancellation/Panel/panel.py` and connect via the ST-Link serial port.

---

## Contributing & Community

Hardware port reports (e.g., STM32H743, STM32F4, STM32G4), acoustic measurements, and DSP improvements are welcome — see [CONTRIBUTING.md](CONTRIBUTING.md).

- **Questions & hardware setups:** [GitHub Discussions](https://github.com/bertankuzeyli/STM32-Audio-Processing-Suite/discussions)
- **Bugs & feature requests:** [GitHub Issues](https://github.com/bertankuzeyli/STM32-Audio-Processing-Suite/issues)
- **Releases:** [GitHub Releases](https://github.com/bertankuzeyli/STM32-Audio-Processing-Suite/releases)

---

## License & Contact

Licensed under the [MIT License](LICENSE).

**Author:** Bertan Kuzeyli — [@bertankuzeyli](https://github.com/bertankuzeyli) · `bertankuzeyli@gmail.com`
