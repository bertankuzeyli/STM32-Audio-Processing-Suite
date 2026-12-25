# Contributing to STM32 Audio Processing Suite

Contributions, hardware port reports (e.g., STM32H743, STM32F4, STM32G4), DSP improvements, and acoustic measurements are very welcome.

## Getting Started

1. Fork the repository and create a feature branch from `main`.
2. Keep changes focused on the relevant subproject (`01-Audio-Gain-Booster`, `02-Real-Time-FFT-Analyzer`, or `03-Active-Noise-Cancellation`).
3. Do not commit STM32CubeIDE build artifacts (`Debug/`, `Release/`, `build/`, `*.elf`, `*.bin`).

## Running Automated Checks (Project 03 — ANC)

Before opening a pull request that touches `03-Active-Noise-Cancellation`, verify both host suites pass:

```bash
cd 03-Active-Noise-Cancellation
python3 Measurements/repeatability.py host
python3 Panel/tests/test_panel.py
```

If you test on real hardware, you can also attach the raw output from:

```bash
python3 Measurements/repeatability.py board --port /dev/ttyACM0 -n 5
```

## Reporting Bugs or Hardware Results

- Use **GitHub Issues** for bugs and feature requests.
- Use **GitHub Discussions** for wiring questions, acoustic setup advice, and board port discussions.
