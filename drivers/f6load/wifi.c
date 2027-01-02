/* f6load, fourth task: what Android does for the Wi-Fi processor and nobody does under Windows. Without it the processor never sleeps or crashes at its next
 * answer, and the whole chip cannot sleep either.
 *
 * 1. Two state entries. At its start the phone's firmware opens three entries of ours in the shared state block (SMP2P), one after the other, and waits
 * without a limit for each that is not there: "wlan", "wlan_soc_wake", "wlan_ep_power_save" (wpss.b06 at C0498168). Only then does the same thread read
 * what we write into "wlan": 1 = may save power, 2 = wake up. Android makes all three (device tree, qcom,smp2p-wlan-1-out to -3-out), Qualcomm's Windows
 * driver qcwlan7280 only "wlan". Made here the way qcwlan7280 makes its own (12b888): interface of qcglink7280, first function (handle, host 13, name).
 * They stay 0, as in Android as long as nobody uses them. Names longer than 15 characters are cut by qcglink7280 exactly as by Linux and by the firmware.
 *
 * 2. The supply of the Wi-Fi radio. Each chip needs its own voltage while it sleeps. The firmware names it in its answer to "what can you do" (service 69
 * of the message router, question 0x24, field 0x16), which the Wi-Fi driver asks at every start, and the chip's power manager (AOP) has to be told: icnss2.ko, icnss_update_cpr_info, right after that
 * answer: "{class: wlan_pdc, res: s3b.v, upval: N}". Limits: wifi_core.h. The way to the power manager belongs to the power driver (f6pep,
 * api\qmp_service.h); an older one does not offer it, then nothing is sent.
 *
 * Hibernation and Fast Startup switch the chip off: shared memory and power manager start empty, while this driver finds its old memory. So both parts are
 * done again whenever qcsubsys7280 reports the Wi-Fi processor as loaded, which it does at every start and after every return.
 *
 * Never ask that question here: the firmware serves one client only, the one that came last. After a question of ours it refuses every request of the Wi-Fi
 * driver (error 0x5A), also the ones that wake it, many per second. Wi-Fi goes on for a while, but then the firmware stops itself ("Long MAC awake"), and
 * switching Wi-Fi off and on fails until the phone restarts (versions 1.0.6.0 and before did that). So the answer to the Wi-Fi driver is read along, in the
 * mailbox of the shared memory. Reads only. About 600 wake-up calls in the first second write over it, so this has to be quick. A value once seen is kept in
 * the registry (it belongs to the chip) for a start at which the answer is missed, for example when Wi-Fi is switched on only later.
 *
 * 3. The reason of a crash. The processor writes it into the shared memory, where a restart of the phone wipes it out, and only such a restart brings Wi-Fi
 * back. So it is read when a network adapter goes, when qcsubsys7280 wants the processor stopped or loaded, and before every sleep and shutdown, and kept in
 * C:\f6woa\wifi_crash.txt. Reads only, and no clock that could keep the chip awake.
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
#define MAIL_ROOM 0x4000u
#define ENTRY_TRIES 50u         /* ten per second */
#define ASK_TRIES 400u          /* twenty per second */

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
#define LOOK 8                  /* an adapter has gone, or something else points to a crash */
#define SHARED_MEMORY 0x81D00000ull     /* live.dts, smem@81d00000, 0x200000 */
#define NOTE_ROOM 160u

