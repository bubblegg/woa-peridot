/* The USB-C connector: takes the port's state from the ADSP (UCSI) and reports it to UcmCx, which tells URS0 whether to load the
 * host or the device side of the controller.
 *
 * Device role also needs the controller to be told that VBUS is there (VBUS is not wired to the DWC3 core): QSCRATCH HS_PHY_CTRL
 * 0x0A6F8810 UTMI_OTG_VBUS_VALID bit 20 (as dwc3_override_vbus_status in the phone's dwc3-msm.ko) and SW_SESSVLD_SEL bit 28.
 * QSCRATCH is only touched while the controller is powered and clocked; reading it otherwise hangs the bus: GDSC 0x139004 bit 31 =
 * on, master clock 0x139018 bit 31 = off. The 5 V for devices is switched by the ADSP itself. */
#include "f6pmgl.h"

#define GCC_USB_PAGE 0x00139000ull
#define GCC_GDSCR 0x004
#define GCC_MASTER_CBCR 0x018
#define QSCRATCH_PAGE 0x0A6F8000ull
#define DWC3_PAGE 0x0A60C000ull
#define DWC3_DCFG 0x700     /* bits 3-9: our address, given by the host */
#define DWC3_DALEPENA 0x720 /* endpoints in use; bits 0-1 = endpoint 0, the others only after SET_CONFIGURATION */
#define QS_HS_PHY_CTRL 0x810
#define QS_VBUS_BITS ((1u << 20) | (1u << 28))
#define START_DELAY_MS 2000u /* URS0 starts after us and must have found the connector */
#define SLOW_MS 8000u
#define SETTLE_MS 1500u      /* URS takes a stack away or loads one */
#define FALLBACK_MS 15000u   /* no word from the ADSP by then: device role, so that the PC link works */

static const char* const role_name[] = { "nothing", "host", "device" };

typedef struct { dev_ctx_t* c; } conn_ctx_t;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(conn_ctx_t, get_conn)

static EVT_UCM_CONNECTOR_SET_DATA_ROLE evt_set_data_role;

