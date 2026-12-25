/*
 * anc_cmd.c - Serial command interface (ST-Link virtual COM, USART3, 115200 8N1)
 *
 * Full protocol definition: Panel/PROTOCOL.md
 *
 * DESIGN RULES
 *  1) The audio path never waits. Transmission runs from an interrupt-driven
 *     ring buffer; if it is full, bytes are DROPPED (and counted), not blocked.
 *     At 115200 baud a single 100-character line takes 8.7 ms = 13 audio
 *     blocks: a blocking printf would lose 13 blocks per line.
 *  2) Long outputs (telemetry, DUMP) are split into chunks, at most one per
 *     Poll() call, so the main loop can process audio blocks in between.
 *  3) EMERGENCY MUTE does not depend on the main loop: ANC_Emergency_Mute() is
 *     called as soon as the receive interrupt sees a '!' byte. Even if the main
 *     loop hangs, the DAC goes silent within 0.67 ms.
 *  4) An out-of-range SET is not silently clamped but rejected (ERR RANGE).
 */

#include "anc_cmd.h"
#include "anc_core.h"
#include "anc_selftest.h"
#include "main.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

extern uint8_t anc_legacy_report;

/* ------------------------------------------------------------------------ */
/*  UART ring buffers                                                       */
/* ------------------------------------------------------------------------ */
#define UTX_SIZE   8192u
#define UTX_MASK   (UTX_SIZE - 1u)
#define URX_SIZE   512u
#define URX_MASK   (URX_SIZE - 1u)

static uint8_t           utx_buf[UTX_SIZE];
static volatile uint32_t utx_head = 0, utx_tail = 0;
static uint8_t           urx_buf[URX_SIZE];
static volatile uint32_t urx_head = 0, urx_tail = 0;
static volatile uint32_t utx_dropped = 0, urx_overrun = 0;
static uint8_t           uart_ready = 0;

static inline uint32_t utx_free(void) { return UTX_SIZE - (utx_head - utx_tail); }

static void utx_kick(void)
{
    if (!uart_ready) return;
    uint32_t pm = __get_PRIMASK();
    __disable_irq();
    USART3->CR1 |= USART_CR1_TXEIE_TXFNFIE;
    __set_PRIMASK(pm);
}

static void utx_write(const char* p, uint32_t n)
{
    uint32_t h = utx_head;
    for (uint32_t i = 0; i < n; i++) {
        if ((h - utx_tail) >= UTX_SIZE) { utx_dropped += (n - i); break; }
        utx_buf[h & UTX_MASK] = (uint8_t)p[i];
        h++;
    }
    utx_head = h;
    utx_kick();
}

void USART3_IRQHandler(void)
{
    uint32_t isr = USART3->ISR;

    if (isr & (USART_ISR_ORE | USART_ISR_FE | USART_ISR_NE | USART_ISR_PE)) {
        if (isr & USART_ISR_ORE) urx_overrun++;
        USART3->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF | USART_ICR_PECF;
    }

    if (isr & USART_ISR_RXNE_RXFNE) {
        uint8_t c = (uint8_t)USART3->RDR;
        if (c == '!') {
            ANC_Emergency_Mute();          /* without waiting for the main loop */
        }
        uint32_t h = urx_head;
        if ((h - urx_tail) < URX_SIZE) { urx_buf[h & URX_MASK] = c; urx_head = h + 1; }
    }

    if ((USART3->CR1 & USART_CR1_TXEIE_TXFNFIE) && (isr & USART_ISR_TXE_TXFNF)) {
        uint32_t t = utx_tail;
        if (t != utx_head) { USART3->TDR = utx_buf[t & UTX_MASK]; utx_tail = t + 1; }
        else               { USART3->CR1 &= ~USART_CR1_TXEIE_TXFNFIE; }
    }
}

/* printf path: prefix every line with "# ", skip empty lines */
int ANC_Cmd_LogWrite(const char* ptr, int len)
{
    static uint8_t at_line_start = 1;
    for (int i = 0; i < len; i++) {
        char c = ptr[i];
        if (c == '\r') continue;
        if (at_line_start) {
            if (c == '\n') continue;
            utx_write("# ", 2);
            at_line_start = 0;
        }
        utx_write(&c, 1);
        if (c == '\n') at_line_start = 1;
    }
    return len;
}

static void out(const char* fmt, ...)
{
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof b - 1) n = (int)sizeof b - 1;
    utx_write(b, (uint32_t)n);
}

