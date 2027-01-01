/* f6load, fourth task: what Android does for the Wi-Fi processor and nobody does under Windows. Without it the processor never sleeps or crashes at its next
 * answer, and the whole chip cannot sleep either.
 *
 * 1. Two state entries. At its start the phone's firmware opens three entries of ours in the shared state block (SMP2P), one after the other, and waits
 * without a limit for each that is not there: "wlan", "wlan_soc_wake", "wlan_ep_power_save" (wpss.b06 at C0498168). Only then does the same thread read
 * what we write into "wlan": 1 = may save power, 2 = wake up. Android makes all three (device tree, qcom,smp2p-wlan-1-out to -3-out), Qualcomm's Windows
 * driver qcwlan7280 only "wlan". Made here the way qcwlan7280 makes its own (12b888): interface of qcglink7280, first function (handle, host 13, name).
 * They stay 0, as in Android as long as nobody uses them. Names longer than 15 characters are cut by qcglink7280 exactly as by Linux and by the firmware.
 *
 * 2. The supply of the Wi-Fi radio. Each chip needs its own voltage while it sleeps. The firmware names it in the answer to "what can you do" (service 69
 * of the message router, question 0x24, field 0x16), and the chip's power manager (AOP) has to be told: icnss2.ko, icnss_update_cpr_info, right after that
 * answer: "{class: wlan_pdc, res: s3b.v, upval: N}". Limits: wifi_core.h. The way to the power manager belongs to the power driver (f6pep,
 * api\qmp_service.h); an older one does not offer it, then nothing is sent.
 *
 * Hibernation and Fast Startup switch the chip off: shared memory and power manager start empty, while this driver finds its old memory. So both parts are
 * done again whenever qcsubsys7280 reports the Wi-Fi processor as loaded, which it does at every start and after every return.
 */
#include <ntifs.h>
#include <initguid.h>
#include <wdmguid.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include "f6load.h"
#include "wifi_core.h"

#define TAG 'dlF6'
#define WIFI_HOST 13
#define ST_EXISTS (-5)
#define IO_FIND 0x122008u       /* the router's calls as in its qsocketipcrum.dll, see f6sns */
#define IO_WAIT_DATA 0x122017u
#define IO_NEW_SOCKET 0x12201Fu
#define WIFI_SERVICE 69u
#define ROOM 0x10008u
#define ENTRY_TRIES 50u         /* ten per second */
#define ASK_TRIES 120u          /* one per second: the firmware answers once the Wi-Fi driver has signed on */

NTSYSAPI NTSTATUS NTAPI ZwCancelIoFileEx(HANDLE file, PIO_STATUS_BLOCK which, PIO_STATUS_BLOCK result);   /* exported, but not in the kernel headers */

/* {F9D15453-8335-434C-AA72-FCD925F135F3} the device interface, {4A60E393-4254-45E0-B0E4-0CCCF257C3BC} its functions, version 1 */
static const GUID SMP2P_DEVICE = { 0xf9d15453, 0x8335, 0x434c, { 0xaa, 0x72, 0xfc, 0xd9, 0x25, 0xf1, 0x35, 0xf3 } };
static const GUID SMP2P_FUNCTIONS = { 0x4a60e393, 0x4254, 0x45e0, { 0xb0, 0xe4, 0x0c, 0xcc, 0xf2, 0x57, 0xc3, 0xbc } };
typedef struct {
    INTERFACE head;
    int (*create)(PVOID* handle, int host, PCSTR name);
    PVOID other[9];
} smp2p_t;
C_ASSERT(FIELD_OFFSET(smp2p_t, create) == 0x20 && sizeof(smp2p_t) == 0x70);

/* f6pep, api\qmp_service.h: device interface and functions have the same number, version 1 */
static const GUID POWER_MANAGER = { 0x61e00e5b, 0x0f85, 0x414e, { 0x86, 0x94, 0x9d, 0x8c, 0x6d, 0x9a, 0x4b, 0xe9 } };
typedef struct {
    INTERFACE head;
    LONG (*send)(PVOID context, PCSTR text, ULONG length);
} power_manager_t;
C_ASSERT(FIELD_OFFSET(power_manager_t, send) == 0x20 && sizeof(power_manager_t) == 0x28);

