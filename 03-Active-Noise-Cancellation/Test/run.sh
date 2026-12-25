#!/bin/sh
# Host verification of the ANC engine.
#
# Runs the real anc_core.c / anc_dsp_utils.c in a simulated acoustic loop:
#   mic(n) = d(n) + SUM_j path[j] * spk(n - SIM_DELAY - j)
# and measures whether ANC really REDUCES the noise.
#
# Usage:
#   ./run.sh                      # default: 200 Hz tone, 80 samples of acoustic delay
#   ./run.sh -DTONE_HZ=400.0f     # another tone
#   ./run.sh -DANC_STEP_SIZE=0.05f -DTONE_HZ=80.0f
#
# "SUPPRESSION" must be POSITIVE; a negative value means ANC amplifies the noise.
# The run is deterministic: the same build prints the same numbers every time.
set -e
D=$(cd "$(dirname "$0")" && pwd)
OUT=$(mktemp -d)
gcc -O2 -std=c11 -no-pie \
    -I "$D/stubs" -I "$D/../Core/Inc" \
    -o "$OUT/sim" \
    "$D/sim.c" "$D/../Core/Src/anc_core.c" "$D/../Core/Src/anc_dsp_utils.c" \
    -lm "$@"
"$OUT/sim"
rm -rf "$OUT"
