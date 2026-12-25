# Host ↔ board serial protocol (version 1)

ST-Link virtual COM port (USART3, PD8/PD9), **115200 baud, 8N1**, no flow control.
Line-based ASCII; every line ends with `\n` (`\r` is accepted too).
Firmware side: `Core/Src/anc_cmd.c`. Host side: `Panel/board_link.py`. Fake board: `Panel/fake_board.py` (same protocol).

To try it by hand: `picocom -b 115200 --omap crlf /dev/ttyACM0`

## Line types sent by the board

| First characters | Meaning |
|---|---|
| `T ` | Telemetry (every 200 ms by default), `key=value` pairs |
| `# ` | Log line: `printf` output (state changes, calibration result) |
| `OK …` / `ERR …` | Command reply |
| `VAL`, `PAR`, `VER`, `PONG`, `DATA`, `D`, `END …`, `HELLO` | Query replies |

## Commands

| Command | Reply | Description |
|---|---|---|
| `PING` | `PONG` | Connection test |
| `VER` | `VER anc-panel-fw 1.0 proto=1 fs=… blk=… secmax=… ancmax=… clk=… icache=… dcache=… …` | Version and hardware information |
| `INFO` | `PAR <name> <f\|u> <L\|R> <min> <max> <default> <staged> <active>` … `END INFO` | Whole parameter table. `L` = live, `R` = on restart |
| `GET <name>` | `VAL <name> <staged> <active>` | One parameter. `GET *` lists all and ends with `END GET` |
| `SET <name> <value>` | `OK SET <name> <accepted> <L\|R>` or `ERR RANGE <name> <min> <max>` / `ERR UNKNOWN <name>` / `ERR SYNTAX …` | Out-of-range values are **rejected, not clamped** |
| `OUT <0\|1>` | `OK OUT <state>` or `ERR BUSY …` | Audio output off/on. **0** after power-on |
| `START` | `OK START` or `ERR OUTOFF …` | Warm-up → calibration → ANC. Rejected while the output is off |
| `SELFTEST` | `OK SELFTEST` | On-chip virtual acoustic loop. Switches the output **off**; the loudspeaker stays silent |
| `STOP` | `OK STOP` | Stops the engine (leaves the output flag alone) |
| `MUTE` | `OK MUTE` | Output off and engine stopped |
| `!` (single byte) | — | **Emergency mute.** Handled in the receive interrupt; does not wait for the main loop |
| `TELE <ms>` | `OK TELE <ms>` | Telemetry interval (50–5000; 0 = off) |
| `STAT` | one `T` line | Telemetry now |
| `RSTAT` | `OK RSTAT` | Resets the worst-time and FIFO statistics |
| `DEFAULTS` | `OK DEFAULTS` | All parameters back to their defaults |
| `DUMP <S\|W>` | `DATA <S\|W> <n>`, `D <index> v v v v v v v v` …, `END DATA` | Ŝ or W coefficients |

### "Staged" and "active" values

Every parameter has two copies. `SET` writes the **staged** one.

- **Live (`L`)** parameters move to the active copy at the next audio block (0.67 ms).
- **Restart (`R`)** parameters move on `START` / `SELFTEST`. While the engine is stopped both are synchronised every block.

The panel reads every `SET` back with `GET` and shows both values.

### Why is the emergency mute a separate byte?

As soon as the receive interrupt sees `!`, it calls `ANC_Emergency_Mute()`, which only writes two flags. The I2S transmit
interrupt then fills the next half-buffer with zeros (within 0.67 ms), even if the main loop is stuck or busy with a long
output. The panel sends `!\nMUTE\n`: the byte mutes, the line produces the confirmation (`OK MUTE`).

## Telemetry fields

| Field | Meaning |
|---|---|
| `ms` | Time since power-on (ms) |
| `st` | State: 0 warm-up, 1 calibration, 2 ANC active, 3 failed, 4 stopped |
| `fr` | Reason for FAILED: 1 Ŝ too weak, 2 no distinct peak, 3 peak at the window end, 4 repeated block loss, 5 divergence |
| `arm` `out` `src` | Engine running · output on · source (0 microphone, 1 virtual loop) |
| `n` `run` | Samples since start · samples in ANC |
| `mic` | Microphone level after gain and DC filter (dBFS, last interval) |
| `pk` `iclip` | Raw input peak (0–1) · input samples at full scale |
| `err` `dist` `supp` | Power of the error e · of the disturbance estimate x̂ · their difference (dB). Only meaningful while ANC runs |
| `oclip` `opk` `olim` | Samples at the output limit · output peak · limit in effect incl. soft start |
| `w2` `wm` | ‖W‖² · largest \|W[k]\| |
| `xp` `nl` | x′ power estimate · NLMS normalisation length |
| `se` `sp` `sv` | ‖Ŝ‖² · peak tap · Ŝ status (0 none, 1 learning, 2 valid, 3 failed, 4 peak at the window end) |
| `cyc` | Processing time of the last block (CPU cycles; 550 = 1 µs) |
| `cmax` | Longest block per state: `warm-up,calibration,ANC,failed,stopped` |
| `lat` `loop` | Longest time from the RX interrupt until the block is queued · longest main-loop iteration (cycles) |
| `drop` `ur` | Dropped input blocks · TX FIFO underruns. **Must be 0.** |
| `ff` | TX FIFO depth: `now,min,max` (before draining; healthy value 64) |
| `rxb` `txh` | RX blocks · TX half-buffers (must grow equally) |
| `eps` | Delay of the TX interrupt after the last RX interrupt: `last,min,max` (cycles) |
| `bcyc` | Average cycles between two RX interrupts (368 640 → 47 743 Hz) |
| `udrop` `tskip` | Bytes dropped because the serial buffer was full · skipped telemetry lines |
| `stn` `stref` `stwin` `stgen` | Virtual loop only: samples generated · suppression in the reference window (same as `Test/sim.c`) · last 1 s · generation time |

Budget: **368 640 cycles** per block (550 MHz ÷ 47 743 Hz × 32 samples = 670 µs).