/* {CAC88484-7515-4C03-82E6-71A87ABAC361} network adapters */
static const GUID NET_DEVICE = { 0xcac88484, 0x7515, 0x4c03, { 0x82, 0xe6, 0x71, 0xa8, 0x7a, 0xba, 0xc3, 0x61 } };

#define NEW_LINK 1              /* qcglink7280 has come */
#define LOADED 2                /* the Wi-Fi processor has started anew */
#define NET_CAME 4              /* an adapter has come: perhaps Wi-Fi, which was switched off until now */

static WDFDEVICE g_dev;
static PVOID g_notice[2], g_thread, g_pow_cb;
static KEVENT g_stop_ev, g_work_ev, g_idle_ev;
static volatile LONG g_todo, g_away;
/* only the thread uses these */
static WDFIOTARGET g_link;
static smp2p_t g_smp2p;
static PVOID g_entry[2];
static HANDLE g_ipc, g_io_h;     /* the calls to the router take the event as a handle */
static PKEVENT g_io_ev;
static IO_STATUS_BLOCK g_io;
static LARGE_INTEGER g_from;     /* always 0: a handle like this wants a position */
static UCHAR* g_buf;             /* ROOM to receive, 64 to send */
static USHORT g_number;

DRIVER_NOTIFICATION_CALLBACK_ROUTINE on_arrival;
static KSTART_ROUTINE worker;
static CALLBACK_FUNCTION on_system;

static VOID want(LONG what) { InterlockedOr(&g_todo, what); KeSetEvent(&g_work_ev, IO_NO_INCREMENT, FALSE); }

/* opens the first device that offers the interface `device` and asks it for its functions */
static NTSTATUS open_functions(const GUID* device, const GUID* functions, PINTERFACE f, USHORT size, WDFIOTARGET* out)
{
    WDF_OBJECT_ATTRIBUTES a;
    WDF_IO_TARGET_OPEN_PARAMS p;
    UNICODE_STRING name;
    PWSTR list = NULL;
    WDFIOTARGET t;
    NTSTATUS st = IoGetDeviceInterfaces(device, NULL, 0, &list);
    *out = NULL;
    if (!NT_SUCCESS(st)) return st;
    if (!list[0]) { ExFreePool(list); return STATUS_NOT_FOUND; }
    RtlInitUnicodeString(&name, list);
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ParentObject = g_dev;
    st = WdfIoTargetCreate(g_dev, &a, &t);
    if (NT_SUCCESS(st)) {
        WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&p, &name, STANDARD_RIGHTS_ALL);
        st = WdfIoTargetOpen(t, &p);
        if (NT_SUCCESS(st)) st = WdfIoTargetQueryForInterface(t, functions, f, size, 1, NULL);
        if (NT_SUCCESS(st)) *out = t; else WdfObjectDelete(t);
    }
    ExFreePool(list);
    return st;
}

/* ------------------------------------------------ the state entries ------------------------------------------------ */
static VOID link_open(VOID)
{
    NTSTATUS st;
    if (g_link) { WdfObjectDelete(g_link); g_link = NULL; } /* the driver was replaced: its entries are new as well */
    RtlZeroMemory(&g_smp2p, sizeof(g_smp2p));
    RtlZeroMemory(g_entry, sizeof(g_entry));
    st = open_functions(&SMP2P_DEVICE, &SMP2P_FUNCTIONS, &g_smp2p.head, sizeof(g_smp2p), &g_link);
    if (!NT_SUCCESS(st) || !g_smp2p.create) say("state entries: qcglink7280 not reached, %08X", st);
}
/* TRUE: both are there */
static BOOLEAN entries(BOOLEAN tell)
{
    static const PCSTR name[2] = { "wlan_soc_wake", "wlan_ep_power_save" };
    BOOLEAN ok = TRUE;
    int r[2];
    ULONG i;
    for (i = 0; i < 2; i++) {
        PVOID h = NULL;
        r[i] = g_smp2p.create(&h, WIFI_HOST, name[i]);
        if (h) g_entry[i] = h;
        if (r[i] != 0 && r[i] != ST_EXISTS) ok = FALSE;
    }
    if (ok || tell) say("state entries for the Wi-Fi processor: %d %d (0 made, %d there already)", r[0], r[1], ST_EXISTS);
    return ok;
}

