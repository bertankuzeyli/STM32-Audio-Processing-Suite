# Bench photos

The files `01_…` to `08_…` are **placeholders**. To publish a real photo, overwrite the file with the same name; every page
that shows it is updated automatically.

| File | What to photograph |
|---|---|
| `01_bench_overview.jpg` | Whole setup: board, microphone, loudspeaker, noise source |
| `02_board_wiring.jpg` | NUCLEO board from above, I2S wires readable (cover the ST-Link serial number label) |
| `03_microphone.jpg` | Microphone module, orientation and mounting |
| `04_dac_amplifier.jpg` | DAC module, line-out connection, volume knob position |
| `05_speaker_mic_distance.jpg` | Side view with a ruler |
| `06_noise_source.jpg` | Where the external tone comes from |
| `07_panel_live_anc.jpg` | Panel in hardware mode while ANC runs |
| `08_anc_off_on.jpg` | Level or spectrum with the anti-noise off and on |

Phone photos contain the GPS position and other metadata. Remove it and shrink the picture before committing:

```bash
magick photo.jpg -auto-orient -resize 1600x1600\> -strip -quality 85 docs/images/01_bench_overview.jpg
```