static WDFDEVICE g_dev;
static PVOID g_notice[2], g_thread, g_pow_cb;
static KEVENT g_stop_ev, g_work_ev, g_idle_ev;
static volatile LONG g_todo, g_away, g_looking;
static volatile LONG g_noted;   /* this crash is kept already; 0 again when the processor has started anew */
/* only the thread uses these */
static WDFIOTARGET g_link;
static smp2p_t g_smp2p;
static PVOID g_entry[2];
static ULONG g_mv;               /* what the firmware has named. It belongs to the chip, so once is enough, also after hibernation */
static UCHAR* g_buf;             /* copy of the mailbox, its beginning once more at the end */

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
static word_t* map(ULONG at, ULONG size)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)(SHARED_MEMORY + at);
    return (word_t*)MmMapIoSpaceEx(pa, size, PAGE_READONLY | PAGE_NOCACHE);
}
/* the Wi-Fi processor's own part of the shared memory, 0 = not there */
static ULONG wifi_area(ULONG* size)
{
    word_t* t = map(SMEM_TABLE, PAGE_SIZE);
    unsigned int n = 0, at;
    if (!t) return 0;
    at = area_of(t, WIFI_HOST << 16, &n);
    if (!at) at = area_of(t, WIFI_HOST, &n);
    MmUnmapIoSpace((PVOID)t, PAGE_SIZE);
    *size = n;
    return at;
}
/* the voltage in the answer to the Wi-Fi driver. Result as cap_voltage, -1: not there yet */
static int overheard(ULONG* mv)
{
    ULONG size, at = wifi_area(&size), i;
    unsigned int p, n = 0, v = 0;
    word_t* a;
    int r = -1;
    *mv = 0;
    if (!at || (a = map(at, size)) == NULL) return -1;
    p = item_of(a, size, MAIL_ITEM, &n);
    if (p && n == MAIL_ROOM) {
        for (i = 0; i < MAIL_ROOM / 4; i++) ((ULONG*)g_buf)[i] = a[p / 4 + i];
        RtlCopyMemory(g_buf + MAIL_ROOM, g_buf, TAIL);
        r = cap_overheard(g_buf, MAIL_ROOM + TAIL, &v);
        *mv = v;
    }
    MmUnmapIoSpace((PVOID)a, size);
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
/* HKLM\SYSTEM\CurrentControlSet\Services\f6load\Parameters, WifiMillivolts. 0 = never seen */
static ULONG kept_value(VOID)
{
    RTL_QUERY_REGISTRY_TABLE q[2];
    ULONG v = 0;
    RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].Name = L"WifiMillivolts";
    q[0].EntryContext = &v;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    return NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, L"f6load\\Parameters", q, NULL, NULL)) ? v : 0;
}
static VOID keep_value(ULONG mv)
{
    if (kept_value() == mv) return;
    (VOID)RtlCreateRegistryKey(RTL_REGISTRY_SERVICES, L"f6load\\Parameters");
    (VOID)RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"f6load\\Parameters", L"WifiMillivolts", REG_DWORD, &mv, sizeof(mv));
}
/* TRUE: done, one way or the other */
static BOOLEAN voltage(BOOLEAN last)
{
    ULONG mv = g_mv, n;
    NTSTATUS st;
    int r = mv ? 1 : overheard(&mv);
    if (r < 0) {
        if (!last) return FALSE;
        mv = kept_value();
        say("Wi-Fi voltage: no answer to the Wi-Fi driver seen, %u mV from an earlier start (0 = none)", mv);
        if (!mv) return FALSE;
        r = 1;
    } else if (!g_mv && mv) keep_value(mv);
    n = r ? voltage_to_send(mv) : 0;
    if (!n) { say("Wi-Fi voltage: the firmware names %u mV, nothing sent", mv); return TRUE; }
    g_mv = mv;
    st = tell_power_manager(n);
    if (!NT_SUCCESS(st) && !last) return FALSE;      /* after a return it may not be there yet */
    say("Wi-Fi voltage: the firmware names %u mV, %u mV sent to the power manager: %08X", mv, n, st);
    return TRUE;
}

