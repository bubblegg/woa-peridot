/* f6rpc - gives the sensor part of the Poco F6's audio processor its settings files, as Android's "sscrpcd sensorspd" does.
 *
 * Without them the sensor hub starts no sensor at all. The way: Qualcomm's FastRPC over qcglink's channel "fastrpcglink-apps-dsp". We attach to the sensor part
 * (number 2 in the low bits of every message, as in Android's frpc-adsprpc.ko), register as its listener and then answer its calls to "apps_std": open, read, ...
 *
 * The audio part gets its loadable modules the same way, as Android's "audioadsprpcd audiopd" does (number 1, started by the name "audiopd"): the ultrasound of the
 * proximity sensor is made by two such modules. It shares the channel, has its own thread, memory and SMMU entries, and is only served where those entries are there.
 *
 * Files: everything below the folder C:\ProgramData\f6sns, with Android's paths. Only /mnt/vendor/persist/sensors may be written.
 * Needs the SMMU entries of our UEFI (build with -Sens): without them the sensor part cannot reach the shared memory, and the driver does nothing.
 * The channel is closed before the whole system goes down (hibernation, Fast Startup) and opened again afterwards, see f6snd. Log: C:\f6dev\logs\f6rpc.log. */
#include <ntifs.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <stdarg.h>
#include "rpc_core.h"

#define TAG 'cpR6'
#define ROOT L"\\??\\C:\\ProgramData\\f6sns"
#define SMALL 0x10000u            /* one page head + small arguments */
#define MEM_SIZE(data) (SMALL + 0x1000u + 2 * (data) + 0x1000u)
#define RX_MAX 128u
#define TX_SLOTS 8u
#define FILES 48u
#define HANDLE_STD 0x64u
#define LOG_CAP (1024 * 1024)      /* bytes, then the log begins anew */

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD evt_add;
static EVT_WDF_DEVICE_PREPARE_HARDWARE evt_prepare;
static EVT_WDF_DEVICE_RELEASE_HARDWARE evt_release;
static EVT_WDF_DRIVER_UNLOAD evt_unload;
static KSTART_ROUTINE worker;
static CALLBACK_FUNCTION on_system;

/* ------------------------------------------------ qcglink ------------------------------------------------ */
typedef struct {
    const CHAR *transport, *remote, *name;
    ULONG options;
    const VOID* priv;
    VOID (*on_rx)(PVOID h, const VOID* priv, const VOID* pkt, const VOID* p, SIZE_T n, SIZE_T buffer);
    PVOID on_rx_tracer, on_rxv;
    VOID (*on_tx_done)(PVOID h, const VOID* priv, const VOID* pkt, const VOID* p, SIZE_T n);
    VOID (*on_state)(PVOID h, const VOID* priv, ULONG event);
    BOOLEAN (*on_intent_req)(PVOID h, const VOID* priv, SIZE_T n);
    VOID (*on_intent)(PVOID h, const VOID* priv, SIZE_T n);
    PVOID on_sigs;
    VOID (*on_rx_abort)(PVOID h, const VOID* priv, const VOID* pkt);
    VOID (*on_tx_abort)(PVOID h, const VOID* priv, const VOID* pkt);
    ULONG intent_ms;
    PVOID alloc, release;
} glink_cfg_t;
typedef struct {
    INTERFACE head;
    PVOID link_register, link_deregister;
    int (*open)(const glink_cfg_t* cfg, PVOID* h);
    int (*close)(PVOID h);
    int (*tx)(PVOID h, const VOID* pkt, const VOID* p, SIZE_T n, ULONG options);
    PVOID txv;
    int (*queue_rx_intent)(PVOID h, const VOID* pkt, SIZE_T n);
    int (*rx_done)(PVOID h, const VOID* p, BOOLEAN reuse);
    PVOID more[12];
} glink_if_t;
C_ASSERT(sizeof(glink_if_t) == 0xC0 && FIELD_OFFSET(glink_if_t, open) == 0x30 && FIELD_OFFSET(glink_if_t, rx_done) == 0x58);
C_ASSERT(sizeof(glink_cfg_t) == 0x90 && FIELD_OFFSET(glink_cfg_t, on_rx) == 0x28 && FIELD_OFFSET(glink_cfg_t, on_state) == 0x48);
static const GUID GLINK_IF = { 0xdc424aec, 0x4d0f, 0x4a41, { 0x8e, 0xa6, 0xb3, 0x3f, 0x4c, 0xca, 0xdf, 0x28 } };

/* ------------------------------------------------ FastRPC ------------------------------------------------ */
typedef struct { ULONG pid, tid; ULONGLONG ctx; ULONG handle, sc; ULONGLONG addr, size; } rpc_msg_t;
typedef struct { ULONGLONG ctx; LONG ret; ULONG flags, early, version; } rpc_rsp_t;      /* the last three only in the long form (version 0xABCD) */
typedef struct { ULONGLONG at, n; } rpc_buf_t;
typedef struct { ULONG num, first; } rpc_list_t;
typedef struct { PVOID p; ULONG n; BOOLEAN out; } rpc_arg_t;
C_ASSERT(sizeof(rpc_msg_t) == 40);
#define SC(method, in, out) ((ULONG)(method) << 24 | (ULONG)(in) << 16 | (ULONG)(out) << 8)
typedef struct { volatile LONG busy; rpc_msg_t m; } slot_t;
typedef struct { volatile LONGLONG ctx; volatile LONG ret; KEVENT done; } wait_t;
typedef struct { HANDLE h; LONGLONG at; BOOLEAN end, write; ULONG who; } file_t;
typedef struct {
    const CHAR* what;
    ULONG no;                     /* low bits of every message */
    ULONG id;                     /* our name towards it */
    ULONGLONG stream;             /* the stream's low digit goes above the address */
    ULONG smr[2];
    const CHAR* start;            /* name for "create static", NULL = attach only */
    ULONG data;                   /* each direction of the listener; the audio part reads a module in one piece (Android: ADSP_LISTENER_MEM_CACHE_SIZE) */
    UCHAR* mem;
    wait_t wait[2];               /* 0 commands, 1 the listener */
    ULONG opened, missing, calls;
} part_t;

