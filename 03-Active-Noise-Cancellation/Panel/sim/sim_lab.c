/*
 * sim_lab.c - extended "laboratory" simulation of the ANC engine.
 *
 * Superset of Test/sim.c. It #includes the unmodified firmware sources
 * (anc_core.c / anc_dsp_utils.c) into one translation unit, which gives it
 * read access to static variables such as xp_power or anc_state.
 *
 * Without options it generates BIT-IDENTICAL input to Test/sim.c (same LCG, same
 * float operation order) and therefore the same suppression.
 *
 * Panel/sim_engine.py builds it once with -DPANEL_CORE; engine parameters are
 * then passed at run time as "P.<name>=<value>", without recompiling:
 *   gcc -O2 -std=c11 -no-pie -DPANEL_CORE -I Test/stubs -I Core/Inc \
 *       -DCORE_C='"<path>/anc_core.c"' -DDSP_C='"<path>/anc_dsp_utils.c"' \
 *       Panel/sim/sim_lab.c -lm -o lab
 *
 * Constants that are not runtime parameters can be overridden at compile time
 * with -DOVR_<NAME>=value (see the block below).
 *
 * Run-time options: key=value (see the option table).
 * Output: a single JSON object on stdout.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

/* ---- 1) Configuration + overrides of unguarded #defines ---------------- */
#include "anc_config.h"

#ifdef OVR_SEC_PATH_LENGTH
#undef  SEC_PATH_LENGTH
#define SEC_PATH_LENGTH OVR_SEC_PATH_LENGTH
#endif
#ifdef OVR_HISTORY_SIZE
#undef  HISTORY_SIZE
#undef  HISTORY_MASK
#define HISTORY_SIZE OVR_HISTORY_SIZE
#define HISTORY_MASK (HISTORY_SIZE - 1)
#endif
#ifdef OVR_POWER_BETA
#undef  POWER_BETA
#define POWER_BETA OVR_POWER_BETA
#endif
#ifdef OVR_POWER_EPS
#undef  POWER_EPS
#define POWER_EPS OVR_POWER_EPS
#endif
#ifdef OVR_CALIB_GEAR_DECAY
#undef  CALIB_GEAR_DECAY
#define CALIB_GEAR_DECAY OVR_CALIB_GEAR_DECAY
#endif
#ifdef OVR_ANC_OUTPUT_LIMIT
#undef  ANC_OUTPUT_LIMIT
#define ANC_OUTPUT_LIMIT OVR_ANC_OUTPUT_LIMIT
#endif
#ifdef OVR_MIC_SOFTWARE_GAIN
#undef  MIC_SOFTWARE_GAIN
#define MIC_SOFTWARE_GAIN OVR_MIC_SOFTWARE_GAIN
#endif
#ifdef OVR_WARMUP_SAMPLES
#undef  WARMUP_SAMPLES
#define WARMUP_SAMPLES OVR_WARMUP_SAMPLES
#endif
#ifdef OVR_DC_ALPHA
#undef  DC_ALPHA
#define DC_ALPHA OVR_DC_ALPHA
#endif
#ifdef OVR_SEC_PATH_MIN_ENERGY
#undef  SEC_PATH_MIN_ENERGY
#define SEC_PATH_MIN_ENERGY OVR_SEC_PATH_MIN_ENERGY
#endif
#ifdef OVR_TX_FIFO_PREFILL
#undef  TX_FIFO_PREFILL
#define TX_FIFO_PREFILL OVR_TX_FIFO_PREFILL
#endif
#ifdef OVR_TX_FIFO_SIZE
#undef  TX_FIFO_SIZE
#undef  TX_FIFO_MASK
#define TX_FIFO_SIZE OVR_TX_FIFO_SIZE
#define TX_FIFO_MASK (TX_FIFO_SIZE - 1)
#endif

/* ---- 2) Capture the engine's printf output ------------------------------ */
static int L_verbose = 0;
static int L_core_printf(const char *fmt, ...);
#define printf(...) L_core_printf(__VA_ARGS__)

/* ---- 3) HAL / CMSIS stubs (same as Test/sim.c) -------------------------- */
#include "main.h"
uint32_t SystemCoreClock = 550000000u;
static CoreDebug_Type L_cd_inst;  CoreDebug_Type *CoreDebug = &L_cd_inst;
static DWT_Type       L_dwt_inst; DWT_Type       *DWT       = &L_dwt_inst;
static uint64_t L_sample_clock = 0;
uint32_t HAL_GetTick(void) { return (uint32_t)(L_sample_clock * 1000ull / SAMPLING_RATE); }

/* ---- 4) Engine sources --------------------------------------------------- */
#ifndef CORE_C
#define CORE_C "../Core/Src/anc_core.c"
#endif
#ifndef DSP_C
#define DSP_C "../Core/Src/anc_dsp_utils.c"
#endif
#include DSP_C
#include CORE_C

