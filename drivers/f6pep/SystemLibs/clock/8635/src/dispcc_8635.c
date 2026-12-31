/* Poco F6 (SM8635): the screen's clock block, 0x0AF00000. Same interface as 8250/src/dispcc.c, own hardware: no request block
 * (CRM), and the main clock always runs from generator 0 divided by 3 - its speed is changed at the generator itself, as
 * Android's dispcc-pineapple.ko does (speed table "..._cliffs", generator type "Lucid evo").
 * With a picture on, the speed changes while everything runs: write the new value, latch it, wait for the lock. The way over the
 * base clock (19.2 MHz) would tear the picture. Steps as in alpha_pll_lucid_evo_set_rate of clk-qcom.ko.
 * The caller raises the voltage before and lowers it afterwards (dispcc_level).
 * Only registers that Android's driver names may be touched: a sweep over this block reset the phone (2026-12-26). */
#include "dispcc.h"
#include "lucid_8635.h"
#include <string.h>

#define MDP_CBCR 0x800Cu
#define AHB_CBCR 0x80A4u
#define MDP_CMD 0x80D8u
#define MDP_CFG 0x80DCu
#define MDP_DIV 5u /* half steps: 5 = divided by 3 */
#define SRC_XO 0u
#define SRC_PLL0 1u

#define XO_HZ 19200000u
#define HZ_TOLERANCE 2000u

/* generator = 19.2 MHz * (l + alpha / 65536) = 3 * hz. level = the higher need of clock and generator, for both supplies
 * (vdd_mm = mmcx.lvl, vdd_mxa = mx.lvl), from the rate_max lists of the same driver. */
static const dispcc_step_t steps[] = {
    {19200000u, 0u, 0u, 56u},          {85714286u, 0x0Du, 0x6492u, 56u},  {100000000u, 0x0Fu, 0xA000u, 56u},
    {155000000u, 0x18u, 0x3800u, 56u}, {200000000u, 0x1Fu, 0x4000u, 64u}, {342000000u, 0x35u, 0x7000u, 128u},
    {402000000u, 0x3Eu, 0xD000u, 192u}, {514000000u, 0x50u, 0x5000u, 256u}, {600000000u, 0x5Du, 0xC000u, 384u},
};
#define STEP_CNT (sizeof(steps) / sizeof(steps[0]))

const dispcc_step_t* dispcc_step(uint32_t hz)
{
    uint32_t i;
    for (i = 0u; hz && i < STEP_CNT; ++i)
        if (steps[i].hz >= hz)
            return &steps[i];
    return NULL;
}

uint32_t dispcc_level(uint32_t hz)
{
    /* a measured speed may be some Hz above its step */
    const dispcc_step_t* s = dispcc_step(hz > HZ_TOLERANCE ? hz - HZ_TOLERANCE : hz);
    return s ? s->level : hz ? steps[STEP_CNT - 1u].level : 0u;
}

int dispcc_rate_group(const gcc_clock_t* clock)
{
    /* the lookup table clock (0x8018) runs from the same generator, but has no switch of its own: kind VIRTUAL */
    return clock && clock->controller == CLOCK_CTL_DISPCC && clock->cbcr_offset == MDP_CBCR;
}

int dispcc_probe(dispcc_t* d)
{
    uint32_t a = 0u, b = 0u;
    return d && !d->quarantined && d->clocks.read32 && d->clocks.write32 && d->clocks.barrier &&
           d->clocks.stall_microseconds && rd(&d->clocks, AHB_CBCR, &a) && rd(&d->clocks, AHB_CBCR, &b) &&
           !((a ^ b) & CBCR_CLK_ENABLE);
}

/* speed of the main clock as the registers say; 0: its source does not run or is not one of ours */
static int main_hz(dispcc_t* d, uint32_t* hz)
{
    uint32_t cfg, mode, l, alpha, half;
    *hz = 0u;
    if (!rd(&d->clocks, MDP_CFG, &cfg))
        return 0;
    half = (cfg & CFG_RCGR_SRC_DIV) + 1u;
    if (half < 2u)
        half = 2u;
    if (((cfg & CFG_RCGR_SRC_SEL) >> CFG_RCGR_SRC_SHIFT) == SRC_XO) {
        *hz = XO_HZ * 2u / half;
        return 1;
    }
    if (((cfg & CFG_RCGR_SRC_SEL) >> CFG_RCGR_SRC_SHIFT) != SRC_PLL0)
        return 1;
    if (!rd(&d->clocks, PLL_MODE, &mode) || !rd(&d->clocks, PLL_L, &l) || !rd(&d->clocks, PLL_ALPHA, &alpha))
        return 0;
    if (pll_running(mode))
        *hz = (uint32_t)(((UINT64_C(19200000) * (((uint64_t)(l & 0xFFFFu) << 16) | (alpha & 0xFFFFu))) >> 16) * 2u / half);
    return 1;
}

