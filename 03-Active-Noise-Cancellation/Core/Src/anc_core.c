/*
 * anc_core.c - Single-microphone feedback ANC engine (Internal Model Control)
 *
 * State machine: IDLE (warm-up) -> CALIBRATION -> RUNNING, plus FAILED and
 * STOPPED. The signal path is described at PHASE 2 and PHASE 3 below.
 *
 * Design notes
 *  - Every tuning constant in anc_config.h is the DEFAULT of a runtime
 *    parameter. anc_p is the staged copy (written over the serial link), A is
 *    the active copy that the signal path reads.
 *  - The output is OFF and the engine is STOPPED after reset
 *    (ANC_BOOT_AUTOSTART = 0). OUT 1 + START are required to make any sound.
 *  - ANC_Fill_TX_Half() writes zeros to the DAC while the output is disabled
 *    but still consumes FIFO samples, so the FIFO alignment is preserved.
 *  - Telemetry (levels, clipping, worst block time per state, FIFO depth) is
 *    collected here and read through ANC_Get_Status().
 *  - Weak input/output hooks let anc_selftest.c close the loop on the chip.
 *
 * Safety net
 *  - Adaptation hold-off: W is frozen for the first samples of RUNNING.
 *  - S_hat quality check: energy, peak ratio and peak position; otherwise
 *    FAILED and the output is muted.
 *  - A lost block during calibration/ANC mutes the output, repairs the FIFO
 *    depth and recalibrates; FAILED after ANC_MAX_RECOVERIES attempts.
 *  - Divergence guard: an output pinned to its limit ends in FAILED.
 *  - x_hat goes through a DC blocker before it reaches W.
 *
 * Bugs of the previous FFT + sine-reference FxLMS version, fixed by this design
 *  1) Sign error in the LMS update (+= instead of -=): the error energy was
 *     being MAXIMISED.
 *  2) Output scaling overflowed int32: every sample with |y| > 0.5 flipped sign.
 *  3) A synthetic reference (FFT + sine) derived from the only microphone
 *     caused acoustic feedback and an unsolvable phase-lock problem. Replaced
 *     by the IMC reference estimate.
 *  4) A leakage of 0.995 per sample gave a 4 ms time constant, so the filter
 *     could never grow to a useful size.
 *  5) Fixed mu -> NLMS (independent of the setup).
 *  6) The SYSTEM_LATENCY guess is gone; the secondary path is learned together
 *     with its true delay.
 *  7) The TX half-buffer was chosen from the RX callback (DMA tearing). A TX
 *     FIFO now sits in between and is drained by the TX callbacks.
 */

#include "anc_core.h"
#include "main.h"   // HAL_GetTick(), SystemCoreClock, CoreDebug, DWT
#include <stdio.h>
#include <stddef.h>
#include <string.h>

// ==========================================================================
// PARAMETERS
// ==========================================================================
anc_params_t        anc_p;   // staged: written by SET
static anc_params_t A;       // active: the only copy the signal path reads

#define P_F(field, fl, mn, mx, df) { #field, ANC_PT_FLOAT, fl, (uint16_t)offsetof(anc_params_t, field), mn, mx, df }
#define P_U(field, fl, mn, mx, df) { #field, ANC_PT_UINT,  fl, (uint16_t)offsetof(anc_params_t, field), mn, mx, df }

// min/max: the widest range the firmware ACCEPTS (physical validity). The
// "safe range" shown by the panel is narrower (from the stability analysis).
static const anc_param_desc_t anc_param_table[] = {
    P_F(anc_step,    ANC_PF_LIVE,    0.0f,     1.0f,       ANC_STEP_SIZE),
    P_F(anc_leak,    ANC_PF_LIVE,    0.9f,     1.0f,       ANC_LEAKAGE),
    P_F(coeff_clamp, ANC_PF_LIVE,    0.01f,    100.0f,     ANC_COEFF_CLAMP),
    P_F(out_limit,   ANC_PF_LIVE,    0.0f,     1.0f,       ANC_OUTPUT_LIMIT),
    P_F(power_beta,  ANC_PF_LIVE,    1e-5f,    0.5f,       POWER_BETA),
    P_F(power_eps,   ANC_PF_LIVE,    0.0f,     1.0f,       POWER_EPS),
    P_F(mic_gain,    ANC_PF_RESTART, 0.01f,    64.0f,      MIC_SOFTWARE_GAIN),
    P_F(sec_step,    ANC_PF_RESTART, 0.0f,     1.0f,       SEC_PATH_STEP),
    P_F(calib_vol,   ANC_PF_RESTART, 0.0f,     1.0f,       CALIB_NOISE_VOL),
    P_F(gear_decay,  ANC_PF_RESTART, 0.0f,     1000.0f,    CALIB_GEAR_DECAY),
    P_F(sec_min_e,   ANC_PF_RESTART, 0.0f,     1000.0f,    SEC_PATH_MIN_ENERGY),
    P_U(anc_len,     ANC_PF_RESTART, 1.0f,     (float32_t)ANC_FILTER_MAX, (float32_t)ANC_FILTER_LENGTH),
    P_U(sec_len,     ANC_PF_RESTART, 16.0f,    (float32_t)SEC_PATH_MAX,   (float32_t)SEC_PATH_LENGTH),
    P_U(soft_start,  ANC_PF_RESTART, 1.0f,     4800000.0f, (float32_t)ANC_SOFT_START),
    P_U(warmup,      ANC_PF_RESTART, 0.0f,     960000.0f,  (float32_t)WARMUP_SAMPLES),
    P_U(calib_dur,   ANC_PF_RESTART, 3200.0f,  4800000.0f, (float32_t)CALIB_DURATION),
    P_U(holdoff,     ANC_PF_RESTART, 0.0f,     480000.0f,  (float32_t)ANC_ADAPT_HOLDOFF),
    P_F(st_hz,       ANC_PF_RESTART, 10.0f,    8000.0f,    200.0f),
    P_F(st_amp,      ANC_PF_RESTART, 0.0f,     0.9f,       0.20f),
    P_F(st_noise,    ANC_PF_RESTART, 0.0f,     0.5f,       0.004f),
    P_U(st_delay,    ANC_PF_RESTART, 32.0f,    300.0f,     80.0f),
};
#define ANC_PARAM_N ((int)(sizeof(anc_param_table) / sizeof(anc_param_table[0])))