/* ---- 4b) Access to the engine configuration (run time or compile time) --- */
#ifdef PANEL_CORE
#define C_ANC_LEN    ((int)anc_p.anc_len)
#define C_SEC_LEN    ((int)anc_p.sec_len)
#define C_WARMUP     (anc_p.warmup)
#define C_CALIB      (anc_p.calib_dur)
#define C_OUT_LIMIT  (anc_p.out_limit)
#define C_STEP       (anc_p.anc_step)
#define C_EPS        (anc_p.power_eps)
#define C_LEAK       (anc_p.anc_leak)
#define C_CLAMP      (anc_p.coeff_clamp)
#define C_SOFT       (anc_p.soft_start)
#define C_SECSTEP    (anc_p.sec_step)
#define C_CALVOL     (anc_p.calib_vol)
#define C_GEAR       (anc_p.gear_decay)
#define C_BETA       (anc_p.power_beta)
#define C_MICGAIN    (anc_p.mic_gain)
#else
#define C_ANC_LEN    ANC_FILTER_LENGTH
#define C_SEC_LEN    SEC_PATH_LENGTH
#define C_WARMUP     WARMUP_SAMPLES
#define C_CALIB      CALIB_DURATION
#define C_OUT_LIMIT  ANC_OUTPUT_LIMIT
#define C_STEP       ANC_STEP_SIZE
#define C_EPS        POWER_EPS
#define C_LEAK       ANC_LEAKAGE
#define C_CLAMP      ANC_COEFF_CLAMP
#define C_SOFT       ANC_SOFT_START
#define C_SECSTEP    SEC_PATH_STEP
#define C_CALVOL     CALIB_NOISE_VOL
#define C_GEAR       CALIB_GEAR_DECAY
#define C_BETA       POWER_BETA
#define C_MICGAIN    MIC_SOFTWARE_GAIN
#endif

#undef printf
#include <stdarg.h>
static int L_core_printf(const char *fmt, ...)
{
    if (!L_verbose) return 0;
    va_list ap; va_start(ap, fmt);
    int r = vfprintf(stderr, fmt, ap);
    va_end(ap);
    return r;
}

/* ======================================================================== */
/*  OPTIONS                                                                 */
/* ======================================================================== */
typedef struct {
    /* duration */
    double secs;          /* total time (s). 0 -> same as Test/sim.c (15000 blocks) */
    double win;           /* measurement window (s), from the end */
    double trace_dt;      /* trace resolution (s) */
    /* disturbance */
    double tone_hz, tone_amp;
    double tone2_hz, tone2_amp;
    double h2, h3;        /* 2nd and 3rd harmonic (relative to the tone) */
    double bb_amp;        /* broadband floor (uniform distribution, peak) */
    double nb_bw;         /* >0: narrowband noise of this bandwidth instead of a pure tone (Hz) */
    double fm_dev, fm_rate; /* frequency modulation: deviation (Hz), rate (Hz) */
    double drift;         /* linear frequency drift (Hz/s) after ANC has started */
    double am_depth, am_rate;
    double dist_start;    /* the disturbance starts at this time (s) */
    int    legacy;        /* 1: tone generation bit-compatible with Test/sim.c */
    /* secondary path */
    double delay;         /* acoustic+DAC delay (samples, may be fractional) */
    double path_gain;     /* path gain factor (whole run, incl. calibration) */
    double chg_t;         /* time of the path change (s); <0 none */
    double chg_gain;      /* EXTRA gain factor after the change */
    double chg_delay;     /* EXTRA delay after the change (samples, fractional, +/-) */
    double chg_ramp;      /* ramp of the change (s) */
    double rev_rt60;      /* reverberation time (s); 0 none */
    double rev_level;     /* reverb tail energy / direct path energy */
    int    rev_len;       /* reverb tail length (taps) */
    int    rev_seed;
    /* loudspeaker */
    double spk_a2, spk_a3;  /* polynomial distortion coefficients */
    double spk_sat;         /* >0: tanh saturation level */
    double spk_f0, spk_q;   /* >0: 2nd-order high-pass (loudspeaker resonance) */
    /* microphone */
    double mic_noise;     /* Gaussian noise rms (relative to full scale) */
    double mic_dc;        /* DC offset */
    /* timing events */
    double drop_t;        /* a block is dropped at this time (s); <0 none */
    int    drop_n;        /* number of consecutive dropped blocks */
    /* output */
    int    verbose;
    const char *dump;     /* prefix: writes <prefix>_w.f32, _s.f32, _sfinal.f32 */
    const char *wav;      /* prefix: writes the mic/d/spk traces as raw floats */
    double ftrace_t0;     /* start of the fine trace (s, relative to ANC start); <-1e8 none */
    int    ftrace_n;      /* number of fine-trace blocks */
    int    spec;          /* 1: tone suppression via Goertzel in the last window */
    int    emit_taps;     /* 1: write the W and S_hat coefficients to the JSON */
    int    emit_psd;      /* 1: write the power spectra of d and mic to the JSON */
    double psd_fmax;      /* upper frequency of the spectrum (Hz) */
} lab_opt_t;

static lab_opt_t O = {
    .secs = 0, .win = 1.0, .trace_dt = 0.05,
    .tone_hz = 200.0, .tone_amp = 0.20, .tone2_hz = 0, .tone2_amp = 0,
    .h2 = 0, .h3 = 0, .bb_amp = 0.004, .nb_bw = 0, .fm_dev = 0, .fm_rate = 1.0,
    .drift = 0, .am_depth = 0, .am_rate = 1.0, .dist_start = 0, .legacy = 1,
    .delay = 80, .path_gain = 1.0, .chg_t = -1, .chg_gain = 1.0, .chg_delay = 0, .chg_ramp = 0,
    .rev_rt60 = 0, .rev_level = 0.3, .rev_len = 4096, .rev_seed = 1,
    .spk_a2 = 0, .spk_a3 = 0, .spk_sat = 0, .spk_f0 = 0, .spk_q = 0.707,
    .mic_noise = 0, .mic_dc = 0,
    .drop_t = -1, .drop_n = 1,
    .verbose = 0, .dump = NULL, .wav = NULL, .ftrace_t0 = -1e9, .ftrace_n = 0, .spec = 1,
    .emit_taps = 0, .emit_psd = 0, .psd_fmax = 4000.0,
};