static PDRIVER_OBJECT g_drv;
static glink_if_t g_if;
static PFILE_OBJECT g_file;
static PVOID g_h, g_thread, g_pow_cb;
/* memory of its own for the audio part, as Android gives it (2 MB, handed over to the owners in qcom,adsp-remoteheap-vmid). It lies in an area our UEFI keeps from Windows:
 * after the handover nobody here may touch it, not even while the memory is written out for hibernation. Our UEFI's note says whether this start has had its handover yet */
#define HEAP_AT 0xD4000000ULL
#define HEAP_SIZE 0x200000ULL
#define HEAP_NOTE 0xD4B00200ULL
#define NOTE_MAGIC 0x554D4D53u
#define NOTE_GIVEN 0x100u
VOID scm_smc(_Inout_updates_(8) ULONG64* regs);
static ULONG g_priv;
static volatile LONG g_job;
/* qcom,msm_fastrpc_compute_cb11 and _cb12 of the device tree */
static part_t g_part[2] = {
    { "sensor part", 2, 0x6601, 4ULL << 32, { 0x1004, 0x1044 }, NULL, 0x40000 },
    { "audio part", 1, 0x6701, 5ULL << 32, { 0x1005, 0x1045 }, "audiopd", 0x100000 },
};
static part_t* g_cur;              /* whose call is being served, under g_serve_ev */
static PVOID g_thread2;
static KEVENT g_serve_ev, g_up_ev, g_idle2_ev;
static volatile LONG g_state, g_extra, g_away; /* channel: 0 none, 1 waiting, 2 open, 3 closed by us, 4 left by the other side */
static BOOLEAN g_stuck;
static KEVENT g_stop_ev, g_break_ev, g_idle_ev;
static slot_t* g_tx;
static file_t g_f[FILES];
static HANDLE g_dir[4];
static ULONG g_dir_who[4];
static WCHAR g_path[300];          /* only the thread uses it */

static VOID say(_In_z_ _Printf_format_string_ PCSTR fmt, ...)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\??\\C:\\f6dev\\logs\\f6rpc.log");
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
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
        FILE_STANDARD_INFORMATION size;
        if (NT_SUCCESS(ZwQueryInformationFile(h, &io, &size, sizeof(size), FileStandardInformation)) && size.EndOfFile.QuadPart > LOG_CAP) { /* begin anew */
            ZwClose(h);
            if (!NT_SUCCESS(ZwCreateFile(&h, FILE_WRITE_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) return;
        }
        (VOID)RtlStringCbLengthA(line, sizeof(line), &n);
        (VOID)ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
        ZwClose(h);
    }
}
static VOID pause_ms(ULONG ms) { LARGE_INTEGER d; d.QuadPart = -10000LL * ms; KeDelayExecutionThread(KernelMode, FALSE, &d); }

static VOID on_rx(PVOID h, const VOID* priv, const VOID* pkt, const VOID* p, SIZE_T n, SIZE_T buffer)
{
    const rpc_rsp_t* r = (const rpc_rsp_t*)p;
    ULONG i;
    UNREFERENCED_PARAMETER(priv); UNREFERENCED_PARAMETER(pkt); UNREFERENCED_PARAMETER(buffer);
    /* flags 1 and 2 only announce that an answer is near */
    if (n >= 12 && !(n >= sizeof(*r) && r->version == 0xABCD && (r->flags == 1 || r->flags == 2)))
        for (i = 0; i < 2 * ARRAYSIZE(g_part); i++) {
            wait_t* w = &g_part[i / 2].wait[i & 1];
            if (r->ctx && (ULONGLONG)w->ctx == (r->ctx & ~0x3FULL)) {
                w->ret = r->ret;
                InterlockedExchange64(&w->ctx, 0);
                KeSetEvent(&w->done, IO_NO_INCREMENT, FALSE);
                break;
            }
        }
    (VOID)g_if.rx_done(h, p, TRUE);
}
static VOID on_tx_done(PVOID h, const VOID* priv, const VOID* pkt, const VOID* p, SIZE_T n)
{
    slot_t* s = (slot_t*)pkt;
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(priv); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(n);
    if (s >= g_tx && s < g_tx + TX_SLOTS) InterlockedExchange(&s->busy, 0);
}
static VOID on_tx_abort(PVOID h, const VOID* priv, const VOID* pkt) { on_tx_done(h, priv, pkt, NULL, 0); }
static VOID on_rx_abort(PVOID h, const VOID* priv, const VOID* pkt) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(priv); UNREFERENCED_PARAMETER(pkt); }
static VOID on_state(PVOID h, const VOID* priv, ULONG event)
{
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(priv);
    InterlockedExchange(&g_state, event == 0 ? 2 : event == 1 ? 3 : 4);
    if (event > 1) KeSetEvent(&g_break_ev, IO_NO_INCREMENT, FALSE);
}
static BOOLEAN on_intent_req(PVOID h, const VOID* priv, SIZE_T n)
{
    UNREFERENCED_PARAMETER(priv);
    if (n > RX_MAX || InterlockedIncrement(&g_extra) > 32) return FALSE;
    return g_if.queue_rx_intent(h, &g_priv, RX_MAX) == 0;
}
static VOID on_intent(PVOID h, const VOID* priv, SIZE_T n) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(priv); UNREFERENCED_PARAMETER(n); }