static float32_t param_read(const anc_params_t* ps, const anc_param_desc_t* d)
{
    const uint8_t* base = (const uint8_t*)ps + d->offset;
    if (d->type == ANC_PT_UINT) { uint32_t u; memcpy(&u, base, sizeof u); return (float32_t)u; }
    float32_t f; memcpy(&f, base, sizeof f); return f;
}

static void param_write(anc_params_t* ps, const anc_param_desc_t* d, float32_t v)
{
    uint8_t* base = (uint8_t*)ps + d->offset;
    if (d->type == ANC_PT_UINT) { uint32_t u = (uint32_t)(v + 0.5f); memcpy(base, &u, sizeof u); }
    else                        { memcpy(base, &v, sizeof v); }
}

void ANC_Params_Defaults(void)
{
    for (int i = 0; i < ANC_PARAM_N; i++) param_write(&anc_p, &anc_param_table[i], anc_param_table[i].def);
}

int ANC_Param_Count(void) { return ANC_PARAM_N; }

const anc_param_desc_t* ANC_Param_Desc(int idx)
{
    return (idx >= 0 && idx < ANC_PARAM_N) ? &anc_param_table[idx] : NULL;
}

int ANC_Param_Find(const char* name)
{
    for (int i = 0; i < ANC_PARAM_N; i++) if (strcmp(name, anc_param_table[i].name) == 0) return i;
    return ANC_PERR_UNKNOWN;
}

int ANC_Param_Set(int idx, float32_t value)
{
    if (idx < 0 || idx >= ANC_PARAM_N) return ANC_PERR_UNKNOWN;
    const anc_param_desc_t* d = &anc_param_table[idx];
    if (value != value) return ANC_PERR_NAN;                       // NaN
    if (value < d->min || value > d->max) return ANC_PERR_RANGE;   // never clamp silently: reject
    param_write(&anc_p, d, value);
    return ANC_PERR_OK;
}

float32_t ANC_Param_Get(int idx)
{
    return (idx >= 0 && idx < ANC_PARAM_N) ? param_read(&anc_p, &anc_param_table[idx]) : 0.0f;
}

float32_t ANC_Param_GetActive(int idx)
{
    return (idx >= 0 && idx < ANC_PARAM_N) ? param_read(&A, &anc_param_table[idx]) : 0.0f;
}

// ==========================================================================
// CONTROL STATE
// ==========================================================================
volatile uint8_t        anc_output_enabled = 0;   // read in the ISR
static volatile uint8_t anc_mute_req       = 0;   // ISR -> main loop
static uint8_t          anc_armed          = 0;   // engine is running
static uint8_t          anc_src            = ANC_SRC_MIC;
uint8_t                 anc_legacy_report  = 1;   // 1 s "[ANC] Error..." lines

// --- interval measurements (read/reset by ANC_Get_Status) ---
static float32_t iv_mic_e = 0.0f;  static uint32_t iv_mic_n = 0;
static float32_t iv_err_e = 0.0f;  static float32_t iv_xh_e = 0.0f;  static uint32_t iv_run_n = 0;
static float32_t iv_in_peak = 0.0f; static uint32_t iv_in_clip = 0;
static float32_t iv_out_peak = 0.0f; static uint32_t iv_out_clip = 0;
static float32_t cur_out_limit = 0.0f;
static float32_t xh_hp_in = 0.0f, xh_hp_out = 0.0f;   // x_hat DC blocker state
static uint32_t  cyc_max_state[5] = {0, 0, 0, 0, 0};
static volatile uint32_t fifo_min = 0xFFFFFFFFu, fifo_max = 0;
static uint8_t   s_hat_status = 0;   // 0 none, 1 learning, 2 valid, 3 failed, 4 peak at window end
static uint8_t   fail_reason  = ANC_FAIL_NONE;    // why the engine is in FAILED
static float32_t calib_peak_ratio = 0.0f;         // peak^2 / mean tap power
static uint32_t  loss_seen    = 0;    // last observed drop + underrun total
static uint8_t   recoveries   = 0;    // consecutive recovery attempts
static uint8_t   recovery_report_req = 0;
static uint32_t  div_n = 0, div_clip = 0;   // divergence window

// --- hooks: default (weak) bodies ---
__attribute__((weak)) int32_t* ANC_Input_Hook(int32_t* rx, uint8_t src) { (void)src; return rx; }
__attribute__((weak)) void     ANC_Output_Hook(const float32_t* out, uint32_t n, uint8_t src) { (void)out; (void)n; (void)src; }
__attribute__((weak)) void     ANC_Start_Hook(uint8_t src) { (void)src; }

// --- I2S DMA BUFFERS ---
int32_t i2s_rx_buffer[I2S_BUFFER_SIZE] __attribute__((aligned(32)));
int32_t i2s_tx_buffer[I2S_BUFFER_SIZE] __attribute__((aligned(32)));
volatile int32_t* volatile active_buffer __attribute__((section(".dtcmram"), aligned(4))) = NULL;

static float32_t input_buffer[BLOCK_SIZE]  __attribute__((aligned(4)));
static float32_t output_buffer[BLOCK_SIZE] __attribute__((aligned(4)));

// --- DIAGNOSTIC COUNTERS ---
volatile uint32_t dropped_block_count = 0;
volatile uint32_t tx_underrun_count   = 0;
static   uint32_t block_cycles        = 0;   // processing time of the last block (cycles)

