/* f6sns - the Poco F6's motion sensor for Windows.
 *
 * The sensor belongs to the sensor hub in the audio processor (f6rpc gives the hub its settings files). This driver asks the hub for it, over Qualcomm's own
 * message router (qcipcrouter, \\.\IPC, the same calls as its qsocketipcrum.dll), and shows it to Windows as a HID accelerometer through Microsoft's virtual
 * HID framework; Windows' own SensorsHidClassDriver does the rest, screen rotation included.
 * The hub only measures while Windows wants values. The router is closed otherwise, and before the whole system goes down. Log: C:\f6dev\logs\f6sns.log. */
#include <ntifs.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <stdarg.h>
#include <vhf.h>
#include "sns_core.h"

#define TAG 'nsR6'
#define IO_FIND 0x122008u
#define IO_WAIT_DATA 0x122017u
#define IO_NEW_SOCKET 0x12201Fu
#define HUB_SERVICE 400u
#define ROOM 0x10008u
#define QUIET_MS 3000u              /* so long without a value although they are switched on: start over */

NTSYSAPI NTSTATUS NTAPI ZwCancelIoFileEx(HANDLE file, PIO_STATUS_BLOCK which, PIO_STATUS_BLOCK result);   /* exported, but not in the kernel headers */

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD evt_add;
static EVT_WDF_DEVICE_PREPARE_HARDWARE evt_prepare;
static EVT_WDF_DEVICE_RELEASE_HARDWARE evt_release;
static EVT_WDF_DRIVER_UNLOAD evt_unload;
static KSTART_ROUTINE worker;
static CALLBACK_FUNCTION on_system;
static EVT_VHF_ASYNC_OPERATION on_get, on_set, on_input;

static KEVENT g_stop_ev, g_kick_ev, g_idle_ev;
static HANDLE g_io_h;                                     /* the calls to the router take the event as a handle */
static PKEVENT g_io_ev;
static KSPIN_LOCK g_lock;                                 /* g_feat, g_last */
static feature_t g_feat;
static report_t g_last;
static volatile LONG g_away;
static PVOID g_thread, g_pow_cb;
static VHFHANDLE g_vhf;
static HANDLE g_ipc;
static UCHAR* g_buf;                                      /* ROOM to receive, 256 to send */
static IO_STATUS_BLOCK g_io;
static LARGE_INTEGER g_from;                              /* always 0: a handle like this wants a position */
static ULONG g_node, g_port;
static USHORT g_tx;

static VOID say(_In_z_ _Printf_format_string_ PCSTR fmt, ...)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\??\\C:\\f6dev\\logs\\f6sns.log");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    CHAR line[320];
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

