/* Poco F6 (SM8635): the video unit's clock block, 0x0AAF0000. Same interface as 8250/src/videocc.c, own hardware: one generator, no
 * second engine. The unit gets a third of the generator (fixed divider). Speeds, places and voltages from Android's
 * videocc-pineapple.ko, the parts it changes for "qcom,cliffs-videocc"; the block read on the phone on 2026-12-26 was untouched
 * (generator blank, both switches off). Only registers that driver names may be touched. */
#include "videocc.h"
#include "lucid_8635.h"

#define CORE_CMD 0x8000u
#define SRC_XO 0u
#define SRC_PLL0 1u
#define DIV_ONE 1u /* half steps: 1 = divided by 1 */

/* generator = 19.2 MHz * (l + alpha / 65536) = 3 * hz. level: mmcx.lvl (rate_max of the source clock), level_mxc: the higher need of
 * source clock and generator. */
static const videocc_rate_t rates[] = {
    {192000000u, 0x1Eu, 0x0000u, 56u, 56u},   /*  576 MHz */
    {211000000u, 0x20u, 0xF800u, 64u, 128u},  /*  633 MHz */
    {240000000u, 0x25u, 0x8000u, 64u, 128u},  /*  720 MHz */
    {338000000u, 0x34u, 0xD000u, 128u, 128u}, /* 1014 MHz */
    {366000000u, 0x39u, 0x3000u, 192u, 192u}, /* 1098 MHz */
    {371000000u, 0x39u, 0xF800u, 256u, 256u}, /* 1113 MHz */
    {444000000u, 0x45u, 0x6000u, 256u, 256u}, /* 1332 MHz */
    {533333333u, 0x53u, 0x5555u, 384u, 384u}, /* 1600 MHz */
};
#define RATE_CNT (sizeof(rates) / sizeof(rates[0]))

int videocc_engine(const gcc_clock_t* clock)
{
    const gcc_domain_t* d;
    if (!clock || clock->controller != CLOCK_CTL_VIDEOCC || !(d = gcc_clock_domain(clock)))
        return -1;
    return d->cmd_rcgr_offset == CORE_CMD ? 0 : -1;
}

const videocc_rate_t* videocc_select(uint32_t engine, uint32_t hz)
{
    uint32_t i;
    if (engine || !hz)
        return 0;
    for (i = 0u; i + 1u < RATE_CNT; ++i)
        if (rates[i].hz >= hz)
            break;
    return &rates[i];
}

/* bus, base and sleep clock of the block: Android switches them on when its driver starts and never off. The block may have lost them
 * with its supply, so before every use. */
int videocc_base_on(const gcc_io_t* io)
{
    static const uint32_t always[] = {0x80F4u, 0x8124u, 0x8140u};
    uint32_t i, v;
    if (!io || !io->read32 || !io->write32 || !io->barrier)
        return 0;
    for (i = 0u; i < 3u; ++i)
        if (!rd(io, always[i], &v) || (!(v & CBCR_CLK_ENABLE) && !wr(io, always[i], v | CBCR_CLK_ENABLE)))
            return 0;
    return 1;
}

int videocc_set_rate(const gcc_io_t* io, uint32_t engine, const videocc_rate_t* rate)
{
    uint32_t mode;
    if (!io || !io->read32 || !io->write32 || !io->barrier || !io->stall_microseconds || engine)
        return 0;
    if (!rate)
        return select_source(io, CORE_CMD, SRC_XO, DIV_ONE) && pll_stop(io);
    if (!rd(io, PLL_MODE, &mode))
        return 0;
    /* a running generator changes its speed while the unit works, a stopped one is started behind the base clock */
    if ((pll_running(mode) || select_source(io, CORE_CMD, SRC_XO, DIV_ONE)) && pll_set(io, rate->l, rate->alpha) &&
        select_source(io, CORE_CMD, SRC_PLL0, DIV_ONE))
        return 1;
    (void)select_source(io, CORE_CMD, SRC_XO, DIV_ONE);
    (void)pll_stop(io);
    return 0;
}