#define OPT_D(name) if (strcmp(k, #name) == 0) { O.name = atof(v); return 1; }
#define OPT_I(name) if (strcmp(k, #name) == 0) { O.name = atoi(v); return 1; }
#define OPT_S(name) if (strcmp(k, #name) == 0) { O.name = v; return 1; }
static int set_opt(const char *k, const char *v)
{
    OPT_D(secs) OPT_D(win) OPT_D(trace_dt)
    OPT_D(tone_hz) OPT_D(tone_amp) OPT_D(tone2_hz) OPT_D(tone2_amp)
    OPT_D(h2) OPT_D(h3) OPT_D(bb_amp) OPT_D(nb_bw) OPT_D(fm_dev) OPT_D(fm_rate)
    OPT_D(drift) OPT_D(am_depth) OPT_D(am_rate) OPT_D(dist_start) OPT_I(legacy)
    OPT_D(delay) OPT_D(path_gain) OPT_D(chg_t) OPT_D(chg_gain) OPT_D(chg_delay) OPT_D(chg_ramp)
    OPT_D(rev_rt60) OPT_D(rev_level) OPT_I(rev_len) OPT_I(rev_seed)
    OPT_D(spk_a2) OPT_D(spk_a3) OPT_D(spk_sat) OPT_D(spk_f0) OPT_D(spk_q)
    OPT_D(mic_noise) OPT_D(mic_dc)
    OPT_D(drop_t) OPT_I(drop_n)
    OPT_I(verbose) OPT_S(dump) OPT_S(wav) OPT_D(ftrace_t0) OPT_I(ftrace_n) OPT_I(spec)
    OPT_I(emit_taps) OPT_I(emit_psd) OPT_D(psd_fmax)
    return 0;
}

/* ======================================================================== */
/*  HELPERS                                                                 */
/* ======================================================================== */
#define L_SIM_TAPS 3
static const float L_sim_path[L_SIM_TAPS] = { 0.6f, 0.3f, 0.1f };

static uint32_t L_rs = 12345;   /* same LCG as Test/sim.c */
static float L_urand(void) { L_rs = L_rs * 1664525u + 1013904223u; return ((float)(L_rs >> 8) / 8388608.0f) - 1.0f; }

static uint64_t L_g = 0x9E3779B97F4A7C15ull;   /* separate generator (xorshift64*) for the extra effects */
static double L_u01(void) {
    L_g ^= L_g >> 12; L_g ^= L_g << 25; L_g ^= L_g >> 27;
    return (double)((L_g * 0x2545F4914F6CDD1Dull) >> 11) / 9007199254740992.0;
}
static double L_gauss(void) {
    double u1 = L_u01(), u2 = L_u01();
    if (u1 < 1e-300) u1 = 1e-300;
    return sqrt(-2.0 * log(u1)) * cos(6.283185307179586 * u2);
}

/* Goertzel: amplitude (peak) at frequency f in x[0..n) */
static double goertzel_amp(const float *x, uint32_t n, double f)
{
    double w = 6.283185307179586 * f / (double)SAMPLING_RATE;
    double c = 2.0 * cos(w), s0 = 0, s1 = 0, s2 = 0;
    for (uint32_t i = 0; i < n; i++) {
        /* Hann window: reduces leakage */
        double h = 0.5 - 0.5 * cos(6.283185307179586 * (double)i / (double)(n - 1));
        s0 = h * (double)x[i] + c * s1 - s2; s2 = s1; s1 = s0;
    }
    double re = s1 - s2 * cos(w), im = s2 * sin(w);
    return 2.0 * sqrt(re * re + im * im) / (0.5 * (double)n);
}

/* In-place radix-2 FFT (n is a power of two) */
static void fft_c(double *re, double *im, int n)
{
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { double t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= n; len <<= 1) {
        double ang = -6.283185307179586 / len, wr = cos(ang), wi = sin(ang);
        for (int i = 0; i < n; i += len) {
            double cr = 1, ci = 0;
            for (int k = 0; k < len / 2; k++) {
                double ur = re[i + k], ui = im[i + k];
                double vr = re[i + k + len / 2] * cr - im[i + k + len / 2] * ci;
                double vi = re[i + k + len / 2] * ci + im[i + k + len / 2] * cr;
                re[i + k] = ur + vr; im[i + k] = ui + vi;
                re[i + k + len / 2] = ur - vr; im[i + k + len / 2] = ui - vi;
                double t = cr * wr - ci * wi; ci = cr * wi + ci * wr; cr = t;
            }
        }
    }
}

/* Welch power spectrum (Hann, 50% overlap), dB re full-scale sine. out[0..nfft/2] */
static void welch_db(const float *x, uint32_t n, int nfft, double *out)
{
    double *re = malloc(sizeof(double) * nfft), *im = malloc(sizeof(double) * nfft);
    double *acc = calloc(nfft / 2 + 1, sizeof(double));
    int segs = 0; double wsum = 0;
    for (int i = 0; i < nfft; i++) { double h = 0.5 - 0.5 * cos(6.283185307179586 * i / nfft); wsum += h; }
    for (uint32_t st = 0; st + (uint32_t)nfft <= n; st += (uint32_t)nfft / 2) {
        for (int i = 0; i < nfft; i++) {
            double h = 0.5 - 0.5 * cos(6.283185307179586 * i / nfft);
            re[i] = h * (double)x[st + i]; im[i] = 0;
        }
        fft_c(re, im, nfft);
        for (int k = 0; k <= nfft / 2; k++) acc[k] += re[k] * re[k] + im[k] * im[k];
        segs++;
    }
    for (int k = 0; k <= nfft / 2; k++) {
        /* amplitude: 2|X|/sum(w)  ->  full-scale sine = 0 dB */
        double a2 = segs ? (4.0 * acc[k] / segs) / (wsum * wsum) : 0;
        out[k] = 10.0 * log10(a2 + 1e-20);
    }
    free(re); free(im); free(acc);
}

