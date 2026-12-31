#ifndef VIDEOCC_H
#define VIDEOCC_H
/* SM8250 VIDEO_CC rate owner: the two Lucid PLLs (PLL0 -> mvs0/mvs0c, PLL1 -> mvs1) and their RCGs. */

#include "gcc.h"

#if defined(PEP_TARGET_8635) /* 8635/src/videocc_8635.c */
#define VIDEOCC_ENGINES 1u
#else
#define VIDEOCC_ENGINES 2u
#endif

typedef struct videocc_rate {
    uint32_t hz;    /* core branch rate (PLL / 3), the unit of the ACPI requests. */
    uint32_t l;     /* PLL = 19.2 MHz * (l + alpha / 65536). */
    uint32_t alpha;
    uint32_t level; /* minimum RPMh level of VDD_MMCX. */
#if defined(PEP_TARGET_8635)
    uint32_t level_mxc; /* and of VDD_MXC, the generator hangs on it */
#endif
} videocc_rate_t;

/* engine (0: mvs0/mvs0c, 1: mvs1) whose PLL feeds this branch, or -1. */
int videocc_engine(const gcc_clock_t* clock);
/* lowest rate >= hz; a request above the SM8250 maximum gets the maximum. NULL for hz 0. */
const videocc_rate_t* videocc_select(uint32_t engine, uint32_t hz);
/* run the engine's RCG from its PLL at this rate; rate NULL: RCG on XO, PLL stopped. A failed start
 * leaves the RCG on XO and returns 0. */
int videocc_set_rate(const gcc_io_t* io, uint32_t engine, const videocc_rate_t* rate);
#if defined(PEP_TARGET_8635)
int videocc_base_on(const gcc_io_t* io); /* clocks of the block that Android keeps on all the time */
#endif

#endif