static BOOLEAN wait_state(LONG want, ULONG ms)
{
    ULONG i;
    for (i = 0; i <= ms / 10; i++) { if (g_state == want) return TRUE; pause_ms(10); }
    return FALSE;
}
static NTSTATUS find_glink(VOID)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Device\\GLINK");
    PDEVICE_OBJECT dev;
    IO_STATUS_BLOCK io = { 0 };
    KEVENT done;
    PIO_STACK_LOCATION s;
    PIRP irp;
    NTSTATUS st;
    if (g_file) return STATUS_SUCCESS;
    st = IoGetDeviceObjectPointer(&name, STANDARD_RIGHTS_ALL, &g_file, &dev);
    if (!NT_SUCCESS(st)) { g_file = NULL; return st; }
    KeInitializeEvent(&done, NotificationEvent, FALSE);
    irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP, dev, NULL, 0, NULL, &done, &io);
    if (!irp) st = STATUS_INSUFFICIENT_RESOURCES;
    else {
        irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
        s = IoGetNextIrpStackLocation(irp);
        s->MinorFunction = IRP_MN_QUERY_INTERFACE;
        s->Parameters.QueryInterface.InterfaceType = &GLINK_IF;
        s->Parameters.QueryInterface.Size = sizeof(g_if);
        s->Parameters.QueryInterface.Version = 1;
        s->Parameters.QueryInterface.Interface = (PINTERFACE)&g_if;
        s->Parameters.QueryInterface.InterfaceSpecificData = NULL;
        st = IoCallDriver(dev, irp);
        if (st == STATUS_PENDING) { KeWaitForSingleObject(&done, Executive, KernelMode, FALSE, NULL); st = io.Status; }
    }
    if (!NT_SUCCESS(st)) { ObDereferenceObject(g_file); g_file = NULL; }
    return st;
}
static BOOLEAN channel_close(VOID)
{
    BOOLEAN closed = TRUE;
    if (g_h) {
        LONG before = g_state;
        closed = g_if.close(g_h) == 0 && (wait_state(3, 3000) || before == 4);
        KeFlushQueuedDpcs();
        if (closed) g_h = NULL; else g_stuck = TRUE;
    }
    if (closed) g_state = 0;
    return closed;
}
static BOOLEAN channel_open(VOID)
{
    glink_cfg_t k;
    ULONG i;
    int e;
    if (g_stuck || (g_h && !channel_close()) || !NT_SUCCESS(find_glink())) return FALSE;
    for (i = 0; i < TX_SLOTS; i++) g_tx[i].busy = 0;
    RtlZeroMemory(&k, sizeof(k));
    k.transport = "SMEM"; k.remote = "lpass"; k.name = "fastrpcglink-apps-dsp"; k.priv = &g_priv;
    k.on_rx = on_rx; k.on_tx_done = on_tx_done; k.on_state = on_state; k.on_intent_req = on_intent_req; k.on_intent = on_intent;
    k.on_rx_abort = on_rx_abort; k.on_tx_abort = on_tx_abort;
    g_extra = 0;
    g_state = 1;
    e = g_if.open(&k, &g_h);
    if (e) { g_h = NULL; g_state = 0; say("the channel does not open: %d", e); return FALSE; }
    if (!wait_state(2, 5000)) { say("the audio processor does not take the channel, state %d", g_state); return FALSE; }
    for (i = 0; i < 16; i++) if (g_if.queue_rx_intent(g_h, &g_priv, RX_MAX)) break;
    return TRUE;
}

/* One call to a part. The arguments lie in our shared memory behind the head (one page). which: 0 commands, 1 the listener. ms 0 = until something breaks it off.
 * Returns the processor's result, or -1000.. when there was none */
static LONG call_dsp(part_t* who, ULONG which, ULONG pid, ULONG handle, ULONG sc, const rpc_arg_t* a, ULONG n, ULONG ms, BOOLEAN breakable)
{
    UCHAR* head = who->mem + (which ? SMALL : 0);
    ULONGLONG phys = (ULONGLONG)MmGetPhysicalAddress(who->mem).QuadPart;
    rpc_buf_t* buf = (rpc_buf_t*)head;
    rpc_list_t* list = (rpc_list_t*)(buf + n);
    rpc_buf_t* page = (rpc_buf_t*)(list + n);
    wait_t* w = &who->wait[which];
    slot_t* s = NULL;
    PVOID ev[3];
    LARGE_INTEGER d;
    ULONGLONG ctx;
    NTSTATUS st;
    ULONG i;
    if (g_state != 2) return -1001;
    RtlZeroMemory(head, 0x400);                                                      /* 4 x 32 bytes of lists, 16 x 8 and 64 x 4 the processor may write; the listener's numbers lie further back */
    for (i = 0; i < n; i++) {
        ULONGLONG at = phys + (ULONGLONG)((UCHAR*)a[i].p - who->mem);
        buf[i].n = a[i].n;
        list[i].first = i;
        if (!a[i].n) continue;
        buf[i].at = at;
        list[i].num = 1;
        page[i].at = (at & ~0xFFFULL) | who->stream;
        page[i].n = ((at + a[i].n + 0xFFF) & ~0xFFFULL) - (at & ~0xFFFULL);
    }
    for (i = 0; i < TX_SLOTS && !s; i++) if (!InterlockedCompareExchange(&g_tx[i].busy, 1, 0)) s = &g_tx[i];
    if (!s) return -1002;
    ctx = (ULONGLONG)(ULONG)InterlockedIncrement(&g_job) << 16 | (ULONGLONG)(which + 1) << 6;
    KeClearEvent(&w->done);
    InterlockedExchange64(&w->ctx, (LONGLONG)ctx);
    s->m.pid = pid; s->m.tid = who->id + which; s->m.ctx = ctx | who->no; s->m.handle = handle; s->m.sc = sc;
    s->m.addr = n ? (phys + (ULONGLONG)(head - who->mem)) | who->stream : 0; s->m.size = n ? 0x1000 : 0;
    KeMemoryBarrier();
    if (g_if.tx(g_h, s, &s->m, sizeof(s->m), 1)) { InterlockedExchange(&s->busy, 0); w->ctx = 0; return -1003; }
    ev[0] = &w->done; ev[1] = &g_break_ev; ev[2] = &g_stop_ev;
    d.QuadPart = -10000LL * ms;
    st = KeWaitForMultipleObjects(breakable ? 3 : 1, ev, WaitAny, Executive, KernelMode, FALSE, ms ? &d : NULL, NULL);
    KeMemoryBarrier();
    if (st == STATUS_WAIT_0) return w->ret;
    InterlockedExchange64(&w->ctx, 0);
    return st == STATUS_TIMEOUT ? -1004 : -1005;
}

