/* f6sns - the Poco F6's sensors for Windows: motion, gyroscope, magnetometer, orientation, light, proximity.
 *
 * They belong to the sensor hub in the audio processor (f6rpc gives the hub its settings files). This driver asks the hub for them, over Qualcomm's own
 * message router (qcipcrouter, \\.\IPC, the same calls as its qsocketipcrum.dll), and shows each to Windows as a HID sensor through Microsoft's virtual
 * HID framework; Windows' own SensorsHidClassDriver does the rest, screen rotation included.
 * Each sensor has its own thread and its own connection, so none waits for another. The hub only measures what Windows wants at the moment, and nothing while the
 * screen is off: a program that forgot to close a sensor would keep the phone awake all night. The router is closed otherwise, and before the whole system goes down. Log: C:\f6dev\logs\f6sns.log.
 * The light sensor sits under the screen and sees the screen's light as well. The helper f6light.exe knows the picture there and works out the light of the room: it asks with one call,
 * gets the sensor's numbers when Windows wants light values, and brings the result with its next call.
 * Proximity does not come from the hub: the sound driver f6snd measures it with ultrasound. The two drivers talk through Windows' callback object
 * \Callback\F6Proximity: 1 = a program wants it (0/1), 2 = near (1), far (2) or not known (0), 3 = the sound driver can do it (0/1), 4 = can anybody? */
#include <ntifs.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <stdarg.h>
#include <vhf.h>
#include "sns_core.h"
#include "light/f6light_io.h"

#define TAG 'nsR6'
#define IO_FIND 0x122008u
#define IO_WAIT_DATA 0x122017u
#define IO_NEW_SOCKET 0x12201Fu
#define HUB_SERVICE 400u
#define ROOM 0x10008u
#define LIGHT_FAST_MS 250u           /* the light: a new question for the helper, when the values moved and when they did not */
#define LIGHT_SLOW_MS 1000u
#define PROX_HOLD_MS 3000u           /* proximity stays on so long after the last program: Windows stops the sensor after every single question, and each start costs half a second */
#define QUIET_MS 3000u              /* so long without a value although they are switched on: start over */

NTSYSAPI NTSTATUS NTAPI ZwCancelIoFileEx(HANDLE file, PIO_STATUS_BLOCK which, PIO_STATUS_BLOCK result);   /* exported, but not in the kernel headers */

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD evt_add;
static EVT_WDF_DEVICE_PREPARE_HARDWARE evt_prepare;
static EVT_WDF_DEVICE_RELEASE_HARDWARE evt_release;
static EVT_WDF_DRIVER_UNLOAD evt_unload;
static KSTART_ROUTINE worker;
static CALLBACK_FUNCTION on_system, on_prox;
static EVT_VHF_ASYNC_OPERATION on_get, on_set, on_input;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL on_light;
static EVT_WDF_OBJECT_CONTEXT_CLEANUP on_gone;