/* ------------------------------------------------ the voltage ------------------------------------------------ */
/* waits for the running call; a call that is given up is really over afterwards */
static NTSTATUS io_end(NTSTATUS st, ULONG ms)
{
    PVOID ev[2] = { g_io_ev, &g_stop_ev };
    LARGE_INTEGER d;
    IO_STATUS_BLOCK x;
    if (st != STATUS_PENDING) return st;
    d.QuadPart = -10000LL * ms;
    st = KeWaitForMultipleObjects(2, ev, WaitAny, Executive, KernelMode, FALSE, &d, NULL);
    if (st == STATUS_WAIT_0) return g_io.Status;
    (VOID)ZwCancelIoFileEx(g_ipc, &g_io, &x);
    KeWaitForSingleObject(g_io_ev, Executive, KernelMode, FALSE, NULL);
    if (NT_SUCCESS(g_io.Status)) return g_io.Status;     /* it was just done */
    return st == STATUS_TIMEOUT ? STATUS_IO_TIMEOUT : STATUS_CANCELLED;
}
static NTSTATUS ctl(ULONG code, PVOID in, ULONG in_n, PVOID out, ULONG out_n)
{
    KeClearEvent(g_io_ev);
    return io_end(ZwDeviceIoControlFile(g_ipc, g_io_h, NULL, NULL, &g_io, code, in, in_n, out, out_n), 1000);
}
/* asks the firmware. Result as cap_voltage, or -3 with the Windows error in *mv when there was no conversation */
static int ask(ULONG* mv)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\??\\IPC");
    ULONG question[4] = { WIFI_SERVICE, 1, 0, 8 };
    ULONG* in = (ULONG*)g_buf;
    ULONG* out = (ULONG*)(g_buf + ROOM);
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    ULONG node, port, n, i;
    NTSTATUS st;
    int r = -3;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&g_ipc, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, 0, NULL, 0);
    if (!NT_SUCCESS(st)) { g_ipc = NULL; *mv = (ULONG)st; return -3; }
    st = ctl(IO_NEW_SOCKET, NULL, 0, NULL, 0);
    if (!NT_SUCCESS(st)) goto out;
    RtlZeroMemory(in, 8 + 16 * 8);
    st = ctl(IO_FIND, question, sizeof(question), in, 8 + 16 * 8);
    if (!NT_SUCCESS(st)) goto out;
    if (!in[1]) { st = STATUS_NOT_FOUND; goto out; }
    node = out[0] = in[4]; port = out[1] = in[5];
    n = cap_ask((UCHAR*)(out + 2), ++g_number);
    KeClearEvent(g_io_ev);
    st = io_end(ZwWriteFile(g_ipc, g_io_h, NULL, NULL, &g_io, out, n + 8, &g_from, NULL), 1000);
    for (i = 0; NT_SUCCESS(st) && i < 8; i++) {          /* other messages may come first */
        st = ctl(IO_WAIT_DATA, NULL, 0, NULL, 0);
        if (!NT_SUCCESS(st)) break;
        n = (ULONG)g_io.Information;
        if (n <= 8 || n > ROOM) { st = STATUS_INVALID_BUFFER_SIZE; break; }
        KeClearEvent(g_io_ev);
        st = io_end(ZwReadFile(g_ipc, g_io_h, NULL, NULL, &g_io, in, n, &g_from, NULL), 1000);
        if (!NT_SUCCESS(st)) break;
        n = (ULONG)g_io.Information;
        if (n <= 8 || in[0] != node || in[1] != port) continue;
        r = cap_voltage((const UCHAR*)(in + 2), n - 8, g_number, (unsigned int*)mv);
        if (r != -1) goto out;
        r = -3;
    }