/* ------------------------------------------------ files ------------------------------------------------ */
#define E_NOENT 2u
#define E_BADF 9u
#define E_IO 5u
#define E_ACCES 13u
#define E_MFILE 24u
#define E_UNSUPPORTED 20u          /* AEE_EUNSUPPORTED */
static int full_path(const char* a, UNICODE_STRING* u)
{
    ULONG k = ARRAYSIZE(ROOT) - 1;
    int r;
    RtlCopyMemory(g_path, ROOT, k * sizeof(WCHAR));
    r = a ? path_map(a, g_path + k, ARRAYSIZE(g_path) - k) : 0;
    if (r) RtlInitUnicodeString(u, g_path);
    return r;
}
static file_t* file_of(ULONG no) { return no >= 1 && no <= FILES && g_f[no - 1].h ? &g_f[no - 1] : NULL; }
static ULONG file_open(const char* a, const char* mode, ULONG* no)
{
    UNICODE_STRING u;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    FILE_STANDARD_INFORMATION si;
    ULONG i, how = FILE_OPEN;
    ACCESS_MASK want = GENERIC_READ | SYNCHRONIZE;
    BOOLEAN write, append = FALSE;
    NTSTATUS st;
    int r = full_path(a, &u);
    *no = 0;
    if (!r || !mode) { say("open refused: %s", a ? a : "(no name)"); return E_ACCES; }
    write = mode[0] == 'w' || mode[0] == 'a' || mode[1] == '+' || (mode[1] && mode[2] == '+');
    if (write) {
        if (r != 2) { say("may not be written: %s", a); return E_ACCES; }
        want |= GENERIC_WRITE;
        if (mode[0] == 'w') how = FILE_OVERWRITE_IF; else if (mode[0] == 'a') { how = FILE_OPEN_IF; append = TRUE; }
    }
    for (i = 0; i < FILES && g_f[i].h; i++) ;
    if (i == FILES) return E_MFILE;
    InitializeObjectAttributes(&oa, &u, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&g_f[i].h, want, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE, how,
                      FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_OPEN_REPARSE_POINT, NULL, 0);
    if (!NT_SUCCESS(st)) { g_f[i].h = NULL; if (g_cur->missing++ < 150) say("not there: %s (%s) %08X", a, mode, st); return E_NOENT; }
    g_f[i].at = 0; g_f[i].end = FALSE; g_f[i].write = write; g_f[i].who = g_cur->no;
    if (append && NT_SUCCESS(ZwQueryInformationFile(g_f[i].h, &io, &si, sizeof(si), FileStandardInformation))) g_f[i].at = si.EndOfFile.QuadPart;
    if (g_cur->opened++ < 60) say("open %s (%s)", a, mode);
    *no = i + 1;
    return 0;
}
static VOID file_close(file_t* f) { if (f->h) ZwClose(f->h); f->h = NULL; }
static LONGLONG file_size(file_t* f)
{
    IO_STATUS_BLOCK io;
    FILE_STANDARD_INFORMATION si;
    return NT_SUCCESS(ZwQueryInformationFile(f->h, &io, &si, sizeof(si), FileStandardInformation)) ? si.EndOfFile.QuadPart : -1;
}
static ULONG file_read(file_t* f, UCHAR* to, ULONG n, ULONG* got)
{
    IO_STATUS_BLOCK io;
    LARGE_INTEGER at;
    NTSTATUS st;
    *got = 0;
    at.QuadPart = f->at;
    if (!n) return 0;
    st = ZwReadFile(f->h, NULL, NULL, NULL, &io, to, n, &at, NULL);
    if (st == STATUS_END_OF_FILE) { f->end = TRUE; return 0; }
    if (!NT_SUCCESS(st)) return E_IO;
    *got = (ULONG)io.Information;
    f->at += *got;
    if (*got < n) f->end = TRUE;
    return 0;
}
static ULONG open_plain(const char* a, ACCESS_MASK want, ULONG options, ULONG how, HANDLE* h, ULONG need)
{
    UNICODE_STRING u;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    int r = full_path(a, &u);
    if (!r || (ULONG)r < need) return E_ACCES;
    InitializeObjectAttributes(&oa, &u, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    return NT_SUCCESS(ZwCreateFile(h, want | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, how,
                                   FILE_SYNCHRONOUS_IO_NONALERT | FILE_OPEN_REPARSE_POINT | options, NULL, 0)) ? 0 : E_NOENT;
}
static LONGLONG unix_time(LARGE_INTEGER t) { return t.QuadPart / 10000000LL - 11644473600LL; }
static ULONG file_stat(const char* a, call_t* c)
{
    struct { ULONGLONG size_of, dev, ino; ULONG mode, links; ULONGLONG rdev, size; LONGLONG at, at_ns, mt, mt_ns, ct, ct_ns; } s = { 0 };
    FILE_NETWORK_OPEN_INFORMATION o;
    IO_STATUS_BLOCK io;
    HANDLE h;
    NTSTATUS st;
    ULONG e = open_plain(a, FILE_READ_ATTRIBUTES, 0, FILE_OPEN, &h, 1);
    if (e) { if (g_cur->missing++ < 150) say("not there: %s (stat)", a ? a : "?"); return e; }
    st = ZwQueryInformationFile(h, &io, &o, sizeof(o), FileNetworkOpenInformation);
    ZwClose(h);
    if (!NT_SUCCESS(st)) return E_IO;
    s.size_of = sizeof(s); s.ino = 1; s.links = 1; s.size = (ULONGLONG)o.EndOfFile.QuadPart;
    s.mode = o.FileAttributes & FILE_ATTRIBUTE_DIRECTORY ? 040755 : 0100644;
    s.at = unix_time(o.LastAccessTime); s.mt = s.ct = unix_time(o.LastWriteTime);
    if (c->n_out) RtlCopyMemory(c->out[0], &s, min(sizeof(s), c->out_n[0]));
    return 0;
}
static ULONG dir_next(ULONG no, call_t* c)
{
    union { FILE_NAMES_INFORMATION i; UCHAR room[600]; } b;
    IO_STATUS_BLOCK io;
    ULONG k, n;
    NTSTATUS st;
    if (no < 1 || no > ARRAYSIZE(g_dir) || !g_dir[no - 1]) return E_BADF;
    if (!c->n_out || c->out_n[0] < 264) return E_UNSUPPORTED;
    st = ZwQueryDirectoryFile(g_dir[no - 1], NULL, NULL, NULL, &io, &b, sizeof(b), FileNamesInformation, TRUE, NULL, FALSE);
    if (st == STATUS_NO_MORE_FILES) { *(ULONG*)(c->out[0] + 260) = 1; return 0; }
    if (!NT_SUCCESS(st)) return E_IO;
    n = min(b.i.FileNameLength / 2, 254);
    *(ULONG*)c->out[0] = 1;
    for (k = 0; k < n; k++) c->out[0][4 + k] = b.i.FileName[k] < 0x7F ? (UCHAR)b.i.FileName[k] : '?';
    return 0;
}

/* ------------------------------------------------ what the sensor part asks ------------------------------------------------ */
/* the numbers are the order of apps_std in Qualcomm's interface; from 31 on the number is the first word of the arguments */
static ULONG serve_std(call_t* c)
{
    static const char* const where[] = { "/odm/lib/rfsa/adsp/", "/vendor/lib/rfsa/adsp/", "/vendor/dsp/adsp/", "/vendor/dsp/" };
    CHAR full[200];
    ULONG m = c->method, no, got = 0, e, i;
    file_t* f = NULL;
    if (m == 31) m = arg(c, 0);
    if ((m >= 1 && m <= 14) || m == 20 || m == 23) { f = file_of(arg(c, 0)); if (!f) return E_BADF; }
    switch (m) {
    case 0: e = file_open(text(c, 1), text(c, 2), &no); ret32(c, 0, no); return e;
    case 2: case 23: return 0;                                                       /* fflush, fsync */
    case 3: file_close(f); return 0;
    case 4: case 20: {                                                               /* fread, fgets */
        ULONG n = min(arg(c, 1), c->n_out > 1 ? c->out_n[1] : 0);
        LONGLONG at = f->at;
        if (m == 20) {
            if (!n) return E_IO;
            e = file_read(f, c->out[1], n - 1, &got);
            for (i = 0; i < got && c->out[1][i] != '\n'; i++) ;
            if (i < got) { i++; f->at = at + i; f->end = FALSE; }
            RtlZeroMemory(c->out[1] + i, n - i);
            ret32(c, 0, !got);
            return e;
        }
        e = file_read(f, c->out[1], n, &got);
        ret32(c, 0, got); ret32(c, 1, f->end);
        return e;
    }
    case 5: {
        IO_STATUS_BLOCK io;
        LARGE_INTEGER at;
        ULONG n = c->n_in > 1 ? c->in_n[1] : 0;
        if (!f->write) return E_BADF;
        at.QuadPart = f->at;
        if (n && !NT_SUCCESS(ZwWriteFile(f->h, NULL, NULL, NULL, &io, (PVOID)c->in[1], n, &at, NULL))) return E_IO;
        f->at += n;
        ret32(c, 0, n); ret32(c, 1, 0);
        return 0;
    }
    case 8: ret32(c, 0, (ULONG)f->at); return 0;
    case 9: {
        LONG by = (LONG)arg(c, 1);
        LONGLONG to = arg(c, 2) == 0 ? by : arg(c, 2) == 1 ? f->at + by : file_size(f) + by;
        if (to < 0) return E_IO;
        f->at = to; f->end = FALSE;
        return 0;
    }
    case 10: { LONGLONG n = file_size(f); if (n < 0) return E_IO; ret32(c, 0, (ULONG)n); ret32(c, 1, (ULONG)(n >> 32)); return 0; }
    case 11: f->at = 0; f->end = FALSE; return 0;
    case 12: ret32(c, 0, f->end); return 0;
    case 13: ret32(c, 0, 0); return 0;
    case 14: f->end = FALSE; return 0;
    case 15: say("the %s says: %.200s", g_cur->what, text(c, 1) ? text(c, 1) : ""); return 0;
    case 19: {                                                                       /* fopen_with_env: name of a search path, separator, name, mode */
        const char *name = text(c, 3), *mode = text(c, 4);
        ret32(c, 0, 0);
        if (!name || !mode) return E_ACCES;
        if (*name == '/') { e = file_open(name, mode, &no); ret32(c, 0, no); return e; }
        for (i = 0; i < ARRAYSIZE(where); i++) {
            HANDLE h;
            if (!NT_SUCCESS(RtlStringCbPrintfA(full, sizeof(full), "%s%s", where[i], name))) return E_NOENT;
            if (open_plain(full, FILE_READ_ATTRIBUTES, FILE_NON_DIRECTORY_FILE, FILE_OPEN, &h, 1)) continue;
            ZwClose(h);
            e = file_open(full, mode, &no);
            ret32(c, 0, no);
            return e;
        }
        if (g_cur->missing++ < 150) say("not there: %s (search path)", name);
        return E_NOENT;
    }
    case 22: { HANDLE h; e = open_plain(text(c, 1), FILE_READ_ATTRIBUTES, 0, FILE_OPEN, &h, 1); if (!e) ZwClose(h); ret32(c, 0, !e); return 0; }
    case 24: {
        HANDLE h;
        FILE_DISPOSITION_INFORMATION del = { TRUE };
        IO_STATUS_BLOCK io;
        e = open_plain(text(c, 1), DELETE, FILE_NON_DIRECTORY_FILE, FILE_OPEN, &h, 2);
        if (e) return e;
        e = NT_SUCCESS(ZwSetInformationFile(h, &io, &del, sizeof(del), FileDispositionInformation)) ? 0 : E_IO;
        ZwClose(h);
        say("removed: %s, %u", text(c, 1), e);
        return e;
    }
    case 26:
        for (i = 0; i < ARRAYSIZE(g_dir) && g_dir[i]; i++) ;
        if (i == ARRAYSIZE(g_dir)) return E_MFILE;
        e = open_plain(text(c, 1), FILE_LIST_DIRECTORY, FILE_DIRECTORY_FILE, FILE_OPEN, &g_dir[i], 1);
        if (e) g_dir[i] = NULL; else g_dir_who[i] = g_cur->no;
        say("folder %s: %u", text(c, 1) ? text(c, 1) : "?", e);
        ret32(c, 0, e ? 0 : i + 1); ret32(c, 1, 0);
        return e;
    case 27: i = arg(c, 0); if (i < 1 || i > ARRAYSIZE(g_dir) || !g_dir[i - 1]) return E_BADF; ZwClose(g_dir[i - 1]); g_dir[i - 1] = NULL; return 0;
    case 28: return dir_next(arg(c, 0), c);
    case 29: {
        HANDLE h;
        e = open_plain(text(c, 1), FILE_LIST_DIRECTORY, FILE_DIRECTORY_FILE, FILE_OPEN_IF, &h, 2);
        if (!e) ZwClose(h);
        return e;
    }
    case 31: return file_stat(text(c, 1), c);
    default: { static ULONG told; if (told++ < 20) say("not offered: apps_std %u (%u in, %u out)", m, c->n_in, c->n_out); return E_UNSUPPORTED; } /* the hub asks for 33 all the time */
    }
}
static ULONG serve(ULONG handle, call_t* c)
{
    if (handle == HANDLE_STD) return serve_std(c);
    if (handle == 0 && c->method == 0) {                                             /* open one of our interfaces by its name */
        const char* name = text(c, 1);
        const char* p;
        BOOLEAN std = FALSE;
        for (p = name; p && *p; p++) if (starts(p, "apps_std")) std = TRUE;
        say("interface wanted: %s%s", name ? name : "?", std ? "" : " - not offered");
        ret32(c, 0, std ? HANDLE_STD : 0); ret32(c, 1, std ? 0 : (ULONG)-5);
        return 0;
    }
    if (handle == 0 && c->method == 1) { ret32(c, 0, 0); return 0; }
    say("unknown call: interface %X method %u", handle, c->method);
    return E_UNSUPPORTED;
}

/* ------------------------------------------------ one session ------------------------------------------------ */
static VOID serve_lock(part_t* who) { KeWaitForSingleObject(&g_serve_ev, Executive, KernelMode, FALSE, NULL); g_cur = who; }
static VOID serve_free(VOID) { KeSetEvent(&g_serve_ev, IO_NO_INCREMENT, FALSE); }
static VOID files_close(const part_t* who)
{
    ULONG i;
    for (i = 0; i < FILES; i++) if (g_f[i].h && g_f[i].who == who->no) file_close(&g_f[i]);
    for (i = 0; i < ARRAYSIZE(g_dir); i++) if (g_dir[i] && g_dir_who[i] == who->no) { ZwClose(g_dir[i]); g_dir[i] = NULL; }
}
/* qcom_scm_assign_mem: from us (3) to the audio processor (0x16) and its heap (0x25), both may read, write and run. Returns the secure world's answer */
static LONGLONG heap_assign(VOID)
{
    PHYSICAL_ADDRESS lo, hi;
    ULONGLONG at, r[8], id = 0x42000C16ULL, session = 0;
    ULONGLONG* m;
    ULONG i;
    lo.QuadPart = 0; hi.QuadPart = 0xFFFFFFFF;
    m = (ULONGLONG*)MmAllocateContiguousMemorySpecifyCache(0x1000, lo, hi, lo, MmNonCached);
    if (!m) return -2000;
    at = (ULONGLONG)MmGetPhysicalAddress(m).QuadPart;
    RtlZeroMemory(m, 0x1000);
    ((ULONG*)m)[0] = 3;                                                              /* 0x000: the owner now */
    m[0x40 / 8] = HEAP_AT; m[0x48 / 8] = HEAP_SIZE;                                  /* 0x040: the area */
    ((ULONG*)m)[0x80 / 4] = 0x16; ((ULONG*)m)[0x84 / 4] = 7;                         /* 0x080: the new owners, 24 bytes each */
    ((ULONG*)m)[0x98 / 4] = 0x25; ((ULONG*)m)[0x9C / 4] = 7;
    m[0xC0 / 8] = 4; m[0xC8 / 8] = at + 0x80; m[0xD0 / 8] = 48; m[0xD8 / 8] = 0;     /* 0x0C0: arguments 4 to 7 */
    KeMemoryBarrier();
    for (i = 0; i < 100000; i++) {
        r[0] = id; r[1] = 0x1117; r[2] = at + 0x40; r[3] = 16; r[4] = at; r[5] = at + 0xC0; r[6] = session; r[7] = 0;
        scm_smc(r);
        if (r[0] != 1) break;                                                        /* 1: interrupted, go on with it */
        id = r[0]; session = r[6];
    }
    MmFreeContiguousMemory(m);
    return r[0] ? (LONGLONG)r[0] : (LONGLONG)r[1];
}
/* TRUE = the audio part may be started; *fresh = and it has to be told its memory (only once in the life of the processor) */
static BOOLEAN heap_ready(BOOLEAN* fresh)
{
    PHYSICAL_ADDRESS a;
    volatile ULONG* note;
    BOOLEAN ok = FALSE;
    *fresh = FALSE;
    a.QuadPart = HEAP_NOTE;
    note = (volatile ULONG*)MmMapIoSpaceEx(a, 0x40, PAGE_READWRITE | PAGE_NOCACHE);
    if (!note) return FALSE;
    if (note[0] == NOTE_MAGIC && note[1] == NOTE_GIVEN) ok = TRUE;
    else if (note[0] == NOTE_MAGIC && !note[1]) {
        LONGLONG r = heap_assign();
        say("memory for the audio part: %lld", r);
        if (!r) { note[1] = NOTE_GIVEN; (VOID)note[1]; ok = *fresh = TRUE; }
    }
    MmUnmapIoSpace((PVOID)note, 0x40);
    return ok;
}
/* TRUE = it had begun: the listener was there. The channel has to be open */
static BOOLEAN part_session(part_t* who)
{
    static const CHAR name[] = "adsp_default_listener";
    UCHAR* small = who->mem + 0x1000;
    UCHAR* prim = who->mem + SMALL + 0x800;                                          /* in the head's page, behind everything the head needs */
    UCHAR* in = who->mem + SMALL + 0x1000 + who->data;                                    /* our answers */
    UCHAR* out = who->mem + SMALL + 0x1000;                                          /* its calls */
    rpc_arg_t a[4];
    call_t* c;
    ULONG listener, prev = 0, err = 0, used = 0;
    BOOLEAN begun = FALSE;
    LONG r;
    RtlZeroMemory(small, 0x1000);
    *(ULONG*)small = who->id;
    a[0].p = small; a[0].n = 4;
    if (who->start) {                                                                /* fastrpc_init_create_static_process */
        size_t n = strlen(who->start) + 1;
        BOOLEAN fresh;
        if (!heap_ready(&fresh)) return FALSE;
        ((ULONG*)small)[1] = (ULONG)n;
        ((ULONG*)small)[2] = fresh;
        if (fresh) { ((ULONGLONG*)(small + 0x200))[0] = HEAP_AT; ((ULONGLONG*)(small + 0x200))[1] = HEAP_SIZE; }
        RtlCopyMemory(small + 0x100, who->start, n);
        a[0].n = 12; a[1].p = small + 0x100; a[1].n = (ULONG)n; a[2].p = small + 0x200; a[2].n = 16;
        r = call_dsp(who, 0, 0, 1, SC(8, 3, 0), a, 3, 10000, TRUE);
    } else r = call_dsp(who, 0, 0, 1, SC(0, 1, 0), a, 1, 10000, TRUE);
    if (r) { say("attaching to the %s: %d", who->what, r); return FALSE; }
    ((ULONG*)small)[0] = sizeof(name); ((ULONG*)small)[1] = 256;
    RtlCopyMemory(small + 0x100, name, sizeof(name));
    RtlZeroMemory(small + 0x200, 0x300);
    a[0].p = small; a[0].n = 8; a[1].p = small + 0x100; a[1].n = sizeof(name); a[2].p = small + 0x200; a[2].n = 8; a[3].p = small + 0x300; a[3].n = 256;
    r = call_dsp(who, 0, who->id, 0, SC(0, 2, 2), a, 4, 10000, TRUE);
    listener = *(ULONG*)(small + 0x200);
    if (r || *(ULONG*)(small + 0x204)) { small[0x3FF] = 0; say("%s, opening the listener: %d, %d %s", who->what, r, *(LONG*)(small + 0x204), small + 0x300); goto release; }
    r = call_dsp(who, 0, who->id, listener, SC(0, 0, 0), a, 0, 10000, TRUE);
    if (r) { say("%s, registering as listener: %d", who->what, r); goto release; }
    r = call_dsp(who, 0, who->id, 3, SC(3, 0, 0), a, 0, 10000, TRUE);
    if (r) { say("%s, preparing the listener: %d", who->what, r); goto release; }
    say("attached: the %s can have its files", who->what);
    begun = TRUE;
    who->opened = who->missing = who->calls = 0;
    c = (call_t*)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*c), TAG);
    if (!c) goto release;
    if (!who->start) KeSetEvent(&g_up_ev, IO_NO_INCREMENT, FALSE);                   /* now the other part may come */
    for (;;) {
        ULONG* pi = (ULONG*)prim;
        ULONG* po = (ULONG*)(prim + 0x100);
        ULONG handle, sc, n;
        pi[0] = prev; pi[1] = err; pi[2] = used; pi[3] = who->data;
        a[0].p = pi; a[0].n = 16; a[1].p = in; a[1].n = used; a[2].p = po; a[2].n = 16; a[3].p = out; a[3].n = who->data;
        r = call_dsp(who, 1, who->id, 3, SC(4, 2, 2), a, 4, 0, TRUE);
        if (r) { say("the listener of the %s ends: %d after %u calls, %u files opened, %u not there", who->what, r, who->calls, who->opened, who->missing); break; }
        prev = po[0]; handle = po[1]; sc = po[2]; n = po[3];
        who->calls++;
        used = 0;
        if (n > who->data) { say("call too large: %u", n); err = E_UNSUPPORTED; continue; }
        RtlZeroMemory(in, 0x1000);
        if (!call_read(c, sc, out, n, in, who->data)) { say("call not understood: %08X, %u bytes", sc, n); err = E_UNSUPPORTED; continue; }
        serve_lock(who);
        err = serve(handle, c);
        serve_free();
        if (!err) used = c->used;
    }
    ExFreePoolWithTag(c, TAG);
    serve_lock(who);
    files_close(who);
    serve_free();
