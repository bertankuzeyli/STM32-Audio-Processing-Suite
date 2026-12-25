# ANC tuning panel

A browser panel for the ANC firmware. Python 3 standard library + `pyserial`; the simulation mode also needs `gcc`.

```bash
pip install pyserial            # Arch: sudo pacman -S python-pyserial
python3 Panel/panel.py          # opens http://127.0.0.1:8765
```

- **Simulation mode:** compiles the firmware's own `Core/Src/anc_core.c` on the host and runs it against an acoustic
  model. Shows suppression, spectrum, Ŝ, W and a frequency sweep. No hardware needed.
- **Hardware mode:** connects to the board over the ST-Link serial port, sends parameters, reads them back and plots the
  live telemetry. Connecting never changes anything on the board.

![Simulation mode](../docs/images/panel_simulation.png)

*Screenshot of the simulation mode with default parameters (simulated data, not a measurement).*

## First run on the hardware

1. Turn the amplifier volume **down**.
2. Connect. Load the preset `hardware_400hz` and press **Send all**.
3. Press **Virtual loop test**. It is silent and must end with ≈ the simulated suppression and 0 lost blocks.
4. Tick the sound confirmation, press **Output on**, then **Start**. You hear 3 s of white noise (calibration), then ANC runs.
5. **MUTE OUTPUT** or `Esc` silences the loudspeaker at any time.

The preset belongs to one loudspeaker, one amplifier setting and one microphone position. For another setup, lower
`calib_vol` until the learned ‖Ŝ‖² no longer depends on it; otherwise the loudspeaker is clipping during calibration.

## Files

| File | Purpose |
|---|---|
| `panel.py` | HTTP server and API |
| `parameters.py` | Parameter table (must match the table in `anc_core.c`; the tests check this) |
| `safety.py` | Stability, delay, CPU-load and level warnings |
| `board_link.py` | Serial connection |
| `sim_engine.py`, `sim/sim_lab.c` | Host simulation |
| `fake_board.py` | Imitates the board on a virtual serial port (invented numbers, for testing only) |
| `presets/` | Saved parameter sets |
| `tests/test_panel.py` | Automated acceptance tests |
| `PROTOCOL.md` | Serial protocol |

## Tests

```bash
python3 Panel/tests/test_panel.py                                    # simulation + fake board
python3 Panel/tests/test_panel.py --board /dev/ttyACM0 --board-only  # real board, silent
```