/* ------------------------------------------------------------------------ */
/*  Timing measurements (from the main.c callbacks)                         */
/* ------------------------------------------------------------------------ */
uint8_t anc_dwt_ok_without_lar = 0;
uint8_t anc_dwt_ok_with_lar    = 0;
extern uint32_t anc_ccr_at_boot;   /* main.c */
extern uint32_t anc_dwt_lsr;

static volatile uint32_t rx_blocks = 0, tx_halves = 0;
static volatile uint32_t rx_stamp = 0;             /* time of the last RX callback (cycles) */
static volatile uint8_t  rx_pending = 0;
static volatile uint32_t eps_last = 0, eps_min = 0xFFFFFFFFu, eps_max = 0;
static volatile uint32_t bcyc_sum = 0, bcyc_cnt = 0;
static uint32_t          lat_max = 0;              /* RX callback -> block processed */
static uint32_t          loop_max = 0;             /* longest main-loop iteration */

void ANC_Cmd_OnRxBlock(void)
{
    uint32_t now = DWT->CYCCNT;
    if (rx_blocks > 0) { bcyc_sum += now - rx_stamp; bcyc_cnt++; }
    rx_stamp = now;
    rx_pending = 1;
    rx_blocks++;
}

void ANC_Cmd_OnTxHalf(void)
{
    uint32_t e = DWT->CYCCNT - rx_stamp;           /* how long after the last RX callback the TX callback came */
    eps_last = e;
    if (e < eps_min) eps_min = e;
    if (e > eps_max) eps_max = e;
    tx_halves++;
}

/* ------------------------------------------------------------------------ */
/*  State machines                                                          */
/* ------------------------------------------------------------------------ */
static uint32_t tele_period_ms = 200;
static uint32_t tele_last_ms   = 0;
static uint8_t  tele_chunk     = 0;       /* 0: idle, 1..N: producing a chunk */
static uint8_t  tele_once      = 0;
static uint32_t tele_skipped   = 0;
static anc_status_t          tele_st;
static anc_selftest_status_t tele_sf;
static uint32_t tele_bcyc_avg  = 0;

static char     dump_kind = 0;            /* 0 none, 'S' or 'W' */
static uint32_t dump_pos = 0, dump_len = 0;

static char     line[96];
static uint32_t line_len = 0;

static const char* flag_str(const anc_param_desc_t* d) { return (d->flags & ANC_PF_LIVE) ? "L" : "R"; }

static void fmt_val(char* dst, size_t cap, const anc_param_desc_t* d, float v)
{
    if (d->type == ANC_PT_UINT) snprintf(dst, cap, "%lu", (unsigned long)(uint32_t)(v + 0.5f));
    else                        snprintf(dst, cap, "%.9g", (double)v);
}

static void send_val(int idx)
{
    const anc_param_desc_t* d = ANC_Param_Desc(idx);
    char a[24], b[24];
    fmt_val(a, sizeof a, d, ANC_Param_Get(idx));
    fmt_val(b, sizeof b, d, ANC_Param_GetActive(idx));
    out("VAL %s %s %s\n", d->name, a, b);
}

static void send_par(int idx)
{
    const anc_param_desc_t* d = ANC_Param_Desc(idx);
    char a[24], b[24], mn[24], mx[24], df[24];
    fmt_val(a, sizeof a, d, ANC_Param_Get(idx));
    fmt_val(b, sizeof b, d, ANC_Param_GetActive(idx));
    fmt_val(mn, sizeof mn, d, d->min);
    fmt_val(mx, sizeof mx, d, d->max);
    fmt_val(df, sizeof df, d, d->def);
    out("PAR %s %c %s %s %s %s %s %s\n", d->name, d->type == ANC_PT_UINT ? 'u' : 'f',
        flag_str(d), mn, mx, df, a, b);
}

/* INFO / GET * output is chunked too */
static uint8_t  list_kind = 0;            /* 0 none, 'I' INFO, 'G' GET * */
static int      list_pos  = 0;