typedef struct {
    u32 kind;
    KEVENT kick_ev, idle_ev;
    HANDLE io_h;                                          /* the calls to the router take the event as a handle */
    PKEVENT io_ev;
    KSPIN_LOCK lock;                                      /* feat, last */
    feature_t feat;
    any_t last;
    PVOID thread;
    VHFHANDLE vhf;
    HANDLE ipc;
    UCHAR* buf;                                           /* ROOM to receive, 256 to send */
    IO_STATUS_BLOCK io;
    LARGE_INTEGER from;                                   /* always 0: a handle like this wants a position */
    ULONG node, port;
    USHORT tx;
} sen_t;
static sen_t g_s[KINDS];
static KEVENT g_stop_ev;
static volatile LONG g_away, g_dark;                      /* the system goes down; the screen is off */
static PVOID g_pow_cb, g_dark_cb, g_prox_reg;
static PCALLBACK_OBJECT g_prox_cb;
static volatile LONG g_prox, g_prox_can, g_prox_new;     /* what f6snd said last; whether it can measure; it has just come */
static PDEVICE_OBJECT g_dev;
static WDFDEVICE g_light_dev;                              /* the helper's door */
static WDFQUEUE g_light_q;                                /* its question, until there are numbers for it */
/* tells Windows the virtual devices apart; the motion sensor keeps the one it always had (none) */
static WCHAR g_id[KINDS][39] = { L"", L"{F6A10002-5343-4E53-8635-000000000001}", L"{F6A10003-5343-4E53-8635-000000000001}", L"{F6A10004-5343-4E53-8635-000000000001}", L"{F6A10005-5343-4E53-8635-000000000001}", L"{F6A10006-5343-4E53-8635-000000000001}" };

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
static NTSTATUS io_end(sen_t* s, NTSTATUS st, ULONG ms, BOOLEAN kick)
{
    PVOID ev[3] = { s->io_ev, &g_stop_ev, &s->kick_ev };
    LARGE_INTEGER d;
    IO_STATUS_BLOCK x;
    if (st != STATUS_PENDING) return st;
    d.QuadPart = -10000LL * ms;
    st = KeWaitForMultipleObjects(kick ? 3 : 2, ev, WaitAny, Executive, KernelMode, FALSE, ms ? &d : NULL, NULL);
    if (st == STATUS_WAIT_0) return s->io.Status;
    (VOID)ZwCancelIoFileEx(s->ipc, &s->io, &x);
    KeWaitForSingleObject(s->io_ev, Executive, KernelMode, FALSE, NULL);
    if (NT_SUCCESS(s->io.Status)) return s->io.Status;                                   /* it was just done */
    return st == STATUS_TIMEOUT ? STATUS_IO_TIMEOUT : STATUS_CANCELLED;
}
static NTSTATUS ctl(sen_t* s, ULONG code, PVOID in, ULONG in_n, PVOID out, ULONG out_n, ULONG ms, BOOLEAN kick)
{
    KeClearEvent(s->io_ev);
    return io_end(s, ZwDeviceIoControlFile(s->ipc, s->io_h, NULL, NULL, &s->io, code, in, in_n, out, out_n), ms, kick);
}
static VOID ipc_close(sen_t* s) { if (s->ipc) { ZwClose(s->ipc); s->ipc = NULL; } }
static NTSTATUS ipc_open(sen_t* s)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\??\\IPC");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    ULONG* r = (ULONG*)s->buf;
    ULONG ask[4] = { HUB_SERVICE, 1, 0, 8 };
    NTSTATUS st;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&s->ipc, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, 0, NULL, 0);
    if (!NT_SUCCESS(st)) { s->ipc = NULL; return st; }
    st = ctl(s, IO_NEW_SOCKET, NULL, 0, NULL, 0, 2000, FALSE);
    if (!NT_SUCCESS(st)) return st;
    RtlZeroMemory(r, 8 + 16 * 8);
    st = ctl(s, IO_FIND, ask, sizeof(ask), r, 8 + 16 * 8, 2000, FALSE);
    if (!NT_SUCCESS(st)) return st;
    if (!r[1]) return STATUS_NOT_FOUND;                                                  /* the hub is not up yet */
    s->node = r[4]; s->port = r[5];
    return STATUS_SUCCESS;
}
static NTSTATUS ask(sen_t* s, const suid_t* who, ULONG id, const UCHAR* pay, ULONG n)
{
    ULONG* b = (ULONG*)(s->buf + ROOM);
    ULONG len = msg_make((UCHAR*)(b + 2), 248, ++s->tx, who, id, pay, n);
    LARGE_INTEGER d;
    NTSTATUS st;
    ULONG i;
    if (!len) return STATUS_INVALID_PARAMETER;
    b[0] = s->node; b[1] = s->port;
    d.QuadPart = -10000LL * 10;
    for (i = 0;; i++) {                                                                  /* right after another message the router may answer "busy, try again" */
        KeClearEvent(s->io_ev);
        st = io_end(s, ZwWriteFile(s->ipc, s->io_h, NULL, NULL, &s->io, b, len + 8, &s->from, NULL), 2000, FALSE);
        if (st != STATUS_DEVICE_BUSY || i == 100 || KeWaitForSingleObject(&g_stop_ev, Executive, KernelMode, FALSE, &d) == STATUS_SUCCESS) break;
    }
    if (i) say("%s: the router was busy, %u more tries: %08X", g_kind[s->kind].name, i, st);
    return st;
}
/* the next message of the hub; other senders are ignored */
static NTSTATUS hear(sen_t* s, news_t* w, ULONG ms, BOOLEAN kick)
{
    const ULONG* b = (const ULONG*)s->buf;
    NTSTATUS st = ctl(s, IO_WAIT_DATA, NULL, 0, NULL, 0, ms, kick);
    ULONG n;
    RtlZeroMemory(w, sizeof(*w));
    w->found = -1;
    if (!NT_SUCCESS(st)) return st;
    n = (ULONG)s->io.Information;
    if (n <= 8 || n > ROOM) return STATUS_INVALID_BUFFER_SIZE;
    KeClearEvent(s->io_ev);
    st = io_end(s, ZwReadFile(s->ipc, s->io_h, NULL, NULL, &s->io, s->buf, n, &s->from, NULL), 2000, FALSE);
    if (!NT_SUCCESS(st)) return st;
    n = (ULONG)s->io.Information;
    if (n > 8 && b[0] == s->node && b[1] == s->port) msg_read(s->buf + 8, n - 8, w);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------ measuring ------------------------------------------------ */
static VOID feat(sen_t* s, feature_t* f) { KIRQL q; KeAcquireSpinLock(&s->lock, &q); *f = s->feat; KeReleaseSpinLock(&s->lock, q); }
static BOOLEAN over(VOID) { return g_away || g_dark || KeReadStateEvent(&g_stop_ev) != 0; }
static ULONG now_ms(VOID) { return (ULONG)(KeQueryInterruptTime() / 10000); }
static VOID show(sen_t* s, const any_t* r)
{
    HID_XFER_PACKET p;
    any_t c = *r;
    KIRQL q;
    KeAcquireSpinLock(&s->lock, &q); s->last = *r; KeReleaseSpinLock(&s->lock, q);
    p.reportBuffer = c.b; p.reportBufferLen = g_kind[s->kind].size; p.reportId = REP_ID;
    (VOID)VhfReadReportSubmit(s->vhf, &p);
}
static VOID say_first(u32 kind, const any_t* r)
{
    if (kind == K_ACC) say("first value: %d %d %d thousandths of g", r->acc.x, r->acc.y, r->acc.z);
    if (kind == K_GYRO) say("first value: %d %d %d thousandths of a degree per second", r->gyro.x, r->gyro.y, r->gyro.z);
    if (kind == K_MAG) say("first value: %d %d %d milligauss, accuracy %u", r->mag.x, r->mag.y, r->mag.z, r->mag.accuracy);
    if (kind == K_ROT) say("first value: %d %d %d %d, accuracy %u", r->rot.q[0], r->rot.q[1], r->rot.q[2], r->rot.q[3], r->rot.accuracy);
}
/* ------------------------------------------------ light ------------------------------------------------ */
typedef struct { u32 v[2], asked[2]; ULONG at; BOOLEAN have, old; } lit_t;
/* hands the newest numbers to the helper, if it is waiting: not too often, and seldom as long as nothing changes */
static VOID light_feed(lit_t* l)
{
    WDFREQUEST q;
    f6light_out* o;
    ULONG gone = now_ms() - l->at;
    if (!l->have || !g_light_q) return;
    if (l->old && (gone < LIGHT_FAST_MS || (gone < LIGHT_SLOW_MS && !light_moved(l->v[0], l->asked[0]) && !light_moved(l->v[1], l->asked[1])))) return;
    if (!NT_SUCCESS(WdfIoQueueRetrieveNextRequest(g_light_q, &q))) return;
    if (!NT_SUCCESS(WdfRequestRetrieveOutputBuffer(q, sizeof(*o), (PVOID*)&o, NULL))) { WdfRequestComplete(q, STATUS_BUFFER_TOO_SMALL); return; }
    o->size = sizeof(*o); o->fresh = !l->old; o->value[0] = l->v[0]; o->value[1] = l->v[1];
    WdfRequestCompleteWithInformation(q, STATUS_SUCCESS, sizeof(*o));
    l->asked[0] = l->v[0]; l->asked[1] = l->v[1]; l->at = now_ms(); l->old = TRUE;
}
/* the helper: the light of the room for the last question, and the next question */
static VOID on_light(WDFQUEUE queue, WDFREQUEST q, size_t out_n, size_t in_n, ULONG code)
{
    sen_t* s = &g_s[K_LIGHT];
    f6light_in* in;
    feature_t f;
    any_t r;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(queue);
    if (code != F6LIGHT_NEXT || out_n < sizeof(f6light_out) || in_n != sizeof(*in)) { WdfRequestComplete(q, STATUS_INVALID_DEVICE_REQUEST); return; }
    st = WdfRequestRetrieveInputBuffer(q, sizeof(*in), (PVOID*)&in, NULL);
    if (NT_SUCCESS(st) && in->size != sizeof(*in)) st = STATUS_REVISION_MISMATCH;
    if (!NT_SUCCESS(st)) { WdfRequestComplete(q, st); return; }
    feat(s, &f);
    if (in->centilux != F6LIGHT_NONE && s->vhf && wanted(&f) && !over()) {
        light_report(&r, in->centilux);                                                      /* every answer, also the same once more: Windows waits for a first value each time it starts listening */
        show(s, &r);
    }
    st = WdfRequestForwardToIoQueue(q, g_light_q);
    if (!NT_SUCCESS(st)) WdfRequestComplete(q, st);
}
static VOID light_door(WDFDRIVER drv)
{
    DECLARE_CONST_UNICODE_STRING(sddl, L"D:P(A;;GA;;;SY)");                                  /* only the system itself */
    DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\F6SnsLight");
    DECLARE_CONST_UNICODE_STRING(link, L"\\DosDevices\\Global\\F6SnsLight");
    PWDFDEVICE_INIT i;
    WDF_IO_QUEUE_CONFIG c;
    WDFDEVICE dev = NULL;
    WDFQUEUE q = NULL;
    NTSTATUS st;
    if (g_light_dev) return;
    i = WdfControlDeviceInitAllocate(drv, &sddl);
    if (!i) return;
    WdfDeviceInitSetExclusive(i, TRUE);
    st = WdfDeviceInitAssignName(i, &name);
    if (NT_SUCCESS(st)) st = WdfDeviceCreate(&i, WDF_NO_OBJECT_ATTRIBUTES, &dev);
    if (!NT_SUCCESS(st)) { if (i) WdfDeviceInitFree(i); say("light: no door for the helper: %08X", st); return; }
    WDF_IO_QUEUE_CONFIG_INIT(&c, WdfIoQueueDispatchManual);
    st = WdfIoQueueCreate(dev, &c, WDF_NO_OBJECT_ATTRIBUTES, &q);
    if (NT_SUCCESS(st)) { WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&c, WdfIoQueueDispatchParallel); c.EvtIoDeviceControl = on_light; st = WdfIoQueueCreate(dev, &c, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE); }
    if (NT_SUCCESS(st)) st = WdfDeviceCreateSymbolicLink(dev, &link);
    if (!NT_SUCCESS(st)) { WdfObjectDelete(dev); say("light: no door for the helper: %08X", st); return; }
    g_light_q = q; g_light_dev = dev;
    WdfControlFinishInitializing(dev);
}
/* the sensors' device goes for good: the door too, otherwise the driver could never be unloaded */
static VOID on_gone(WDFOBJECT o) { WDFDEVICE d = g_light_dev; UNREFERENCED_PARAMETER(o); g_light_q = NULL; g_light_dev = NULL; if (d) WdfObjectDelete(d); }