uint32_t dispcc_main_hz(dispcc_t* d)
{
    uint32_t hz = 0u;
    return dispcc_probe(d) && main_hz(d, &hz) ? hz : 0u;
}

int dispcc_read(dispcc_t* d, const gcc_clock_t* clock, gcc_state_t* state)
{
    if (!d || d->quarantined || !clock || clock->controller != CLOCK_CTL_DISPCC ||
        gcc_readback(&d->clocks, clock, state) != GCC_OK)
        return 0;
    /* the divider is the same at every speed, the table cannot tell them apart */
    return !dispcc_rate_group(clock) || main_hz(d, &state->hz);
}

int dispcc_verify(dispcc_t* d, const gcc_clock_t* clock, uint32_t minimum_hz)
{
    gcc_state_t a, b;
    if (!dispcc_read(d, clock, &a) || !dispcc_read(d, clock, &b) || !a.enabled || !b.enabled ||
        ((a.cbcr ^ b.cbcr) & (CBCR_CLK_ENABLE | CBCR_CLK_HW_CTL)))
        return 0;
    if (clock->kind != GCC_KIND_REQ && ((!a.on && !(a.cbcr & CBCR_CLK_HW_CTL)) || (!b.on && !(b.cbcr & CBCR_CLK_HW_CTL))))
        return 0;
    if (!minimum_hz)
        return 1;
    return dispcc_rate_group(clock) && (uint64_t)a.hz + HZ_TOLERANCE >= minimum_hz &&
           (uint64_t)b.hz + HZ_TOLERANCE >= minimum_hz;
}

/* l = 0: base clock, generator stopped (parked). The main clock leaves the generator before that stops. */
static gcc_commit_result_t main_set(dispcc_t* d, uint32_t l, uint32_t alpha)
{
    const gcc_io_t* io = &d->clocks;
    uint32_t user;
    int ok;
    if (!dispcc_probe(d) || !rd(io, PLL_USER_CTL, &user) || (user & USER_HW_VOTE))
        return GCC_COMMIT_DECLINED;
    ++d->write_sequence;
    ok = l ? pll_set(io, l, alpha) && select_source(io, MDP_CMD, SRC_PLL0, MDP_DIV) : select_source(io, MDP_CMD, SRC_XO, 1u) && pll_stop(io);
    if (ok)
        return GCC_COMMIT_OK;
    d->quarantined = 1u;
    return GCC_COMMIT_UNCERTAIN;
}

/* words: source, generator, fraction. Same speed as at the snapshot. */
int dispcc_rate_snapshot(dispcc_t* d, uint64_t words[3])
{
    uint32_t cfg, mode, l, alpha;
    if (!words || !dispcc_probe(d) || !rd(&d->clocks, MDP_CFG, &cfg) || !rd(&d->clocks, PLL_MODE, &mode) ||
        !rd(&d->clocks, PLL_L, &l) || !rd(&d->clocks, PLL_ALPHA, &alpha))
        return 0;
    words[0] = (cfg & CFG_RCGR_SRC_SEL) >> CFG_RCGR_SRC_SHIFT;
    words[1] = words[0] == SRC_PLL0 && pll_running(mode) ? l & 0xFFFFu : 0u;
    words[2] = words[1] ? alpha & 0xFFFFu : 0u;
    return 1;
}

gcc_commit_result_t dispcc_rate_restore(dispcc_t* d, const uint64_t words[3])
{
    uint64_t now[3];
    if (!words || words[0] > SRC_PLL0 || words[1] > 0xFFFFu || words[2] > 0xFFFFu || (words[0] == SRC_PLL0 && !words[1]) ||
        !dispcc_rate_snapshot(d, now))
        return GCC_COMMIT_DECLINED;
    if (!memcmp(now, words, sizeof(now)))
        return GCC_COMMIT_OK;
    return main_set(d, (uint32_t)words[1], (uint32_t)words[2]);
}

gcc_commit_result_t dispcc_branch_restore(dispcc_t* d, const gcc_clock_t* clock, int enable)
{
    gcc_state_t state;
    uint32_t i;
    if (!d || !clock || d->quarantined || !d->clocks.stall_microseconds || !dispcc_read(d, clock, &state))
        return GCC_COMMIT_DECLINED;
    if (state.enabled != (enable != 0)) {
        ++d->write_sequence;
        if ((enable ? gcc_enable(&d->clocks, clock) : gcc_disable(&d->clocks, clock)) != GCC_OK) {
            d->quarantined = 1u;
            return GCC_COMMIT_UNCERTAIN;
        }
    }
    for (i = 0u; i < WAIT_POLLS; ++i) {
        if (dispcc_read(d, clock, &state) && state.enabled == (enable != 0) &&
            (!enable || clock->kind == GCC_KIND_REQ || state.on || (state.cbcr & CBCR_CLK_HW_CTL)))
            return GCC_COMMIT_OK;
        d->clocks.stall_microseconds(d->clocks.ctx, 1u);
    }
    d->quarantined = 1u;
    return GCC_COMMIT_UNCERTAIN;
}

