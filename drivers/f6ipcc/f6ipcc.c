/* f6ipcc: the doorbell between the processors of the Poco F6 (peridot, SM8635) for Qualcomm's own drivers. ACPI\F6WA0008 (\_SB.IPCC).
 *
 * Qualcomm's connection driver (qcglink7280) does not touch the doorbell block itself, it asks the driver behind \Device\IPCC. The
 * official one (qcipcc7280) cannot be used here: it has its addresses built in, our side at 0x408000, and on this chip that is another
 * processor's; ours is 0x406000 (device tree: qcom,ipcc@406000, SPI 229). This driver offers the same five functions, read from
 * qcipcc7280 and from the places where qcglink7280 calls them, and takes address and interrupt from ACPI.
 *
 *   open(&handle, group)                                   group 0 = the processors; the others (PCIe, ...) nobody here needs
 *   close(&handle)
 *   listen(handle, processor, first, last, callback, value)  callback(value, processor, signal), at DISPATCH_LEVEL
 *   unlisten(handle, processor, first, last)
 *   ring(handle, processor, first, last)
 *
 * Going to sleep ends every sign-up, as in qcipcc7280 (39f0): qcglink7280 never signs off, but signs up again after waking. Keeping the
 * list refused that with STATUS_ALREADY_REGISTERED, so no connection came back and the Wi-Fi driver crashed 12 s later (2026-12-25).
 *
 * Second role: upper filter of Qualcomm's router (qcipcrouter7280, ACPI\QCOM0A0D, package f6rtr). When the system goes down the router closes
 * its channels and frees them at once, without waiting for the other processor's confirmation (8df0). A confirmation that arrives before
 * qcglink7280 has gone down too, some 0.2 ms, was delivered into the freed channel: blue screen 0xD1 in qcipcrouter7280+b284 on hibernating
 * (2026-12-25). As a filter we hear of it before the router: from then on signals are only noted, not delivered.
 *
 * Log: C:\f6dev\logs\f6ipcc.log
 */
#include <ntddk.h>
#include <wdf.h>
#include <wdmsec.h>
#include <ntstrsafe.h>

#define IPCC_LEN 0x1000u
#define IPCC_SEND 0x0Cu
#define IPCC_RECV 0x10u
#define IPCC_ENABLE 0x14u
#define IPCC_DISABLE 0x18u
#define IPCC_CLEAR 0x1Cu
#define IPCC_NONE 0xFFFFFFFFu
#define ID(proc, sig) ((ULONG)(proc) << 16 | (ULONG)(sig))
#define MAX_PROC 64
#define MAX_SIG 32
#define SLOTS 32u

/* {2130e2ee-62f7-4e86-af75-0aa920ef6422} */
static const GUID IPCC_GUID = { 0x2130e2ee, 0x62f7, 0x4e86, { 0xaf, 0x75, 0x0a, 0xa9, 0x20, 0xef, 0x64, 0x22 } };

typedef VOID (*ring_cb_t)(PVOID value, int proc, int sig);
typedef struct {
    INTERFACE head;
    NTSTATUS (*open)(PVOID* handle, int group);
    NTSTATUS (*close)(PVOID* handle);
    NTSTATUS (*listen)(PVOID handle, int proc, ULONG first, ULONG last, ring_cb_t cb, PVOID value);
    NTSTATUS (*unlisten)(PVOID handle, int proc, ULONG first, ULONG last);
    NTSTATUS (*ring)(PVOID handle, int proc, ULONG first, ULONG last);
    PVOID spare;
} ipcc_if_t;
C_ASSERT(sizeof(ipcc_if_t) == 0x50 && FIELD_OFFSET(ipcc_if_t, open) == 0x20 && FIELD_OFFSET(ipcc_if_t, ring) == 0x40);

typedef struct { ring_cb_t cb; PVOID value; ULONG id; volatile LONG due; ULONG count; } slot_t; /* cb = NULL: free */
typedef struct {
    PUCHAR reg;
    WDFINTERRUPT irq;
    BOOLEAN on;                /* between D0 entry and D0 exit */
    slot_t slot[SLOTS];
    ULONG stray, stray_id;     /* signals nobody listens to */
} dev_ctx_t;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(dev_ctx_t, get_ctx)