/* ------------------------------------------------ the router ------------------------------------------------ */
/* waits for the running call; ms = 0: for ever. kick: a change in what Windows wants ends it too. A call that is given up is really over afterwards */
static NTSTATUS io_end(NTSTATUS st, ULONG ms, BOOLEAN kick)
{
    PVOID ev[3] = { g_io_ev, &g_stop_ev, &g_kick_ev };
    LARGE_INTEGER d;
    IO_STATUS_BLOCK x;
    if (st != STATUS_PENDING) return st;
    d.QuadPart = -10000LL * ms;
    st = KeWaitForMultipleObjects(kick ? 3 : 2, ev, WaitAny, Executive, KernelMode, FALSE, ms ? &d : NULL, NULL);
    if (st == STATUS_WAIT_0) return g_io.Status;
    (VOID)ZwCancelIoFileEx(g_ipc, &g_io, &x);
    KeWaitForSingleObject(g_io_ev, Executive, KernelMode, FALSE, NULL);
    if (NT_SUCCESS(g_io.Status)) return g_io.Status;                                   /* it was just done */
    return st == STATUS_TIMEOUT ? STATUS_IO_TIMEOUT : STATUS_CANCELLED;
}
static NTSTATUS ctl(ULONG code, PVOID in, ULONG in_n, PVOID out, ULONG out_n, ULONG ms, BOOLEAN kick)
{
    KeClearEvent(g_io_ev);
    return io_end(ZwDeviceIoControlFile(g_ipc, g_io_h, NULL, NULL, &g_io, code, in, in_n, out, out_n), ms, kick);
}
static VOID ipc_close(VOID) { if (g_ipc) { ZwClose(g_ipc); g_ipc = NULL; } }
static NTSTATUS ipc_open(VOID)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\??\\IPC");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    ULONG* r = (ULONG*)g_buf;
    ULONG ask[4] = { HUB_SERVICE, 1, 0, 8 };
    NTSTATUS st;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&g_ipc, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, 0, NULL, 0);
    if (!NT_SUCCESS(st)) { g_ipc = NULL; return st; }
    st = ctl(IO_NEW_SOCKET, NULL, 0, NULL, 0, 2000, FALSE);
    if (!NT_SUCCESS(st)) return st;
    RtlZeroMemory(r, 8 + 16 * 8);
    st = ctl(IO_FIND, ask, sizeof(ask), r, 8 + 16 * 8, 2000, FALSE);
    if (!NT_SUCCESS(st)) return st;
    if (!r[1]) return STATUS_NOT_FOUND;                                                  /* the hub is not up yet */
    g_node = r[4]; g_port = r[5];
    return STATUS_SUCCESS;
}
static NTSTATUS ask(const suid_t* s, ULONG id, const UCHAR* pay, ULONG n)
{
    ULONG* b = (ULONG*)(g_buf + ROOM);
    ULONG len = msg_make((UCHAR*)(b + 2), 248, ++g_tx, s, id, pay, n);
    if (!len) return STATUS_INVALID_PARAMETER;
    b[0] = g_node; b[1] = g_port;
    KeClearEvent(g_io_ev);
    return io_end(ZwWriteFile(g_ipc, g_io_h, NULL, NULL, &g_io, b, len + 8, &g_from, NULL), 2000, FALSE);
}
/* the next message of the hub; other senders are ignored */
static NTSTATUS hear(news_t* w, ULONG ms, BOOLEAN kick)
{
    const ULONG* b = (const ULONG*)g_buf;
    NTSTATUS st = ctl(IO_WAIT_DATA, NULL, 0, NULL, 0, ms, kick);
    ULONG n;
    RtlZeroMemory(w, sizeof(*w));
    w->found = -1;
    if (!NT_SUCCESS(st)) return st;
    n = (ULONG)g_io.Information;
    if (n <= 8 || n > ROOM) return STATUS_INVALID_BUFFER_SIZE;
    KeClearEvent(g_io_ev);
    st = io_end(ZwReadFile(g_ipc, g_io_h, NULL, NULL, &g_io, g_buf, n, &g_from, NULL), 2000, FALSE);
    if (!NT_SUCCESS(st)) return st;
    n = (ULONG)g_io.Information;
    if (n > 8 && b[0] == g_node && b[1] == g_port) msg_read(g_buf + 8, n - 8, w);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------ measuring ------------------------------------------------ */
static VOID feat(feature_t* f) { KIRQL q; KeAcquireSpinLock(&g_lock, &q); *f = g_feat; KeReleaseSpinLock(&g_lock, q); }
static BOOLEAN over(VOID) { return g_away || KeReadStateEvent(&g_stop_ev) != 0; }
static ULONG now_ms(VOID) { return (ULONG)(KeQueryInterruptTime() / 10000); }
static VOID show(const report_t* r)
{
    HID_XFER_PACKET p;
    report_t c = *r;
    KIRQL q;
    KeAcquireSpinLock(&g_lock, &q); g_last = *r; KeReleaseSpinLock(&g_lock, q);
    p.reportBuffer = (PUCHAR)&c; p.reportBufferLen = sizeof(c); p.reportId = REP_ID;
    (VOID)VhfReadReportSubmit(g_vhf, &p);
}
/* finds the sensor and passes its values on as long as Windows wants them. FALSE = it did not work, try again later */
static BOOLEAN session(BOOLEAN tell)
{
    static const suid_t lookup = { SUID_LOOKUP, SUID_LOOKUP };
    UCHAR pay[64];
    suid_t s = { 0 };
    news_t w = { 0 };
    feature_t f;
    report_t r, sent = { 0 };
    ULONG rate = 0, t0, last, last_sent = 0, total = 0, unsure = 0, low = 0, i;
    BOOLEAN ok = FALSE;
    NTSTATUS st = ipc_open();
    if (!NT_SUCCESS(st)) { if (tell) say("the hub is not there: %08X", st); goto out; }
    st = ask(&lookup, MSG_FIND, pay, pay_find(pay, "accel"));
    for (i = 0, w.found = -1; NT_SUCCESS(st) && w.found < 0 && i < 20; i++) st = hear(&w, 1500, FALSE);
    if (!NT_SUCCESS(st) || w.found < 1) { if (tell) say("no motion sensor yet: %08X, %d found", st, w.found); goto out; }
    s = w.suid;
    t0 = last = now_ms();
    for (;;) {
        KeClearEvent(&g_kick_ev);
        feat(&f);
        if (over() || !wanted(&f)) { ok = TRUE; break; }
        /* faster at once, slower only after 2 s: Windows flips the speed for every single question, and each change costs the first values */
        if (rate_of(&f) >= rate) low = now_ms();
        if (rate_of(&f) > rate || (rate_of(&f) < rate && now_ms() - low > 2000)) {
            rate = rate_of(&f);
            st = ask(&s, MSG_RATE, pay, pay_rate(pay, rate));
            say("measuring, %u per second (%u ms, change %u)", rate, f.step_ms, f.change);
            if (!NT_SUCCESS(st)) break;
        }
        st = hear(&w, QUIET_MS, TRUE);
        if (st == STATUS_CANCELLED) continue;
        if (!NT_SUCCESS(st)) break;
        if (w.refused) { say("the hub refuses: %X", w.refused); break; }
        unsure += w.unsure;
        if (!w.samples) { if (now_ms() - last > QUIET_MS) { st = STATUS_IO_TIMEOUT; break; } continue; }
        last = now_ms();
        report_fill(&r, w.v, EVENT_DATA);
        if (!total++) say("first value: %d %d %d thousandths of g", r.x, r.y, r.z);
        if (sent.id && (last - last_sent + 4 < step_of(&f) || !far_enough(&r, &sent, f.change))) continue;
        show(&r); sent = r; last_sent = last;
    }
    if (ok) { st = ask(&s, MSG_STOP, NULL, 0); say("stopped after %u values in %u ms (%u more were not reliable): %08X", total, now_ms() - t0, unsure, st); }
    else say("the values stay away: %08X after %u values", st, total);
out:
    ipc_close();
    return ok;
}
static VOID worker(PVOID ctx)
{
    PVOID ev[2] = { &g_stop_ev, &g_kick_ev };
    ULONG failed = 0;
    feature_t f;
    LARGE_INTEGER d;
    UNREFERENCED_PARAMETER(ctx);
    for (;;) {
        d.QuadPart = -10000LL * (failed ? 2000 : 500);
        feat(&f);
        if (KeWaitForMultipleObjects(2, ev, WaitAny, Executive, KernelMode, FALSE, wanted(&f) || g_away ? &d : NULL, NULL) == STATUS_WAIT_0) break;
        KeClearEvent(&g_kick_ev);
        feat(&f);
        if (!wanted(&f)) { failed = 0; continue; }
        KeClearEvent(&g_idle_ev);
        if (!g_away) { if (session(failed < 3 || failed % 30 == 0)) failed = 0; else failed++; }
        KeSetEvent(&g_idle_ev, IO_NO_INCREMENT, FALSE);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}
/* before the first device goes down and after the last one is back */
static VOID on_system(PVOID ctx, PVOID what, PVOID up)
{
    LARGE_INTEGER d;
    UNREFERENCED_PARAMETER(ctx);
    if ((ULONG_PTR)what != PO_CB_SYSTEM_STATE_LOCK) return;
    InterlockedExchange(&g_away, up ? 0 : 1);
    if (!g_thread) return;
    KeSetEvent(&g_kick_ev, IO_NO_INCREMENT, FALSE);
    if (up || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    d.QuadPart = -10000LL * 6000;
    say("the system goes down: closed %u", KeWaitForSingleObject(&g_idle_ev, Executive, KernelMode, FALSE, &d) == STATUS_SUCCESS);
}

/* ------------------------------------------------ what Windows' sensor driver asks ------------------------------------------------ */
static VOID on_get(PVOID ctx, VHFOPERATIONHANDLE op, PVOID opctx, PHID_XFER_PACKET p)
{
    NTSTATUS st = STATUS_INVALID_PARAMETER;
    UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(opctx);
    if (p->reportId == REP_ID && p->reportBufferLen >= sizeof(feature_t)) { feat((feature_t*)p->reportBuffer); p->reportBufferLen = sizeof(feature_t); st = STATUS_SUCCESS; }
    (VOID)VhfAsyncOperationComplete(op, st);
}
static VOID on_set(PVOID ctx, VHFOPERATIONHANDLE op, PVOID opctx, PHID_XFER_PACKET p)
{
    NTSTATUS st = STATUS_INVALID_PARAMETER;
    KIRQL q;
    UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(opctx);
    if (p->reportId == REP_ID && p->reportBufferLen >= sizeof(feature_t)) {
        KeAcquireSpinLock(&g_lock, &q); feature_set(&g_feat, (const feature_t*)p->reportBuffer); KeReleaseSpinLock(&g_lock, q);
        KeSetEvent(&g_kick_ev, IO_NO_INCREMENT, FALSE);
        st = STATUS_SUCCESS;
    }
    (VOID)VhfAsyncOperationComplete(op, st);
}
static VOID on_input(PVOID ctx, VHFOPERATIONHANDLE op, PVOID opctx, PHID_XFER_PACKET p)
{
    NTSTATUS st = STATUS_INVALID_PARAMETER;
    KIRQL q;
    UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(opctx);
    if (p->reportId == REP_ID && p->reportBufferLen >= sizeof(report_t)) {
        KeAcquireSpinLock(&g_lock, &q); *(report_t*)p->reportBuffer = g_last; KeReleaseSpinLock(&g_lock, q);
        ((report_t*)p->reportBuffer)->event = 5;                                         /* an answer to a question */
        p->reportBufferLen = sizeof(report_t); st = STATUS_SUCCESS;
    }
    (VOID)VhfAsyncOperationComplete(op, st);
}

/* ------------------------------------------------ the device ------------------------------------------------ */
static NTSTATUS evt_prepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST tr)
{
    VHF_CONFIG c;
    HANDLE th;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(raw); UNREFERENCED_PARAMETER(tr);
    if (g_thread) return STATUS_SUCCESS;
    g_feat = g_first;
    report_fill(&g_last, NULL, 1);
    KeClearEvent(&g_stop_ev);
    VHF_CONFIG_INIT(&c, WdfDeviceWdmGetDeviceObject(dev), sizeof(g_desc), (PUCHAR)g_desc);
    c.VendorID = 0x05C6; c.ProductID = 0xF6A1; c.VersionNumber = 1;
    c.EvtVhfAsyncOperationGetFeature = on_get;
    c.EvtVhfAsyncOperationSetFeature = on_set;
    c.EvtVhfAsyncOperationGetInputReport = on_input;
    st = VhfCreate(&c, &g_vhf);
    if (!NT_SUCCESS(st)) { g_vhf = NULL; say("no virtual sensor: %08X", st); return st; }
    st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, worker, NULL);
    if (NT_SUCCESS(st)) { st = ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, &g_thread, NULL); ZwClose(th); }
    if (NT_SUCCESS(st)) st = VhfStart(g_vhf);
    say("---- started, %08X", st);
    if (!NT_SUCCESS(st)) (VOID)evt_release(dev, NULL);
    return st;
}
static NTSTATUS evt_release(WDFDEVICE dev, WDFCMRESLIST tr)
{
    UNREFERENCED_PARAMETER(dev); UNREFERENCED_PARAMETER(tr);
    if (g_thread) {
        KeSetEvent(&g_stop_ev, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(g_thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_thread);
        g_thread = NULL;
        say("stopped");
    }
    if (g_vhf) { VhfDelete(g_vhf, TRUE); g_vhf = NULL; }
    return STATUS_SUCCESS;
}
static NTSTATUS evt_add(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDFDEVICE dev;
    UNREFERENCED_PARAMETER(drv);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = evt_prepare;
    pnp.EvtDeviceReleaseHardware = evt_release;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    return WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &dev);
}
static VOID tidy(VOID)
{
    if (g_io_ev) { ObDereferenceObject(g_io_ev); g_io_ev = NULL; }
    if (g_io_h) { ZwClose(g_io_h); g_io_h = NULL; }
    if (g_buf) { ExFreePoolWithTag(g_buf, TAG); g_buf = NULL; }
}
static VOID evt_unload(WDFDRIVER drv)
{
    UNREFERENCED_PARAMETER(drv);
    if (g_pow_cb) { ExUnregisterCallback(g_pow_cb); g_pow_cb = NULL; }
    tidy();
}
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    WDF_DRIVER_CONFIG k;
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Callback\\PowerState");
    OBJECT_ATTRIBUTES oa;
    PCALLBACK_OBJECT cb;
    NTSTATUS st;
    KeInitializeEvent(&g_stop_ev, NotificationEvent, FALSE);
    KeInitializeEvent(&g_kick_ev, NotificationEvent, FALSE);
    KeInitializeEvent(&g_idle_ev, NotificationEvent, TRUE);
    KeInitializeSpinLock(&g_lock);
    g_buf = (UCHAR*)ExAllocatePool2(POOL_FLAG_NON_PAGED, ROOM + 256, TAG);
    if (!g_buf) return STATUS_INSUFFICIENT_RESOURCES;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwCreateEvent(&g_io_h, EVENT_ALL_ACCESS, &oa, NotificationEvent, FALSE);
    if (NT_SUCCESS(st)) st = ObReferenceObjectByHandle(g_io_h, EVENT_ALL_ACCESS, *ExEventObjectType, KernelMode, (PVOID*)&g_io_ev, NULL);
    if (!NT_SUCCESS(st)) { tidy(); return st; }
    WDF_DRIVER_CONFIG_INIT(&k, evt_add);
    k.EvtDriverUnload = evt_unload;
    st = WdfDriverCreate(drv, reg, WDF_NO_OBJECT_ATTRIBUTES, &k, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) { tidy(); return st; }
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ExCreateCallback(&cb, &oa, FALSE, TRUE))) { g_pow_cb = ExRegisterCallback(cb, on_system, NULL); ObDereferenceObject(cb); }
    return STATUS_SUCCESS;
}