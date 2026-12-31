/* Poco F6 (SM8635): generator 1 of the graphics clock block, the source of the controller (GMU) clock. The firmware leaves it
 * unset. Steps and values are those of Android's gpucc-cliffs.ko / clk-qcom.ko (type "Lucid evo"); tried by hand on the phone on
 * 2026-12-25: locks at once, 22.9167 x 19.2 MHz = 440 MHz, half of it drives the GMU. */
#include "gcc.h"

#define PLL1 GPUCC_PLL1_MODE
#define PLL_RESET_N 0x4u
#define PLL_VOTE_RUN 0x02000000u /* USER_CTL: run state belongs to hardware votes */

typedef struct reg_value {
    uint32_t offset, value;
} reg_value_t;

/* L (with calibration values), alpha, config x3, user upper, test upper x3; USER_CTL 7 = all outputs, as Android writes first */
static const reg_value_t setup[] = {
    {0x18u, 0x00000007u}, {0x10u, 0x44440016u}, {0x14u, 0x0000EAAAu}, {0x20u, 0x20485699u}, {0x24u, 0x00182261u},
    {0x28u, 0x82AA299Cu}, {0x1Cu, 0x00000005u}, {0x30u, 0x00000003u}, {0x34u, 0x00009000u}, {0x38u, 0x00000034u},
};

static int update(const gcc_io_t* io, uint32_t offset, uint32_t set, uint32_t clear)
{
    uint32_t v;
    return io->read32(io->ctx, offset, &v) && v != UINT32_MAX && io->write32(io->ctx, offset, (v & ~clear) | set);
}

int gpucc_pll1_start(const gcc_io_t* io)
{
    uint32_t mode, l, alpha, user, i;
    if (!io || !io->read32 || !io->write32 || !io->barrier || !io->stall_microseconds || !io->read32(io->ctx, PLL1, &mode) ||
        mode == UINT32_MAX || !io->read32(io->ctx, PLL1 + 0x10u, &l) || !io->read32(io->ctx, PLL1 + 0x14u, &alpha) ||
        !io->read32(io->ctx, PLL1 + 0x18u, &user) || (user & PLL_VOTE_RUN))
        return 0;
    if ((mode & PLL_MODE_LOCK_DET) && (mode & PLL_MODE_OUTCTRL))
        return (l & 0xFFFFu) == 0x16u && (alpha & 0xFFFFu) == 0xEAAAu; /* already runs; another rate is not ours */
    if ((l & 0xFFFFu) != 0x16u || (alpha & 0xFFFFu) != 0xEAAAu) {      /* unset: after a start, or after the block lost its power */
        for (i = 0u; i < sizeof(setup) / sizeof(setup[0]); ++i)
            if (!io->write32(io->ctx, PLL1 + setup[i].offset, setup[i].value))
                return 0;
        if (!update(io, PLL1, 0u, PLL_MODE_OUTCTRL) || !io->write32(io->ctx, PLL1 + 4u, 0u))
            return 0;
        io->barrier(io->ctx);
    }
    if (!update(io, PLL1, PLL_RESET_N, 0u) || !io->write32(io->ctx, PLL1 + 4u, 1u))
        return 0;
    io->barrier(io->ctx);
    for (i = 0u; i < 200u; ++i) {
        if (!io->read32(io->ctx, PLL1, &mode))
            break;
        if (mode & PLL_MODE_LOCK_DET) {
            if (!update(io, PLL1, PLL_MODE_OUTCTRL, 0u))
                break;
            io->barrier(io->ctx);
            return 1;
        }
        io->stall_microseconds(io->ctx, 1u);
    }
    (void)io->write32(io->ctx, PLL1 + 4u, 0u); /* did not lock: standby, nothing was switched to it */
    return 0;
}

/* 1: the clock's rate generator already runs from the base clock (19.2 MHz). */
int gpucc_rate_parked(const gcc_io_t* io, const gcc_clock_t* clock)
{
    const gcc_domain_t* d = gcc_clock_domain(clock);
    uint32_t cfg;
    return d && io->read32(io->ctx, d->cmd_rcgr_offset + 4u, &cfg) && !((cfg >> 8) & 7u);
}

/* Before a source stops, its rate generator goes back to the base clock (clk-qcom.ko does the same: enable_safe_config is set on
 * both). Needed: with a rate left on a stopped source the main switch hangs half-way at its next start (phone, 2026-12-25:
 * 10 of 10 starts good when parked, the second one hung when not). The old source must still run here. */
int gpucc_rate_park(const gcc_io_t* io, const gcc_clock_t* clock)
{
    const gcc_domain_t* d = gcc_clock_domain(clock);
    return d && d->freq_cnt && gcc_freqs[d->freq_first].src_kind == GCC_SRC_XO &&
           gcc_set_freq(io, clock, &gcc_freqs[d->freq_first]) == GCC_OK && gpucc_rate_parked(io, clock);
}

/* The caller has parked every rate that uses it. */
int gpucc_pll1_stop(const gcc_io_t* io)
{
    uint32_t mode;
    if (!io || !io->read32 || !io->write32 || !io->barrier || !io->read32(io->ctx, PLL1, &mode) || mode == UINT32_MAX)
        return 0;
    if (!(mode & (PLL_MODE_OUTCTRL | PLL_MODE_LOCK_DET)))
        return 1;
    if (!update(io, PLL1, 0u, PLL_MODE_OUTCTRL) || !io->write32(io->ctx, PLL1 + 4u, 0u))
        return 0;
    io->barrier(io->ctx);
    return 1;
}