static dev_ctx_t* volatile g_dev; /* the chip has one block */
static volatile LONG g_quiet;      /* the router is gone, the system is going down: deliver nothing */

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD evt_add;
EVT_WDF_DEVICE_PREPARE_HARDWARE evt_prepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE evt_release;
EVT_WDF_DEVICE_D0_ENTRY_POST_INTERRUPTS_ENABLED evt_d0_post;
EVT_WDF_DEVICE_D0_EXIT_PRE_INTERRUPTS_DISABLED evt_d0_pre;
EVT_WDF_DEVICE_D0_ENTRY evt_router_on;
EVT_WDF_DEVICE_D0_EXIT evt_router_off;
EVT_WDF_INTERRUPT_ISR evt_isr;
EVT_WDF_INTERRUPT_DPC evt_dpc;

static VOID say(_In_z_ _Printf_format_string_ PCSTR fmt, ...)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\??\\C:\\f6dev\\logs\\f6ipcc.log");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    CHAR line[200];
    LARGE_INTEGER now;
    TIME_FIELDS tf;
    size_t n = 0;
    va_list ap;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    KeQuerySystemTime(&now);
    ExSystemTimeToLocalTime(&now, &now);
    RtlTimeToTimeFields(&now, &tf);
    (VOID)RtlStringCbPrintfA(line, sizeof(line), "%02u:%02u:%02u.%03u ", tf.Hour, tf.Minute, tf.Second, tf.Milliseconds);
    (VOID)RtlStringCbLengthA(line, sizeof(line), &n);
    va_start(ap, fmt);
    (VOID)RtlStringCbVPrintfA(line + n, sizeof(line) - n - 2, fmt, ap);
    va_end(ap);
    (VOID)RtlStringCbCatA(line, sizeof(line), "\r\n");
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
        (VOID)RtlStringCbLengthA(line, sizeof(line), &n);
        (VOID)ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
        ZwClose(h);
    }
}

static __forceinline ULONG rd(const dev_ctx_t* c, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG*)(c->reg + o)); }
static __forceinline VOID wr(const dev_ctx_t* c, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG*)(c->reg + o), v); }

/* ---------------- the five functions ---------------- */
static BOOLEAN bad(const dev_ctx_t* c, int proc, ULONG first, ULONG last)
{
    return !c || c != g_dev || proc < 0 || proc >= MAX_PROC || first > last || last >= MAX_SIG;
}

static NTSTATUS ipcc_open(PVOID* handle, int group)
{
    dev_ctx_t* c = g_dev;
    if (!handle) return STATUS_INVALID_PARAMETER;
    *handle = NULL;
    if (!c) return STATUS_DEVICE_NOT_READY;
    if (group) { say("group %d wanted: not supported", group); return STATUS_NOT_SUPPORTED; }
    *handle = c;
    say("opened");
    return STATUS_SUCCESS;
}

static NTSTATUS ipcc_close(PVOID* handle)
{
    if (!handle || !*handle) return STATUS_INVALID_PARAMETER;
    *handle = NULL;
    say("closed");
    return STATUS_SUCCESS;
}

static NTSTATUS ipcc_unlisten(PVOID handle, int proc, ULONG first, ULONG last)
{
    dev_ctx_t* c = handle;
    ULONG s, i;
    if (bad(c, proc, first, last)) return STATUS_INVALID_PARAMETER;
    WdfInterruptAcquireLock(c->irq);
    for (s = first; s <= last; s++)
        for (i = 0; i < SLOTS; i++)
            if (c->slot[i].cb && c->slot[i].id == ID(proc, s)) {
                if (c->on) wr(c, IPCC_DISABLE, ID(proc, s));
                c->slot[i].cb = NULL;
                c->slot[i].due = 0;
            }
    WdfInterruptReleaseLock(c->irq);
    if (KeGetCurrentIrql() == PASSIVE_LEVEL) KeFlushQueuedDpcs(); /* a callback that is running now has ended when we return */
    say("processor %d, signals %u-%u: no longer wanted", proc, first, last);
    return STATUS_SUCCESS;
}

