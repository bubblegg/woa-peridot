#include "bwmon.h"

/* SM8635 memory monitors: Poco F6 device tree qcom,bwmon-llcc@240B7300, qcom,bwmon-ddr@24091000, llcc-pmu@24095000.
 * Not verified on the chip (PEP_CAP_BUS_DCVS stays 0): a first read in this area may be what reset the phone on
 * 2026-12-23. Limits are the lowest and highest entry of llcc-freq-table and ddr-freq-table. */
#define BUS_BYTES_SEC(khz, width) ((uint64_t)(khz) * (width) * 1000u)

static const bwmon_rate_t llcc_ddr_rates[] = {
    {BUS_BYTES_SEC(466500u, 16u), BUS_BYTES_SEC(768000u, 4u)},
    {BUS_BYTES_SEC(600000u, 16u), BUS_BYTES_SEC(1555000u, 4u)},
    {BUS_BYTES_SEC(806000u, 16u), BUS_BYTES_SEC(2092000u, 4u)},
    {BUS_BYTES_SEC(933000u, 16u), BUS_BYTES_SEC(3187000u, 4u)},
    {BUS_BYTES_SEC(1066000u, 16u), BUS_BYTES_SEC(4224000u, 4u)},
};

static const bwmon_link_t llcc_ddr = {"ICBID_MASTER_LLCC", "ICBID_SLAVE_EBI1", llcc_ddr_rates,
                                      sizeof(llcc_ddr_rates) / sizeof(llcc_ddr_rates[0])};

const bwmon_target_t bwmon_targets[BWMON_COUNT] = {
    {"llcc", "\\_SB.PEP0#BWM0", "ICBID_MASTER_APPSS_PROC", "ICBID_SLAVE_LLCC", UINT64_C(0x240b7400),
     UINT64_C(0x240b7300), BUS_BYTES_SEC(300000u, 16u), BUS_BYTES_SEC(1066000u, 16u), 613u, 19200000u,
     65536u, 2u, 0xffu, 4u, 0u, &llcc_ddr},
    {"ddr", "\\_SB.PEP0#BWM2", "ICBID_MASTER_LLCC", "ICBID_SLAVE_EBI1", UINT64_C(0x24091000), 0u,
     BUS_BYTES_SEC(547000u, 4u), BUS_BYTES_SEC(4224000u, 4u), 113u, 19200000u, 65536u, 2u, 0xffu, 5u,
     0u, NULL},
};

const uint64_t lagg_base = UINT64_C(0x24095000);
const uint8_t lagg_cpu_indices[LAGG_CPUS] = {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u};