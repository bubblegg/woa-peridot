/* f6snd: the microphones. Chip WCD937x (three inputs: 1 = the microphone at the bottom, 3 = the one at the top), its SoundWire connection into the audio
 * processor and the receive filters there. Order and values as in Xiaomi's Android drivers (lpass_cdc_va_macro, lpass_cdc_tx_macro, swr_ctrl, wcd937x),
 * proven with f6dev\mic_read.ps1. Everything here runs under g_hw, with the sound hardware given (dsp_ready): without it the registers do not answer.
 * Included by f6snd.cpp only. */
#pragma once

#define MIC_REC 1u                   /* who needs them: recording (both), ultrasound (the upper one) */
#define MIC_ULTRA 2u
/* Windows' microphone volume is the receive filters' own amplification, in 1/65536 dB. Android uses 30 dB for the lower microphone alone */
#define MIC_MIN (-10 * 65536)
#define MIC_MAX (30 * 65536)
static volatile LONG g_mic_vol[2] = { 20 * 65536, 20 * 65536 };

typedef struct { volatile ULONG* r; ULONG old; } undo_t;
static volatile ULONG *g_ltx, *g_lva, *g_swr, *g_mpin[5];            /* receive filters, VA part, SoundWire, pins */
static const USHORT mpin_no[5] = { 0, 1, 2, 14, 12 };               /* clock, three data lines, the chip's reset */
static undo_t g_undo[40];
static ULONG g_undos, g_mic, g_mic_id;                               /* g_mic: MIC_... that are on now */
static BOOLEAN g_mic_up, g_mic_bad, g_mclk[2];

static VOID hold(ULONG ms);                                          /* waits, playing goes on */

static VOID set_bits(volatile ULONG* r, ULONG mask, ULONG v)
{
    ULONG old = READ_REGISTER_ULONG(r);
    if (g_undos < ARRAYSIZE(g_undo)) { g_undo[g_undos].r = r; g_undo[g_undos++].old = old; }
    reg_w(r, (old & ~mask) | (v & mask));
}
static VOID bit_w(volatile ULONG* r, ULONG mask, ULONG v) { reg_w(r, (READ_REGISTER_ULONG(r) & ~mask) | (v & mask)); }
static VOID swr(ULONG at, ULONG v) { WRITE_REGISTER_ULONG(g_swr + at / 4, v); }
static ULONG swr_rd(ULONG at) { return READ_REGISTER_ULONG(g_swr + at / 4); }

/* one register of the chip over the bus: value or length, device 1, number 1..14 (0 would look like an empty answer), register */
static ULONG next_id(VOID) { g_mic_id = g_mic_id % 14 + 1; return g_mic_id; }
static ULONG chip_rd(ULONG reg)
{
    ULONG t, i, a, id;
    if (g_mic_bad) return 0;
    for (t = 0; t < 5; t++) {
        id = next_id();
        swr(0x5024, 0x01000000 | (1 << 20) | (id << 16) | reg);
        for (i = 0; i < 40; i++) {
            KeStallExecutionProcessor(50);
            a = swr_rd(0x5040);
            if (((a >> 8) & 15) == id) return a & 0xFF;
        }
    }
    g_mic_bad = TRUE;
    say("microphone chip: register %04X does not answer (messages %08X, chips %08X)", reg, swr_rd(0x5000), swr_rd(0x1090));
    return 0;
}
static VOID chip_wr(ULONG reg, ULONG v)
{
    if (g_mic_bad) return;
    swr(0x5020, (v << 24) | (1 << 20) | (next_id() << 16) | reg);
    KeStallExecutionProcessor(100);                                  /* one command each round of the bus, 83 us */
}
static VOID chip(ULONG reg, ULONG mask, ULONG v) { chip_wr(reg, (chip_rd(reg) & ~mask) | v); }

/* Which microphone is on which place of the bus. Android adds up what the microphones need: one = 4.8 MHz, two = 9.6 MHz with another row of its table
 * (qcom,swr-tx-port-params). The bus has two sets of registers: the one not in use is filled, then all switch over at once */