static NTSTATUS ipcc_listen(PVOID handle, int proc, ULONG first, ULONG last, ring_cb_t cb, PVOID value)
{
    dev_ctx_t* c = handle;
    ULONG s, i, room = 0;
    NTSTATUS st = STATUS_SUCCESS;
    if (bad(c, proc, first, last) || !cb) return STATUS_INVALID_PARAMETER;
    WdfInterruptAcquireLock(c->irq);
    for (i = 0; i < SLOTS; i++) {
        if (!c->slot[i].cb) room++;
        else if (c->slot[i].id >= ID(proc, first) && c->slot[i].id <= ID(proc, last)) st = STATUS_ALREADY_REGISTERED;
    }
    if (NT_SUCCESS(st) && room < last - first + 1) st = STATUS_INSUFFICIENT_RESOURCES;
    for (s = first, i = 0; NT_SUCCESS(st) && s <= last; i++) {
        if (c->slot[i].cb) continue; /* there is room, so i stays inside */
        c->slot[i].id = ID(proc, s);
        c->slot[i].value = value;
        c->slot[i].due = 0;
        c->slot[i].count = 0;
        c->slot[i].cb = cb;
        if (c->on) wr(c, IPCC_ENABLE, ID(proc, s));
        s++;
    }
    WdfInterruptReleaseLock(c->irq);
    say("processor %d, signals %u-%u: listening, %08X", proc, first, last, st);
    return st;
}

static NTSTATUS ipcc_ring(PVOID handle, int proc, ULONG first, ULONG last)
{
    dev_ctx_t* c = handle;
    ULONG s;
    if (bad(c, proc, first, last)) return STATUS_INVALID_PARAMETER;
    if (!c->on) return STATUS_DEVICE_NOT_READY;
    KeMemoryBarrier(); /* what the signal announces is in memory first */
    for (s = first; s <= last; s++) wr(c, IPCC_SEND, ID(proc, s));
    return STATUS_SUCCESS;
}

/* ---------------- interrupt ---------------- */
_Use_decl_annotations_
BOOLEAN evt_isr(WDFINTERRUPT irq, ULONG msg)
{
    dev_ctx_t* c = get_ctx(WdfInterruptGetDevice(irq));
    ULONG n, i, v;
    BOOLEAN mine = FALSE;
    UNREFERENCED_PARAMETER(msg);
    for (n = 0; n < 64; n++) {
        v = rd(c, IPCC_RECV);
        if (v == IPCC_NONE) break;
        mine = TRUE;
        wr(c, IPCC_CLEAR, v);
        for (i = 0; i < SLOTS; i++) if (c->slot[i].cb && c->slot[i].id == v) break;
        if (i < SLOTS) { c->slot[i].due = 1; c->slot[i].count++; }
        else { wr(c, IPCC_DISABLE, v); c->stray++; c->stray_id = v; } /* left over from the firmware */
    }
    if (mine) (VOID)WdfInterruptQueueDpcForIsr(irq);
    return mine;
}

_Use_decl_annotations_
VOID evt_dpc(WDFINTERRUPT irq, WDFOBJECT obj)
{
    dev_ctx_t* c = get_ctx(WdfInterruptGetDevice(irq));
    ULONG i;
    UNREFERENCED_PARAMETER(obj);
    for (i = 0; i < SLOTS; i++) {
        ring_cb_t cb = NULL;
        PVOID value = NULL;
        ULONG id = 0;
        if (g_quiet) return; /* what is due stays due */
        if (!c->slot[i].due) continue;
        WdfInterruptAcquireLock(irq);
        if (c->slot[i].due && c->slot[i].cb) { cb = c->slot[i].cb; value = c->slot[i].value; id = c->slot[i].id; }
        c->slot[i].due = 0;
        WdfInterruptReleaseLock(irq);
        if (cb) cb(value, (int)(id >> 16), (int)(id & 0xFFFF));
    }
}