static void handle_line(char* s)
{
    /* strip the '!' emergency bytes and leading blanks */
    char* w = s;
    for (char* r = s; *r; r++) if (*r != '!') *w++ = *r;
    *w = 0;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == 0) return;

    char* cmd = strtok(s, " \t");
    char* a1  = strtok(NULL, " \t");
    char* a2  = strtok(NULL, " \t");
    for (char* p = cmd; *p; p++) *p = (char)toupper((unsigned char)*p);

    if (strcmp(cmd, "PING") == 0) {
        out("PONG\n");
    }
    else if (strcmp(cmd, "VER") == 0) {
        out("VER %s %s proto=%d fs=%d blk=%d secmax=%d ancmax=%d clk=%lu",
            ANC_FW_NAME, ANC_FW_VERSION, ANC_PROTO_VER, SAMPLING_RATE, NUM_SAMPLES,
            SEC_PATH_MAX, ANC_FILTER_MAX, (unsigned long)SystemCoreClock);
        /* icache/dcache: current state (CCR bit17 / bit16); ccr0: raw value at boot */
        out(" icache=%u dcache=%u ccr0=%lx dwt_nolar=%u dwt_lar=%u dwt_lsr=%lx\n",
            (unsigned)((SCB->CCR >> 17) & 1u), (unsigned)((SCB->CCR >> 16) & 1u),
            (unsigned long)anc_ccr_at_boot,
            (unsigned)anc_dwt_ok_without_lar, (unsigned)anc_dwt_ok_with_lar,
            (unsigned long)anc_dwt_lsr);
    }
    else if (strcmp(cmd, "INFO") == 0) {
        list_kind = 'I'; list_pos = 0;
    }
    else if (strcmp(cmd, "GET") == 0) {
        if (!a1) { out("ERR SYNTAX GET <name|*>\n"); return; }
        if (strcmp(a1, "*") == 0) { list_kind = 'G'; list_pos = 0; return; }
        int idx = ANC_Param_Find(a1);
        if (idx < 0) { out("ERR UNKNOWN %s\n", a1); return; }
        send_val(idx);
    }
    else if (strcmp(cmd, "SET") == 0) {
        if (!a1 || !a2) { out("ERR SYNTAX SET <name> <value>\n"); return; }
        int idx = ANC_Param_Find(a1);
        if (idx < 0) { out("ERR UNKNOWN %s\n", a1); return; }
        char* end = NULL;
        float v = strtof(a2, &end);
        if (end == a2 || (end && *end != 0)) { out("ERR SYNTAX %s not a number\n", a1); return; }
        const anc_param_desc_t* d = ANC_Param_Desc(idx);
        int r = ANC_Param_Set(idx, v);
        if (r == ANC_PERR_RANGE || r == ANC_PERR_NAN) {
            char mn[24], mx[24];
            fmt_val(mn, sizeof mn, d, d->min);
            fmt_val(mx, sizeof mx, d, d->max);
            out("ERR RANGE %s %s %s\n", d->name, mn, mx);
            return;
        }
        char a[24];
        fmt_val(a, sizeof a, d, ANC_Param_Get(idx));
        out("OK SET %s %s %s\n", d->name, a, flag_str(d));
    }
    else if (strcmp(cmd, "OUT") == 0) {
        if (!a1) { out("ERR SYNTAX OUT <0|1>\n"); return; }
        ANC_Output_Enable(a1[0] == '1' ? 1 : 0);
        if (a1[0] == '1' && !anc_output_enabled) { out("ERR BUSY output stays off during the selftest\n"); return; }
        out("OK OUT %u\n", (unsigned)anc_output_enabled);
    }
    else if (strcmp(cmd, "START") == 0) {
        if (ANC_Start(ANC_SRC_MIC) != 0) { out("ERR OUTOFF send OUT 1 first\n"); return; }
        out("OK START\n");
    }
    else if (strcmp(cmd, "SELFTEST") == 0) {
        ANC_Start(ANC_SRC_SELFTEST);
        out("OK SELFTEST\n");
    }
    else if (strcmp(cmd, "STOP") == 0) {
        ANC_Stop();
        out("OK STOP\n");
    }
    else if (strcmp(cmd, "MUTE") == 0) {
        ANC_Emergency_Mute();
        ANC_Stop();
        out("OK MUTE\n");
    }
    else if (strcmp(cmd, "TELE") == 0) {
        if (!a1) { out("ERR SYNTAX TELE <ms>\n"); return; }
        long ms = strtol(a1, NULL, 10);
        if (ms != 0 && (ms < 50 || ms > 5000)) { out("ERR RANGE tele 50 5000\n"); return; }
        tele_period_ms = (uint32_t)ms;
        out("OK TELE %lu\n", (unsigned long)tele_period_ms);
    }
    else if (strcmp(cmd, "STAT") == 0) {
        tele_once = 1;
    }
    else if (strcmp(cmd, "RSTAT") == 0) {
        ANC_Reset_Stats();
        lat_max = 0; loop_max = 0; eps_min = 0xFFFFFFFFu; eps_max = 0;
        out("OK RSTAT\n");
    }
    else if (strcmp(cmd, "DEFAULTS") == 0) {
        ANC_Params_Defaults();
        out("OK DEFAULTS\n");
    }
    else if (strcmp(cmd, "DUMP") == 0) {
        if (!a1 || (a1[0] != 'S' && a1[0] != 's' && a1[0] != 'W' && a1[0] != 'w')) { out("ERR SYNTAX DUMP <S|W>\n"); return; }
        int isS = (a1[0] == 'S' || a1[0] == 's');
        dump_kind = isS ? 'S' : 'W';
        dump_len  = (uint32_t)ANC_Param_GetActive(ANC_Param_Find(isS ? "sec_len" : "anc_len"));
        dump_pos  = 0;
        out("DATA %c %lu\n", dump_kind, (unsigned long)dump_len);
    }
    else {
        out("ERR CMD %s\n", cmd);
    }
}

