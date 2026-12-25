/*
 * anc_dsp_utils.h
 * Description: helper DSP functions (conversion, normalisation, ...)
 */

#ifndef ANC_DSP_UTILS_H_
#define ANC_DSP_UTILS_H_

#include "anc_config.h"

/*
 * Converts one float sample to I2S (24-bit, left-aligned).
 *
 * The value is clamped to the int24 range BEFORE it is shifted up. Without the
 * clamp, |v| > 1 overflows int32 and positive peaks turn NEGATIVE: that is both
 * audible crackling and a loudspeaker signal unrelated to the model, which
 * ruins the LMS gradient.
 *
 * Used by the block conversion and by the TX FIFO ISR.
 */
__attribute__((always_inline))
static inline int32_t float_to_i2s_sample(float32_t v)
{
    int32_t val = (int32_t)(v * (float32_t)MAX_24BIT_POS);

    if      (val > MAX_24BIT_POS) val = MAX_24BIT_POS;
    else if (val < MAX_24BIT_NEG) val = MAX_24BIT_NEG;

    // Left-shifting a negative number is undefined behaviour in C. The
    // multiplication compiles to the same instruction and is well defined:
    // -2^31 <= val*256 <= 2^31-256.
    return val * 256;
}

// --- FUNCTION PROTOTYPES ---
void ANC_DSP_Init(void);
void i2s_to_float(int32_t* i2s_data, float32_t* float_data, uint32_t num_samples);
void float_to_i2s_stereo(float32_t* float_data, int32_t* i2s_data, uint32_t num_samples);
void remove_dc_offset(float32_t* data, uint32_t num_samples);
void normalize_audio(float32_t* input, float32_t* output, uint32_t num_samples);

#endif /* ANC_DSP_UTILS_H_ */