static volatile UCHAR* io_map(ULONGLONG pa)
{
    PHYSICAL_ADDRESS p;
    p.QuadPart = (LONGLONG)pa;
    return (volatile UCHAR*)MmMapIoSpaceEx(p, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
}

static BOOLEAN controller_on(const dev_ctx_t* c)
{
    return (READ_REGISTER_ULONG((volatile ULONG*)(c->gcc + GCC_GDSCR)) & 0x80000000u) &&
           !(READ_REGISTER_ULONG((volatile ULONG*)(c->gcc + GCC_MASTER_CBCR)) & 0x80000000u);
}

BOOLEAN port_configured(dev_ctx_t* c)
{
    if (c->role != ROLE_DEVICE || !controller_on(c)) return FALSE;
    return (READ_REGISTER_ULONG((volatile ULONG*)(c->dwc + DWC3_DCFG)) & 0x3F8u) &&
           (READ_REGISTER_ULONG((volatile ULONG*)(c->dwc + DWC3_DALEPENA)) & ~3u);
}

/* does nothing while the controller is off */
static VOID vbus_override(dev_ctx_t* c, BOOLEAN on)
{
    ULONG v, want;
    if (!controller_on(c)) return;
    v = READ_REGISTER_ULONG((volatile ULONG*)(c->qs + QS_HS_PHY_CTRL));
    want = on ? v | QS_VBUS_BITS : v & ~QS_VBUS_BITS;
    if (want != v) WRITE_REGISTER_ULONG((volatile ULONG*)(c->qs + QS_HS_PHY_CTRL), want);
}

/* Windows asks for the other role (PD data role swap); the thread answers with UcmConnectorDataDirectionChanged */
_Use_decl_annotations_
static NTSTATUS evt_set_data_role(UCMCONNECTOR connector, UCM_DATA_ROLE role)
{
    dev_ctx_t* c = get_conn(connector)->c;
    InterlockedExchange(&c->swap_to, role == UcmDataRoleDfp ? ROLE_HOST : ROLE_DEVICE);
    KeSetEvent(&c->wake, IO_NO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}

NTSTATUS port_create(dev_ctx_t* c)
{
    if (!c->connector) {
        UCM_CONNECTOR_CONFIG cfg;
        UCM_CONNECTOR_TYPEC_CONFIG tc;
        WDF_OBJECT_ATTRIBUTES a;
        NTSTATUS st;
        UCM_CONNECTOR_TYPEC_CONFIG_INIT(&tc, UcmTypeCOperatingModeDrp, UcmTypeCCurrentDefaultUsb);
        tc.EvtSetDataRole = evt_set_data_role;
        UCM_CONNECTOR_CONFIG_INIT(&cfg, 0);
        cfg.TypeCConfig = &tc;
        WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, conn_ctx_t);
        st = UcmConnectorCreate(c->dev, &cfg, &a, &c->connector);
        if (!NT_SUCCESS(st)) return st;
        get_conn(c->connector)->c = c;
    }
    c->gcc = io_map(GCC_USB_PAGE);
    c->qs = io_map(QSCRATCH_PAGE);
    c->dwc = io_map(DWC3_PAGE);
    return c->gcc && c->qs && c->dwc ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

VOID port_unmap(dev_ctx_t* c)
{
    if (c->gcc) MmUnmapIoSpace((PVOID)c->gcc, 0x1000);
    if (c->qs) MmUnmapIoSpace((PVOID)c->qs, 0x1000);
    if (c->dwc) MmUnmapIoSpace((PVOID)c->dwc, 0x1000);
    c->gcc = c->qs = c->dwc = NULL;
}

/* the port changed: read its state and confirm, until there is nothing new */
VOID port_read(dev_ctx_t* c)
{
    ULONG i, cci;
    for (i = 0; i < 8; i++) {
        USHORT w;
        ULONG mode, partner;
        if (!ucsi_cmd(c, 0x12 | (1ull << 16), "GET_CONNECTOR_STATUS")) return;
        if (RtlCompareMemory(c->cs, c->ucsi + 16, sizeof(c->cs)) != sizeof(c->cs)) say_hex("port:", c->ucsi + 16, sizeof(c->cs));
        RtlCopyMemory(c->cs, c->ucsi + 16, sizeof(c->cs));
        RtlCopyMemory(&w, c->cs + 2, 2);
        mode = w & 7;             /* 1 USB default, 2 BC 1.2, 3 PD, 4 1.5 A, 5 3 A */
        partner = w >> 13;        /* 1 host, 2 device, 3 powered cable, 4 powered cable and device, 5 debug, 6 audio */
        c->want = !(w & 8) ? ROLE_NONE : partner == 1 ? ROLE_DEVICE : partner == 2 || partner == 4 ? ROLE_HOST : ROLE_NONE;
        c->want_known = TRUE;
        c->adv = mode == 3 || mode == 5 ? UcmTypeCCurrent3000mA : mode == 4 ? UcmTypeCCurrent1500mA : UcmTypeCCurrentDefaultUsb;
        RtlCopyMemory(&cci, c->ucsi + 4, 4);
        if (!(cci & 0xFE)) return; /* no change left to confirm */
        if (!ucsi_cmd(c, 4 | (1ull << 16), NULL)) return; /* ACK_CC_CI: connector change */
    }
    say("port: still changing after %u reads", i);
}

VOID port_detach(dev_ctx_t* c)
{
    if (c->role == ROLE_NONE) return;
    if (c->role == ROLE_DEVICE && c->gcc && c->qs) vbus_override(c, FALSE);
    (VOID)UcmConnectorTypeCDetach(c->connector);
    c->role = ROLE_NONE;
    c->chg = 0; /* unknown for the next partner */
    c->slow_since = 0;
}

/* what the battery values say about the supply; slow = less than 7.5 W */
VOID port_power(dev_ctx_t* c)
{
    UCM_CHARGING_STATE s = UcmChargingStateNotCharging;
    BOOLEAN sink = !(c->cs[2] & 0x10); /* power direction: 0 = we take power */
    if (sink && c->usb[U_ONLINE])
        s = (ULONGLONG)c->usb[U_VOLT_MAX] / 1000 * (c->usb[U_CURR_MAX] / 1000) < 7500000ull ? UcmChargingStateSlowCharging : UcmChargingStateNominalCharging;
    /* a supply starts at 5 V and little current and agrees on more a moment later: "slow" only when it stays so, otherwise Windows warns each time */
    if (s != UcmChargingStateSlowCharging) c->slow_since = 0;
    else {
        if (!c->slow_since) c->slow_since = now_ms();
        if (now_ms() - c->slow_since < SLOW_MS) return;
    }
    if (s == c->chg) return;
    c->chg = s;
    if (c->role != ROLE_NONE) (VOID)UcmConnectorChargingStateChanged(c->connector, s);
}

/* SET_UOR: bit 23 swap to host, bit 24 to device, bit 25 accept swaps of the partner */
static BOOLEAN set_uor(dev_ctx_t* c, role_t to)
{
    if (!c->ucsi_ok || !ucsi_cmd(c, 9 | (1ull << 16) | (to == ROLE_HOST ? 1ull << 23 : 1ull << 24) | (1ull << 25), "SET_UOR")) return FALSE;
    port_read(c);
    return c->want == to;
}

BOOLEAN port_take_host(dev_ctx_t* c)
{
    return set_uor(c, ROLE_HOST);
}

VOID port_swap(dev_ctx_t* c)
{
    ULONG to = (ULONG)InterlockedExchange(&c->swap_to, 0);
    if (!to || c->role == ROLE_NONE) return;
    if (to != (ULONG)c->role) {
        if (set_uor(c, (role_t)to)) {
            vbus_override(c, to == ROLE_DEVICE);
            c->role = (role_t)to;
            c->vbus_until = now_ms() + 60000;
            say("role swapped by Windows: %s", role_name[to]);
            UcmConnectorDataDirectionChanged(c->connector, TRUE, to == ROLE_HOST ? UcmDataRoleDfp : UcmDataRoleUfp);
            return;
        }
    }
    UcmConnectorDataDirectionChanged(c->connector, to == (ULONG)c->role, c->role == ROLE_HOST ? UcmDataRoleDfp : UcmDataRoleUfp);
}

/* brings Windows' view in line with the port; sets the time for the next look */
BOOLEAN port_apply(dev_ctx_t* c)
{
    ULONGLONG age = now_ms() - c->started;
    if (age < START_DELAY_MS) return pause(c, (ULONG)(START_DELAY_MS - age));
    if (c->woke) { /* system sleep: the function side lost its set-up, load it anew */
        c->woke = FALSE;
        if (c->role != ROLE_NONE) {
            port_detach(c);
            if (pause(c, SETTLE_MS)) return TRUE;
        }
    }
    if (!c->want_known && age > FALLBACK_MS) {
        say("no word about the port: device role as a fallback");
        c->want = ROLE_DEVICE;
        c->want_known = TRUE;
        c->adv = UcmTypeCCurrentDefaultUsb;
    }
    if (c->want_known && c->want != c->role) {
        role_t want = c->want;
        if (c->role != ROLE_NONE) {
            say("port: %s role ends", role_name[c->role]);
            port_detach(c);
            if (pause(c, SETTLE_MS)) return TRUE;
            want = c->want; /* may have changed meanwhile */
        }
        if (want != ROLE_NONE) {
            UCM_CONNECTOR_TYPEC_ATTACH_PARAMS p;
            NTSTATUS st;
            UCM_CONNECTOR_TYPEC_ATTACH_PARAMS_INIT(&p, want == ROLE_HOST ? UcmTypeCPartnerUfp : UcmTypeCPartnerDfp);
            p.CurrentAdvertisement = want == ROLE_HOST ? UcmTypeCCurrentDefaultUsb : c->adv;
            p.ChargingState = c->chg ? c->chg : UcmChargingStateNotCharging;
            st = UcmConnectorTypeCAttach(c->connector, &p);
            c->role = want; /* also on failure: not to be repeated all the time */
            c->vbus_until = now_ms() + 60000;
            say("port: %s role, status %08X", role_name[want], st);
            if (pause(c, SETTLE_MS)) return TRUE;
        }
    }
    if (c->role == ROLE_DEVICE && now_ms() < c->vbus_until) vbus_override(c, TRUE); /* again if the function driver reset the block */
    return FALSE;
}
