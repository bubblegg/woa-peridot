#ifndef DISPCC_H
#define DISPCC_H

#include "commit.h"

#define DISP_CRM_PHYS UINT64_C(0x09BC3000)
#define DISP_CRM_BYTES 0x9000u
#define DISP_CRM_COMMON_PHYS UINT64_C(0x09BCEE00)
#define DISP_CRM_COMMON_BYTES 0x200u

typedef struct dispcc {
    gcc_io_t clocks, crm, common;
    uint32_t irq_enable;
    uint32_t write_sequence;
    uint8_t quarantined;
} dispcc_t;

/* CESTA owns the MDP source and its voltage scaling. Requests use the display
 * CRM software bandwidth voter; this interface never reprograms its PLL. */
int dispcc_probe(dispcc_t*);
int dispcc_rate_group(const gcc_clock_t*);
#if defined(PEP_TARGET_8635) /* 8635/src/dispcc_8635.c */
typedef struct dispcc_step {
    uint32_t hz, l, alpha, level; /* level: lowest one of mmcx.lvl and mx.lvl for this speed */
} dispcc_step_t;
const dispcc_step_t* dispcc_step(uint32_t hz); /* lowest step >= hz, NULL above the last */
uint32_t dispcc_level(uint32_t hz);
uint32_t dispcc_main_hz(dispcc_t*); /* speed the main clock has now, 0 unknown */
/* clocks of the link to the panel (pclk0, byte0, esc0): source and divider as the graphics driver names them. div in half steps + 1, 0 = as 1.
 * DECLINED: nothing written; UNCERTAIN: written, but the switch-over was not confirmed (source not running) */
gcc_commit_result_t dispcc_link_source(dispcc_t*, const char* name, uint32_t src, uint32_t div, uint32_t m, uint32_t n);
#endif
int dispcc_read(dispcc_t*, const gcc_clock_t*, gcc_state_t*);
int dispcc_verify(dispcc_t*, const gcc_clock_t*, uint32_t minimum_hz);
int dispcc_rate_snapshot(dispcc_t*, uint64_t words[3]);
gcc_commit_result_t dispcc_rate_restore(dispcc_t*, const uint64_t words[3]);
gcc_commit_result_t dispcc_branch_restore(dispcc_t*, const gcc_clock_t*, int enable);
gcc_commit_result_t dispcc_commit(dispcc_t*, const gcc_clock_t*, uint32_t hz, int enable,
                                  int rate_only, int update_rate, uint32_t* programmed_hz);

#endif
