/* Poco F6 (SM8635): clock generator type "Lucid evo" as the screen's and the video unit's clock blocks have it, generator 0 at offset 0
 * of the block. Steps as in alpha_pll_lucid_evo_configure / _set_rate of Android's clk-qcom.ko. Included by one .c file per block. */
#ifndef LUCID_8635_H
#define LUCID_8635_H
#include "gcc.h"

#define PLL_MODE 0x00u
#define PLL_OPMODE 0x04u
#define PLL_L 0x10u
#define PLL_ALPHA 0x14u
#define PLL_USER_CTL 0x18u
#define MODE_RESET_N 0x4u
#define MODE_LATCHED 0x2000u
#define MODE_LATCH 0x4000u
#define USER_HW_VOTE 0x02000000u /* run state belongs to hardware votes */

#define WAIT_POLLS 2000u

/* disp_cc_pll0_config and video_cc_pll0_config_cliffs (the same); the running firmware uses them for the screen too (read on the phone, 2026-12-26). L carries the calibration
 * values in its upper half. */
static const struct {
    uint32_t offset, value;
} setup[] = {
    {0x18u, 0x00000007u}, {0x10u, 0x44440000u}, {0x20u, 0x20485699u}, {0x24u, 0x00182261u}, {0x28u, 0x82AA299Cu},
    {0x1Cu, 0x00000005u}, {0x30u, 0x00000003u}, {0x34u, 0x00009000u}, {0x38u, 0x00000034u},
};

static int rd(const gcc_io_t* io, uint32_t off, uint32_t* value)
{
    return io->read32 && io->read32(io->ctx, off, value) && *value != UINT32_MAX;
}

static int wr(const gcc_io_t* io, uint32_t off, uint32_t value)
{
    if (!io->write32 || !io->barrier || !io->write32(io->ctx, off, value))
        return 0;
    io->barrier(io->ctx);
    return 1;
}

static int update(const gcc_io_t* io, uint32_t off, uint32_t mask, uint32_t bits)
{
    uint32_t v;
    return rd(io, off, &v) && wr(io, off, (v & ~mask) | bits);
}

static int poll(const gcc_io_t* io, uint32_t off, uint32_t mask, uint32_t want)
{
    uint32_t i, v;
    if (!io->stall_microseconds)
        return 0;
    for (i = 0u; i < WAIT_POLLS; ++i) {
        if (!rd(io, off, &v))
            return 0;
        if ((v & mask) == want)
            return 1;
        io->stall_microseconds(io->ctx, 1u);
    }
    return 0;
}

static int pll_running(uint32_t mode)
{
    return (mode & PLL_MODE_LOCK_DET) && (mode & PLL_MODE_OUTCTRL);
}

static int select_source(const gcc_io_t* io, uint32_t cmd, uint32_t src, uint32_t div)
{
    uint32_t cfg, want;
    if (!rd(io, cmd + RCG_CFG_OFFSET, &cfg) || !poll(io, cmd, CMD_RCGR_UPDATE, 0u))
        return 0;
    want = (cfg & ~(CFG_RCGR_SRC_SEL | CFG_RCGR_SRC_DIV | CFG_RCGR_MODE)) | (src << CFG_RCGR_SRC_SHIFT) | div;
    if (want == cfg)
        return 1;
    return wr(io, cmd + RCG_CFG_OFFSET, want) && update(io, cmd, 0u, CMD_RCGR_UPDATE) && poll(io, cmd, CMD_RCGR_UPDATE, 0u);
}

static int pll_stop(const gcc_io_t* io)
{
    uint32_t mode;
    if (!rd(io, PLL_MODE, &mode))
        return 0;
    if (!(mode & (PLL_MODE_LOCK_DET | PLL_MODE_OUTCTRL)))
        return 1;
    return update(io, PLL_MODE, PLL_MODE_OUTCTRL, 0u) && wr(io, PLL_OPMODE, 0u);
}

/* generator 0 to this speed, running or not. 0: it does not run as wanted. */
static int pll_set(const gcc_io_t* io, uint32_t l, uint32_t alpha)
{
    uint32_t mode, now_l, now_alpha, i;
    if (!rd(io, PLL_MODE, &mode) || !rd(io, PLL_L, &now_l) || !rd(io, PLL_ALPHA, &now_alpha))
        return 0;
    if ((now_l & 0xFFFFu) != l || (now_alpha & 0xFFFFu) != alpha) {
        if (!(now_l & 0xFFFFu)) { /* unset: the block had lost its power */
            for (i = 0u; i < sizeof(setup) / sizeof(setup[0]); ++i)
                if (!wr(io, setup[i].offset, setup[i].value))
                    return 0;
            if (!update(io, PLL_MODE, PLL_MODE_OUTCTRL, 0u) || !wr(io, PLL_OPMODE, 0u))
                return 0;
        }
        if (!update(io, PLL_L, 0xFFFFu, l) || !wr(io, PLL_ALPHA, alpha) || !rd(io, PLL_MODE, &mode))
            return 0;
        if (mode & MODE_RESET_N) {
            if (!update(io, PLL_MODE, 0u, MODE_LATCH))
                return 0;
            io->stall_microseconds(io->ctx, 1u);
            i = (uint32_t)poll(io, PLL_MODE, MODE_LATCHED, MODE_LATCHED);
            if (!update(io, PLL_MODE, MODE_LATCH, 0u) || !i)
                return 0;
        }
    }
    if (pll_running(mode))
        return poll(io, PLL_MODE, PLL_MODE_LOCK_DET, PLL_MODE_LOCK_DET);
    return update(io, PLL_MODE, 0u, MODE_RESET_N) && wr(io, PLL_OPMODE, 1u) &&
           poll(io, PLL_MODE, PLL_MODE_LOCK_DET, PLL_MODE_LOCK_DET) && update(io, PLL_MODE, 0u, PLL_MODE_OUTCTRL);
}
#endif