// --- TX FIFO (processing side -> I2S3 DMA) ---
// head/tail are free-running counters; depth = head - tail (unsigned wrap is
// fine). Accesses are masked with TX_FIFO_MASK.
static float32_t        tx_fifo[TX_FIFO_SIZE];
static volatile uint32_t tx_head = 0;
static volatile uint32_t tx_tail = 0;

// --- TIMING ---
static uint64_t global_sample_counter = 0;

// --- STATE & REPORTING ---
static uint8_t  anc_state       = ANC_STATE_IDLE;
static uint8_t  prev_anc_state  = 255;
static uint32_t last_report_time = 0;
static uint8_t  calib_report_req = 0;

// Error energy (for reporting)
static float32_t err_energy_acc = 0.0f;
static uint32_t  err_energy_cnt = 0;

// Calibration result (computed in the audio path, printed by the handler)
static float32_t calib_energy = 0.0f;
static uint32_t  calib_peak_i = 0;

// NLMS normalisation length = ANC_FILTER_LENGTH + measured secondary-path delay.
// The FxLMS stability bound is mu < 2 / (P_x' * (L + delta)): the delay makes
// the gradient stale and TIGHTENS the bound. delta depends on the hardware
// (block delays + acoustic distance), so the peak tap MEASURED during
// calibration is used instead of a hard-coded number.
static float32_t anc_norm_len = (float32_t)ANC_FILTER_LENGTH;   // set to A.anc_len on START

// Samples processed in RUNNING (for the soft-start ramp)
static uint32_t run_samples = 0;

// --- ADAPTIVE FILTERS ---
float32_t sec_path_coeffs[SEC_PATH_MAX];      // S_hat : loudspeaker -> microphone path
float32_t anc_coeffs[ANC_FILTER_MAX];         // W     : control filter

// --- DELAY LINES (ring buffers) ---
// y_history: the signal ACTUALLY sent to the loudspeaker (after limiting).
//            Used in calibration (white noise) and in ANC (anti-noise).
static float32_t y_history[HISTORY_SIZE];
static float32_t x_history[HISTORY_SIZE];         // x_hat : estimated disturbance
static float32_t x_prime_history[HISTORY_SIZE];   // x'    : filtered reference
static uint32_t  hist_index = 0;

// --- NLMS POWER ESTIMATES ---
static float32_t y_power  = 0.0f;   // power of the calibration regressor
static float32_t xp_power = 0.0f;   // power of x'

// --- XORSHIFT RNG ---
static uint32_t rng_state = 2463534242;

static inline uint32_t xorshift32(void)
{
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

// --- HELPER MACRO ---
// All arguments must be parenthesised: with an expression such as "A + k" the
// unparenthesised form expands to (idx - A + k) and silently REVERSES the
// delay line.
#define GET_HIST(buff, idx, delay)  ((buff)[((idx) - (delay)) & HISTORY_MASK])


// ==========================================================================
//  TX FIFO
// ==========================================================================

static void tx_fifo_push(const float32_t* src, uint32_t n)
{
    uint32_t h = tx_head;

    // Overflow check: should never happen (RX and TX run from the same PLL).
    if ((h - tx_tail) + n > TX_FIFO_SIZE) {
        dropped_block_count++;
        return;   // drop the new block rather than overwrite (keeps alignment)
    }

    for (uint32_t i = 0; i < n; i++) {
        tx_fifo[h & TX_FIFO_MASK] = src[i];
        h++;
    }
    tx_head = h;
}

// Called from the I2S3 TX DMA callbacks (ISR context). Fills half a buffer from
// the FIFO; outputs silence and counts an underrun if the FIFO is empty.
void ANC_Fill_TX_Half(int32_t* dest)
{
    uint32_t t = tx_tail;

    // FIFO depth statistics (before draining)
    uint32_t depth = tx_head - t;
    if (depth < fifo_min) fifo_min = depth;
    if (depth > fifo_max) fifo_max = depth;

    if ((tx_head - t) < NUM_SAMPLES) {
        tx_underrun_count++;
        for (uint32_t i = 0; i < NUM_SAMPLES * 2; i++) dest[i] = 0;
        return;
    }

    // While the output is off, samples are still CONSUMED (FIFO alignment and depth
    // must not change) but zeros go to the DAC. The flag is read once per ISR, so
    // an emergency mute takes effect within one half-buffer (0.67 ms).
    const uint8_t en = anc_output_enabled;

    for (uint32_t i = 0; i < NUM_SAMPLES; i++) {
        int32_t s = float_to_i2s_sample(tx_fifo[t & TX_FIFO_MASK]);
        t++;
        if (!en) s = 0;
        dest[i * 2]     = s;   // left
        dest[i * 2 + 1] = s;   // right (mono -> stereo)
    }
    tx_tail = t;
}


// ==========================================================================
// INITIALISATION
// ==========================================================================

static void dwt_cycle_counter_init(void)
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL  |= DWT_CTRL_CYCCNTENA_Msk;
}

// Resets all state of one run (warm-up -> calibration -> ANC). Does NOT touch
// the TX FIFO or the DWT: an ISR may be using the FIFO at this moment.
static void reset_run_state(void)
{
    global_sample_counter = 0;
    calib_report_req = 0;

    err_energy_acc = 0.0f;
    err_energy_cnt = 0;

    for (int i = 0; i < SEC_PATH_MAX;   i++) sec_path_coeffs[i] = 0.0f;
    for (int i = 0; i < ANC_FILTER_MAX; i++) anc_coeffs[i]      = 0.0f;

    for (int i = 0; i < HISTORY_SIZE; i++) {
        y_history[i]       = 0.0f;
        x_history[i]       = 0.0f;
        x_prime_history[i] = 0.0f;
    }
    hist_index = 0;

    y_power  = 0.0f;
    xp_power = 0.0f;
    run_samples  = 0;
    anc_norm_len = (float32_t)A.anc_len;

    calib_energy = 0.0f;
    calib_peak_i = 0;
    calib_peak_ratio = 0.0f;
    s_hat_status = 0;
    fail_reason  = ANC_FAIL_NONE;
    div_n = 0; div_clip = 0;
    cur_out_limit = 0.0f;
    xh_hp_in = 0.0f; xh_hp_out = 0.0f;

    rng_state = 2463534242;
}

