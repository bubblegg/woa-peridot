/* f6pmgl: the heat sensors on the board, read through the converter of the power chip (SPMI slave 0, 0x9000), and the mix of them that
 * Android's charging control goes by.
 * Steps: the phone's own qcom-spmi-adc5-gen3.ko (adc5_gen3_do_conversion), channels and settings: its device tree (vadc@9000).
 * Degrees: qcom-vadc-common.ko (qcom_vadc7_scale_hw_calib_therm). Its table has 1024 units per degree and Android takes them as 1/1000 C;
 * the mix and its limits were made with those numbers, so they are used unchanged here.
 * Mix: thermal-chg-only.conf, VIRTUAL-SENSOR0, formula mi_thermald (virtual_read_temp).
 * The converter's registers belong to us (owner 0 in the arbiter); the ADSP has its own set, the power chip keeps the two apart.
 * Only the thread calls this. */
#include "f6pmgl.h"
#include "therm_100k.h"

#define ARB_CORE_PHYS 0x0C400000ull /* PMIC arbiter version 7: number of channels, channel -> peripheral */
#define ARB_CORE_LEN 0x3000u
#define ARB_OWNER_PHYS 0x0C42D000ull
#define ARB_READ_PHYS 0x0C440000ull  /* 0x20 per channel */
#define ARB_WRITE_PHYS 0x0C500000ull /* 0x1000 per channel */
#define ADC_PPID 0x090u

#define ADC_HANDSHAKE 0x45u /* 1 = ready */
#define ADC_STATUS 0x46u
#define ADC_DONE 0x4Au      /* bit 0 = result there */
#define ADC_DONE_CLEAR 0x4Bu
#define ADC_SETUP 0x4Fu     /* slave, request, timer, calibration and samples, average, channel, settle time */
#define ADC_REQUEST 0x50u
#define ADC_RESULT 0x5Cu
#define ADC_START 0xE5u
#define ADC_READY_MS 40u    /* Android: 150 looks, 100 us apart */
#define ADC_RESULT_MS 130u  /* Android: 10 x 50 ms at most */

#define LOWEST (-40960)
#define HIGHEST 130048

static ULONG rd(volatile UCHAR* b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG*)(b + o)); }
static VOID wr(volatile UCHAR* b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG*)(b + o), v); }

static volatile UCHAR* map(ULONGLONG pa, SIZE_T n)
{
    PHYSICAL_ADDRESS p;
    p.QuadPart = (LONGLONG)pa;
    return (volatile UCHAR*)MmMapIoSpaceEx(p, n, PAGE_READWRITE | PAGE_NOCACHE);
}

VOID board_temp_unmap(dev_ctx_t* c)
{
    if (c->adc_rd) MmUnmapIoSpace((PVOID)(c->adc_rd - c->adc_rd_off), PAGE_SIZE);
    if (c->adc_wr) MmUnmapIoSpace((PVOID)c->adc_wr, PAGE_SIZE);
    c->adc_rd = c->adc_wr = NULL;
    pmic_bus_close(&c->bus);
}

/* finds the converter's channel in the arbiter; it must be ours */
static BOOLEAN adc_map(dev_ctx_t* c)
{
    volatile UCHAR *core, *own;
    ULONG i, n, ch = MAXULONG;
    if (c->adc_rd && c->adc_wr) return TRUE;
    if (!c->bus.ev && !NT_SUCCESS(pmic_bus_open(&c->bus))) return FALSE;
    core = map(ARB_CORE_PHYS, ARB_CORE_LEN);
    own = map(ARB_OWNER_PHYS, PAGE_SIZE);
    if (core && own && (rd(core, 0) >> 28) == 7) {
        n = min(rd(core, 4) & 0x7FF, 1024);
        for (i = 0; i < n && ch == MAXULONG; i++) {
            ULONG v = rd(core, 0x2000 + 4 * i);
            if (v && ((v >> 8) & 0xFFF) == ADC_PPID && !(rd(own, 4 * i) & 7)) ch = i;
        }
    }
    if (core) MmUnmapIoSpace((PVOID)core, ARB_CORE_LEN);
    if (own) MmUnmapIoSpace((PVOID)own, PAGE_SIZE);
    if (ch == MAXULONG) return FALSE;
    c->adc_rd_off = (0x20 * ch) & (PAGE_SIZE - 1);
    c->adc_rd = map(ARB_READ_PHYS + 0x20 * ch - c->adc_rd_off, PAGE_SIZE);
    if (c->adc_rd) c->adc_rd += c->adc_rd_off;
    c->adc_wr = map(ARB_WRITE_PHYS + 0x1000ull * ch, PAGE_SIZE);
    if (c->adc_rd && c->adc_wr) return TRUE;
    board_temp_unmap(c);
    return FALSE;
}

