/*
 * anc_selftest.c - On-chip virtual acoustic loop (SELFTEST)
 *
 * Built only into the firmware (not into Test/run.sh).
 *
 * Purpose: run the ANC engine WITHOUT loudspeaker and microphone, but on the
 * real processor, with the real block timing (I2S DMA interrupts) and the real
 * FPU. The microphone data is replaced by a signal from the SAME model as
 * Test/sim.c:
 *
 *     mic(n) = d(n) + SUM_j path[j] * spk(n - st_delay - j)
 *     d(n)   = st_amp * sin(2*pi*st_hz*n/fs) + st_noise * urand()
 *     spk(n) = engine output, delayed by the TX FIFO pre-fill (TX_FIFO_PREFILL)
 *
 * The DAC is always muted in this mode (enforced by ANC_Start): the anti-noise
 * only reaches the virtual loudspeaker in this file.
 *
 * Measurement: Test/sim.c evaluates the last second of 480000 samples. The same
 * ratio over the same window [432000, 480000) is computed here (ref_supp_db),
 * so the board result can be compared directly with the host simulation.
 */

#include "anc_core.h"
#include "anc_selftest.h"
#include "main.h"

extern anc_params_t anc_p;

#define ST_TAPS        3
#define ST_RING        1024
#define ST_RING_MASK   (ST_RING - 1)
#define ST_REF_END     480000u               /* Test/sim.c: 15000 blocks * 32 */
#define ST_REF_START   (ST_REF_END - 48000u)

static const float32_t st_path[ST_TAPS] = { 0.6f, 0.3f, 0.1f };

static float32_t st_spk[ST_RING];     /* what would leave the DAC (quantised) */
static uint32_t  st_wr;               /* samples written */
static uint32_t  st_n;                /* microphone samples generated */
static uint32_t  st_rs;               /* LCG state (same as Test/sim.c) */
static int32_t   st_rx[NUM_SAMPLES * 2];

static float32_t st_hz, st_amp, st_noise;
static uint32_t  st_total_delay;

/* measurement */
static double    ref_d, ref_m;        /* reference-window energies */
static float32_t ref_supp_db;
static uint8_t   ref_done;
static double    win_d, win_m;        /* consecutive 1 s windows */
static uint32_t  win_n;
static float32_t win_supp_db;
static uint32_t  gen_cycles_max;

static float32_t st_urand(void)
{
    st_rs = st_rs * 1664525u + 1013904223u;
    return ((float32_t)(st_rs >> 8) / 8388608.0f) - 1.0f;
}

void ANC_Selftest_Get(anc_selftest_status_t* s)
{
    s->n           = st_n;
    s->ref_done    = ref_done;
    s->ref_supp_db = ref_supp_db;
    s->win_supp_db = win_supp_db;
    s->gen_cycles_max = gen_cycles_max;
}

/* Called from ANC_Start() (overrides the weak hook). */
void ANC_Start_Hook(uint8_t src)
{
    if (src != ANC_SRC_SELFTEST) return;

    for (int i = 0; i < ST_RING; i++) st_spk[i] = 0.0f;
    st_wr = 0;
    st_n  = 0;
    st_rs = 12345u;

    st_hz    = anc_p.st_hz;
    st_amp   = anc_p.st_amp;
    st_noise = anc_p.st_noise;
    /* In Test/sim.c the loudspeaker signal passes through the FIFO, so it lags
     * the engine output by TX_FIFO_PREFILL. */
    st_total_delay = anc_p.st_delay + TX_FIFO_PREFILL;

    ref_d = ref_m = 0.0; ref_supp_db = 0.0f; ref_done = 0;
    win_d = win_m = 0.0; win_n = 0; win_supp_db = 0.0f;
    gen_cycles_max = 0;

    /* The host simulation starts with a cleared DC filter: same condition here. */
    ANC_DSP_Init();
}

/* Called at the start of process_audio_block() (overrides the weak hook). */
int32_t* ANC_Input_Hook(int32_t* rx, uint8_t src)
{
    if (src != ANC_SRC_SELFTEST) return rx;

    uint32_t t0 = DWT->CYCCNT;

    for (uint32_t i = 0; i < NUM_SAMPLES; i++)
    {
        uint32_t n = st_n + i;

        float32_t d = st_amp * sinf(2.0f * PI * st_hz * (float32_t)n / (float32_t)SAMPLING_RATE)
                    + st_noise * st_urand();

        float32_t s = 0.0f;
        for (int j = 0; j < ST_TAPS; j++) {
            /* spk(n - delay - j): only samples already written are valid */
            uint32_t back = st_total_delay + (uint32_t)j;
            if (n >= back) {
                uint32_t idx = n - back;
                if (idx < st_wr) s += st_path[j] * st_spk[idx & ST_RING_MASK];
            }
        }
        float32_t m = d + s;

        /* measurement */
        double dd = (double)d * (double)d, mm = (double)m * (double)m;
        if (n >= ST_REF_START && n < ST_REF_END) { ref_d += dd; ref_m += mm; }
        win_d += dd; win_m += mm; win_n++;
        if (win_n >= (uint32_t)SAMPLING_RATE) {
            win_supp_db = 10.0f * log10f((float32_t)(win_d / (win_m + 1e-20)));
            win_d = win_m = 0.0; win_n = 0;
        }

        int32_t raw = (int32_t)(m * 8388607.0f);
        if (raw >  8388607) raw =  8388607;
        if (raw < -8388608) raw = -8388608;
        int32_t v = (int32_t)((uint32_t)raw << 8);
        st_rx[i * 2]     = v;
        st_rx[i * 2 + 1] = v;
    }
    st_n += NUM_SAMPLES;

    if (!ref_done && st_n >= ST_REF_END) {
        ref_supp_db = 10.0f * log10f((float32_t)(ref_d / (ref_m + 1e-20)));
        ref_done = 1;
    }

    uint32_t dt = DWT->CYCCNT - t0;
    if (dt > gen_cycles_max) gen_cycles_max = dt;

    return st_rx;
}

/* Called at the end of process_audio_block() (overrides the weak hook). */
void ANC_Output_Hook(const float32_t* out, uint32_t n, uint8_t src)
{
    if (src != ANC_SRC_SELFTEST) return;

    for (uint32_t i = 0; i < n; i++) {
        /* the value the DAC would see, incl. 24-bit quantisation (as in Test/sim.c) */
        int32_t q = float_to_i2s_sample(out[i]);
        st_spk[st_wr & ST_RING_MASK] = (float32_t)(q >> 8) * INV_MAX_24BIT;
        st_wr++;
    }
}