void ANC_Core_Init(void)
{
    active_buffer = NULL;

    // parameters: defaults = anc_config.h values
    ANC_Params_Defaults();
    A = anc_p;

    prev_anc_state   = 255;
    last_report_time = 0;

    dropped_block_count = 0;
    tx_underrun_count   = 0;
    block_cycles        = 0;

    reset_run_state();

    // Clear and pre-fill the TX FIFO (leaves jitter margin in both directions)
    for (int i = 0; i < TX_FIFO_SIZE; i++) tx_fifo[i] = 0.0f;
    tx_tail = 0;
    tx_head = TX_FIFO_PREFILL;

    // Power-on: output OFF and engine stopped by default.
    anc_src            = ANC_SRC_MIC;
    anc_mute_req       = 0;
    anc_armed          = ANC_BOOT_AUTOSTART ? 1 : 0;
    anc_output_enabled = ANC_BOOT_AUTOSTART ? 1 : 0;
    anc_state          = ANC_BOOT_AUTOSTART ? ANC_STATE_IDLE : ANC_STATE_STOPPED;

    ANC_Reset_Stats();

    dwt_cycle_counter_init();
}


// ==========================================================================
// CONTROL API
// ==========================================================================

int ANC_Start(uint8_t src)
{
    // With the real microphone, calibration cannot learn anything while the output
    // is off; the user must send OUT 1 deliberately first.
    if (src == ANC_SRC_MIC && !anc_output_enabled) return -1;

    anc_armed = 0;
    if (src == ANC_SRC_SELFTEST) anc_output_enabled = 0;   // the DAC is always silent in the virtual loop

    A = anc_p;                 // RESTART parameters take effect now
    reset_run_state();
    recoveries = 0;
    loss_seen  = dropped_block_count + tx_underrun_count;
    anc_src = src;
    ANC_Start_Hook(src);

    anc_mute_req = 0;
    anc_state    = ANC_STATE_IDLE;
    anc_armed    = 1;
    return 0;
}

void ANC_Stop(void)
{
    anc_armed = 0;
    anc_state = ANC_STATE_STOPPED;
}

void ANC_Output_Enable(uint8_t on)
{
    if (on) {
        // Never open the DAC while the virtual loop runs: the engine output is not
        // computed for the real acoustics.
        if (anc_armed && anc_src == ANC_SRC_SELFTEST) return;
        anc_output_enabled = 1;
    } else {
        anc_output_enabled = 0;
        if (anc_src == ANC_SRC_MIC) ANC_Stop();
    }
}

// Safe to call from interrupt context (only writes two flags).
void ANC_Emergency_Mute(void)
{
    anc_output_enabled = 0;
    anc_mute_req       = 1;
}

void ANC_Reset_Stats(void)
{
    for (int i = 0; i < 5; i++) cyc_max_state[i] = 0;
    fifo_min = 0xFFFFFFFFu;
    fifo_max = 0;
}

void ANC_Get_Status(anc_status_t* st, int reset_interval)
{
    st->state       = anc_state;
    st->armed       = anc_armed;
    st->out_enabled = anc_output_enabled;
    st->src         = anc_src;
    st->samples     = (uint32_t)global_sample_counter;
    st->run_samples = run_samples;

    st->mic_db   = (iv_mic_n > 0) ? 10.0f * log10f(iv_mic_e / (float32_t)iv_mic_n + 1e-20f) : -200.0f;
    st->mic_peak = iv_in_peak;
    st->in_clip  = iv_in_clip;

    if (iv_run_n > 0) {
        st->err_db  = 10.0f * log10f(iv_err_e / (float32_t)iv_run_n + 1e-20f);
        st->dist_db = 10.0f * log10f(iv_xh_e  / (float32_t)iv_run_n + 1e-20f);
        st->supp_db = st->dist_db - st->err_db;
    } else {
        st->err_db = -200.0f; st->dist_db = -200.0f; st->supp_db = 0.0f;
    }
    st->out_clip      = iv_out_clip;
    st->out_peak      = iv_out_peak;
    st->out_limit_now = cur_out_limit;

    float32_t wn = 0.0f, wm = 0.0f;
    for (uint32_t k = 0; k < A.anc_len; k++) {
        float32_t w = anc_coeffs[k];
        wn += w * w;
        float32_t a = fabsf(w);
        if (a > wm) wm = a;
    }
    st->w_norm2  = wn;
    st->w_maxabs = wm;
    st->xp_power = xp_power;
    st->norm_len = anc_norm_len;
    st->s_energy = calib_energy;
    st->s_peak   = calib_peak_i;
    st->s_valid  = (anc_state == ANC_STATE_CALIBRATION) ? 1 : s_hat_status;
    st->fail_reason = (anc_state == ANC_STATE_FAILED) ? fail_reason : ANC_FAIL_NONE;

    st->cyc_last = block_cycles;
    for (int i = 0; i < 5; i++) st->cyc_max[i] = cyc_max_state[i];
    st->drop       = dropped_block_count;
    st->underrun   = tx_underrun_count;
    st->fifo_depth = tx_head - tx_tail;
    st->fifo_min   = fifo_min;
    st->fifo_max   = fifo_max;

    if (reset_interval) {
        iv_mic_e = 0.0f; iv_mic_n = 0;
        iv_err_e = 0.0f; iv_xh_e = 0.0f; iv_run_n = 0;
        iv_in_peak = 0.0f; iv_in_clip = 0;
        iv_out_peak = 0.0f; iv_out_clip = 0;
    }
}