static VOID bus_ports(ULONG users)
{
    ULONG set = !(swr_rd(0x104C) & 1), c = set * 0x10, r = set * 0x40, i;
    BOOLEAN two = (users & MIC_REC) != 0;
    ULONG gap = two ? 3 : 1;
    ULONG off[2], lane[2], ch[2];
    off[0] = 1; lane[0] = 0; ch[0] = two ? 1 : 0;                    /* chip port 1 -> receiver port 2: lower microphone */
    off[1] = two ? 0 : 1; lane[1] = two ? 1 : 0; ch[1] = users ? 2 : 0;  /* chip port 2 -> receiver port 3: upper microphone */
    for (i = 0; i < 2; i++) {
        ULONG p = 0x120 + 0x100 * i + c, q = 0x1224 + 0x100 * i + r;
        chip_wr(p, ch[i]); chip_wr(p + 2, gap); chip_wr(p + 3, 0); chip_wr(p + 4, off[i]); chip_wr(p + 5, 0); chip_wr(p + 8, lane[i]);
        swr(q, (ch[i] << 24) | (off[i] << 8) | gap); swr(q + 4, lane[i]); swr(q + 0x10, 0xF0); swr(q + 0x18, 0);
    }
    swr(0x101C + r, (swr_rd(0x101C + r) & 0xFF00F800) | (two ? 0x5000F : 0x2010F));
    KeStallExecutionProcessor(200);
    swr(0x5020, 0x0FFF0060 | c);
    for (i = 0; i < 100 && (swr_rd(0x104C) & 1) != set; i++) KeStallExecutionProcessor(50);
    if ((swr_rd(0x104C) & 1) != set) { say("microphones: the bus does not switch over"); g_mic_bad = TRUE; }
}
/* A filter starts as in Android (lpass_cdc_tx_macro_enable_dec): silent and cutting off below 150 Hz, because the microphone's supply still settles;
 * sound after 100 ms, the low tones after 300 ms. late[] = what is still to be done, looked after by the thread */