static BOOLEAN bus_wait(dev_ctx_t* c, volatile UCHAR* ch)
{
    ULONG i, st = 0;
    for (i = 0; i < 500 && !(st & 0xF); i++) { KeStallExecutionProcessor(1); st = rd(ch, 8); }
    if ((st & 0xF) != 1) c->adc_bus = st; /* 0 = no answer in time */
    return (st & 0xF) == 1;
}

static BOOLEAN adc_get(dev_ctx_t* c, ULONG off, _Out_writes_(n) UCHAR* b, ULONG n) /* n <= 8 */
{
    ULONG w[2] = { 0, 0 };
    BOOLEAN ok;
    RtlZeroMemory(b, n);
    if (!pmic_bus_take(&c->bus)) return FALSE;
    wr(c->adc_rd, 0, (1u << 27) | (off << 4) | (n - 1));
    ok = bus_wait(c, c->adc_rd);
    if (ok) {
        w[0] = rd(c->adc_rd, 0x18);
        if (n > 4) w[1] = rd(c->adc_rd, 0x1C);
    }
    pmic_bus_give(&c->bus);
    RtlCopyMemory(b, w, n);
    return ok;
}

static BOOLEAN adc_put(dev_ctx_t* c, ULONG off, _In_reads_(n) const UCHAR* b, ULONG n) /* n <= 8 */
{
    ULONG w[2] = { 0, 0 };
    BOOLEAN ok;
    RtlCopyMemory(w, b, n);
    if (!pmic_bus_take(&c->bus)) return FALSE;
    wr(c->adc_wr, 0x10, w[0]);
    if (n > 4) wr(c->adc_wr, 0x14, w[1]);
    wr(c->adc_wr, 0, (off << 4) | (n - 1));
    ok = bus_wait(c, c->adc_wr);
    pmic_bus_give(&c->bus);
    return ok;
}

static BOOLEAN adc_put1(dev_ctx_t* c, ULONG off, UCHAR v) { return adc_put(c, off, &v, 1); }

/* takes the result away, so that the converter is free again */
static BOOLEAN adc_finish(dev_ctx_t* c) { return adc_put1(c, ADC_DONE_CLEAR, 1) && adc_put1(c, ADC_REQUEST, 0) && adc_put1(c, ADC_START, 1); }

static BOOLEAN adc_ready(dev_ctx_t* c)
{
    ULONGLONG until = now_ms() + ADC_READY_MS;
    UCHAR hs, req;
    for (;;) {
        if (!adc_get(c, ADC_HANDSHAKE, &hs, 1) || !adc_get(c, ADC_START, &req, 1)) return FALSE;
        if (hs == 1 && !req) return TRUE;
        if (now_ms() > until || pause(c, 1)) return FALSE;
    }
}

/* what the converter shows when a step fails */
static BOOLEAN adc_fail(dev_ctx_t* c, PCSTR step, ULONGLONG since)
{
    UCHAR b[8] = { 0 }, s = 0;
    BOOLEAN ok = adc_get(c, ADC_HANDSHAKE, b, 7) && adc_get(c, ADC_START, &s, 1);
    if (c->adc_fails++ < 40) say("heat sensors: %s failed after %u ms, bus %s 0x%X, shows %02X %02X %02X %02X %02X %02X %02X, start %02X", step, (ULONG)(now_ms() - since),
                                 ok ? "ok" : "bad", c->adc_bus, b[0], b[1], b[2], b[3], b[4], b[5], b[6], s);
    return FALSE;
}