static void tele_emit_chunk(void)
{
    const anc_status_t* s = &tele_st;
    switch (tele_chunk) {
    case 1:
        out("T ms=%lu st=%u arm=%u out=%u src=%u n=%lu run=%lu mic=%.1f pk=%.4f iclip=%lu",
            (unsigned long)HAL_GetTick(), s->state, s->armed, s->out_enabled, s->src,
            (unsigned long)s->samples, (unsigned long)s->run_samples,
            (double)s->mic_db, (double)s->mic_peak, (unsigned long)s->in_clip);
        break;
    case 2:
        out(" err=%.1f dist=%.1f supp=%.1f oclip=%lu opk=%.4f olim=%.4f w2=%.6g wm=%.5f xp=%.5g",
            (double)s->err_db, (double)s->dist_db, (double)s->supp_db, (unsigned long)s->out_clip,
            (double)s->out_peak, (double)s->out_limit_now, (double)s->w_norm2, (double)s->w_maxabs,
            (double)s->xp_power);
        break;
    case 3:
        out(" nl=%.0f se=%.6g sp=%lu sv=%u fr=%u cyc=%lu cmax=%lu,%lu,%lu,%lu,%lu lat=%lu loop=%lu",
            (double)s->norm_len, (double)s->s_energy, (unsigned long)s->s_peak, s->s_valid, s->fail_reason,
            (unsigned long)s->cyc_last,
            (unsigned long)s->cyc_max[0], (unsigned long)s->cyc_max[1], (unsigned long)s->cyc_max[2],
            (unsigned long)s->cyc_max[3], (unsigned long)s->cyc_max[4],
            (unsigned long)lat_max, (unsigned long)loop_max);
        break;
    case 4:
        out(" drop=%lu ur=%lu ff=%lu,%lu,%lu rxb=%lu txh=%lu eps=%lu,%lu,%lu bcyc=%lu udrop=%lu tskip=%lu",
            (unsigned long)s->drop, (unsigned long)s->underrun,
            (unsigned long)s->fifo_depth, (unsigned long)s->fifo_min, (unsigned long)s->fifo_max,
            (unsigned long)rx_blocks, (unsigned long)tx_halves,
            (unsigned long)eps_last, (unsigned long)eps_min, (unsigned long)eps_max,
            (unsigned long)tele_bcyc_avg, (unsigned long)utx_dropped, (unsigned long)tele_skipped);
        break;
    case 5:
        if (s->src == ANC_SRC_SELFTEST) {
            if (tele_sf.ref_done) out(" stn=%lu stref=%.2f stwin=%.2f stgen=%lu\n", (unsigned long)tele_sf.n,
                                      (double)tele_sf.ref_supp_db, (double)tele_sf.win_supp_db,
                                      (unsigned long)tele_sf.gen_cycles_max);
            else                  out(" stn=%lu stref=nan stwin=%.2f stgen=%lu\n", (unsigned long)tele_sf.n,
                                      (double)tele_sf.win_supp_db, (unsigned long)tele_sf.gen_cycles_max);
        } else {
            out("\n");
        }
        tele_chunk = 0;
        return;
    default:
        tele_chunk = 0;
        return;
    }
    tele_chunk++;
}

