/* Poco F6: what the PEP reports as covered at the start. The first supply is also the one it reads to prove that the
 * request channel works. */
#include "platform_resources.h"

const char* const platform_rail_names[] = {
    "PPP_RESOURCE_ID_LDO23_B", /* touch, 1.8 V */
    "PPP_RESOURCE_ID_LDO13_B", /* touch, 3.3 V */
};
const unsigned int platform_rail_cnt = sizeof(platform_rail_names) / sizeof(platform_rail_names[0]);

const dsdt_route_t platform_routes[] = {
    {"ICBID_MASTER_APPSS_PROC", "ICBID_SLAVE_LLCC"}, {"ICBID_MASTER_LLCC", "ICBID_SLAVE_EBI1"},
    {"ICBID_MASTER_APPSS_PROC", "ICBID_SLAVE_QUP_0"}, {"ICBID_MASTER_APPSS_PROC", "ICBID_SLAVE_QUP_1"},
    {"ICBID_MASTER_QUP_0", "ICBID_SLAVE_EBI1"}, {"ICBID_MASTER_QUP_1", "ICBID_SLAVE_EBI1"},
    {"ICBID_MASTER_APPSS_PROC", "ICBID_SLAVE_UFS_MEM_CFG"}, {"ICBID_MASTER_UFS_MEM", "ICBID_SLAVE_EBI1"},
    {"ICBID_MASTER_APPSS_PROC", "ICBID_SLAVE_USB3_0"}, {"ICBID_MASTER_USB3_0", "ICBID_SLAVE_EBI1"},
};
const unsigned int platform_route_cnt = sizeof(platform_routes) / sizeof(platform_routes[0]);

const char* const platform_clock_names[] = {
    "gcc_qupv3_wrap0_core_clk", "gcc_qupv3_wrap0_core_2x_clk", "gcc_qupv3_wrap_0_m_ahb_clk", "gcc_qupv3_wrap_0_s_ahb_clk",
    "gcc_qupv3_wrap1_core_clk", "gcc_qupv3_wrap1_core_2x_clk", "gcc_qupv3_wrap_1_m_ahb_clk", "gcc_qupv3_wrap_1_s_ahb_clk",
    "gcc_ufs_phy_ahb_clk", "gcc_ufs_phy_axi_clk", "gcc_usb30_prim_master_clk", "gcc_usb30_prim_mock_utmi_clk",
};
const unsigned int platform_clock_cnt = sizeof(platform_clock_names) / sizeof(platform_clock_names[0]);

const unsigned short platform_tlmm_pins[] = {52u};
const unsigned int platform_tlmm_pin_cnt = 1u;