/* one sensor: 100 kOhm pull-up, measured against its own supply, 1360 samples, 200 us to settle */
static BOOLEAN adc_measure(dev_ctx_t* c, USHORT channel, _Out_ USHORT* code)
{
    UCHAR b[7], st;
    ULONGLONG until, t0 = now_ms();
    *code = 0;
    if (!adc_ready(c)) return adc_fail(c, "ready", t0);
    if (!adc_get(c, ADC_DONE, &st, 1)) return adc_fail(c, "look", t0);
    if ((st & 1) && (!adc_finish(c) || !adc_ready(c))) return adc_fail(c, "clear", t0); /* left over from a measurement that was cut off: not our result */
    if (!adc_get(c, ADC_SETUP, b, sizeof(b))) return adc_fail(c, "setup read", t0);
    b[0] = (UCHAR)(channel >> 8) & 0xF;
    b[1] = 0x80;
    b[2] = 1;
    b[3] = (b[3] & 0xC3) | (1 << 4) | (2 << 2);
    b[4] = (b[4] & 0x78) | 0x80;
    b[5] = (UCHAR)channel;
    b[6] = (b[6] & 0xF0) | 2;
    if (!adc_put(c, ADC_SETUP, b, sizeof(b)) || !adc_put1(c, ADC_START, 1)) return adc_fail(c, "start", t0);
    until = now_ms() + ADC_RESULT_MS;
    for (;;) {
        if (!adc_get(c, ADC_DONE, &st, 1)) return adc_fail(c, "poll", t0);
        if (st & 1) break;
        if (now_ms() > until) return adc_fail(c, "result", t0);
        if (pause(c, 2)) return FALSE;
    }
    if (!adc_get(c, ADC_RESULT, b, 2)) return adc_fail(c, "value", t0);
    *code = (USHORT)(b[0] | (b[1] << 8));
    return adc_finish(c) || adc_fail(c, "finish", t0);
}

static LONG degrees(USHORT code) /* Android's unit, see above */
{
    LONG r, i, x1, x2;
    r = (LONG)((ULONG)code * 100000u / (0x4000u - code));
    for (i = 0; i < ARRAYSIZE(therm_100k) && therm_100k[i] > r; i++) { }
    if (!i) return LOWEST;
    if (i == ARRAYSIZE(therm_100k)) return HIGHEST;
    x1 = therm_100k[i - 1];
    x2 = therm_100k[i];
    return LOWEST + 1024 * (i - 1) + 1024 * (r - x1) / (x2 - x1);
}

static const struct { USHORT channel; SHORT weight; PCSTR name; } board[N_BOARD] = {
    { 0x145, -26, "cpu" }, { 0x749, 147, "charger" }, { 0x74C, 330, "wifi" }, { 0x144, 36, "pa0" }, { 0x146, 119, "pa1" }, { 0x147, -2, "quiet" } };
#define BATTERY_WEIGHT 301
#define WEIGHT_SUM 1000
#define MIX_OFFSET 2015

/* the temperature Android's charging control goes by, 0.01 C; FALSE = a sensor does not answer or shows nonsense (cut off, shorted) */
BOOLEAN board_temp(dev_ctx_t* c, LONG battery, _Out_ LONG* mix)
{
    LONG sum = battery * 10 * BATTERY_WEIGHT; /* 0.01 C -> 0.001 C */
    ULONG i, tries;
    USHORT code;
    *mix = 0;
    if (!adc_map(c)) { c->board_bad = "no converter"; return FALSE; }
    for (i = 0; i < N_BOARD; i++) {
        c->board_bad = board[i].name;
        for (tries = 0;; tries++) { /* Android too looks again before it gives a sensor up */
            if (adc_measure(c, board[i].channel, &code) && code && code < 0x4000) {
                c->board[i] = degrees(code);
                if (c->board[i] > -30000 && c->board[i] < 125000) break;
            }
            if (tries == 2 || KeReadStateEvent(&c->stop)) return FALSE;
        }
        sum += c->board[i] * board[i].weight;
    }
    c->board_bad = NULL;
    *mix = (sum / WEIGHT_SUM + MIX_OFFSET) / 10;
    return TRUE;
}