/* finds the sensor and passes its values on as long as Windows wants them. FALSE = it did not work, try again later */
static BOOLEAN session(sen_t* s, BOOLEAN tell)
{
    static const suid_t lookup = { SUID_LOOKUP, SUID_LOOKUP };
    const kind_t* k = &g_kind[s->kind];
    UCHAR pay[64];
    suid_t id[SOURCES] = { 0 };
    news_t w = { 0 };
    keep_t keep = { 0 };
    feature_t f;
    any_t r, sent = { 0 };
    lit_t lit = { 0 };
    ULONG rate = 0, t0, last, last_sent = 0, total = 0, unsure = 0, low = 0, i, j;
    BOOLEAN ok = FALSE;
    NTSTATUS st = ipc_open(s);
    if (!NT_SUCCESS(st)) { if (tell) say("%s: the hub is not there: %08X", k->name, st); goto out; }
    for (j = 0; j < k->n; j++) {
        st = ask(s, &lookup, MSG_FIND, pay, pay_find(pay, k->src[j].name));
        for (i = 0, w.found = -1; NT_SUCCESS(st) && w.found < 0 && i < 20; i++) st = hear(s, &w, 1500, FALSE);
        if (!NT_SUCCESS(st) || w.found < 1) { if (tell) say("%s: no %s yet: %08X, %d found", k->name, k->src[j].name, st, w.found); goto out; }
        id[j] = w.suid;
    }
    for (j = 0; j < k->n; j++) if (k->src[j].change) { st = ask(s, &id[j], MSG_CHANGE, NULL, 0); if (!NT_SUCCESS(st)) goto out; }
    t0 = last = now_ms();
    for (;;) {
        KeClearEvent(&s->kick_ev);
        feat(s, &f);
        if (over() || !wanted(&f)) { ok = TRUE; break; }
        /* faster at once, slower only after 2 s: Windows flips the speed for every single question, and each change costs the first values */
        if (rate_for(s->kind, &f) >= rate) low = now_ms();
        if (rate_for(s->kind, &f) > rate || (rate_for(s->kind, &f) < rate && now_ms() - low > 2000)) {
            rate = rate_for(s->kind, &f);
            for (j = 0, st = STATUS_SUCCESS; j < k->n && NT_SUCCESS(st); j++) if (!k->src[j].change) st = ask(s, &id[j], MSG_RATE, pay, pay_rate(pay, rate));
            say("%s: measuring, %u per second (%u ms, change %u)", k->name, rate, f.step_ms, f.change);
            if (!NT_SUCCESS(st)) break;
        }
        st = hear(s, &w, s->kind == K_LIGHT && lit.have ? LIGHT_SLOW_MS : QUIET_MS, TRUE);
        if (st == STATUS_CANCELLED) continue;
        if (st == STATUS_IO_TIMEOUT && lit.have && now_ms() - last < 30000) { light_feed(&lit); continue; }     /* the hub is silent while the light stays exactly the same */
        if (!NT_SUCCESS(st)) break;
        if (w.refused) { say("%s: the hub refuses: %X", k->name, w.refused); break; }
        for (j = 0; j < k->n && (w.from.lo != id[j].lo || w.from.hi != id[j].hi); j++) ;
        if (j == 0) unsure += w.unsure;
        if (j == 0 && w.any) last = now_ms();
        if (s->kind == K_LIGHT && j < k->n) {
            if (light_take(j, &w, lit.v)) { lit.have = TRUE; if (!total++) say("first value: visible %u, infrared %u", whole(lit.v[0]), whole(lit.v[1])); }
            light_feed(&lit);
            continue;
        }
        if (j == k->n || !sense(s->kind, j, &w, &keep, &r)) { if (now_ms() - last > QUIET_MS) { st = STATUS_IO_TIMEOUT; break; } continue; }
        if (!total++) say_first(s->kind, &r);
        if (sent.b[0] && (now_ms() - last_sent + 4 < step_of(&f) || !news_enough(s->kind, &r, &sent, f.change))) continue;
        show(s, &r); sent = r; last_sent = now_ms();
    }
    for (j = 0; ok && j < k->n; j++) st = ask(s, &id[j], MSG_STOP, NULL, 0);
    if (ok) say("%s: stopped after %u values in %u ms (%u more were not reliable): %08X", k->name, total, now_ms() - t0, unsure, st);
    else say("%s: the values stay away: %08X after %u values", k->name, st, total);
out:
    ipc_close(s);
    return ok;
}
/* ------------------------------------------------ proximity ------------------------------------------------ */
static VOID on_prox(PVOID ctx, PVOID what, PVOID v)
{
    UNREFERENCED_PARAMETER(ctx);
    if ((ULONG_PTR)what == 2) InterlockedExchange(&g_prox, (LONG)(ULONG_PTR)v);
    else if ((ULONG_PTR)what == 3) { InterlockedExchange(&g_prox_can, v != NULL); InterlockedExchange(&g_prox_new, 1); }
    else return;
    KeSetEvent(&g_s[K_PROX].kick_ev, IO_NO_INCREMENT, FALSE);
}
static VOID prox_want(BOOLEAN on) { if (g_prox_cb) ExNotifyCallback(g_prox_cb, (PVOID)1, (PVOID)(ULONG_PTR)on); }
/* as long as Windows wants it. Each change in what Windows wants gets an answer too: it waits for a first value each time it starts listening */
static VOID prox_session(sen_t* s)
{
    PVOID ev[2] = { &g_stop_ev, &s->kick_ev };
    feature_t f;
    any_t r;
    LARGE_INTEGER d;
    ULONG n = 0, left = 0;
    BOOLEAN idle = FALSE;
    say("proximity: wanted");
    InterlockedExchange(&g_prox_new, 1);
    for (;;) {
        KeClearEvent(&s->kick_ev);
        feat(s, &f);
        if (over()) break;
        if (wanted(&f)) idle = FALSE;
        else if (!idle) { idle = TRUE; left = now_ms(); }
        if (idle && now_ms() - left >= PROX_HOLD_MS) break;
        if (InterlockedExchange(&g_prox_new, 0)) prox_want(TRUE);
        if (!idle) { prox_report(&r, (u32)g_prox); show(s, &r); n++; }
        d.QuadPart = -10000LL * PROX_HOLD_MS;
        KeWaitForMultipleObjects(2, ev, WaitAny, Executive, KernelMode, FALSE, idle ? &d : NULL, NULL);
    }
    prox_want(FALSE);
    say("proximity: stopped after %u reports", n);
}
static NTSTATUS sen_show(sen_t* s);
static VOID worker(PVOID ctx)
{
    sen_t* s = (sen_t*)ctx;
    PVOID ev[2] = { &g_stop_ev, &s->kick_ev };
    ULONG failed = 0;
    feature_t f;
    LARGE_INTEGER d;
    for (;;) {
        d.QuadPart = -10000LL * (failed ? 2000 : 500);
        feat(s, &f);
        if (KeWaitForMultipleObjects(2, ev, WaitAny, Executive, KernelMode, FALSE, wanted(&f) && !over() ? &d : NULL, NULL) == STATUS_WAIT_0) break;
        KeClearEvent(&s->kick_ev);
        if (!s->vhf) { if (g_prox_can && !NT_SUCCESS(sen_show(s))) g_prox_can = 0; continue; }   /* proximity: only when there is somebody to measure it */
        feat(s, &f);
        if (!wanted(&f)) { failed = 0; continue; }
        KeClearEvent(&s->idle_ev);
        if (s->kind == K_PROX) { if (!over()) prox_session(s); }
        else if (!over()) { if (session(s, failed < 3 || failed % 30 == 0)) failed = 0; else failed++; }
        KeSetEvent(&s->idle_ev, IO_NO_INCREMENT, FALSE);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}
static VOID kick_all(VOID) { ULONG i; for (i = 0; i < KINDS; i++) if (g_s[i].thread) KeSetEvent(&g_s[i].kick_ev, IO_NO_INCREMENT, FALSE); }
/* GUID_CONSOLE_DISPLAY_STATE: 0 off, 1 on, 2 dimmed. Windows also calls it once right at the start */
static NTSTATUS on_display(LPCGUID what, PVOID value, ULONG n, PVOID ctx)
{
    LONG dark;
    UNREFERENCED_PARAMETER(what); UNREFERENCED_PARAMETER(ctx);
    if (!value || n < sizeof(ULONG)) return STATUS_SUCCESS;
    dark = *(ULONG*)value == 0;
    if (InterlockedExchange(&g_dark, dark) != dark) kick_all();
    return STATUS_SUCCESS;
}
/* before the first device goes down and after the last one is back */
static VOID on_system(PVOID ctx, PVOID what, PVOID up)
{
    LARGE_INTEGER until;
    ULONG i, open = 0;
    UNREFERENCED_PARAMETER(ctx);
    if ((ULONG_PTR)what != PO_CB_SYSTEM_STATE_LOCK) return;
    InterlockedExchange(&g_away, up ? 0 : 1);
    kick_all();
    if (up || !g_s[K_ACC].thread || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    KeQuerySystemTime(&until);
    until.QuadPart += 10000LL * 6000;                                                       /* all together */
    for (i = 0; i < KINDS; i++) if (g_s[i].thread && KeWaitForSingleObject(&g_s[i].idle_ev, Executive, KernelMode, FALSE, &until) != STATUS_SUCCESS) open++;
    say("the system goes down: %u still open", open);
}

/* ------------------------------------------------ what Windows' sensor driver asks ------------------------------------------------ */
static VOID on_get(PVOID ctx, VHFOPERATIONHANDLE op, PVOID opctx, PHID_XFER_PACKET p)
{
    sen_t* s = (sen_t*)ctx;
    NTSTATUS st = STATUS_INVALID_PARAMETER;
    UNREFERENCED_PARAMETER(opctx);
    if (p->reportId == REP_ID && p->reportBufferLen >= sizeof(feature_t)) { feat(s, (feature_t*)p->reportBuffer); p->reportBufferLen = sizeof(feature_t); st = STATUS_SUCCESS; }
    (VOID)VhfAsyncOperationComplete(op, st);
}
static VOID on_set(PVOID ctx, VHFOPERATIONHANDLE op, PVOID opctx, PHID_XFER_PACKET p)
{
    sen_t* s = (sen_t*)ctx;
    NTSTATUS st = STATUS_INVALID_PARAMETER;
    KIRQL q;
    UNREFERENCED_PARAMETER(opctx);
    if (p->reportId == REP_ID && p->reportBufferLen >= sizeof(feature_t)) {
        KeAcquireSpinLock(&s->lock, &q); feature_set(&s->feat, (const feature_t*)p->reportBuffer); KeReleaseSpinLock(&s->lock, q);
        KeSetEvent(&s->kick_ev, IO_NO_INCREMENT, FALSE);
        st = STATUS_SUCCESS;
    }
    (VOID)VhfAsyncOperationComplete(op, st);
}
static VOID on_input(PVOID ctx, VHFOPERATIONHANDLE op, PVOID opctx, PHID_XFER_PACKET p)
{
    sen_t* s = (sen_t*)ctx;
    NTSTATUS st = STATUS_INVALID_PARAMETER;
    KIRQL q;
    UNREFERENCED_PARAMETER(opctx);
    if (p->reportId == REP_ID && p->reportBufferLen >= g_kind[s->kind].size) {
        any_t c;
        KeAcquireSpinLock(&s->lock, &q); c = s->last; KeReleaseSpinLock(&s->lock, q);
        c.b[2] = 5;                                                                          /* event: an answer to a question */
        RtlCopyMemory(p->reportBuffer, c.b, g_kind[s->kind].size);
        p->reportBufferLen = g_kind[s->kind].size; st = STATUS_SUCCESS;
    }
    (VOID)VhfAsyncOperationComplete(op, st);
}

/* ------------------------------------------------ the device ------------------------------------------------ */
static VOID sen_stop(sen_t* s)                            /* g_stop_ev is set */
{
    if (s->thread) {
        KeWaitForSingleObject(s->thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(s->thread);
        s->thread = NULL;
    }
    if (s->vhf) { VhfDelete(s->vhf, TRUE); s->vhf = NULL; }
}
static NTSTATUS sen_show(sen_t* s)
{
    const kind_t* k = &g_kind[s->kind];
    VHF_CONFIG c;
    NTSTATUS st;
    VHF_CONFIG_INIT(&c, g_dev, k->desc_n, (PUCHAR)k->desc);
    c.VhfClientContext = s;
    c.VendorID = 0x05C6; c.ProductID = (USHORT)(0xF6A1 + s->kind); c.VersionNumber = 1;
    if (s->kind != K_ACC) { c.InstanceID = g_id[s->kind]; c.InstanceIDLength = sizeof(g_id[0]); }
    c.EvtVhfAsyncOperationGetFeature = on_get;
    c.EvtVhfAsyncOperationSetFeature = on_set;
    c.EvtVhfAsyncOperationGetInputReport = on_input;
    st = VhfCreate(&c, &s->vhf);
    if (!NT_SUCCESS(st)) { s->vhf = NULL; say("%s: no virtual sensor: %08X", k->name, st); return st; }
    if (s->kind == K_PROX) { st = VhfStart(s->vhf); say("---- %s started, %08X", k->name, st); }
    return st;
}
static NTSTATUS sen_start(sen_t* s, PDEVICE_OBJECT dev)
{
    const kind_t* k = &g_kind[s->kind];
    HANDLE th;
    NTSTATUS st = STATUS_SUCCESS;
    g_dev = dev;
    s->feat = k->first;
    empty_report(s->kind, &s->last);
    if (s->kind != K_PROX) st = sen_show(s);
    if (!NT_SUCCESS(st)) return st;
    st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, worker, s);
    if (NT_SUCCESS(st)) { st = ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, &s->thread, NULL); ZwClose(th); }
    if (s->kind == K_PROX) { if (g_prox_cb) ExNotifyCallback(g_prox_cb, (PVOID)4, NULL); return st; }
    if (NT_SUCCESS(st)) st = VhfStart(s->vhf);
    say("---- %s started, %08X", k->name, st);
    return st;
}
static NTSTATUS evt_prepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST tr)
{
    static const GUID display = { 0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 } };
    NTSTATUS st;
    ULONG i;
    UNREFERENCED_PARAMETER(raw); UNREFERENCED_PARAMETER(tr);
    if (g_s[K_ACC].thread) return STATUS_SUCCESS;
    KeClearEvent(&g_stop_ev);
    /* screen rotation hangs on the motion sensor, so only that one decides whether the device works */
    st = sen_start(&g_s[K_ACC], WdfDeviceWdmGetDeviceObject(dev));
    if (!NT_SUCCESS(st)) { (VOID)evt_release(dev, NULL); return st; }
    for (i = K_ACC + 1; i < KINDS; i++) if (!NT_SUCCESS(sen_start(&g_s[i], WdfDeviceWdmGetDeviceObject(dev))) && g_s[i].vhf && !g_s[i].thread) { VhfDelete(g_s[i].vhf, TRUE); g_s[i].vhf = NULL; }
    st = PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(dev), &display, on_display, NULL, &g_dark_cb);
    if (!NT_SUCCESS(st)) { g_dark_cb = NULL; say("no news about the screen: %08X", st); }
    light_door(WdfDeviceGetDriver(dev));
    return STATUS_SUCCESS;
}
static NTSTATUS evt_release(WDFDEVICE dev, WDFCMRESLIST tr)
{
    ULONG i;
    UNREFERENCED_PARAMETER(dev); UNREFERENCED_PARAMETER(tr);
    if (g_dark_cb) { PoUnregisterPowerSettingCallback(g_dark_cb); g_dark_cb = NULL; }
    InterlockedExchange(&g_dark, 0);
    KeSetEvent(&g_stop_ev, IO_NO_INCREMENT, FALSE);
    for (i = 0; i < KINDS; i++) sen_stop(&g_s[i]);
    say("stopped");
    return STATUS_SUCCESS;
}
static NTSTATUS evt_add(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES a;
    WDFDEVICE dev;
    UNREFERENCED_PARAMETER(drv);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = evt_prepare;
    pnp.EvtDeviceReleaseHardware = evt_release;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.EvtCleanupCallback = on_gone;
    return WdfDeviceCreate(&init, &a, &dev);
}
static VOID tidy(VOID)
{
    ULONG i;
    for (i = 0; i < KINDS; i++) {
        sen_t* s = &g_s[i];
        if (s->io_ev) { ObDereferenceObject(s->io_ev); s->io_ev = NULL; }
        if (s->io_h) { ZwClose(s->io_h); s->io_h = NULL; }
        if (s->buf) { ExFreePoolWithTag(s->buf, TAG); s->buf = NULL; }
    }
}
static VOID prox_end(VOID) { if (g_prox_reg) { ExUnregisterCallback(g_prox_reg); g_prox_reg = NULL; } if (g_prox_cb) { ObDereferenceObject(g_prox_cb); g_prox_cb = NULL; } }
static VOID evt_unload(WDFDRIVER drv)
{
    UNREFERENCED_PARAMETER(drv);
    prox_end();
    if (g_pow_cb) { ExUnregisterCallback(g_pow_cb); g_pow_cb = NULL; }
    tidy();
}
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    WDF_DRIVER_CONFIG k;
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Callback\\PowerState");
    OBJECT_ATTRIBUTES oa;
    PCALLBACK_OBJECT cb;
    NTSTATUS st = STATUS_SUCCESS;
    ULONG i;
    KeInitializeEvent(&g_stop_ev, NotificationEvent, FALSE);
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    for (i = 0; i < KINDS && NT_SUCCESS(st); i++) {
        sen_t* s = &g_s[i];
        s->kind = i;
        KeInitializeEvent(&s->kick_ev, NotificationEvent, FALSE);
        KeInitializeEvent(&s->idle_ev, NotificationEvent, TRUE);
        KeInitializeSpinLock(&s->lock);
        s->buf = (UCHAR*)ExAllocatePool2(POOL_FLAG_NON_PAGED, ROOM + 256, TAG);
        if (!s->buf) { st = STATUS_INSUFFICIENT_RESOURCES; break; }
        st = ZwCreateEvent(&s->io_h, EVENT_ALL_ACCESS, &oa, NotificationEvent, FALSE);
        if (NT_SUCCESS(st)) st = ObReferenceObjectByHandle(s->io_h, EVENT_ALL_ACCESS, *ExEventObjectType, KernelMode, (PVOID*)&s->io_ev, NULL);
    }
    if (!NT_SUCCESS(st)) { tidy(); return st; }
    WDF_DRIVER_CONFIG_INIT(&k, evt_add);
    k.EvtDriverUnload = evt_unload;
    st = WdfDriverCreate(drv, reg, WDF_NO_OBJECT_ATTRIBUTES, &k, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) { tidy(); return st; }
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ExCreateCallback(&cb, &oa, FALSE, TRUE))) { g_pow_cb = ExRegisterCallback(cb, on_system, NULL); ObDereferenceObject(cb); }
    RtlInitUnicodeString(&name, L"\\Callback\\F6Proximity");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    if (NT_SUCCESS(ExCreateCallback(&g_prox_cb, &oa, TRUE, TRUE))) g_prox_reg = ExRegisterCallback(g_prox_cb, on_prox, NULL); else g_prox_cb = NULL;
    return STATUS_SUCCESS;
}