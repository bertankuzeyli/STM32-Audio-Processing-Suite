/*
 * anc_cmd.h - Serial command interface (ST-Link virtual COM, USART3)
 *
 * Protocol: Panel/PROTOCOL.md
 */
#ifndef ANC_CMD_H_
#define ANC_CMD_H_

#include <stdint.h>

#define ANC_FW_NAME     "anc-panel-fw"
#define ANC_FW_VERSION  "1.0"
#define ANC_PROTO_VER   1

/* Call AFTER USART3 is ready (BSP_COM_Init). */
void ANC_Cmd_Init(void);

/* Call from the main loop after ANC_Cycle_Handler(). Never blocks. */
void ANC_Cmd_Poll(void);

/* printf -> serial port (_write in main.c redirects here).
 * Prefixes every line with "# " so that hosts can treat it as a log line. */
int  ANC_Cmd_LogWrite(const char* ptr, int len);

/* From the main.c DMA callbacks: time stamps (DWT cycles). */
void ANC_Cmd_OnRxBlock(void);
void ANC_Cmd_OnTxHalf(void);

/* Does the DWT counter run without / with unlocking LAR (measured in main.c). */
extern uint8_t anc_dwt_ok_without_lar;
extern uint8_t anc_dwt_ok_with_lar;

#endif /* ANC_CMD_H_ */