/* The generator of the panel link sits in the DSI block and belongs to the graphics driver. So the driver names the source, as in
 * Qualcomm's "select external source" request, and sets the same registers itself when no power driver takes the request
 * (qcdxkm8380 131640). Places from dispcc-pineapple.ko; only pclk0 has a fraction (M/N). */
gcc_commit_result_t dispcc_link_source(dispcc_t* d, const char* name, uint32_t src, uint32_t div, uint32_t m, uint32_t n)
{
    static const struct {
        const char* name;
        uint32_t cmd, fraction;
    } link[] = {{"disp_cc_mdss_pclk0_clk", 0x80A8u, 1u}, {"disp_cc_mdss_byte0_clk", 0x8108u, 0u}, {"disp_cc_mdss_esc0_clk", 0x8140u, 0u}};
    const gcc_io_t* io;
    uint32_t i, cfg, want;
    for (i = 0u; name && i < 3u && strcmp(name, link[i].name); ++i)
        ;
    if (!d || !name || i == 3u || src > 4u || div > 32u || (m && (!link[i].fraction || m >= n || n > 0xFFu)) || !dispcc_probe(d))
        return GCC_COMMIT_DECLINED;
    io = &d->clocks;
    if (!rd(io, link[i].cmd + 4u, &cfg))
        return GCC_COMMIT_DECLINED;
    want = (cfg & ~(CFG_RCGR_SRC_SEL | CFG_RCGR_SRC_DIV | CFG_RCGR_MODE)) | (src << CFG_RCGR_SRC_SHIFT) | (div ? div - 1u : 0u) |
           (m ? 0x2000u : 0u);
    ++d->write_sequence;
    if ((m && (!wr(io, link[i].cmd + 8u, m) || !wr(io, link[i].cmd + 0xCu, ~(n - m)) || !wr(io, link[i].cmd + 0x10u, ~n))) ||
        !wr(io, link[i].cmd + 4u, want) || !update(io, link[i].cmd, 0u, CMD_RCGR_UPDATE) ||
        !poll(io, link[i].cmd, CMD_RCGR_UPDATE, 0u))
        return GCC_COMMIT_UNCERTAIN;
    return GCC_COMMIT_OK;
}

/* hz 0 with update_rate: nobody uses the main clock any more, park it. Without update_rate the speed stays as it is. */
gcc_commit_result_t dispcc_commit(dispcc_t* d, const gcc_clock_t* clock, uint32_t hz, int enable, int rate_only,
                                  int update_rate, uint32_t* programmed_hz)
{
    gcc_commit_result_t result;
    gcc_state_t state;
    const dispcc_step_t* step = NULL;
    uint32_t before;
    int group = dispcc_rate_group(clock);
    if (!d || !clock || !programmed_hz || d->quarantined || clock->controller != CLOCK_CTL_DISPCC || (hz && !group) ||
        !dispcc_read(d, clock, &state))
        return GCC_COMMIT_DECLINED;
    before = d->write_sequence;
    if (group && update_rate && hz) {
        step = dispcc_step(hz);
        if (!step)
            return GCC_COMMIT_DECLINED;
        if (state.hz + HZ_TOLERANCE < step->hz || state.hz > step->hz + HZ_TOLERANCE) {
            result = main_set(d, step->l, step->alpha);
            if (result != GCC_COMMIT_OK)
                return result;
        }
        *programmed_hz = step->hz;
    }
    if (!rate_only) {
        result = dispcc_branch_restore(d, clock, enable);
        if (result != GCC_COMMIT_OK) {
            if (d->write_sequence == before)
                return result;
            d->quarantined = 1u;
            return GCC_COMMIT_UNCERTAIN;
        }
    }
    if (group && update_rate && !hz) {
        if (!enable) {
            result = main_set(d, 0u, 0u);
            if (result != GCC_COMMIT_OK)
                return result;
        }
        *programmed_hz = 0u;
    }
    if (enable && !dispcc_verify(d, clock, hz)) {
        if (d->write_sequence == before)
            return GCC_COMMIT_DECLINED;
        d->quarantined = 1u;
        return GCC_COMMIT_UNCERTAIN;
    }
    return GCC_COMMIT_OK;
}