static void jarr(const char *name, const double *a, int n, int last)
{
    fprintf(stdout, "\"%s\":[", name);
    for (int i = 0; i < n; i++) {
        if (isfinite(a[i])) fprintf(stdout, "%s%.6g", i ? "," : "", a[i]);
        else                fprintf(stdout, "%snull", i ? "," : "");
    }
    fprintf(stdout, "]%s", last ? "" : ",");
}
static void jnum(const char *name, double v, int last)
{
    if (isfinite(v)) fprintf(stdout, "\"%s\":%.9g%s", name, v, last ? "" : ",");
    else             fprintf(stdout, "\"%s\":null%s", name, last ? "" : ",");
}

/* ======================================================================== */
/*  MAIN PROGRAM                                                            */
/* ======================================================================== */
int main(int argc, char **argv)
{
    /* "P.<name>=<value>": run-time engine parameters */
    const char *pk[64]; double pv[64]; int pn = 0;
    for (int i = 1; i < argc; i++) {
        char *eq = strchr(argv[i], '=');
        if (!eq) { fprintf(stderr, "invalid option: %s\n", argv[i]); return 2; }
        *eq = 0;
        if (argv[i][0] == 'P' && argv[i][1] == '.') {
#ifdef PANEL_CORE
            if (pn < 64) { pk[pn] = argv[i] + 2; pv[pn] = atof(eq + 1); pn++; }
            continue;
#else
            fprintf(stderr, "P.* options are only valid in a PANEL_CORE build\n"); return 2;
#endif
        }
        if (!set_opt(argv[i], eq + 1)) { fprintf(stderr, "unknown option: %s\n", argv[i]); return 2; }
    }
    L_verbose = O.verbose;
    (void)pk; (void)pv; (void)pn;

    /* legacy=1 is bit-compatible only in scenarios that Test/sim.c supports */
    int pure_legacy = O.legacy && O.nb_bw == 0 && O.fm_dev == 0 && O.drift == 0 &&
                      O.am_depth == 0 && O.tone2_amp == 0 && O.h2 == 0 && O.h3 == 0 &&
                      O.dist_start == 0;

    uint32_t total_blocks = (O.secs > 0) ? (uint32_t)(O.secs * SAMPLING_RATE / NUM_SAMPLES + 0.5) : 15000u;
    uint32_t total = total_blocks * NUM_SAMPLES;

    /* Initialise the engine here: its parameters determine anc_start. */
    ANC_DSP_Init();
    ANC_Core_Init();
#ifdef PANEL_CORE
    {
        int bad = 0;
        for (int i = 0; i < pn; i++) {
            int idx = ANC_Param_Find(pk[i]);
            int r = (idx < 0) ? ANC_PERR_UNKNOWN : ANC_Param_Set(idx, (float)pv[i]);
            if (r != ANC_PERR_OK) {
                const anc_param_desc_t *d = ANC_Param_Desc(idx);
                if (r == ANC_PERR_UNKNOWN) fprintf(stderr, "ERR UNKNOWN %s\n", pk[i]);
                else fprintf(stderr, "ERR RANGE %s %g %g\n", pk[i], d ? (double)d->min : 0.0, d ? (double)d->max : 0.0);
                bad = 1;
            }
        }
        if (bad) return 4;
        /* Same order as on the firmware: output on, then START (warm-up -> calibration -> ANC) */
        ANC_Output_Enable(1);
        if (ANC_Start(ANC_SRC_MIC) != 0) { fprintf(stderr, "START rejected\n"); return 5; }
    }
#endif
    uint32_t anc_start = (uint32_t)C_WARMUP + (uint32_t)C_CALIB;

    float *d_sig = calloc(total + 1024, sizeof(float));
    float *spk   = calloc(total + 1024, sizeof(float));   /* leaving the DAC */
    float *spv   = calloc(total + 1024, sizeof(float));   /* after the loudspeaker model */
    float *mic   = calloc(total + 1024, sizeof(float));
    if (!d_sig || !spk || !spv || !mic) { fprintf(stderr, "out of memory\n"); return 3; }

    /* --- reverb tail --- */
    float *rev = NULL; int rev_n = 0;
    if (O.rev_rt60 > 0 && O.rev_level > 0) {
        rev_n = O.rev_len; if (rev_n > 16384) rev_n = 16384;
        rev = calloc(rev_n, sizeof(float));
        L_g = 0x9E3779B97F4A7C15ull ^ ((uint64_t)O.rev_seed * 0x100000001B3ull);
        for (int w = 0; w < 8; w++) L_u01();
        double e = 0, direct = 0;
        for (int j = 0; j < L_SIM_TAPS; j++) direct += (double)L_sim_path[j] * L_sim_path[j];
        for (int j = L_SIM_TAPS; j < rev_n; j++) {
            double env = exp(-6.9078 * (double)j / (O.rev_rt60 * SAMPLING_RATE));   /* -60 dB @ RT60 */
            rev[j] = (float)(L_gauss() * env); e += (double)rev[j] * rev[j];
        }
        double sc = sqrt(O.rev_level * direct / (e + 1e-30));
        for (int j = 0; j < rev_n; j++) rev[j] *= (float)sc;
    }
    L_g = 0xD1B54A32D192ED03ull;

    /* --- loudspeaker high-pass (RBJ biquad) --- */
    double hb0 = 1, hb1 = 0, hb2 = 0, ha1 = 0, ha2 = 0, hz1 = 0, hz2 = 0;
    if (O.spk_f0 > 0) {
        double w0 = 6.283185307179586 * O.spk_f0 / SAMPLING_RATE, al = sin(w0) / (2.0 * O.spk_q), cs = cos(w0);
        double a0 = 1 + al;
        hb0 = (1 + cs) / 2 / a0; hb1 = -(1 + cs) / a0; hb2 = (1 + cs) / 2 / a0;
        ha1 = -2 * cs / a0; ha2 = (1 - al) / a0;
    }

    /* --- narrowband noise resonator --- */
    double nb_r = 0, nb_c = 0, nb_y1 = 0, nb_y2 = 0, nb_scale = 1;
    if (O.nb_bw > 0) {
        nb_r = exp(-3.141592653589793 * O.nb_bw / SAMPLING_RATE);
        nb_c = 2.0 * nb_r * cos(6.283185307179586 * O.tone_hz / SAMPLING_RATE);
        /* measure the output variance and scale (dry run) */
        double y1 = 0, y2 = 0, acc = 0; uint64_t gs = L_g; int NN = 400000;
        for (int i = 0; i < NN; i++) { double y = L_gauss() + nb_c * y1 - nb_r * nb_r * y2; y2 = y1; y1 = y; if (i > 100000) acc += y * y; }
        nb_scale = (O.tone_amp / sqrt(2.0)) / sqrt(acc / (NN - 100001));
        L_g = gs ^ 0xABCDEF;
    }

    static int32_t txbuf[I2S_BUFFER_SIZE];

    /* --- trace --- */
    uint32_t tr_step = (uint32_t)(O.trace_dt * SAMPLING_RATE / NUM_SAMPLES + 0.5); if (tr_step < 1) tr_step = 1;
    int tr_cap = (int)(total_blocks / tr_step) + 4, tr_n = 0;
    double *tr_t = calloc(tr_cap, sizeof(double)), *tr_mic = calloc(tr_cap, sizeof(double)),
           *tr_d = calloc(tr_cap, sizeof(double)), *tr_spk = calloc(tr_cap, sizeof(double)),
           *tr_wn = calloc(tr_cap, sizeof(double)), *tr_wmax = calloc(tr_cap, sizeof(double)),
           *tr_xp = calloc(tr_cap, sizeof(double)), *tr_clip = calloc(tr_cap, sizeof(double));
    double a_mic = 0, a_d = 0, a_spk = 0; uint32_t a_clip = 0, a_cnt = 0;

    /* --- fine trace (per block) --- */
    int ft_cap = O.ftrace_n > 0 ? O.ftrace_n : 0, ft_n = 0;
    double *ft_t = calloc(ft_cap + 1, sizeof(double)), *ft_xp = calloc(ft_cap + 1, sizeof(double)),
           *ft_wn = calloc(ft_cap + 1, sizeof(double)), *ft_wmax = calloc(ft_cap + 1, sizeof(double)),
           *ft_mu = calloc(ft_cap + 1, sizeof(double)), *ft_mic = calloc(ft_cap + 1, sizeof(double)),
           *ft_spk = calloc(ft_cap + 1, sizeof(double));
    long ft_first = (O.ftrace_n > 0) ? (long)((anc_start + O.ftrace_t0 * SAMPLING_RATE) / NUM_SAMPLES) : -1;

    double ph = 0, ph2 = 0;           /* double-precision phase accumulators */
    double spk_peak = 0;
    int    nan_flag = 0;
    uint32_t drop_blk = (O.drop_t >= 0) ? (uint32_t)(O.drop_t * SAMPLING_RATE / NUM_SAMPLES) : 0xFFFFFFFFu;
    uint32_t dropped = 0;
    double calib_energy_snap = 0; uint32_t calib_peak_snap = 0; int calib_done = 0;

    for (uint32_t b = 0; b < total_blocks; b++)
    {
        uint32_t base = b * NUM_SAMPLES;

        /* 1) microphone signal */
        for (uint32_t i = 0; i < NUM_SAMPLES; i++) {
            uint32_t n = base + i;
            double t = (double)n / SAMPLING_RATE;
            float d;
            if (pure_legacy) {
                d = (float)O.tone_amp * sinf(2.0f * PI * (float)O.tone_hz * (float)n / (float)SAMPLING_RATE)
                  + (float)O.bb_amp * L_urand();
            } else {
                double f = O.tone_hz;
                if (O.fm_dev != 0) f += O.fm_dev * sin(6.283185307179586 * O.fm_rate * t);
                if (O.drift != 0 && n > anc_start) f += O.drift * (double)(n - anc_start) / SAMPLING_RATE;
                ph  += 6.283185307179586 * f / SAMPLING_RATE;       if (ph  > 6.283185307179586e3) ph  -= 6.283185307179586e3;
                ph2 += 6.283185307179586 * O.tone2_hz / SAMPLING_RATE; if (ph2 > 6.283185307179586e3) ph2 -= 6.283185307179586e3;
                double am = 1.0 + O.am_depth * sin(6.283185307179586 * O.am_rate * t);
                double v;
                if (O.nb_bw > 0) {
                    double y = L_gauss() + nb_c * nb_y1 - nb_r * nb_r * nb_y2; nb_y2 = nb_y1; nb_y1 = y;
                    v = nb_scale * y;
                } else {
                    v = O.tone_amp * (sin(ph) + O.h2 * sin(2 * ph + 0.7) + O.h3 * sin(3 * ph + 1.9));
                }
                v = am * v + O.tone2_amp * sin(ph2);
                if (t < O.dist_start) v = 0;
                d = (float)(v + O.bb_amp * (double)L_urand());
            }
            d_sig[n] = d;

            /* secondary path: time-varying gain + fractional delay */
            double g = O.path_gain, xdel = 0;
            if (O.chg_t >= 0 && t >= O.chg_t) {
                double a = (O.chg_ramp > 0) ? fmin(1.0, (t - O.chg_t) / O.chg_ramp) : 1.0;
                g   *= 1.0 + a * (O.chg_gain - 1.0);
                xdel = a * O.chg_delay;
            }
            double dl = O.delay + xdel;
            float s = 0.0f;
            if (dl == floor(dl) && !rev) {
                /* integer delay: same operation order as Test/sim.c */
                long D = (long)dl;
                for (int j = 0; j < L_SIM_TAPS; j++) {
                    long idx = (long)n - D - j;
                    if (idx >= 0) s += L_sim_path[j] * spv[idx];
                }
                if (g != 1.0) s = (float)(g * (double)s);
            } else {
                long D = (long)floor(dl); double fr = dl - (double)D;
                /* 4-point Lagrange fractional delay */
                double c0 = -fr * (fr - 1) * (fr - 2) / 6.0, c1 = (fr + 1) * (fr - 1) * (fr - 2) / 2.0,
                       c2 = -(fr + 1) * fr * (fr - 2) / 2.0, c3 = (fr + 1) * fr * (fr - 1) / 6.0;
                double acc = 0;
                int nt = rev ? rev_n : L_SIM_TAPS;
                for (int j = 0; j < nt; j++) {
                    double hj = (j < L_SIM_TAPS ? (double)L_sim_path[j] : 0.0) + (rev ? (double)rev[j] : 0.0);
                    if (hj == 0.0) continue;
                    long idx = (long)n - D - j;   /* fr=0 -> spv[idx] */
                    if (idx - 2 < 0) continue;
                    double v = (fr == 0.0) ? (double)spv[idx]
                             : c0 * spv[idx + 1] + c1 * spv[idx] + c2 * spv[idx - 1] + c3 * spv[idx - 2];
                    acc += hj * v;
                }
                s = (float)(g * acc);
            }

            float m = d + s;
            if (O.mic_noise > 0) m += (float)(O.mic_noise * L_gauss());
            if (O.mic_dc != 0)   m += (float)O.mic_dc;
            mic[n] = m;
            if (!isfinite(m)) nan_flag = 1;

            int32_t raw = (int32_t)(mic[n] * 8388607.0f);
            if (raw >  8388607) raw =  8388607;
            if (raw < -8388608) raw = -8388608;
            i2s_rx_buffer[i * 2]     = (int32_t)((uint32_t)raw << 8);
            i2s_rx_buffer[i * 2 + 1] = (int32_t)((uint32_t)raw << 8);
        }

        /* 2) engine (except when a block is dropped) */
        int skip = (b >= drop_blk && b < drop_blk + (uint32_t)O.drop_n);
        if (!skip) {
            active_buffer = i2s_rx_buffer;
            process_audio_block();
        } else { dropped++; dropped_block_count++; }   /* the RX callback in main.c counts it too */
        L_sample_clock += NUM_SAMPLES;
        ANC_Cycle_Handler();

        if (!calib_done && (anc_state == ANC_STATE_RUNNING || (anc_state == ANC_STATE_FAILED && base >= anc_start))) {
            calib_done = 1; calib_energy_snap = calib_energy; calib_peak_snap = calib_peak_i;
            if (O.dump) {
                char fn[512]; FILE *f;
                snprintf(fn, sizeof fn, "%s_s.f32", O.dump);
                if ((f = fopen(fn, "wb"))) { fwrite(sec_path_coeffs, sizeof(float), C_SEC_LEN, f); fclose(f); }
            }
        }

        /* 3) DAC output -> loudspeaker model */
        ANC_Fill_TX_Half(txbuf);
        for (uint32_t i = 0; i < NUM_SAMPLES; i++) {
            float y = (float)(txbuf[i * 2] >> 8) * INV_MAX_24BIT;
            spk[base + i] = y;
            double v = y;
            if (O.spk_a2 != 0 || O.spk_a3 != 0) v = v + O.spk_a2 * v * v + O.spk_a3 * v * v * v;
            if (O.spk_sat > 0) v = O.spk_sat * tanh(v / O.spk_sat);
            if (O.spk_f0 > 0) {
                double o = hb0 * v + hz1; hz1 = hb1 * v - ha1 * o + hz2; hz2 = hb2 * v - ha2 * o; v = o;
            }
            spv[base + i] = (float)v;
            if (base + i >= anc_start + 4 * NUM_SAMPLES + (uint32_t)O.delay && fabs(y) > spk_peak) spk_peak = fabs(y);
        }

        /* 4) traces */
        for (uint32_t n = base; n < base + NUM_SAMPLES; n++) {
            a_mic += (double)mic[n] * mic[n]; a_d += (double)d_sig[n] * d_sig[n]; a_spk += (double)spk[n] * spk[n];
            if (fabsf(spk[n]) >= 0.999f * C_OUT_LIMIT) a_clip++;
            a_cnt++;
        }
        double wn = 0, wmax = 0;
        for (int k = 0; k < C_ANC_LEN; k++) { double w = anc_coeffs[k]; wn += w * w; if (fabs(w) > wmax) wmax = fabs(w); }
        if (!isfinite(wn)) nan_flag = 1;

        if ((b + 1) % tr_step == 0 && tr_n < tr_cap) {
            tr_t[tr_n] = (double)(base + NUM_SAMPLES) / SAMPLING_RATE;
            tr_mic[tr_n] = sqrt(a_mic / a_cnt); tr_d[tr_n] = sqrt(a_d / a_cnt); tr_spk[tr_n] = sqrt(a_spk / a_cnt);
            tr_wn[tr_n] = wn; tr_wmax[tr_n] = wmax; tr_xp[tr_n] = xp_power; tr_clip[tr_n] = (double)a_clip / a_cnt;
            tr_n++; a_mic = a_d = a_spk = 0; a_clip = 0; a_cnt = 0;
        }
        if (ft_first >= 0 && (long)b >= ft_first && ft_n < ft_cap) {
            double em = 0, es = 0;
            for (uint32_t n = base; n < base + NUM_SAMPLES; n++) { em += (double)mic[n] * mic[n]; es += (double)spk[n] * spk[n]; }
            ft_t[ft_n] = ((double)(base + NUM_SAMPLES) - (double)anc_start) / SAMPLING_RATE;
            ft_xp[ft_n] = xp_power; ft_wn[ft_n] = wn; ft_wmax[ft_n] = wmax;
            ft_mu[ft_n] = (double)C_STEP / ((double)anc_norm_len * (double)xp_power + (double)C_EPS);
            ft_mic[ft_n] = sqrt(em / NUM_SAMPLES); ft_spk[ft_n] = sqrt(es / NUM_SAMPLES);
            ft_n++;
        }
    }

    /* ---- RESULT ---- */
    uint32_t w = (uint32_t)(O.win * SAMPLING_RATE); if (w > total) w = total;
    uint32_t st = total - w;
    double e_mic = 0, e_d = 0, e_spk = 0; uint32_t clipc = 0;
    for (uint32_t n = st; n < total; n++) {
        e_mic += (double)mic[n] * mic[n]; e_d += (double)d_sig[n] * d_sig[n]; e_spk += (double)spk[n] * spk[n];
        if (fabsf(spk[n]) >= 0.999f * C_OUT_LIMIT) clipc++;
    }
    double supp = 10.0 * log10(e_d / (e_mic + 1e-20));

    /* Worst moment of the ANC phase: mic/d (dB), and the convergence time */
    double peak_gain_db = -300, t_conv = NAN, t_last_bad = -1;
    double t_anc = (double)anc_start / SAMPLING_RATE;
    for (int i = 0; i < tr_n; i++) {
        if (tr_t[i] <= t_anc + O.trace_dt) continue;   /* first slice: tail of the calibration noise */
        double r = 20.0 * log10((tr_mic[i] + 1e-12) / (tr_d[i] + 1e-12));
        if (r > peak_gain_db) peak_gain_db = r;
        if (r > -10.0) t_last_bad = tr_t[i];
    }
    if (tr_n > 0 && t_last_bad < tr_t[tr_n - 1]) t_conv = (t_last_bad < 0 ? 0.0 : t_last_bad - t_anc + O.trace_dt);

    double wn = 0, wmax = 0;
    for (int k = 0; k < C_ANC_LEN; k++) { double x = anc_coeffs[k]; wn += x * x; if (fabs(x) > wmax) wmax = fabs(x); }

    if (O.dump) {
        char fn[512]; FILE *f;
        snprintf(fn, sizeof fn, "%s_w.f32", O.dump);
        if ((f = fopen(fn, "wb"))) { fwrite(anc_coeffs, sizeof(float), C_ANC_LEN, f); fclose(f); }
        snprintf(fn, sizeof fn, "%s_sfinal.f32", O.dump);
        if ((f = fopen(fn, "wb"))) { fwrite(sec_path_coeffs, sizeof(float), C_SEC_LEN, f); fclose(f); }
    }
    if (O.wav) {
        char fn[512]; FILE *f;
        snprintf(fn, sizeof fn, "%s_mic.f32", O.wav); if ((f = fopen(fn, "wb"))) { fwrite(mic, sizeof(float), total, f); fclose(f); }
        snprintf(fn, sizeof fn, "%s_d.f32", O.wav);   if ((f = fopen(fn, "wb"))) { fwrite(d_sig, sizeof(float), total, f); fclose(f); }
        snprintf(fn, sizeof fn, "%s_spk.f32", O.wav); if ((f = fopen(fn, "wb"))) { fwrite(spk, sizeof(float), total, f); fclose(f); }
    }

    fprintf(stdout, "{");
    /* configuration echo */
    jnum("fs", SAMPLING_RATE, 0); jnum("num_samples", NUM_SAMPLES, 0);
    jnum("anc_filter_length", C_ANC_LEN, 0); jnum("sec_path_length", C_SEC_LEN, 0);
    jnum("anc_step_size", C_STEP, 0); jnum("anc_leakage", C_LEAK, 0);
    jnum("anc_coeff_clamp", C_CLAMP, 0); jnum("anc_output_limit", C_OUT_LIMIT, 0);
    jnum("anc_soft_start", C_SOFT, 0); jnum("sec_path_step", C_SECSTEP, 0);
    jnum("calib_noise_vol", C_CALVOL, 0); jnum("calib_duration", C_CALIB, 0);
    jnum("calib_gear_decay", C_GEAR, 0); jnum("power_beta", C_BETA, 0);
    jnum("power_eps", C_EPS, 0); jnum("mic_gain", C_MICGAIN, 0);
    jnum("warmup_samples", C_WARMUP, 0); jnum("tx_fifo_prefill", TX_FIFO_PREFILL, 0);
    /* scenario */
    jnum("tone_hz", O.tone_hz, 0); jnum("delay", O.delay, 0); jnum("total_s", (double)total / SAMPLING_RATE, 0);
    jnum("t_anc", t_anc, 0);
    /* calibration */
    jnum("state", anc_state, 0);
#ifdef ANC_FAIL_NONE
    jnum("fail_reason", fail_reason, 0);
#endif
    jnum("s_energy", calib_energy_snap, 0); jnum("peak_tap", calib_peak_snap, 0);
    jnum("norm_len", anc_norm_len, 0);
    /* result */
    jnum("d_db", 10.0 * log10(e_d / w + 1e-20), 0);
    jnum("mic_db", 10.0 * log10(e_mic / w + 1e-20), 0);
    jnum("supp_db", supp, 0);
    jnum("spk_rms", sqrt(e_spk / w), 0); jnum("spk_peak", spk_peak, 0);
    jnum("clip_frac", (double)clipc / w, 0);
    jnum("w_norm2", wn, 0); jnum("w_maxabs", wmax, 0);
    jnum("peak_gain_db", peak_gain_db, 0); jnum("t_conv", t_conv, 0);
    jnum("nan", nan_flag, 0);
    jnum("dropped", dropped, 0); jnum("core_drop", dropped_block_count, 0); jnum("core_ur", tx_underrun_count, 0);
    if (O.spec) {
        double ad = goertzel_amp(d_sig + st, w, O.tone_hz), am = goertzel_amp(mic + st, w, O.tone_hz);
        jnum("tone_d_amp", ad, 0); jnum("tone_mic_amp", am, 0);
        jnum("tone_supp_db", 20.0 * log10((ad + 1e-15) / (am + 1e-15)), 0);
        /* power outside the tone (broadband): total - tone */
        double pd_bb = e_d / w - 0.5 * ad * ad, pm_bb = e_mic / w - 0.5 * am * am;
        if (pd_bb < 1e-20) pd_bb = 1e-20;
        if (pm_bb < 1e-20) pm_bb = 1e-20;
        jnum("bb_change_db", 10.0 * log10(pm_bb / pd_bb), 0);
        if (O.tone2_amp > 0) {
            double ad2 = goertzel_amp(d_sig + st, w, O.tone2_hz), am2 = goertzel_amp(mic + st, w, O.tone2_hz);
            jnum("tone2_supp_db", 20.0 * log10((ad2 + 1e-15) / (am2 + 1e-15)), 0);
        }
    }
    if (O.emit_taps) {
        double *tw = malloc(sizeof(double) * C_ANC_LEN), *ts = malloc(sizeof(double) * C_SEC_LEN);
        for (int k = 0; k < C_ANC_LEN; k++) tw[k] = anc_coeffs[k];
        for (int k = 0; k < C_SEC_LEN; k++) ts[k] = sec_path_coeffs[k];
        jarr("w", tw, C_ANC_LEN, 0); jarr("s_hat", ts, C_SEC_LEN, 0);
        free(tw); free(ts);
    }
    if (O.emit_psd && w >= 8192) {
        int nfft = 4096, nb = (int)(O.psd_fmax / ((double)SAMPLING_RATE / nfft)) + 1;
        if (nb > nfft / 2 + 1) nb = nfft / 2 + 1;
        double *pd = malloc(sizeof(double) * (nfft / 2 + 1)), *pm = malloc(sizeof(double) * (nfft / 2 + 1));
        double *pf = malloc(sizeof(double) * (nfft / 2 + 1));
        welch_db(d_sig + st, w, nfft, pd); welch_db(mic + st, w, nfft, pm);
        for (int k = 0; k < nb; k++) pf[k] = (double)k * SAMPLING_RATE / nfft;
        jarr("psd_f", pf, nb, 0); jarr("psd_d", pd, nb, 0); jarr("psd_mic", pm, nb, 0);
        free(pd); free(pm); free(pf);
    }
    if (ft_n > 0) {
        jarr("ft_t", ft_t, ft_n, 0); jarr("ft_xp", ft_xp, ft_n, 0); jarr("ft_wn", ft_wn, ft_n, 0);
        jarr("ft_wmax", ft_wmax, ft_n, 0); jarr("ft_mu", ft_mu, ft_n, 0);
        jarr("ft_mic", ft_mic, ft_n, 0); jarr("ft_spk", ft_spk, ft_n, 0);
    }
    jarr("tr_t", tr_t, tr_n, 0); jarr("tr_mic", tr_mic, tr_n, 0); jarr("tr_d", tr_d, tr_n, 0);
    jarr("tr_spk", tr_spk, tr_n, 0); jarr("tr_wn", tr_wn, tr_n, 0); jarr("tr_wmax", tr_wmax, tr_n, 0);
    jarr("tr_xp", tr_xp, tr_n, 0); jarr("tr_clip", tr_clip, tr_n, 1);
    fprintf(stdout, "}\n");
    return 0;
}