/* ---------------- device ---------------- */
_Use_decl_annotations_
NTSTATUS evt_prepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST tr)
{
    dev_ctx_t* c = get_ctx(dev);
    ULONG i, n = WdfCmResourceListGetCount(tr);
    NTSTATUS st;
    for (i = 0; i < n; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR t = WdfCmResourceListGetDescriptor(tr, i);
        if (t->Type == CmResourceTypeMemory && !c->reg) {
            if (t->u.Memory.Length != IPCC_LEN) return STATUS_DEVICE_CONFIGURATION_ERROR;
            c->reg = MmMapIoSpaceEx(t->u.Memory.Start, IPCC_LEN, PAGE_READWRITE | PAGE_NOCACHE);
            if (!c->reg) return STATUS_INSUFFICIENT_RESOURCES;
        } else if (t->Type == CmResourceTypeInterrupt && !c->irq) {
            WDF_INTERRUPT_CONFIG ic;
            WDF_INTERRUPT_CONFIG_INIT(&ic, evt_isr, evt_dpc);
            ic.InterruptRaw = WdfCmResourceListGetDescriptor(raw, i);
            ic.InterruptTranslated = t;
            st = WdfInterruptCreate(dev, &ic, WDF_NO_OBJECT_ATTRIBUTES, &c->irq);
            if (!NT_SUCCESS(st)) return st;
        }
    }
    return c->reg && c->irq ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

_Use_decl_annotations_
NTSTATUS evt_release(WDFDEVICE dev, WDFCMRESLIST tr)
{
    dev_ctx_t* c = get_ctx(dev);
    UNREFERENCED_PARAMETER(tr);
    (VOID)InterlockedCompareExchangePointer((PVOID volatile*)&g_dev, NULL, c);
    RtlZeroMemory(c->slot, sizeof(c->slot));
    if (c->reg) MmUnmapIoSpace(c->reg, IPCC_LEN);
    c->reg = NULL;
    c->irq = NULL; /* the framework deletes it */
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS evt_d0_post(WDFDEVICE dev, WDF_POWER_DEVICE_STATE prev)
{
    dev_ctx_t* c = get_ctx(dev);
    ULONG i, n = 0;
    (VOID)InterlockedExchange(&g_quiet, 0); /* qcglink comes up after us and needs its signals before the router is back */
    WdfInterruptAcquireLock(c->irq);
    c->on = TRUE;
    for (i = 0; i < SLOTS; i++) if (c->slot[i].cb) { wr(c, IPCC_ENABLE, c->slot[i].id); n++; }
    WdfInterruptReleaseLock(c->irq);
    (VOID)InterlockedExchangePointer((PVOID volatile*)&g_dev, c);
    say("---- f6ipcc on (from state %d), %u signals wanted", prev, n);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS evt_d0_pre(WDFDEVICE dev, WDF_POWER_DEVICE_STATE target)
{
    dev_ctx_t* c = get_ctx(dev);
    ULONG i;
    WdfInterruptAcquireLock(c->irq);
    c->on = FALSE;
    for (i = 0; i < SLOTS; i++) if (c->slot[i].cb) wr(c, IPCC_DISABLE, c->slot[i].id);
    WdfInterruptReleaseLock(c->irq);
    for (i = 0; i < SLOTS; i++) if (c->slot[i].cb) say("processor %u, signal %u: rang %u times", c->slot[i].id >> 16, c->slot[i].id & 0xFFFF, c->slot[i].count);
    say("off (to state %d), %u signals nobody wanted, last %08X", target, c->stray, c->stray_id);
    WdfInterruptAcquireLock(c->irq);
    RtlZeroMemory(c->slot, sizeof(c->slot));
    WdfInterruptReleaseLock(c->irq);
    KeFlushQueuedDpcs(); /* no callback runs any more when we return */
    return STATUS_SUCCESS;
}

/* ---------------- above the router ---------------- */
_Use_decl_annotations_
NTSTATUS evt_router_off(WDFDEVICE dev, WDF_POWER_DEVICE_STATE target)
{
    POWER_ACTION why = WdfDeviceGetSystemPowerAction(dev);
    if (why != PowerActionNone) { /* the router alone switched off: qcglink stays and needs the answers */
        (VOID)InterlockedExchange(&g_quiet, 1);
        KeFlushQueuedDpcs(); /* a signal that is being delivered now is through when the router begins */
    }
    say("router goes down (to state %d, system action %d): %s", target, why, why != PowerActionNone ? "signals held back" : "signals go on");
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS evt_router_on(WDFDEVICE dev, WDF_POWER_DEVICE_STATE prev)
{
    dev_ctx_t* c = g_dev;
    UNREFERENCED_PARAMETER(dev);
    if (InterlockedExchange(&g_quiet, 0) && c && c->on) (VOID)WdfInterruptQueueDpcForIsr(c->irq); /* going down was called off: what was held back */
    say("router is up (from state %d)", prev);
    return STATUS_SUCCESS;
}

static BOOLEAN is_router(PWDFDEVICE_INIT init)
{
    WCHAR id[256];
    PCWSTR p;
    ULONG n = 0;
    RtlZeroMemory(id, sizeof(id));
    if (!NT_SUCCESS(WdfFdoInitQueryProperty(init, DevicePropertyHardwareID, sizeof(id) - 2 * sizeof(WCHAR), id, &n))) return FALSE;
    for (p = id; *p; p += wcslen(p) + 1) if (!_wcsicmp(p, L"ACPI\\QCOM0A0D")) return TRUE; /* a list of names, two zeros at the end */
    return FALSE;
}

static NTSTATUS add_above_router(PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDFDEVICE dev;
    NTSTATUS st;
    WdfFdoInitSetFilter(init); /* every request goes on to the router unseen */
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDeviceD0Entry = evt_router_on;
    pnp.EvtDeviceD0Exit = evt_router_off;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    st = WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &dev);
    say("above the router, %08X", st);
    return st;
}

_Use_decl_annotations_
NTSTATUS evt_add(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\IPCC"); /* qcglink opens it by this name */
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_QUERY_INTERFACE_CONFIG q;
    WDF_OBJECT_ATTRIBUTES a;
    WDFDEVICE dev;
    ipcc_if_t f;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(drv);
    if (is_router(init)) return add_above_router(init);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = evt_prepare;
    pnp.EvtDeviceReleaseHardware = evt_release;
    pnp.EvtDeviceD0EntryPostInterruptsEnabled = evt_d0_post;
    pnp.EvtDeviceD0ExitPreInterruptsDisabled = evt_d0_pre;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WdfDeviceInitSetCharacteristics(init, FILE_DEVICE_SECURE_OPEN, TRUE);
    st = WdfDeviceInitAssignName(init, &name);
    if (!NT_SUCCESS(st)) return st;
    st = WdfDeviceInitAssignSDDLString(init, &SDDL_DEVOBJ_SYS_ALL_ADM_ALL);
    if (!NT_SUCCESS(st)) return st;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, dev_ctx_t);
    st = WdfDeviceCreate(&init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;
    RtlZeroMemory(&f, sizeof(f));
    f.head.Size = sizeof(f);
    f.head.Version = 1;
    f.head.InterfaceReference = WdfDeviceInterfaceReferenceNoOp;
    f.head.InterfaceDereference = WdfDeviceInterfaceDereferenceNoOp;
    f.open = ipcc_open;
    f.close = ipcc_close;
    f.listen = ipcc_listen;
    f.unlisten = ipcc_unlisten;
    f.ring = ipcc_ring;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&q, (PINTERFACE)&f, &IPCC_GUID, NULL);
    st = WdfDeviceAddQueryInterface(dev, &q);
    if (!NT_SUCCESS(st)) return st;
    return WdfDeviceCreateDeviceInterface(dev, &IPCC_GUID, NULL); /* its arrival is what qcglink waits for */
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, evt_add);
    return WdfDriverCreate(drv, reg, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
