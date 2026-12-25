/*
 * anc_selftest.h - On-chip virtual acoustic loop (SELFTEST)
 */
#ifndef ANC_SELFTEST_H_
#define ANC_SELFTEST_H_

#include <stdint.h>
#include "anc_config.h"

typedef struct {
    uint32_t  n;               /* samples generated */
    uint8_t   ref_done;        /* reference window complete? */
    float32_t ref_supp_db;     /* suppression in the [432000, 480000) window: same as Test/sim.c */
    float32_t win_supp_db;     /* suppression in the last complete 1 s window */
    uint32_t  gen_cycles_max;  /* longest virtual-microphone generation time (cycles) */
} anc_selftest_status_t;

void ANC_Selftest_Get(anc_selftest_status_t* s);

#endif /* ANC_SELFTEST_H_ */