out:
    if (r == -3) *mv = (ULONG)st;
    ZwClose(g_ipc);
    g_ipc = NULL;
    return r;
}
static NTSTATUS tell_power_manager(ULONG mv)
{
    power_manager_t f = { 0 };
    WDFIOTARGET t = NULL;
    CHAR text[64] = { 0 };       /* its box is 64 bytes, the rest stays 0 */
    size_t n = 0;
    NTSTATUS st = RtlStringCbPrintfA(text, sizeof(text), "{class: wlan_pdc, res: s3b.v, upval: %u}", mv);
    if (NT_SUCCESS(st)) st = RtlStringCbLengthA(text, sizeof(text), &n);
    if (NT_SUCCESS(st)) st = open_functions(&POWER_MANAGER, &POWER_MANAGER, &f.head, sizeof(f), &t);
    if (!NT_SUCCESS(st)) return st;
    st = f.send ? f.send(f.head.Context, text, (ULONG)n) : STATUS_NOINTERFACE;
    if (f.head.InterfaceDereference) f.head.InterfaceDereference(f.head.Context);
    WdfObjectDelete(t);
    return st;
}
/* TRUE: done, one way or the other */
static BOOLEAN voltage(BOOLEAN last)
{
    ULONG mv, n;
    int r = ask(&mv);
    if (r < 0) {                 /* not there yet, or the Wi-Fi driver has not signed on (error 0x5A) */
        if (last) say("Wi-Fi voltage: no answer from the firmware, %d %08X", r, mv);
        return FALSE;
    }
    n = r ? voltage_to_send(mv) : 0;
    if (!n) { say("Wi-Fi voltage: the firmware names %u mV, nothing sent", mv); return TRUE; }
    say("Wi-Fi voltage: the firmware names %u mV, %u mV sent to the power manager: %08X", mv, n, tell_power_manager(n));
    return TRUE;
}