void ANC_Cmd_Init(void)
{
    anc_legacy_report = 0;            /* telemetry instead of the 1 s report */

    HAL_NVIC_SetPriority(USART3_IRQn, 6, 0);    /* ses DMA kesmelerinden (0) dusuk oncelik */
    HAL_NVIC_EnableIRQ(USART3_IRQn);
    USART3->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF | USART_ICR_PECF;
    (void)USART3->RDR;
    USART3->CR1 |= USART_CR1_RXNEIE_RXFNEIE;
    uart_ready = 1;
    utx_kick();

    out("\nHELLO %s %s proto=%d\n", ANC_FW_NAME, ANC_FW_VERSION, ANC_PROTO_VER);
}

void ANC_Cmd_Poll(void)
{
    /* --- main-loop period and processing latency --- */
    static uint32_t last_poll = 0;
    static uint8_t  first = 1;
    uint32_t now = DWT->CYCCNT;
    if (!first) { uint32_t d = now - last_poll; if (d > loop_max) loop_max = d; }
    first = 0;
    last_poll = now;

    /* lat = time from the RX callback until that block was processed and queued.
     * Measured only if the block was really processed (active_buffer is free). */
    if (rx_pending && active_buffer == NULL) {
        rx_pending = 0;
        uint32_t d = DWT->CYCCNT - rx_stamp;
        if (d > lat_max) lat_max = d;
    }

    /* --- 1) incoming bytes -> line --- */
    uint32_t budget = 64;
    while (urx_tail != urx_head && budget--) {
        char c = (char)urx_buf[urx_tail & URX_MASK];
        urx_tail++;
        if (c == '\n' || c == '\r') {
            if (line_len > 0) { line[line_len] = 0; line_len = 0; handle_line(line); break; }
        } else if (line_len < sizeof line - 1) {
            line[line_len++] = c;
        } else {
            line_len = 0;                      /* line too long: discard */
            out("ERR SYNTAX line too long\n");
        }
    }

    /* --- 2) chunked output: at most one chunk per iteration --- */
    if (tele_chunk) {
        if (utx_free() > 256) tele_emit_chunk();
        return;
    }
    if (list_kind) {
        if (utx_free() < 256) return;
        if (list_pos < ANC_Param_Count()) {
            if (list_kind == 'I') send_par(list_pos); else send_val(list_pos);
            list_pos++;
        } else {
            out(list_kind == 'I' ? "END INFO\n" : "END GET\n");
            list_kind = 0;
        }
        return;
    }
    if (dump_kind) {
        if (utx_free() < 256) return;
        if (dump_pos < dump_len) {
            const float32_t* src = (dump_kind == 'S') ? sec_path_coeffs : anc_coeffs;
            char b[160];
            int n = snprintf(b, sizeof b, "D %lu", (unsigned long)dump_pos);
            for (int k = 0; k < 8 && dump_pos < dump_len; k++, dump_pos++)
                n += snprintf(b + n, sizeof b - (size_t)n, " %.7g", (double)src[dump_pos]);
            b[n++] = '\n';
            utx_write(b, (uint32_t)n);
        } else {
            out("END DATA\n");
            dump_kind = 0;
        }
        return;
    }

    /* --- 3) periodic telemetry --- */
    uint32_t ms = HAL_GetTick();
    if (tele_once || (tele_period_ms && (ms - tele_last_ms) >= tele_period_ms)) {
        if (utx_free() < 600) { tele_skipped++; tele_last_ms = ms; tele_once = 0; return; }
        tele_last_ms = ms;
        tele_once = 0;
        ANC_Get_Status(&tele_st, 1);
        ANC_Selftest_Get(&tele_sf);
        uint32_t pm = __get_PRIMASK();
        __disable_irq();
        uint32_t s = bcyc_sum, c = bcyc_cnt;
        bcyc_sum = 0; bcyc_cnt = 0;
        __set_PRIMASK(pm);
        tele_bcyc_avg = c ? (s / c) : 0;
        tele_chunk = 1;

        /* LEDs: red = OUTPUT ON, yellow = engine running, green = heartbeat */
        if (tele_st.out_enabled) BSP_LED_On(LED_RED);    else BSP_LED_Off(LED_RED);
        if (tele_st.armed)       BSP_LED_On(LED_YELLOW); else BSP_LED_Off(LED_YELLOW);
        BSP_LED_Toggle(LED_GREEN);
    }
}