release:
    if (g_state == 2) {
        *(ULONG*)small = who->id;
        a[0].p = small; a[0].n = 4;
        r = call_dsp(who, 0, 0, 1, SC(1, 1, 0), a, 1, 2000, FALSE);
        say("%s, signed off: %d", who->what, r);
    }
    return begun;
}
/* the sensor part owns the channel; the audio part only lives beside it and has to be gone before the channel closes */
static BOOLEAN session(VOID)
{
    LARGE_INTEGER d;
    BOOLEAN begun = FALSE;
    if (!channel_open()) return FALSE;
    begun = part_session(&g_part[0]);
    KeClearEvent(&g_up_ev);
    if (g_thread2) {
        BOOLEAN broken = KeReadStateEvent(&g_break_ev) != 0;
        KeSetEvent(&g_break_ev, IO_NO_INCREMENT, FALSE);
        d.QuadPart = -10000LL * 5000;
        if (KeWaitForSingleObject(&g_idle2_ev, Executive, KernelMode, FALSE, &d) != STATUS_SUCCESS) say("the audio part does not let go");
        if (!broken) KeClearEvent(&g_break_ev);
    }
    if (!channel_close()) say("the channel does not close");
    return begun;
}
static KSTART_ROUTINE worker2;
static VOID worker2(PVOID ctx)
{
    PVOID ev[2] = { &g_stop_ev, &g_up_ev };
    LARGE_INTEGER d;
    ULONG failed = 0;
    UNREFERENCED_PARAMETER(ctx);
    while (KeWaitForMultipleObjects(2, ev, WaitAny, Executive, KernelMode, FALSE, NULL, NULL) == STATUS_WAIT_1) {
        KeClearEvent(&g_idle2_ev);
        if (KeReadStateEvent(&g_up_ev) && !KeReadStateEvent(&g_break_ev) && failed < 4) { if (part_session(&g_part[1])) failed = 0; else if (!KeReadStateEvent(&g_break_ev)) failed++; }
        KeSetEvent(&g_idle2_ev, IO_NO_INCREMENT, FALSE);
        d.QuadPart = -10000LL * 5000;
        if (KeWaitForSingleObject(&g_stop_ev, Executive, KernelMode, FALSE, &d) == STATUS_SUCCESS) break;
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}
static VOID worker(PVOID ctx)
{
    ULONG failed = 0;
    LARGE_INTEGER d;
    UNREFERENCED_PARAMETER(ctx);
    for (;;) {
        d.QuadPart = -10000LL * (g_away ? 500 : failed ? 15000 : 1000);
        if (KeWaitForSingleObject(&g_stop_ev, Executive, KernelMode, FALSE, &d) == STATUS_SUCCESS) break;
        if (g_away || g_stuck || failed >= 8) continue;
        KeClearEvent(&g_idle_ev);
        KeClearEvent(&g_break_ev);
        if (!g_away) { if (!NT_SUCCESS(find_glink())) { ; } else if (session()) failed = 0; else if (!g_away) failed++; }
        KeSetEvent(&g_idle_ev, IO_NO_INCREMENT, FALSE);
        if (!g_away && KeReadStateEvent(&g_break_ev)) failed++;                      /* the processor left by itself: not at once again */
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}
/* before the first device goes down and after the last one is back, as in f6snd */
static VOID on_system(PVOID ctx, PVOID what, PVOID up)
{
    LARGE_INTEGER d;
    UNREFERENCED_PARAMETER(ctx);
    if ((ULONG_PTR)what != PO_CB_SYSTEM_STATE_LOCK) return;
    if (up) { InterlockedExchange(&g_away, 0); return; }
    InterlockedExchange(&g_away, 1);
    if (!g_thread || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    KeSetEvent(&g_break_ev, IO_NO_INCREMENT, FALSE);
    d.QuadPart = -10000LL * 8000;
    say("the system goes down: channel closed %u", KeWaitForSingleObject(&g_idle_ev, Executive, KernelMode, FALSE, &d) == STATUS_SUCCESS && !g_h);
}

/* ------------------------------------------------ the device ------------------------------------------------ */
/* did our UEFI give this part's two streams a way to the memory? (SMMU: ID0, SMR, S2CR; reads only) */
static BOOLEAN streams_there(const part_t* who)
{
    PHYSICAL_ADDRESS a;
    volatile ULONG* b;
    ULONG i, n, found = 0;
    a.QuadPart = 0x15000000;
    b = (volatile ULONG*)MmMapIoSpaceEx(a, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!b) return FALSE;
    n = READ_REGISTER_ULONG(b + 0x20 / 4) & 0xFF;
    for (i = 0; i < n; i++) {
        ULONG s = READ_REGISTER_ULONG(b + 0x800 / 4 + i), k;                             /* stream, and in 16-30 the bits that do not count: one entry can serve both parts */
        if (!(s >> 31) || (READ_REGISTER_ULONG(b + 0xC00 / 4 + i) >> 16) & 3) continue;
        for (k = 0; k < 2; k++) if (!((s ^ who->smr[k]) & ~(s >> 16) & 0x7FFF)) found |= 1 << k;
    }
    MmUnmapIoSpace((PVOID)b, 0x1000);
    return found == 3;
}
static NTSTATUS evt_prepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST tr)
{
    PHYSICAL_ADDRESS lo, hi;
    HANDLE th;
    NTSTATUS st;
    ULONG i;
    UNREFERENCED_PARAMETER(dev); UNREFERENCED_PARAMETER(raw); UNREFERENCED_PARAMETER(tr);
    if (g_thread) return STATUS_SUCCESS;
    if (!streams_there(&g_part[0])) { say("nothing to do: this firmware gives the sensor part no way to the memory"); return STATUS_SUCCESS; }
    lo.QuadPart = 0; hi.QuadPart = 0xFFFFFFFF;
    for (i = 0; i < ARRAYSIZE(g_part); i++) {
        if (i && !streams_there(&g_part[i])) continue;
        if (!g_part[i].mem) g_part[i].mem = (UCHAR*)MmAllocateContiguousMemorySpecifyCache(MEM_SIZE(g_part[i].data), lo, hi, lo, MmCached);
        if (g_part[i].mem) RtlZeroMemory(g_part[i].mem, MEM_SIZE(g_part[i].data));
    }
    if (!g_part[0].mem) return STATUS_INSUFFICIENT_RESOURCES;
    KeClearEvent(&g_up_ev);
    KeSetEvent(&g_idle2_ev, IO_NO_INCREMENT, FALSE);
    KeClearEvent(&g_stop_ev);
    KeSetEvent(&g_idle_ev, IO_NO_INCREMENT, FALSE);
    st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, worker, NULL);
    if (!NT_SUCCESS(st)) return st;
    st = ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, &g_thread, NULL);
    ZwClose(th);
    if (NT_SUCCESS(st) && g_part[1].mem && NT_SUCCESS(PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, worker2, NULL))) {
        (VOID)ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, &g_thread2, NULL);
        ZwClose(th);
    }
    say("---- started, %08X, audio part %s", st, g_thread2 ? "too" : "not (no way to the memory)");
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
        if (g_thread2) {
            KeWaitForSingleObject(g_thread2, Executive, KernelMode, FALSE, NULL);
            ObDereferenceObject(g_thread2);
            g_thread2 = NULL;
        }
        say("stopped");
    }
    if (g_file && !g_stuck) {
        if (g_if.head.InterfaceDereference) g_if.head.InterfaceDereference(g_if.head.Context);
        ObDereferenceObject(g_file);
        g_file = NULL;
    }
    return STATUS_SUCCESS;                                                           /* the memory stays: the processor may still have it in use */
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
static VOID evt_unload(WDFDRIVER drv)
{
    UNREFERENCED_PARAMETER(drv);
    if (g_pow_cb) { ExUnregisterCallback(g_pow_cb); g_pow_cb = NULL; }
    if (g_stuck) { ObReferenceObject(g_drv); return; }                               /* qcglink may still call into this code: it stays until the restart */
    if (g_tx) { ExFreePoolWithTag(g_tx, TAG); g_tx = NULL; }
}
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    WDF_DRIVER_CONFIG k;
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Callback\\PowerState");
    OBJECT_ATTRIBUTES oa;
    PCALLBACK_OBJECT cb;
    NTSTATUS st;
    ULONG i;
    g_drv = drv;
    KeInitializeEvent(&g_stop_ev, NotificationEvent, FALSE);
    KeInitializeEvent(&g_break_ev, NotificationEvent, FALSE);
    KeInitializeEvent(&g_idle_ev, NotificationEvent, TRUE);
    KeInitializeEvent(&g_up_ev, NotificationEvent, FALSE);
    KeInitializeEvent(&g_idle2_ev, NotificationEvent, TRUE);
    KeInitializeEvent(&g_serve_ev, SynchronizationEvent, TRUE);
    for (i = 0; i < 2 * ARRAYSIZE(g_part); i++) KeInitializeEvent(&g_part[i / 2].wait[i & 1].done, NotificationEvent, FALSE);
    g_tx = (slot_t*)ExAllocatePool2(POOL_FLAG_NON_PAGED, TX_SLOTS * sizeof(slot_t), TAG);
    if (!g_tx) return STATUS_INSUFFICIENT_RESOURCES;
    WDF_DRIVER_CONFIG_INIT(&k, evt_add);
    k.EvtDriverUnload = evt_unload;
    st = WdfDriverCreate(drv, reg, WDF_NO_OBJECT_ATTRIBUTES, &k, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) { ExFreePoolWithTag(g_tx, TAG); return st; }
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ExCreateCallback(&cb, &oa, FALSE, TRUE))) { g_pow_cb = ExRegisterCallback(cb, on_system, NULL); ObDereferenceObject(cb); }
    return STATUS_SUCCESS;
}
