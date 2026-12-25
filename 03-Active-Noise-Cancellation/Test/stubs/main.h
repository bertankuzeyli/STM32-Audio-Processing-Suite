#ifndef MAIN_H
#define MAIN_H
#include <stdint.h>
extern uint32_t SystemCoreClock;
uint32_t HAL_GetTick(void);
typedef struct { uint32_t DEMCR; } CoreDebug_Type;
typedef struct { uint32_t CTRL; uint32_t reserved[4]; uint32_t CYCCNT; } DWT_Type;
extern CoreDebug_Type *CoreDebug;
extern DWT_Type *DWT;
#define CoreDebug_DEMCR_TRCENA_Msk (1u<<24)
#define DWT_CTRL_CYCCNTENA_Msk     (1u<<0)
#endif