/* ------------------------------------------------ the crash note ------------------------------------------------ */
/* note: what the processor has written, "" = nothing found; *state: its state bits */
static VOID read_note(CHAR* note, ULONG* state)
{
    word_t* t = map(SMEM_TABLE, PAGE_SIZE);
    word_t* a;
    unsigned int at[2], size[2] = { 0, 0 }, p, n;
    ULONG len = 0;
    note[0] = 0;
    *state = 0;
    if (!t) return;
    at[0] = area_of(t, HOSTS_ALL, &size[0]);
    MmUnmapIoSpace((PVOID)t, PAGE_SIZE);
    at[1] = wifi_area(&len);
    size[1] = len;
    if (at[0] && (a = map(at[0], size[0])) != NULL) {
        p = item_of(a, size[0], NOTE_ITEM, &n);
        if (p) text_of(a + p / 4, n, note, NOTE_ROOM);
        MmUnmapIoSpace((PVOID)a, size[0]);
    }
    if (at[1] && (a = map(at[1], size[1])) != NULL) {
        p = item_of(a, size[1], STATE_ITEM, &n);
        if (p) *state = state_of(a + p / 4, n, "slave-kernel");
        MmUnmapIoSpace((PVOID)a, size[1]);
    }
}
static VOID keep(PCSTR note, ULONG state, PCSTR when)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\??\\C:\\f6woa\\wifi_crash.txt");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    CHAR line[320];
    LARGE_INTEGER now;
    TIME_FIELDS f;
    size_t n = 0;
    KeQuerySystemTime(&now);
    ExSystemTimeToLocalTime(&now, &now);
    RtlTimeToTimeFields(&now, &f);
    if (!NT_SUCCESS(RtlStringCbPrintfA(line, sizeof(line), "%04d-%02d-%02d %02d:%02d:%02d Wi-Fi processor crashed (seen %s, state %X): %s\r\n",
                                       f.Year, f.Month, f.Day, f.Hour, f.Minute, f.Second, when, state, note))) return;
    (VOID)RtlStringCbLengthA(line, sizeof(line), &n);
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN_IF,
                                 FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH, NULL, 0))) return;
    (VOID)ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
    (VOID)ZwFlushBuffersFile(h, &io);
    ZwClose(h);
}
static VOID look(PCSTR when)
{
    CHAR note[NOTE_ROOM];
    ULONG state;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || g_noted || InterlockedExchange(&g_looking, 1)) return;
    read_note(note, &state);
#ifdef WIFI_NOTE_TEST            /* test build: shows that reading and writing work in this moment, without a crash */
    keep(note, state, when);
#else
    if (note_is_news(note) || (state & STATE_CRASHED)) {
        g_noted = 1;
        say("Wi-Fi processor crashed (seen %s, state %X): %s", when, state, note);
        keep(note, state, when);
    }
#endif
    InterlockedExchange(&g_looking, 0);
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
    (VOID)KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);      /* a start is busy, the answer stays for a moment only */
    for (;;) {
        d.QuadPart = -10000LL * (make ? 100 : 50);
        if (KeWaitForMultipleObjects(2, ev, WaitAny, Executive, KernelMode, FALSE, make || get || g_todo ? &d : NULL, NULL) == STATUS_WAIT_0) break;
        KeClearEvent(&g_work_ev);
        KeClearEvent(&g_idle_ev);
        if (!g_away) {
            what = InterlockedExchange(&g_todo, 0);
            if (what & LOADED) g_noted = 0;
            else if (what & LOOK) look("while Windows runs");
            if (what & NEW_LINK) link_open();
            if (what & (NEW_LINK | LOADED)) make = g_smp2p.create ? ENTRY_TRIES : 0;
            if (what & LOADED) told = FALSE;
            if ((what & ~LOOK) && !told) get = ASK_TRIES;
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
    look("before sleep or shutdown");
}
_Use_decl_annotations_
NTSTATUS on_arrival(PVOID what, PVOID context)
{
    if (IsEqualGUID(&((PDEVICE_INTERFACE_CHANGE_NOTIFICATION)what)->Event, &GUID_DEVICE_INTERFACE_ARRIVAL)) want((LONG)(LONG_PTR)context);
    else if ((LONG)(LONG_PTR)context == NET_CAME) want(LOOK);
    return STATUS_SUCCESS;
}
VOID wifi_loaded(VOID) { if (g_thread) want(LOADED); }
VOID wifi_look(VOID) { if (g_thread) want(LOOK); }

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
    g_buf = (UCHAR*)ExAllocatePool2(POOL_FLAG_NON_PAGED, MAIL_ROOM + TAIL, TAG);
    st = g_buf ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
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
    if (g_buf) { ExFreePoolWithTag(g_buf, TAG); g_buf = NULL; }
}
