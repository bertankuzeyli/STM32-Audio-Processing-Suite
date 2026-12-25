/*
 * anc_core.h
 * Description: main ANC engine (feedback ANC / IMC + state machine), runtime
 * parameter table, start/stop/mute control, telemetry and I/O hooks.
 */

#ifndef ANC_CORE_H_
#define ANC_CORE_H_

#include "anc_config.h"     // settings
#include "anc_dsp_utils.h"  // helpers

// --- SHARED BUFFERS (used by the DMAs in main.c) ---
extern int32_t i2s_rx_buffer[I2S_BUFFER_SIZE];
extern int32_t i2s_tx_buffer[I2S_BUFFER_SIZE];
extern volatile int32_t* volatile active_buffer;

// --- DIAGNOSTIC COUNTERS (updated from the main.c callbacks) ---
extern volatile uint32_t dropped_block_count;  // main loop was late -> block dropped
extern volatile uint32_t tx_underrun_count;    // TX FIFO ran empty -> silence sent

// --- FILTERS (for the DUMP command) ---
extern float32_t sec_path_coeffs[SEC_PATH_MAX];
extern float32_t anc_coeffs[ANC_FILTER_MAX];

// --- FUNCTION PROTOTYPES ---
void ANC_Core_Init(void);
void ANC_Cycle_Handler(void);
void process_audio_block(void);

// Called from the TX DMA callbacks: fills half a buffer from the FIFO.
void ANC_Fill_TX_Half(int32_t* dest);


// ==========================================================================
//  RUNTIME PARAMETERS
// ==========================================================================
typedef struct {
    // --- live: effective from the next block ---
    float32_t anc_step;      // ANC_STEP_SIZE     normalised NLMS step
    float32_t anc_leak;      // ANC_LEAKAGE       leakage factor
    float32_t coeff_clamp;   // ANC_COEFF_CLAMP   coefficient safety clamp
    float32_t out_limit;     // ANC_OUTPUT_LIMIT  loudspeaker amplitude limit
    float32_t power_beta;    // POWER_BETA        power-estimate smoothing
    float32_t power_eps;     // POWER_EPS         division guard
    // --- restart: effective from the next START ---
    float32_t mic_gain;      // MIC_SOFTWARE_GAIN
    float32_t sec_step;      // SEC_PATH_STEP     calibration step
    float32_t calib_vol;     // CALIB_NOISE_VOL   calibration noise level
    float32_t gear_decay;    // CALIB_GEAR_DECAY
    float32_t sec_min_e;     // SEC_PATH_MIN_ENERGY
    uint32_t  anc_len;       // ANC_FILTER_LENGTH
    uint32_t  sec_len;       // SEC_PATH_LENGTH
    uint32_t  soft_start;    // ANC_SOFT_START    (samples)
    uint32_t  warmup;        // WARMUP_SAMPLES    (samples)
    uint32_t  calib_dur;     // CALIB_DURATION    (samples)
    uint32_t  holdoff;       // ANC_ADAPT_HOLDOFF adaptation hold-off (samples)
    // --- on-chip virtual loop (SELFTEST) scenario ---
    float32_t st_hz;         // tone frequency
    float32_t st_amp;        // tone amplitude
    float32_t st_noise;      // broadband floor
    uint32_t  st_delay;      // acoustic delay (samples); the TX FIFO is added on top
} anc_params_t;

#define ANC_PT_FLOAT    0
#define ANC_PT_UINT     1
#define ANC_PF_LIVE     0x01   // applied immediately
#define ANC_PF_RESTART  0x02   // applied on START

typedef struct {
    const char* name;
    uint8_t     type;
    uint8_t     flags;
    uint16_t    offset;
    float32_t   min, max, def;
} anc_param_desc_t;

#define ANC_PERR_OK       0
#define ANC_PERR_UNKNOWN  (-1)
#define ANC_PERR_RANGE    (-2)
#define ANC_PERR_NAN      (-3)

void   ANC_Params_Defaults(void);
int    ANC_Param_Count(void);
const anc_param_desc_t* ANC_Param_Desc(int idx);
int    ANC_Param_Find(const char* name);
int    ANC_Param_Set(int idx, float32_t value);   // ANC_PERR_*
float32_t ANC_Param_Get(int idx);                 // staged value
float32_t ANC_Param_GetActive(int idx);           // value the engine is using now


// ==========================================================================
//  CONTROL
// ==========================================================================
// Read in the ISR: while 0, only zeros are written to the DAC.
extern volatile uint8_t anc_output_enabled;

void ANC_Output_Enable(uint8_t on);
// Starts the warm-up -> calibration -> ANC sequence from the beginning.
// With src = ANC_SRC_MIC the output must be on; otherwise returns -1.
int  ANC_Start(uint8_t src);
void ANC_Stop(void);
// Safe in interrupt context: mutes the output at once and stops the engine.
void ANC_Emergency_Mute(void);


// ==========================================================================
//  STATUS / TELEMETRY
// ==========================================================================
typedef struct {
    uint8_t   state;          // ANC_STATE_*
    uint8_t   armed;          // is the engine running
    uint8_t   out_enabled;
    uint8_t   src;
    uint32_t  samples;        // samples processed since START
    uint32_t  run_samples;    // samples processed in RUNNING
    float32_t mic_db;         // microphone level (after gain, dBFS, last interval)
    float32_t mic_peak;       // raw input peak (0..1, last interval)
    uint32_t  in_clip;        // input samples at full scale (last interval)
    float32_t err_db;         // RUNNING: power of the error e(n)
    float32_t dist_db;        // RUNNING: power of the disturbance estimate x_hat(n)
    float32_t supp_db;        // dist_db - err_db (an ESTIMATE of the attenuation)
    uint32_t  out_clip;       // samples that hit the output limit (last interval)
    float32_t out_peak;       // output peak (last interval)
    float32_t out_limit_now;  // limit in effect, incl. soft start
    float32_t w_norm2;        // ||W||^2
    float32_t w_maxabs;       // max |W[k]|
    float32_t xp_power;       // x' power estimate
    float32_t norm_len;
    float32_t s_energy;       // ||S_hat||^2
    uint32_t  s_peak;         // peak tap
    uint8_t   s_valid;        // 0 none, 1 learning, 2 valid, 3 failed, 4 peak at window end
    uint8_t   fail_reason;    // ANC_FAIL_*; 0 unless FAILED
    uint32_t  cyc_last;       // processing time of the last block (cycles)
    uint32_t  cyc_max[5];     // longest block per state (cycles)
    uint32_t  drop, underrun;
    uint32_t  fifo_depth;     // current TX FIFO depth
    uint32_t  fifo_min, fifo_max;
} anc_status_t;

// If reset_interval != 0 the interval counters (energy, clipping, peak) are cleared.
void ANC_Get_Status(anc_status_t* st, int reset_interval);
const char* ANC_Fail_Reason_Text(uint8_t r);
void ANC_Reset_Stats(void);   // cyc_max, fifo_min/max


// ==========================================================================
//  HOOKS (weak; overridden only by anc_selftest.c in the firmware)
// ==========================================================================
// Returns the input block to process. Default: returns rx unchanged.
int32_t* ANC_Input_Hook(int32_t* rx, uint8_t src);
// Receives the block produced by the engine (going to the FIFO). Default: no-op.
void     ANC_Output_Hook(const float32_t* out, uint32_t n, uint8_t src);
// Called from ANC_Start. Default: no-op.
void     ANC_Start_Hook(uint8_t src);

#endif /* ANC_CORE_H_ */
