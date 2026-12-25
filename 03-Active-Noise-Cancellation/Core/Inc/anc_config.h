/*
 * anc_config.h
 * Description: system constants and DEFAULT algorithm parameters
 *
 * The algorithm #defines below are the defaults of the RUNTIME parameters (see
 * the table in anc_core.c). They can be changed over the serial link without
 * recompiling.
 *
 * ARCHITECTURE NOTE:
 * There is only ONE microphone, so classic feedforward FxLMS is not possible (no
 * reference microphone). The system uses feedback ANC with Internal Model
 * Control (IMC):
 *
 *   x_hat(n) = e(n) - (S_hat * y)(n)     <- remove the loudspeaker's own share
 *   y(n)     = (W * x_hat)(n)            <- anti-noise
 *   x'(n)    = (S_hat * x_hat)(n)        <- filtered reference
 *   W        <- W - mu * e(n) * x'(n-k)  <- LMS (gradient DESCENT, sign matters!)
 *
 * S_hat (the secondary path) is learned with white noise during calibration.
 */

#ifndef ANC_CONFIG_H_
#define ANC_CONFIG_H_

// --- REQUIRED LIBRARIES ---
#include <stdint.h>
#include "arm_math.h"
#include <math.h>
#include <stdlib.h>

// ==========================================
// 1. BASIC SYSTEM SETTINGS
// ==========================================
#define SAMPLING_RATE           48000
#define NUM_SAMPLES             32
#define BLOCK_SIZE              NUM_SAMPLES
#define I2S_BUFFER_SIZE         (NUM_SAMPLES * 2 * 2)

// TX FIFO: buffer between the processing side and the I2S3 DMA. The RX and TX
// DMAs are independent, so the output cannot be written straight into a TX
// half-buffer (the DMA may be reading it -> tearing). Must be a power of two.
#define TX_FIFO_SIZE            128
#define TX_FIFO_MASK            (TX_FIFO_SIZE - 1)
// Number of zeros placed in the FIFO at start (jitter margin, both directions).
#define TX_FIFO_PREFILL         (NUM_SAMPLES * 2)

// ==========================================
// 2. MATHEMATICAL CONSTANTS
// ==========================================
#define INV_MAX_24BIT           1.1920928955078125e-7f   // 1 / 2^23
#define MAX_24BIT_POS           8388607                  // 2^23 - 1
#define MAX_24BIT_NEG           (-8388608)               // -2^23

// ==========================================
// 3. DSP AND AUDIO SETTINGS
// ==========================================
#define DC_ALPHA                0.9995f
#define TARGET_PEAK             0.9f
#define MAX_GAIN                20.0f
#define MIN_SIGNAL              0.00001f

// Microphone software gain. With NLMS it does NOT affect the convergence speed;
// it only sets numerical resolution / headroom.
#define MIC_SOFTWARE_GAIN       4.0f

// ==========================================
// 4. SECONDARY PATH SETTINGS
// ==========================================
// The secondary path is learned together with its REAL delay, so the window must
// cover the whole loop: RX block, TX FIFO, converters and the acoustic path.
// 320 samples = 6.7 ms. The electronic delay measured on the board is ~128
// samples; with a short air path the total is about 160-210 samples.
#ifndef SEC_PATH_LENGTH
#define SEC_PATH_LENGTH         320
#endif

// Calibration NLMS step (normalised; stability bound 0 < mu < 2). Chosen by a
// simulation sweep: at 0.1, S_hat had a gain of 2.65 instead of 4.00 at the
// disturbance frequency (200 Hz); 0.02 gave 3.9-4.2 over the whole band.
#ifndef SEC_PATH_STEP
#define SEC_PATH_STEP           0.02f
#endif

// Calibration noise level; it directly sets the CALIBRATION SNR. The microphone
// also hears the ambient noise, which disturbs the LMS. If this is too low, S_hat
// is corrupted at the disturbance frequency, exactly the band that matters.
// NOTE: a small loudspeaker may saturate at the default. The setup in README.md
// clipped at a drive of ~0.058 and needed 0.02 (Panel/presets/hardware_400hz.json).
#ifndef CALIB_NOISE_VOL
#define CALIB_NOISE_VOL         0.5f
#endif

