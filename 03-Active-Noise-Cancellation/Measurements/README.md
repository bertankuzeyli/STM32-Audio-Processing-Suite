# Measurements

Raw data and the scripts that reproduce it.

## Contents

| File | What it is |
|---|---|
| `repeatability.py` | Repeats the tests and checks the spread (host / board / acoustic mode) |
| `board_selftest.py` | One virtual-loop run on the board with timing data; produced `data/board_selftest_*.json` |
| `expected_host.json` | Reference results of the host simulation with default parameters |
| `data/board_selftest_cache0.json` | Real board, 13 Nov 2026, both caches off |
| `data/board_selftest_cache1.json` | Same, instruction cache only |
| `data/board_selftest_cache2.json` | Same, instruction + data cache (first run) |
| `data/board_selftest_final.json` | Same, instruction + data cache (later run, same day) |
| `data/board_cpu_sweep.json` | Real board: worst block time for 10 filter-length combinations |
| `data/board_acceptance_2026-11-13.txt` | Real board: acceptance test transcript |
| `results/` | Created by `repeatability.py` (raw telemetry + summary of new runs) |

## How to run

```bash
# 1) no hardware, ~2 s
python3 Measurements/repeatability.py host

# 2) real board, SILENT, ~1 min
python3 Measurements/repeatability.py board --port /dev/ttyACM0 -n 5

# 3) loudspeaker + microphone, MAKES SOUND, ~2 min
python3 Measurements/repeatability.py acoustic --port /dev/ttyACM0 --i-accept-sound \
        --note "speaker-mic 10 cm, 400 Hz tone from a phone"
```

`board` and `acoustic` always send the emergency mute when they end, also after Ctrl+C or an error.

### What the acoustic mode does

1. Loads `Panel/presets/hardware_400hz.json` and runs the calibration three times without touching the setup.
   The learned paths are compared as `10 log10( Σ|Sᵢ − S₁|² / Σ|S₁|² )` over 150–3000 Hz.
2. Lets ANC converge, then **freezes W** (`anc_step = 0`, `anc_leak = 1`).
3. Switches only the anti-noise off and on (`out_limit = 0` / preset value), five times.
   Suppression = microphone level off − level on, i.e. two *measured* levels, not the internal estimate.
4. Reports mean, standard deviation, minimum and maximum, and checks that the noise source itself was steady.

Tips: calibrate in a quiet room and switch the tone on afterwards (add `--settle 15` to have time for it), or keep the
tone at least 10 dB below the calibration noise. A tone close to the room noise floor limits the measurable suppression.

**Status:** the acoustic mode has been tested against `Panel/fake_board.py` only. It has not been run on the bench yet.

## Reading the archived JSON files

- `cyc` in `trace` is the time of the last block in CPU cycles; 550 cycles = 1 µs, budget = 368 640 cycles.
- `drop` and `ur` are counters since power-on, not per run. In `board_cpu_sweep.json` the value 1591 stays constant over
  the four configurations after the 192/256 overload: no block was lost in those four.
- In the `cache*` files the firmware booked the first block after a state change to the *previous* state. There
  `cyc_max.idle` is the worst **calibration** block and `cyc_max.calib` the worst block at the start of **ANC**.
  `board_selftest_final.json` has the corrected labels.
- The free-text log lines of the original files (Turkish) were removed; `s_peak_value` was taken from them. All other
  fields are unchanged.
- With the caches off, blocks are lost but the suppression is still 24.65 dB: the virtual loop advances block by block,
  so lost real-time blocks do not disturb it. With a real microphone they would.
