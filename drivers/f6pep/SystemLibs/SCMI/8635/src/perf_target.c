#include "perf_target.h"

/* SM8635 EPSS blocks: Poco F6 device tree "qcom,cpufreq-epss", freq-domain0..2. */
static const perf_target_t target = {
    {UINT64_C(0x17D91000), UINT64_C(0x17D92000), UINT64_C(0x17D93000)}};

/* First CPU and number of CPUs of each domain: device tree qcom,freq-domain of cpu@0..cpu@700. */
static const uint32_t first_cpu[PERF_TARGET_DOMAINS] = {0u, 3u, 7u};
static const uint32_t cpu_count[PERF_TARGET_DOMAINS] = {3u, 4u, 1u};

const perf_target_t* perf_target(void)
{
    return &target;
}

/* Relative per-MHz capacity: device tree capacity-dmips-mhz (A520 1024, A720 1690, X4 1843). */
uint32_t perf_target_capacity(uint32_t domain)
{
    static const uint32_t capacity[PERF_TARGET_DOMAINS] = {1024u, 1690u, 1843u};
    return domain < PERF_TARGET_DOMAINS ? capacity[domain] : 0u;
}

/* Every hardware LUT level is offered to Windows. */
uint32_t perf_target_minimum_hz(uint32_t domain)
{
    return domain < PERF_TARGET_DOMAINS ? 1u : 0u;
}

int perf_target_perf_domain(uint64_t mpidr, uint32_t* domain, uint32_t* core)
{
    /* One DynamIQ cluster, MPIDR Aff1 = CPU 0..7, Aff0 = Aff2 = Aff3 = 0 (device tree reg 0x0..0x700). */
    uint64_t affinity = mpidr & UINT64_C(0xff00ffffff);
    uint32_t number = (uint32_t)((affinity >> 8) & 0xffu), i;
    if (!domain || !core || (affinity & ~UINT64_C(0xff00)) || number >= PERF_TARGET_CPUS)
        return 0;
    for (i = 0u; i < PERF_TARGET_DOMAINS; ++i)
        if (number >= first_cpu[i] && number - first_cpu[i] < cpu_count[i]) {
            *domain = i;
            *core = number - first_cpu[i];
            return 1;
        }
    return 0;
}

/* Must match Resources\CCGP, which uses the frequency domains as groups. */
int perf_target_core(uint64_t mpidr, uint32_t* domain, uint32_t* core)
{
    return perf_target_perf_domain(mpidr, domain, core);
}

/* Only the three EPSS blocks may be mapped by the performance transport. */
int perf_target_channel(uint64_t address, uint32_t bytes, int write)
{
    uint32_t i;
    (void)write;
    if (!bytes || address > UINT64_MAX - bytes)
        return 0;
    for (i = 0u; i < PERF_TARGET_DOMAINS; ++i)
        if (address >= target.domain_base[i] && address + bytes <= target.domain_base[i] + 0x1000u)
            return 1;
    return 0;
}