// Human-readable reason for FAILED
const char* ANC_Fail_Reason_Text(uint8_t r)
{
    switch (r) {
        case ANC_FAIL_SHAT_WEAK: return "S_hat too weak (sound did not reach the microphone)";
        case ANC_FAIL_SHAT_FLAT: return "S_hat has no distinct peak";
        case ANC_FAIL_SHAT_EDGE: return "S_hat peak at the end of the window";
        case ANC_FAIL_DROPS:     return "repeated block loss";
        case ANC_FAIL_DIVERGED:  return "divergence (output pinned to its limit)";
        default:                 return "-";
    }
}

// ==========================================================================
// CALIBRATION RESULT
// ==========================================================================

// Called in the audio path (NO printf). Judges the calibration, picks the next
// state and stores the results for the handler to print.
static void evaluate_secondary_path(void)
{
    float32_t energy = 0.0f;
    float32_t peak   = 0.0f;
    uint32_t  peak_i = 0;

    for (int k = 0; k < (int)A.sec_len; k++) {
        float32_t c = sec_path_coeffs[k];
        energy += c * c;
        float32_t a = fabsf(c);
        if (a > peak) { peak = a; peak_i = (uint32_t)k; }
    }

    calib_energy = energy;
    calib_peak_i = peak_i;
    // peak ratio = peak^2 / mean tap power
    calib_peak_ratio = (energy > 0.0f) ? (peak * peak * (float32_t)A.sec_len) / energy : 0.0f;

    // Set the NLMS normalisation from the measured delay (see anc_norm_len)
    anc_norm_len = (float32_t)(A.anc_len + peak_i);

    // Running ANC with an unlearned or truncated S_hat only produces howling, so
    // energy, peak ratio and peak position must all pass.
    if      (energy < A.sec_min_e)                              fail_reason = ANC_FAIL_SHAT_WEAK;
    else if (calib_peak_ratio < SEC_PATH_MIN_PEAK_RATIO)        fail_reason = ANC_FAIL_SHAT_FLAT;
    else if (peak_i + SEC_PATH_EDGE_MARGIN >= A.sec_len)        fail_reason = ANC_FAIL_SHAT_EDGE;
    else                                                        fail_reason = ANC_FAIL_NONE;

    anc_state = (fail_reason == ANC_FAIL_NONE) ? ANC_STATE_RUNNING : ANC_STATE_FAILED;

    // S_hat status (for telemetry)
    if      (fail_reason == ANC_FAIL_SHAT_EDGE) s_hat_status = 4;
    else if (fail_reason != ANC_FAIL_NONE)      s_hat_status = 3;
    else                                        s_hat_status = 2;

    calib_report_req = 1;
}

static void report_calibration_result(void)
{
    printf("\n=== CALIBRATION RESULT ===\n");
    printf("  ||S_hat||^2 : %.8f\n", calib_energy);
    printf("  Peak tap    : %lu  (%.2f ms delay)\n",
           (unsigned long)calib_peak_i,
           (calib_peak_i * 1000.0f) / (float32_t)SAMPLING_RATE);
    printf("  Peak value  : %.6f\n", sec_path_coeffs[calib_peak_i]);
    printf("  Peak ratio  : %.1f  (threshold %.0f)\n", calib_peak_ratio, SEC_PATH_MIN_PEAK_RATIO);

    if (fail_reason == ANC_FAIL_SHAT_WEAK) {
        printf("  >>> FAILED: secondary path not learned. ANC NOT STARTED.\n");
        printf("  Check: loudspeaker/DAC wiring, I2S3 MCLK, CALIB_NOISE_VOL,\n");
        printf("         microphone-loudspeaker distance (too far = weak signal).\n");
    } else if (fail_reason == ANC_FAIL_SHAT_FLAT) {
        printf("  >>> FAILED: S_hat has no distinct peak. ANC NOT STARTED.\n");
        printf("  The path may lie outside the window (raise sec_len) or the calibration\n");
        printf("  noise is weak compared with the ambient noise (raise calib_vol).\n");
    } else if (fail_reason == ANC_FAIL_SHAT_EDGE) {
        printf("  >>> FAILED: peak at the END of the window; the path is truncated.\n");
        printf("      ANC NOT STARTED. Raise sec_len (SEC_PATH_LENGTH).\n");
    } else {
        printf("  >>> OK. Starting ANC.\n");
    }
    printf("==========================\n\n");
}


// ==========================================================================
// CYCLE HANDLER & REPORTING
// ==========================================================================