static struct { ULONGLONG t; ULONG step, cut; } g_late[5];
static int mic_gain(ULONG side) { LONG v = g_mic_vol[side] / 65536; return (int)(v < -10 ? -10 : v > 30 ? 30 : v); }
/* receive filter: microphone number of the bus + 1, rate 4 = 48 kHz, 5 = 96 kHz */
static VOID filter(ULONG no, BOOLEAN on, ULONG from, ULONG rate)
{
    volatile ULONG *m = g_ltx + (0x100 + 8 * no) / 4, *c = g_ltx + (0x400 + 0x80 * no) / 4;
    g_late[no].step = 0;
    if (!on) { bit_w(c, 0x10, 0x10); bit_w(c, 0x20, 0); bit_w(c, 0x10, 0); return; }
    bit_w(m, 0xF, from); bit_w(m + 1, 0xF, 1);
    bit_w(c, 0xF, rate);
    bit_w(c + 1, 6, 0);
    bit_w(c, 0x10, 0x10); bit_w(c, 0x20, 0x20);
    KeStallExecutionProcessor(50);
    if (no != 4) reg_w(c + 3, (ULONG)mic_gain(no - 2) & 0xFF);
    g_late[no].cut = READ_REGISTER_ULONG(c + 1) & 0x60;
    bit_w(c + 1, 0x60, 0x40);
    bit_w(c + 6, 3, 2); bit_w(c + 6, 3, 1);
    g_late[no].t = KeQueryInterruptTime();
    g_late[no].step = 1;
}
/* by the thread, all the time: the later steps of a start, and Windows' volume */
static VOID mic_later(VOID)
{
    ULONGLONG now = KeQueryInterruptTime();
    ULONG i;
    if (!g_mic_up || !g_mic) return;
    for (i = 2; i <= 4; i++) {
        volatile ULONG* c = g_ltx + (0x400 + 0x80 * i) / 4;
        if (g_late[i].step == 1 && now - g_late[i].t > 1000000ULL) { bit_w(c, 0x10, 0); g_late[i].step = 2; }
        if (g_late[i].step == 2 && now - g_late[i].t > 3000000ULL) { bit_w(c + 1, 0x60, g_late[i].cut); bit_w(c + 6, 3, 2); KeStallExecutionProcessor(50); bit_w(c + 6, 3, 1); g_late[i].step = 0; }
        if (i < 4 && (g_mic & MIC_REC) && (READ_REGISTER_ULONG(c + 3) & 0xFF) != ((ULONG)mic_gain(i - 2) & 0xFF)) reg_w(c + 3, (ULONG)mic_gain(i - 2) & 0xFF);
    }
}
static BOOLEAN mic_clock(ULONG i, BOOLEAN on)
{
    if (g_mclk[i] == on) return TRUE;
    msg_mic_clock(&g_m, i ? CLK_MIC_VA : CLK_MIC_TX, on);
    if (!ask(4000, TRUE) || g_ans[5] != (on ? RSP_HW_REQUEST : RSP_HW_RELEASE) || g_ans_n < 8 || g_ans[7]) { say("microphone clock %u: not %s", i, on ? "given" : "taken back"); if (on) return FALSE; }
    g_mclk[i] = on;
    return TRUE;
}
/* everything back, last one first */
static VOID mic_down(VOID)
{
    ULONG i;
    if (g_mic_up) for (i = 2; i <= 4; i++) filter(i, FALSE, 0, 0);
    if (g_mic_up) while (g_undos) { g_undos--; reg_w(g_undo[g_undos].r, g_undo[g_undos].old); }
    g_undos = 0;
    g_mic = 0;
    g_mic_up = FALSE;
    (VOID)mic_clock(1, FALSE);
    (VOID)mic_clock(0, FALSE);
}
static BOOLEAN mic_up(VOID)
{
    ULONG i, v;
    if (g_mic_up) return TRUE;
    g_mic_bad = FALSE;
    if (!mic_clock(0, TRUE) || !mic_clock(1, TRUE)) { mic_down(); return FALSE; }
    g_mic_up = TRUE;
    set_bits(g_mpin[0], 0x1BFF, 0x844);                              /* function 1, 4 mA; data lines hold their level */
    for (i = 1; i < 4; i++) set_bits(g_mpin[i], 0x1BFF, 0x846);
    set_bits(g_lva, 1, 1);                                           /* lpass_cdc_va_macro_tx_va_mclk_enable */
    set_bits(g_lva + 1, 3, 3); bit_w(g_lva + 1, 3, 1);
    set_bits(g_lva + 0x80 / 4, 2, 2);
    set_bits(g_lva + 2, 3, 2); bit_w(g_lva + 2, 1, 1); bit_w(g_lva + 2, 2, 0);
    set_bits(g_mpin[4], 0x3FF, 0x3C0); hold(1);                      /* wcd937x_reset */
    set_bits(g_mpin[4] + 1, 2, 2); hold(2);
    v = swr_rd(0x1048);                                              /* swrm_runtime_resume, swrm_master_init */
    swr(8, 1); swr(8, 1); swr(0x1044, 1);
    swr(0x101C, 0x2F0008); swr(0x500, 1); swr(0x1048, v | 0x3E0000); swr(0x314, 3); swr(0x18, 1); swr(4, 2);
    swr(0x5008, 0xFFFFFFFF); swr(0x5004, 0x1DFDFD); swr(4, 3); swr(0x5060, 1);
    for (i = 0; i < 200 && !(swr_rd(0x5064) & 1); i++) KeStallExecutionProcessor(50);
    swr(0x314, swr_rd(0x314) | 0x80000000);
    swr(0x5020, 0x04F00041);
    for (i = 0; i < 20 && ((swr_rd(0x1090) >> 2) & 3) != 1; i++) hold(10);
    if (((swr_rd(0x1090) >> 2) & 3) != 1) { say("microphone chip: not on the bus, %08X", swr_rd(0x1090)); mic_down(); return FALSE; }
    hold(10);
    for (i = 0xD0; i <= 0xD8; i += 4) set_bits(g_lva + i / 4, 0xEE, 0xCC);
    /* wcd937x_init_reg */
    chip(0x3103, 0x0E, chip_rd(0x34CD) & 0x0E); chip(0x3103, 0x80, 0x80); hold(1); chip(0x3103, 0x40, 0x40); hold(1);
    chip(0x312A, 0x10, 0); chip(0x3029, 0xF0, 0x80); chip(0x3001, 0x80, 0x80); chip(0x3001, 0x40, 0x40); hold(10); chip(0x3001, 0x40, 0);
    chip_wr(0x306B, 0xFA); chip_wr(0x306E, 0xFA); chip_wr(0x3071, 0xFA);
    chip(0x306C, 0x38, 0); chip(0x306F, 0x38, 0); chip(0x3072, 0x38, 0);
    v = chip_rd(0x34C0);
    if (v == 1) chip(0x3029, 0xF0, 0xB0);
    if (v == 2) { chip(0x3133, 0x1F, 4); chip(0x3136, 0x1F, 4); chip(0x3029, 0xF0, 0xB0); chip(0x3132, 0xF0, 0x50); }
    /* supplies of 2.75 V for both microphones (wcd937x_micbias_control) */
    chip(0x3022, 0x3F, 0x23); chip(0x3025, 0x3F, 0x23);
    chip(0x3409, 0xF0, 0xF0); chip(0x3408, 0x10, 0x10);
    chip(0x306C, 1, 1); chip(0x306F, 1, 1); chip(0x3072, 1, 1);
    chip(0x3022, 0xC0, 0x40); chip(0x3025, 0xC0, 0x40);
    /* inputs 1 and 3 (wcd937x_codec_enable_adc, wcd937x_enable_req), Android's amplification 8 */
    chip(0x3409, 0x80, 0x80); chip(0x3408, 8, 8); chip(0x3408, 0x10, 0x10);
    chip(0x3457, 2, 2); chip(0x3457, 1, 0);
    chip(0x300F, 0x40, 0x40); chip(0x3011, 0x40, 0x40); chip(0x3409, 0x70, 0x70);
    chip(0x300E, 0x80, 0x80); chip(0x300F, 0x40, 0); chip(0x300F, 0x80, 0x80); chip(0x3010, 0x80, 0x80);
    chip(0x300E, 0x1F, 8); chip(0x3010, 0x1F, 8);
    set_bits(g_ltx, 1, 1); set_bits(g_ltx + 1, 1, 1);
    if (g_mic_bad) { mic_down(); return FALSE; }
    return TRUE;
}
/* brings the microphones to what is needed */
static BOOLEAN mics(ULONG users)
{
    ULONG add = users & ~g_mic, gone = g_mic & ~users;
    if (users == g_mic) return TRUE;
    if (users && !mic_up()) return FALSE;
    if (gone & MIC_REC) { filter(2, FALSE, 0, 0); filter(3, FALSE, 0, 0); }
    if (gone & MIC_ULTRA) filter(4, FALSE, 0, 0);
    if (!users) { mic_down(); return TRUE; }
    bus_ports(users);
    if (add & MIC_REC) { filter(2, TRUE, 1, 4); filter(3, TRUE, 6, 4); }
    if (add & MIC_ULTRA) filter(4, TRUE, 6, 5);
    g_mic = users;
    if (!g_mic_bad) return TRUE;
    mic_down();
    return FALSE;
}
/* the audio processor is gone, and with it the registers: nothing of before counts, nothing is touched */
static VOID mic_forget(VOID) { g_undos = g_mic = 0; g_mic_up = FALSE; g_mclk[0] = g_mclk[1] = FALSE; }
static NTSTATUS mic_map(volatile ULONG* (*get)(ULONGLONG, ULONG))
{
    ULONG i;
    g_ltx = get(0x06AE0000, 0x1000); g_lva = get(0x06D44000, 0x1000); g_swr = get(0x06D30000, 0x6000);
    for (i = 0; i < 5; i++) g_mpin[i] = get(0x06E80000ULL + 0x1000 * mpin_no[i], 0x1000);
    return g_ltx && g_lva && g_swr && g_mpin[0] && g_mpin[1] && g_mpin[2] && g_mpin[3] && g_mpin[4] ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}
static VOID mic_unmap(VOID)
{
    ULONG i;
    if (g_ltx) MmUnmapIoSpace((PVOID)g_ltx, 0x1000);
    if (g_lva) MmUnmapIoSpace((PVOID)g_lva, 0x1000);
    if (g_swr) MmUnmapIoSpace((PVOID)g_swr, 0x6000);
    for (i = 0; i < 5; i++) { if (g_mpin[i]) MmUnmapIoSpace((PVOID)g_mpin[i], 0x1000); g_mpin[i] = NULL; }
    g_ltx = g_lva = g_swr = NULL;
}