// Gear shifting: at the end of calibration the step is SEC_PATH_STEP/(1+this).
// Fast convergence early, low misadjustment late. See PHASE 2 in anc_core.c.
#define CALIB_GEAR_DECAY        50.0f

// Minimum ||S_hat||^2 for a successful calibration; below it ANC does not start.
#define SEC_PATH_MIN_ENERGY     1e-6f

// The energy threshold alone is not enough: when the path lies outside the
// window, S_hat learns only noise yet still has enough energy, and ANC would howl
// at full output. Two extra checks:
//  1) Peak ratio = peak^2 / (||S_hat||^2 / sec_len). A real path has a distinct
//     peak (~100+ in simulation); pure noise gives ~10-15.
//  2) A peak within the last SEC_PATH_EDGE_MARGIN taps means a truncated path.
// If either check fails the state becomes FAILED (output muted).
#define SEC_PATH_MIN_PEAK_RATIO 25.0f
#define SEC_PATH_EDGE_MARGIN    8

// Ring buffer depth. The largest read delay is SEC_PATH_MAX-1 = 383.
// Must be a power of two (for masking).
#define HISTORY_SIZE            512
#define HISTORY_MASK            (HISTORY_SIZE - 1)

// Upper bounds of the runtime-adjustable lengths (static array sizes).
// Required: sec_len <= SEC_PATH_MAX < HISTORY_SIZE.
#define SEC_PATH_MAX            384
#define ANC_FILTER_MAX          256

// States
#define ANC_STATE_IDLE          0
#define ANC_STATE_CALIBRATION   1
#define ANC_STATE_RUNNING       2
#define ANC_STATE_FAILED        3   // calibration failed or loop unsafe -> output muted
#define ANC_STATE_STOPPED       4   // stopped / waiting for START

// Reason for the FAILED state ("fr=" in the telemetry)
#define ANC_FAIL_NONE           0
#define ANC_FAIL_SHAT_WEAK      1   // ||S_hat||^2 below threshold (sound did not reach the mic)
#define ANC_FAIL_SHAT_FLAT      2   // no distinct peak in S_hat (path outside the window / noise)
#define ANC_FAIL_SHAT_EDGE      3   // peak at the end of the window (path truncated)
#define ANC_FAIL_DROPS          4   // repeated block loss
#define ANC_FAIL_DIVERGED       5   // output pinned to its limit (howling)

// Input source
#define ANC_SRC_MIC             0   // real microphone (I2S1)
#define ANC_SRC_SELFTEST        1   // on-chip virtual acoustic loop (DAC muted)

// Power-on behaviour.
//   0 (default, firmware): output OFF, engine STOPPED; waits for START.
//   1 (host simulation, Test/run.sh): start warm-up -> calibration -> ANC
//     automatically.
#ifndef ANC_BOOT_AUTOSTART
#define ANC_BOOT_AUTOSTART      0
#endif

// ==========================================
// 5. ANC (IMC) ENGINE SETTINGS
// ==========================================
// NOTE: some definitions are wrapped in #ifndef so that the host simulation in
// Test/ can sweep them with -D. This does not affect the firmware build.
#ifndef ANC_FILTER_LENGTH
#define ANC_FILTER_LENGTH       32
#endif

// [NLMS] Normalised step size. A fixed mu cannot work because the amplitude of x'
// depends on loudspeaker/microphone gain, distance and room. The normalisation
// length (ANC_FILTER_LENGTH + measured secondary-path delay) is set
// automatically after calibration in anc_core.c.
//
// Chosen from an 80-1500 Hz simulation sweep:
//   0.05 -> 28.7 dB at 200 Hz but DIVERGES at 80 Hz
//   0.02 -> stable over the whole band  <-- selected
// Narrowband inputs have a large eigenvalue spread, which tightens the bound at
// low frequencies; 0.02 also covers that worst case.
#ifndef ANC_STEP_SIZE
#define ANC_STEP_SIZE           0.02f
#endif

