#pragma once
/* Which hardware groups a target may drive. A group is 1 only when its addresses, tables and limits were
 * checked against that chip; a group that is 0 is never mapped, read or written.
 *
 * SM8635 (Poco F6 "peridot") reuses the SM8250 family code (EPSS CPU clocks, one DynamIQ cluster) and is
 * built with PEP_TARGET_8250 and PEP_TARGET_8635. The CPU performance part is always present. */
#if defined(PEP_TARGET_8635)
#define PEP_CAP_QMP 1              /* AOP mailbox 0xC300000 (device tree power-controller@c300000), doorbell IPCC 0x406000 client 0 signal 0 */
#define PEP_CAP_RESOURCE_BACKEND 1 /* RPMh, regulators with limits, GCC clocks, GDSCs, ICB: tables made from this phone */
#define PEP_CAP_CPU_BUS 1          /* L3 follows the CPU clocks (cpu_bus_target.h), table read from the chip */
#define PEP_CAP_CPU_DDR 1          /* LLCC and DDR follow the CPU clocks too, pairs from the device tree */
#define PEP_CAP_BUS_DCVS 0         /* bandwidth monitors: not ported yet */
#else
#define PEP_CAP_QMP 1
#define PEP_CAP_RESOURCE_BACKEND 1
#define PEP_CAP_CPU_BUS 1
#define PEP_CAP_CPU_DDR 1
#define PEP_CAP_BUS_DCVS 1
#endif