/* ------------------------------------------------ when ------------------------------------------------ */
static VOID worker(PVOID ctx)
{
    PVOID ev[2] = { &g_stop_ev, &g_work_ev };
    ULONG make = 0, get = 0;
    BOOLEAN told = FALSE;
    LARGE_INTEGER d;
    LONG what;
    UNREFERENCED_PARAMETER(ctx);
    for (;;) {
        d.QuadPart = -10000LL * (make ? 100 : 1000);
        if (KeWaitForMultipleObjects(2, ev, WaitAny, Executive, KernelMode, FALSE, make || get || g_todo ? &d : NULL, NULL) == STATUS_WAIT_0) break;
        KeClearEvent(&g_work_ev);
        KeClearEvent(&g_idle_ev);
        if (!g_away) {
            what = InterlockedExchange(&g_todo, 0);
            if (what & NEW_LINK) link_open();
            if (what & (NEW_LINK | LOADED)) make = g_smp2p.create ? ENTRY_TRIES : 0;
            if (what & LOADED) told = FALSE;
            if (what && !told) get = ASK_TRIES;
            if (make) { if (entries(make == 1)) make = 0; else make--; }
            else if (get) { told = voltage(get == 1); if (told) get = 0; else get--; }
        }
        KeSetEvent(&g_idle_ev, IO_NO_INCREMENT, FALSE);
    }
    if (g_link) { WdfObjectDelete(g_link); g_link = NULL; }
    PsTerminateSystemThread(STATUS_SUCCESS);
}
/* before the first device goes down and after the last one is back: no conversation with the router while it goes down */
static VOID on_system(PVOID ctx, PVOID what, PVOID up)
{
    LARGE_INTEGER d;
    UNREFERENCED_PARAMETER(ctx);
    if ((ULONG_PTR)what != PO_CB_SYSTEM_STATE_LOCK) return;
    InterlockedExchange(&g_away, up ? 0 : 1);
    if (up && g_thread) KeSetEvent(&g_work_ev, IO_NO_INCREMENT, FALSE);                  /* what was reported meanwhile is waiting */
    if (up || !g_thread || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    d.QuadPart = -10000LL * 6000;
    (VOID)KeWaitForSingleObject(&g_idle_ev, Executive, KernelMode, FALSE, &d);
}
_Use_decl_annotations_
NTSTATUS on_arrival(PVOID what, PVOID context)
{
    if (IsEqualGUID(&((PDEVICE_INTERFACE_CHANGE_NOTIFICATION)what)->Event, &GUID_DEVICE_INTERFACE_ARRIVAL)) want((LONG)(LONG_PTR)context);
    return STATUS_SUCCESS;
}
VOID wifi_loaded(VOID) { if (g_thread) want(LOADED); }

NTSTATUS wifi_start(WDFDEVICE dev)
{
    PDRIVER_OBJECT drv = WdfDriverWdmGetDriverObject(WdfGetDriver());
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Callback\\PowerState");
    OBJECT_ATTRIBUTES oa;
    PCALLBACK_OBJECT cb;
    HANDLE th = NULL;
    NTSTATUS st;
    if (g_thread) return STATUS_SUCCESS;
    g_dev = dev;
    g_todo = g_away = 0;
    KeInitializeEvent(&g_stop_ev, NotificationEvent, FALSE);
    KeInitializeEvent(&g_work_ev, NotificationEvent, FALSE);
    KeInitializeEvent(&g_idle_ev, NotificationEvent, TRUE);
    g_buf = (UCHAR*)ExAllocatePool2(POOL_FLAG_NON_PAGED, ROOM + 64, TAG);
    st = g_buf ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(st)) st = ZwCreateEvent(&g_io_h, EVENT_ALL_ACCESS, &oa, NotificationEvent, FALSE);
    if (NT_SUCCESS(st)) st = ObReferenceObjectByHandle(g_io_h, EVENT_ALL_ACCESS, *ExEventObjectType, KernelMode, (PVOID*)&g_io_ev, NULL);
    if (NT_SUCCESS(st)) st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, worker, NULL);
    if (NT_SUCCESS(st)) { st = ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, &g_thread, NULL); ZwClose(th); }
    if (!NT_SUCCESS(st)) { say("Wi-Fi part: not started, %08X", st); wifi_stop(); return st; }
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ExCreateCallback(&cb, &oa, FALSE, TRUE))) { g_pow_cb = ExRegisterCallback(cb, on_system, NULL); ObDereferenceObject(cb); }
    st = IoRegisterPlugPlayNotification(EventCategoryDeviceInterfaceChange, PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES, (PVOID)&SMP2P_DEVICE, drv,
                                        on_arrival, (PVOID)(LONG_PTR)NEW_LINK, &g_notice[0]);
    if (!NT_SUCCESS(st)) { g_notice[0] = NULL; say("state entries: no notification, %08X", st); }
    if (!NT_SUCCESS(IoRegisterPlugPlayNotification(EventCategoryDeviceInterfaceChange, 0, (PVOID)&NET_DEVICE, drv, on_arrival, (PVOID)(LONG_PTR)NET_CAME, &g_notice[1])))
        g_notice[1] = NULL;
    return st;
}

VOID wifi_stop(VOID)
{
    ULONG i;
    for (i = 0; i < 2; i++) if (g_notice[i]) { (VOID)IoUnregisterPlugPlayNotificationEx(g_notice[i]); g_notice[i] = NULL; }
    if (g_pow_cb) { ExUnregisterCallback(g_pow_cb); g_pow_cb = NULL; }
    if (g_thread) {
        KeSetEvent(&g_stop_ev, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(g_thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_thread);
        g_thread = NULL;
    }
    if (g_io_ev) { ObDereferenceObject(g_io_ev); g_io_ev = NULL; }
    if (g_io_h) { ZwClose(g_io_h); g_io_h = NULL; }
    if (g_buf) { ExFreePoolWithTag(g_buf, TAG); g_buf = NULL; }
}