void ANC_Cycle_Handler(void)
{
    if (active_buffer != NULL) process_audio_block();

    // A) Calibration report (BEFORE the state-change report, because a failure has
    //    already moved anc_state to FAILED)
    if (calib_report_req) {
        calib_report_req = 0;
        report_calibration_result();
    }

    // block-loss recovery message
    if (recovery_report_req) {
        recovery_report_req = 0;
        if (fail_reason == ANC_FAIL_DROPS)
            printf("\n>>> BLOCK LOSS: %u attempts used up. Check CPU load / ITM / blocking serial output.\n",
                   (unsigned)ANC_MAX_RECOVERIES);
        else
            printf("\n>>> BLOCK LOSS: output muted, recalibrating (%u/%u)\n",
                   (unsigned)recoveries, (unsigned)ANC_MAX_RECOVERIES);
    }

    // B) State change
    if (anc_state != prev_anc_state)
    {
        switch (anc_state)
        {
            case ANC_STATE_IDLE:
                printf("\n>>> STATE: IDLE (warm-up) <<<\n");
                break;
            case ANC_STATE_CALIBRATION:
                printf("\n>>> STATE: CALIBRATION (learning the secondary path) <<<\n");
                printf("--- White noise should be audible from the loudspeaker ---\n");
                break;
            case ANC_STATE_RUNNING:
                printf("\n>>> STATE: RUNNING (ANC ACTIVE) <<<\n");
                break;
            case ANC_STATE_FAILED:
                printf("\n>>> STATE: FAILED (output muted) - reason %u: %s <<<\n",
                       (unsigned)fail_reason, ANC_Fail_Reason_Text(fail_reason));
                break;
            case ANC_STATE_STOPPED:
                printf("\n>>> STATE: STOPPED (waiting for START) <<<\n");
                break;
        }
        prev_anc_state = anc_state;
    }

    // C) Periodic heartbeat (anc_cmd.c turns it off in the firmware and sends
    //    telemetry lines instead)
    if (anc_legacy_report && (HAL_GetTick() - last_report_time > 1000))
    {
        last_report_time = HAL_GetTick();

        // CPU load: cycles used per block / cycles available per block
        float32_t cycles_available =
            ((float32_t)SystemCoreClock / (float32_t)SAMPLING_RATE) * (float32_t)NUM_SAMPLES;
        float32_t cpu_load = (100.0f * (float32_t)block_cycles) / cycles_available;

        if (anc_state == ANC_STATE_RUNNING)
        {
            // Filter norm: if it sticks to the clamp (ANC_COEFF_CLAMP) the loop is
            // still unstable.
            float32_t wnorm = 0.0f;
            for (int k = 0; k < (int)A.anc_len; k++) wnorm += anc_coeffs[k] * anc_coeffs[k];

            // Error energy (dB). Must FALL while ANC works.
            float32_t err_db = -200.0f;
            if (err_energy_cnt > 0) {
                err_db = 10.0f * log10f(err_energy_acc / (float32_t)err_energy_cnt + 1e-20f);
            }
            err_energy_acc = 0.0f;
            err_energy_cnt = 0;

            printf("[ANC] Error: %6.1f dB | ||W||^2: %.6f | W[0]: %+.5f | CPU: %.1f%% | drop:%lu ur:%lu\n",
                   err_db, wnorm, anc_coeffs[0], cpu_load,
                   (unsigned long)dropped_block_count, (unsigned long)tx_underrun_count);
        }
        else if (anc_state == ANC_STATE_CALIBRATION)
        {
            printf("[CALIB] Learning... %lu / %lu samples | CPU: %.1f%%\n",
                   (unsigned long)(global_sample_counter - A.warmup),
                   (unsigned long)A.calib_dur, cpu_load);
        }
        else if (anc_state == ANC_STATE_FAILED)
        {
            printf("[FAILED] %s. Send START again.\n", ANC_Fail_Reason_Text(fail_reason));
        }
    }
}


// ==========================================================================
// MAIN ENGINE
// ==========================================================================