// Leakage, applied on EVERY SAMPLE. 0.99999f -> time constant 100000 samples =
// ~2 s. (A value of 0.995 would be 200 samples = 4 ms: the filter forgets
// everything it learns.)
#ifndef ANC_LEAKAGE
#define ANC_LEAKAGE             0.99999f
#endif

// Coefficient safety clamp (a safety net, not an operating point).
#ifndef ANC_COEFF_CLAMP
#define ANC_COEFF_CLAMP         2.0f
#endif

// Final amplitude limit of the loudspeaker signal; also the volume control.
// 0.95f is a safe ceiling for the int24 conversion.
#define ANC_OUTPUT_LIMIT        0.95f

// Soft-start duration (samples). W overshoots while converging from zero;
// without this ramp the loudspeaker emits a loud burst of ~1 s.
// 72000 samples = 1.5 s.
#ifndef ANC_SOFT_START
#define ANC_SOFT_START          72000
#endif

// Cold start: W is not updated and the output stays zero for this many samples of
// RUNNING. The x' delay line is still empty and xp_power starts from zero, so the
// NLMS step (step / (L * xp_power)) would be huge for the first samples and drive
// W into the clamp in the very first block (+7..15 dB burst in simulation).
// Duration = filling the line (SEC_PATH_LENGTH) + settling of the power estimate
// (3 time constants = 3 / POWER_BETA). 0 disables the hold-off.
#ifndef ANC_ADAPT_HOLDOFF
#define ANC_ADAPT_HOLDOFF       (SEC_PATH_LENGTH + 3000)
#endif

// DC runaway (seen on the board as fr=5, all 32 taps of W close to -clamp). The
// real path has zero gain at DC (the loudspeaker does not pass it and the input
// has a DC filter) but the learned S_hat does not. Since x_hat = e - S_hat*y, at
// DC x_hat ~ -S_hat(0)*y and W builds positive feedback there.
// Fix: x_hat passes a one-pole high-pass before it enters W, so y cannot contain
// a DC component. (Removing the mean of S_hat instead degraded 80-400 Hz in
// simulation and is not used.)
// R = 1 - 2*pi*fc/fs; fc ~ 10 Hz.  Define ANC_REF_HPF 0 to disable.
#ifndef ANC_REF_HPF
#define ANC_REF_HPF             1
#endif
#ifndef ANC_REF_HPF_R
#define ANC_REF_HPF_R           0.99869f
#endif


// Divergence guard. When the loop howls, the output becomes a square wave pinned
// to its limit and stays there. After the soft start, if DIVERGE_CLIP_FRAC of the
// samples in a DIVERGE_WINDOW are at the limit, the output is muted (FAILED).
// 90 %: even a legitimate sine that wants ~6x the limit clips only this much,
// and at that point ANC is useless anyway.
#define DIVERGE_WINDOW          12000    // 0.25 s
#define DIVERGE_CLIP_FRAC       0.90f

// Recovery from block loss. If even one block is dropped during calibration or
// ANC, the RX<->TX alignment shifts by 32 samples and S_hat becomes invalid. The
// output is muted and calibration restarts; FAILED after this many consecutive
// attempts.
#define ANC_MAX_RECOVERIES      3

// IIR smoothing factor of the NLMS power estimate.
// tau = 1/POWER_BETA = 1000 samples = ~21 ms.
#define POWER_BETA              0.001f
#define POWER_EPS               1e-9f

// ==========================================
// 6. TIMING
// ==========================================
#define WARMUP_SAMPLES          48000    // ~1.0 s  (DC filter settles)
// ~5.3 s: enough learning per tap for the 320-tap window.
#ifndef CALIB_DURATION
#define CALIB_DURATION          256000
#endif

#endif /* ANC_CONFIG_H_ */
