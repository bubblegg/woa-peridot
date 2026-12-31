#ifndef SCMI_PERF_TARGET_H
#define SCMI_PERF_TARGET_H

#include <stdint.h>

/* SM8635: three EPSS CPU frequency domains (Cortex-A520 CPU0-2, Cortex-A720 CPU3-6, Cortex-X4 CPU7). */
#define PERF_TARGET_DOMAINS 3u
#define PERF_TARGET_CPUS 8u

typedef struct perf_target {
    uint64_t domain_base[PERF_TARGET_DOMAINS];   /* EPSS register block per domain */
} perf_target_t;

const perf_target_t* perf_target(void);
uint32_t perf_target_capacity(uint32_t domain);
uint32_t perf_target_minimum_hz(uint32_t domain);
/* CPU identity for Resources\CCGP (\_SB.CPUn): the same three groups as the frequency domains. */
int perf_target_core(uint64_t mpidr, uint32_t* domain, uint32_t* core);
/* Performance (EPSS) domain of a CPU and its index within that domain. */
int perf_target_perf_domain(uint64_t mpidr, uint32_t* domain, uint32_t* core);
int perf_target_channel(uint64_t address, uint32_t bytes, int write);

#endif
