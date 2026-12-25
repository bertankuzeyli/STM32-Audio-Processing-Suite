/*
 * sim.c - tests the real anc_core.c on the host with simulated acoustics.
 *
 * Purpose: verify the sign convention, the IMC reference estimate, NLMS and the
 * delay bookkeeping without hardware.
 *
 * Simulated loop:
 *   mic(n) = d(n) + SUM_j path[j] * spk(n - SIM_DELAY - j)
 * spk = the signal leaving ANC_Fill_TX_Half() (i.e. including the TX FIFO delay).
 */
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <stdint.h>
#include "anc_core.h"
#include "main.h"

// --- HAL / CMSIS stubs ---
uint32_t SystemCoreClock = 550000000u;
static CoreDebug_Type cd_inst;  CoreDebug_Type *CoreDebug = &cd_inst;
static DWT_Type       dwt_inst; DWT_Type       *DWT       = &dwt_inst;
static uint64_t sim_sample_clock = 0;
uint32_t HAL_GetTick(void) { return (uint32_t)(sim_sample_clock * 1000ull / SAMPLING_RATE); }

// --- Simulation parameters ---
#ifndef SIM_DELAY
#define SIM_DELAY     80
#endif              // acoustic + DAC delay (samples)
#define SIM_TAPS      3
static const float sim_path[SIM_TAPS] = { 0.6f, 0.3f, 0.1f };

#ifndef TONE_HZ
#define TONE_HZ       200.0f
#endif
#define TONE_AMP      0.20f
#define BROADBAND_AMP 0.004f          // noise floor that cannot be cancelled

// 15000 blocks = 10 s: 1 s warm-up, 5.3 s calibration, 3.7 s of ANC.
#ifndef TOTAL_BLOCKS
#define TOTAL_BLOCKS  15000
#endif
#define TOTAL_SAMPLES (TOTAL_BLOCKS * NUM_SAMPLES)

static float d_sig[TOTAL_SAMPLES + 1024];   // primary noise (reference without ANC)
static float spk[TOTAL_SAMPLES + 1024];     // what really leaves the loudspeaker
static float mic[TOTAL_SAMPLES + 1024];     // what the microphone hears (= residual error)

static uint32_t rs = 12345;
static float urand(void) { rs = rs * 1664525u + 1013904223u; return ((float)(rs >> 8) / 8388608.0f) - 1.0f; }

int main(void)
{
    static int32_t txbuf[I2S_BUFFER_SIZE];

    ANC_DSP_Init();
    ANC_Core_Init();

    memset(spk, 0, sizeof(spk));

    for (uint32_t b = 0; b < TOTAL_BLOCKS; b++)
    {
        uint32_t base = b * NUM_SAMPLES;

        // 1) Generate the microphone signal of this block
        for (uint32_t i = 0; i < NUM_SAMPLES; i++) {
            uint32_t n = base + i;
            float d = TONE_AMP * sinf(2.0f * PI * TONE_HZ * (float)n / (float)SAMPLING_RATE)
                    + BROADBAND_AMP * urand();
            d_sig[n] = d;

            float s = 0.0f;
            for (int j = 0; j < SIM_TAPS; j++) {
                long idx = (long)n - SIM_DELAY - j;
                if (idx >= 0) s += sim_path[j] * spk[idx];
            }
            mic[n] = d + s;

            // int32, 24-bit left-aligned, stereo
            int32_t raw = (int32_t)(mic[n] * 8388607.0f);
            if (raw >  8388607) raw =  8388607;
            if (raw < -8388608) raw = -8388608;
            i2s_rx_buffer[i * 2]     = raw << 8;
            i2s_rx_buffer[i * 2 + 1] = raw << 8;
        }

        // 2) Run the engine
        active_buffer = i2s_rx_buffer;
        process_audio_block();
        sim_sample_clock += NUM_SAMPLES;
        ANC_Cycle_Handler();

        // 3) Take the DAC output (incl. TX FIFO delay) -> spk
        ANC_Fill_TX_Half(txbuf);
        for (uint32_t i = 0; i < NUM_SAMPLES; i++) {
            spk[base + i] = (float)(txbuf[i * 2] >> 8) * INV_MAX_24BIT;
        }

        // --- trace: RMS values every 0.25 s during the ANC phase ---
        if (base >= (WARMUP_SAMPLES + CALIB_DURATION) &&
            ((base + NUM_SAMPLES) % 12000) < NUM_SAMPLES) {
            double rm = 0, rs2 = 0, rd = 0;
            uint32_t w2 = 12000, st = base + NUM_SAMPLES - w2;
            for (uint32_t n = st; n < base + NUM_SAMPLES; n++) {
                rm += mic[n]*mic[n]; rs2 += spk[n]*spk[n]; rd += d_sig[n]*d_sig[n];
            }
            printf("   t=%.2fs  mic_rms=%.4f  spk_rms=%.4f  d_rms=%.4f\n",
                   (double)(base + NUM_SAMPLES) / SAMPLING_RATE,
                   sqrt(rm/w2), sqrt(rs2/w2), sqrt(rd/w2));
        }
    }

    // --- RESULT: mic energy vs. d energy over the last second ---
    uint32_t w = SAMPLING_RATE;
    uint32_t start = TOTAL_SAMPLES - w;
    double e_mic = 0.0, e_d = 0.0;
    for (uint32_t n = start; n < TOTAL_SAMPLES; n++) { e_mic += mic[n]*mic[n]; e_d += d_sig[n]*d_sig[n]; }

    printf("\n================ SIMULATION RESULT ================\n");
    printf("  Simulated delay: %d samples (+ TX FIFO %d)\n", SIM_DELAY, TX_FIFO_PREFILL);
    printf("  ANC off (d)    : %.2f dB\n", 10.0 * log10(e_d / w + 1e-20));
    printf("  ANC on  (mic)  : %.2f dB\n", 10.0 * log10(e_mic / w + 1e-20));
    printf("  SUPPRESSION    : %.2f dB\n", 10.0 * log10(e_d / (e_mic + 1e-20)));
    printf("===================================================\n");
    return 0;
}