__attribute__((optimize("O3")))
void process_audio_block(void)
{
    // Input source hook (the virtual loop returns its own block). OUTSIDE the
    // timing measurement, so it does not inflate the processing time.
    int32_t* i2s_source = ANC_Input_Hook((int32_t*)active_buffer, anc_src);

    uint32_t t_start = DWT->CYCCNT;

    // Emergency mute request (from the ISR), or output off with the real
    // microphone: stop. (Without output, y_history does not reflect reality.)
    if (anc_mute_req) { anc_mute_req = 0; anc_armed = 0; }
    if (anc_armed && anc_src == ANC_SRC_MIC && !anc_output_enabled) anc_armed = 0;

    // Parameter sync: everything while stopped, only the live ones while running.
    if (!anc_armed) {
        A = anc_p;
    } else {
        A.anc_step    = anc_p.anc_step;
        A.anc_leak    = anc_p.anc_leak;
        A.coeff_clamp = anc_p.coeff_clamp;
        A.out_limit   = anc_p.out_limit;
        A.power_beta  = anc_p.power_beta;
        A.power_eps   = anc_p.power_eps;
    }
    i2s_to_float(i2s_source, input_buffer, NUM_SAMPLES);

    // raw input peak / full-scale counter (does not alter the signal path)
    for (int i = 0; i < NUM_SAMPLES; i++) {
        float32_t a = fabsf(input_buffer[i]);
        if (a > iv_in_peak) iv_in_peak = a;
        if (a >= 0.999f)    iv_in_clip++;
    }

    remove_dc_offset(input_buffer, NUM_SAMPLES);
    arm_scale_f32(input_buffer, A.mic_gain, input_buffer, NUM_SAMPLES);

    // microphone level (in every state)
    {
        float32_t acc = 0.0f;
        for (int i = 0; i < NUM_SAMPLES; i++) acc += input_buffer[i] * input_buffer[i];
        iv_mic_e += acc;
        iv_mic_n += NUM_SAMPLES;
    }

    // Engine stopped: output silence, do not advance the counter.
    if (!anc_armed)
    {
        anc_state = ANC_STATE_STOPPED;
        for (int i = 0; i < NUM_SAMPLES; i++) output_buffer[i] = 0.0f;
        goto block_done;
    }

    // Block-loss check. A dropped RX block or a TX FIFO underrun during
    // calibration/ANC shifts the RX<->TX alignment: S_hat no longer matches the
    // real path and the IMC subtraction turns into positive feedback. Mute, bring
    // the FIFO back to its pre-fill depth and restart (warm-up -> calibration).
    {
        const uint32_t loss = dropped_block_count + tx_underrun_count;
        if (loss != loss_seen) {
            loss_seen = loss;
            if (anc_state == ANC_STATE_CALIBRATION || anc_state == ANC_STATE_RUNNING) {
                if (recoveries >= ANC_MAX_RECOVERIES) {
                    anc_state   = ANC_STATE_FAILED;
                    fail_reason = ANC_FAIL_DROPS;
                } else {
                    recoveries++;
                    reset_run_state();
                    anc_state = ANC_STATE_IDLE;
                    // Repair the FIFO (safe: this loop is its only producer). After
                    // this block is pushed, the depth seen by the TX interrupt is
                    // current depth + NUM_SAMPLES; the healthy value is
                    // TX_FIFO_PREFILL (ff=64 on the board). After an overload it was
                    // seen to stay at 32. Only the SHORTFALL is filled; the depth
                    // is never raised above the pre-fill.
                    static const float32_t zeros[NUM_SAMPLES] = {0};
                    while ((tx_head - tx_tail) + NUM_SAMPLES < TX_FIFO_PREFILL) tx_fifo_push(zeros, NUM_SAMPLES);
                }
                recovery_report_req = 1;
            }
        }
    }

    global_sample_counter += NUM_SAMPLES;

    // ----------------------------------------------------------------------
    // PHASE 0 : FAILED -> SILENCE
    // ----------------------------------------------------------------------
    if (anc_state == ANC_STATE_FAILED)
    {
        for (int i = 0; i < NUM_SAMPLES; i++) output_buffer[i] = 0.0f;
    }
    // ----------------------------------------------------------------------
    // PHASE 1 : WARM-UP (let the DC filter settle)
    // ----------------------------------------------------------------------
    else if (global_sample_counter < A.warmup)
    {
        anc_state = ANC_STATE_IDLE;
        for (int i = 0; i < NUM_SAMPLES; i++) {
            output_buffer[i] = 0.0f;
            hist_index = (hist_index + 1) & HISTORY_MASK;
            y_history[hist_index] = 0.0f;
        }
    }
    // ----------------------------------------------------------------------
    // PHASE 2 : CALIBRATION - system identification of the secondary path S_hat
    //
    //   y(n)     = white noise (sent to the loudspeaker)
    //   y_hat(n) = (S_hat * y)(n)          <- model prediction
    //   err(n)   = mic(n) - y_hat(n)
    //   S_hat   += mu * err(n) * y(n-k)    <- LMS (err already contains the minus)
    //
    // The regressor has the SAME delay as the output, so S_hat learns the real
    // path together with its real delay.
    // ----------------------------------------------------------------------
    else if (global_sample_counter < ((uint64_t)A.warmup + A.calib_dur))
    {
        anc_state = ANC_STATE_CALIBRATION;

        // [GEAR SHIFTING] Shrink the step as calibration progresses.
        //
        // Why: besides the white noise, the microphone also hears the noise we want
        // to CANCEL. For the LMS this is a disturbance that shows up as tap error
        // (misadjustment) concentrated at the disturbance frequency, i.e. exactly in
        // the band we care about, and proportional to the step size.
        //
        // Fix: a large step first (fast convergence), a small one at the end (low
        // misadjustment). Computed once per block.
        float32_t prog = (float32_t)(global_sample_counter - A.warmup) /
                         (float32_t)A.calib_dur;                     // 0.0 -> 1.0
        float32_t calib_step = A.sec_step / (1.0f + A.gear_decay * prog * prog);
        const int       sec_len   = (int)A.sec_len;
        const float32_t calib_vol = A.calib_vol;
        const float32_t p_beta    = A.power_beta;
        const float32_t p_eps     = A.power_eps;

        for (int i = 0; i < NUM_SAMPLES; i++)
        {
            hist_index = (hist_index + 1) & HISTORY_MASK;

            // 1. White noise  (xorshift -> [-1, 1) -> scale)
            float32_t wn = ((float32_t)(xorshift32() >> 1) / 1073741824.0f) - 1.0f;
            wn *= calib_vol;

            // Signal sent to the loudspeaker = wn (|wn| <= calib_vol, no limiter needed)
            y_history[hist_index] = wn;

            // 2. Model prediction
            float32_t y_hat = 0.0f;
            for (int k = 0; k < sec_len; k++) {
                y_hat += sec_path_coeffs[k] * GET_HIST(y_history, hist_index, k);
            }

            float32_t err = input_buffer[i] - y_hat;

            // 3. NLMS: divide the step by the regressor power -> setup independent
            y_power += p_beta * (wn * wn - y_power);
            float32_t mu = calib_step /
                           ((float32_t)sec_len * y_power + p_eps);

            float32_t mu_err = mu * err;
            for (int k = 0; k < sec_len; k++) {
                sec_path_coeffs[k] += mu_err * GET_HIST(y_history, hist_index, k);
            }

            output_buffer[i] = wn;
        }
    }
    // ----------------------------------------------------------------------
    // PHASE 3 : ACTIVE ANC  (feedback / IMC structure)
    //
    //   e(n)     = mic                                   (error signal)
    //   x_hat(n) = e(n) - (S_hat * y)(n)                 (disturbance estimate)
    //   x'(n)    = (S_hat * x_hat)(n)                    (filtered reference)
    //   y(n)     = (W * x_hat)(n)                        (anti-noise)
    //   W[k]    -= mu * e(n) * x'(n-k)                   (gradient DESCENT!)
    //
    // Sign: e(n) = d(n) + (S*y)(n), hence dJ/dW[k] = 2*e(n)*x'(n-k) and the
    // descent direction is a SUBTRACTION. Adding would amplify the noise.
    // ----------------------------------------------------------------------
    else
    {
        // First block after calibration: judge S_hat and choose RUNNING or FAILED.
        // On failure go silent without running even ONE block of ANC.
        if (anc_state == ANC_STATE_CALIBRATION) {
            evaluate_secondary_path();
        }

        if (anc_state == ANC_STATE_FAILED)
        {
            for (int i = 0; i < NUM_SAMPLES; i++) output_buffer[i] = 0.0f;
        }
        else
        {
            // [SOFT START] While W converges from zero it overshoots, which is heard
            // as a loud burst of about 1 s. Opening the output limit from 0 over
            // ANC_SOFT_START protects both ears and loudspeaker.
            // The counter saturates: a 32-bit wrap (2^32 / 47743 Hz = 25 h) would
            // restart the soft start.
            if (run_samples <= 0xFFFFFFFFu - NUM_SAMPLES) run_samples += NUM_SAMPLES;
            // 10 s of loss-free ANC: reset the ("consecutive") recovery counter.
            if (run_samples == 10u * SAMPLING_RATE) recoveries = 0;

            // Hold-off: W is not updated for the first A.holdoff samples of RUNNING
            // (the x' delay line fills up and xp_power settles). The ramp starts
            // after that. With holdoff == 0 adaptation starts immediately.
            const int      adapt_ok = (run_samples > A.holdoff);
            const uint32_t ramp_pos = adapt_ok ? (run_samples - A.holdoff) : 0u;

            float32_t soft = (ramp_pos >= A.soft_start)
                             ? 1.0f
                             : ((float32_t)ramp_pos / (float32_t)A.soft_start);
            float32_t out_limit = A.out_limit * soft;
            cur_out_limit = out_limit;

            const int       sec_len   = (int)A.sec_len;
            const int       anc_len   = (int)A.anc_len;
            const float32_t p_beta    = A.power_beta;
            const float32_t p_eps     = A.power_eps;
            const float32_t step      = A.anc_step;
            const float32_t leak      = A.anc_leak;
            const float32_t clampv    = A.coeff_clamp;

            for (int i = 0; i < NUM_SAMPLES; i++)
            {
                hist_index = (hist_index + 1) & HISTORY_MASK;

                float32_t e = input_buffer[i];

                // 1. IMC: subtract the loudspeaker's own contribution from the mic.
                //    y(n) does not exist yet; the k=0 term is physically zero anyway
                //    (S_hat[0] ~ 0 because a real path always has some delay).
                float32_t s_y = 0.0f;
                for (int k = 1; k < sec_len; k++) {
                    s_y += sec_path_coeffs[k] * GET_HIST(y_history, hist_index, k);
                }
                float32_t x_hat = e - s_y;
#if ANC_REF_HPF
                // DC blocker: keeps W from feeding itself at DC.
                {
                    const float32_t xh = x_hat;
                    xh_hp_out = xh - xh_hp_in + ANC_REF_HPF_R * xh_hp_out;
                    xh_hp_in  = xh;
                    x_hat     = xh_hp_out;
                }
#endif
                x_history[hist_index] = x_hat;

                // 2. Filtered reference x'(n) = (S_hat * x_hat)(n)
                float32_t x_prime = 0.0f;
                for (int k = 0; k < sec_len; k++) {
                    x_prime += sec_path_coeffs[k] * GET_HIST(x_history, hist_index, k);
                }
                x_prime_history[hist_index] = x_prime;

                // 3. Anti-noise y(n) = (W * x_hat)(n)
                float32_t y_out = 0.0f;
                for (int k = 0; k < anc_len; k++) {
                    y_out += anc_coeffs[k] * GET_HIST(x_history, hist_index, k);
                }

                // 4. NLMS update (gradient descent + leakage + safety clamp)
                xp_power += p_beta * (x_prime * x_prime - xp_power);
                float32_t mu = step / (anc_norm_len * xp_power + p_eps);

                float32_t mu_e = mu * e;
                if (!adapt_ok) mu_e = 0.0f;                                // hold-off
                for (int k = 0; k < anc_len; k++) {
                    float32_t w = anc_coeffs[k];

                    w -= mu_e * GET_HIST(x_prime_history, hist_index, k);  // DESCENT
                    w *= leak;

                    if      (w >  clampv) w =  clampv;
                    else if (w < -clampv) w = -clampv;

                    anc_coeffs[k] = w;
                }

                // 5. Output limit. y_history must receive the value ACTUALLY sent;
                //    otherwise the next IMC subtraction uses the wrong signal and
                //    the estimate is corrupted.
                if      (y_out >  out_limit) { y_out =  out_limit; iv_out_clip++; div_clip++; }
                else if (y_out < -out_limit) { y_out = -out_limit; iv_out_clip++; div_clip++; }

                output_buffer[i]      = y_out;
                y_history[hist_index] = y_out;

                err_energy_acc += e * e;
                err_energy_cnt++;

                // telemetry: error and disturbance-estimate power, output peak
                iv_err_e += e * e;
                iv_xh_e  += x_hat * x_hat;
                {
                    float32_t ay = fabsf(y_out);
                    if (ay > iv_out_peak) iv_out_peak = ay;
                }
            }
            iv_run_n += NUM_SAMPLES;

            // Divergence guard: once the soft start is over, a window that is
            // mostly at the limit means the loop is howling.
            if (ramp_pos >= A.soft_start && out_limit > 0.0f) {
                div_n += NUM_SAMPLES;
                if (div_n >= DIVERGE_WINDOW) {
                    if ((float32_t)div_clip >= DIVERGE_CLIP_FRAC * (float32_t)div_n) {
                        anc_state   = ANC_STATE_FAILED;
                        fail_reason = ANC_FAIL_DIVERGED;
                        for (int i = 0; i < NUM_SAMPLES; i++) output_buffer[i] = 0.0f;
                    }
                    div_n = 0; div_clip = 0;
                }
            } else {
                div_n = 0; div_clip = 0;
            }
        }
    }

block_done:
    // Hand the output to the TX FIFO (never written to the DMA directly -> no tearing)
    tx_fifo_push(output_buffer, NUM_SAMPLES);

    active_buffer = NULL;

    block_cycles = DWT->CYCCNT - t_start;

    // Worst block time per state, booked to the state at the END of the block: in
    // transition blocks the code that ran belongs to the new state.
    {
        const uint8_t st_idx = anc_armed ? anc_state : ANC_STATE_STOPPED;
        if (block_cycles > cyc_max_state[st_idx]) cyc_max_state[st_idx] = block_cycles;
    }

    // output hook (virtual-loop loudspeaker). Outside the timing measurement.
    ANC_Output_Hook(output_buffer, NUM_SAMPLES, anc_src);
}
