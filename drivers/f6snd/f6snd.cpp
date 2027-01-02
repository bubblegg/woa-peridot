/* f6snd - the Poco F6's own speakers as a normal Windows sound output (PortCls, WaveRT).
 *
 *   Windows' sound engine -> buffer in memory -> audio processor (AudioReach through qcglink's channel "adsp_apps") -> converter to 96 kHz
 *   -> speaker line (TDM) -> two amplifiers Awinic AW88261, tuned with Xiaomi's own file aw882xx_acf.bin.
 *
 *   two microphones -> chip WCD937x -> SoundWire -> receive filters (mic_hw.h) -> audio processor -> buffer in memory -> Windows
 *
 * Rules learned on the phone:
 *   - the audio processor's hardware has to be requested before a graph is opened, and is never released: letting it go hangs the processor
 *     (and with it the charging) some seconds later. The cause is still open.
 *   - without the SMMU entries of our UEFI (build with -Sound) the audio processor cannot reach the memory: then this driver does not start.
 *   - amplifiers: on only while the line's clock runs; every error switches them off.
 * Settings: Services\f6snd\Parameters\Down = dB below the amplifiers' full level (default 2 = Xiaomi's level within 0.1 dB; 0 = 2 dB louder, all the amplifiers can do; 0..60);
 * Rest = seconds without a stream until the sound hardware is let go (default 3, 0 = never). Log: C:\f6dev\logs\f6snd.log. */
#define INITGUID
#include <ntddk.h>
#include <portcls.h>
#include <ksmedia.h>
#include <ntstrsafe.h>
#include <stdarg.h>
#include "snd_core.h"

extern "C" NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(HANDLE h, BOOLEAN alertable, PLARGE_INTEGER timeout);
#define TAG 'dnS6'
#define MEM_PLAY 0x40000u            /* the shared memory: what Windows plays, what it records, the blocks the audio processor fills */
#define REC_AT 0x40000u
#define REC_SIZE 0x30000u
#define RING_AT 0x70000u
#define LIST_AT 0x78000u             /* a parameter for the audio processor's list of modules */
#define PIECE 0x800u                 /* one block: 10 ms are 1920 bytes */
#define PIECES 8u
#define MEM_SIZE 0x80000u
#define RATE 48000u
#define RX_MAX 4096u
#define RX_BUFS 20u
#define TX_SLOTS 28u
#define DEPTH 2u                  /* blocks given to the audio processor in advance */
#define TOKEN_DATA 0x50000000u
#define TOKEN_READ 0x60000000u
#define DOWN_DEFAULT 2u
#define REST_DEFAULT 3u
#define HOT 85u                   /* C, the amplifier's own thermometer */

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

typedef struct { volatile LONG busy; ULONG n; ULONG w[MSG_WORDS]; } slot_t;
typedef struct { ULONG no; volatile ULONG* r; ULONG was_c, was_io; } pin_t;
typedef struct { ULONG addr, rst; tune_t tune[2]; ULONG way; BOOLEAN tuned, on, failed, low; ULONG base, vol; } amp_t; /* base = its volume register in Xiaomi's values, vol = steps of 1/8 dB in it now */

/* what the stream is doing. Under g_hw (mutex) except the part marked "spin" */
typedef struct {
    KSSTATE want;
    BOOLEAN used, on;
    ULONG bits, bytes_s;
    ULONG size, block, blocks, per_event;
    KSPIN_LOCK lock;               /* spin: */
    ULONG epoch;
    BOOLEAN run;
    ULONGLONG sent, back, t_back, last, gap;
    ULONG count, dry;              /* blocks played, how often nothing was waiting, and the longest time between two */
    PKEVENT ev[4];
} stream_t;
/* the recording. The audio processor fills blocks of its own; on_rx copies them into Windows' buffer one after the other */
typedef struct {
    KSSTATE want;
    BOOLEAN used, on;
    ULONG size, part;              /* Windows' buffer, and how much of it is one message */
    volatile LONG give;            /* bit = this block waits to be given to the audio processor */
    KSPIN_LOCK lock;               /* spin: */
    BOOLEAN run;
    ULONGLONG at, t_last, gap;
    ULONG count, peak[2];
    PKEVENT ev[4];
} rec_t;

static PDRIVER_OBJECT g_drv;
static PDRIVER_UNLOAD g_pc_unload;
static KMUTEX g_hw;                /* all commands, the amplifiers and the stream's state changes */
static stream_t g_s;
static rec_t g_c;
static BOOLEAN g_line;              /* the speaker line runs */
enum { LOUD, EAR };                  /* the two ways of an amplifier: loudspeaker, upper speaker as an earpiece */
static ULONG* g_ultra;               /* Xiaomi's ultrasound path (ultra.bin); NULL = this phone has none */
static BOOLEAN g_us_on, g_us_listed, g_us_try;      /* try: report near and far in turns, to test the way through Windows */
static ULONG g_us_open;              /* how many of its graphs are open */
static ULONGLONG g_us_tried;
static volatile LONG g_us_want, g_near, g_near_said; /* somebody wants it; 0 unknown, 1 near, 2 far */
static PCALLBACK_OBJECT g_us_cb;     /* \Callback\F6Proximity, between this driver and f6sns: 1 = wanted (0/1), 2 = near (1), far (2), not known (0), 3 = this driver can do it (0/1), 4 = can anybody? */
static PVOID g_us_reg;
static glink_if_t g_if;
static PFILE_OBJECT g_file;
static PVOID g_h;
static ULONG g_priv;
static volatile LONG g_state, g_extra; /* channel: 0 none, 1 waiting, 2 open, 3 closed by us, 4 left by the other side */
static KSPIN_LOCK g_ans_lock;
static KEVENT g_ans_ev, g_work_ev, g_stop_ev, g_never;
static ULONG g_ans_token, g_ans_n, g_ans[64];
static ULONG g_token = 0x100;
static slot_t* g_tx;
static UCHAR* g_mem;
static ULONG g_handle;
static BOOLEAN g_voted, g_clock, g_opened, g_rec_open, g_line_open, g_d0 = TRUE, g_deep, g_mem_lent, g_started, g_stuck;
static volatile LONG g_away;        /* the whole system is going down (hibernation, Fast Startup): the channel is closed until everything is back */
static PVOID g_pow_cb;
static PVOID g_thread;
static volatile ULONG *g_lpi[4];
static ULONG g_lpi_was[4][2];
static pin_t g_pin[5] = { { 44 }, { 45 }, { 98 }, { 76 }, { 152 } };   /* data, clock, speaker switch, reset 1, reset 2 */
static amp_t g_amp[2] = { { 0x34, 3 }, { 0x35, 4 } };
static ULONG g_down = DOWN_DEFAULT;
static ULONG g_rest = REST_DEFAULT; /* seconds without a stream until the sound hardware is let go, 0 = never */
static ULONGLONG g_quiet;           /* since when there is none */
static ULONG g_level, g_volt[2], g_batt_min = 0xFFFF, g_hot, g_bus, g_watch; /* highest level seen in the buffer (of 32768) and highest voltage the amplifiers measured, for the log */
static volatile LONG g_peak[2][8]; /* the same for Windows' level meter: left and right of the last blocks */
static volatile LONG g_vol[2] = { -20 * 65536, -20 * 65536 }, g_mute; /* what Windows wants, left and right, in 1/65536 dB */
#define VOL_MIN (-72 * 65536)
#define VOL_STEP 8192
static ULONGLONG g_looked;
static words_t g_m;                /* message being built, under g_hw */

/* ------------------------------------------------ small helpers ------------------------------------------------ */
static VOID say(_In_z_ _Printf_format_string_ PCSTR fmt, ...)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\??\\C:\\f6dev\\logs\\f6snd.log");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    CHAR line[300];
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
static VOID pause_ms(ULONG ms) { LARGE_INTEGER d; d.QuadPart = -10000LL * ms; KeDelayExecutionThread(KernelMode, FALSE, &d); }
/* short waits: the system clock would make 15 ms out of 1 */
static VOID wait_ms(ULONG ms) { ULONG i; for (i = 0; i < ms * 20; i++) KeStallExecutionProcessor(50); }
static VOID hw_lock(VOID) { KeWaitForSingleObject(&g_hw, Executive, KernelMode, FALSE, NULL); }
static VOID hw_free(VOID) { KeReleaseMutex(&g_hw, FALSE); }

/* ------------------------------------------------ audio processor ------------------------------------------------ */
static VOID on_rx(PVOID h, const VOID* priv, const VOID* pkt, const VOID* p, SIZE_T n, SIZE_T buffer)
{
    const ULONG* w = (const ULONG*)p;
    KIRQL q;
    UNREFERENCED_PARAMETER(priv); UNREFERENCED_PARAMETER(pkt); UNREFERENCED_PARAMETER(buffer);
    if (n >= 24 && w[5] == RSP_WRITTEN) {
        BOOLEAN mine = FALSE;
        KeAcquireSpinLock(&g_s.lock, &q);
        if ((w[4] >> 20) == ((TOKEN_DATA >> 20) | (g_s.epoch & 0xFF)) && g_s.back < g_s.sent) {
            ULONG i;
            mine = TRUE;
            ULONGLONG now = KeQueryInterruptTime();
            g_s.back++;
            if (g_s.run) { if (g_s.count++ && now - g_s.t_back > g_s.gap) g_s.gap = now - g_s.t_back; if (g_s.back == g_s.sent) g_s.dry++; }
            g_s.t_back = now;
            if (g_s.per_event && g_s.back % g_s.per_event == 0)
                for (i = 0; i < ARRAYSIZE(g_s.ev); i++) if (g_s.ev[i]) KeSetEvent(g_s.ev[i], IO_SOUND_INCREMENT, FALSE);
        }
        KeReleaseSpinLock(&g_s.lock, q);
        if (mine) KeSetEvent(&g_work_ev, IO_SOUND_INCREMENT, FALSE);
    } else if (n >= 44 && w[5] == MSG_EVENT) {
        if (w[6] == EV_NEAR && g_us_on && (w[10] == 1 || w[10] == 2)) { InterlockedExchange(&g_near, (LONG)w[10]); KeSetEvent(&g_work_ev, IO_NO_INCREMENT, FALSE); }
    } else if (n >= 44 && w[5] == RSP_READ) {
        ULONG no = (w[7] - (ULONG)MmGetPhysicalAddress(g_mem).LowPart - RING_AT) / PIECE, size = min(w[10], PIECE) & ~3u, i;
        if (no < PIECES && g_c.on) {
            KeAcquireSpinLock(&g_c.lock, &q);
            if (g_c.run && g_c.size && size) {
                const SHORT* from = (const SHORT*)(g_mem + RING_AT + no * PIECE);
                ULONG at = (ULONG)(g_c.at % g_c.size), part = (ULONG)(g_c.at / g_c.part);
                ULONGLONG now = KeQueryInterruptTime();
                for (i = 0; i < size / 4; i++) {
                    LONG l = from[2 * i] < 0 ? -from[2 * i] : from[2 * i], r = from[2 * i + 1] < 0 ? -from[2 * i + 1] : from[2 * i + 1];
                    if ((ULONG)l > g_c.peak[0]) g_c.peak[0] = (ULONG)l;
                    if ((ULONG)r > g_c.peak[1]) g_c.peak[1] = (ULONG)r;
                    *(ULONG*)(g_mem + REC_AT + at) = *(const ULONG*)(from + 2 * i);
                    at += 4;
                    if (at >= g_c.size) at = 0;
                }
                g_c.at += size;
                if (g_c.count++ && now - g_c.t_last > g_c.gap) g_c.gap = now - g_c.t_last;
                g_c.t_last = now;
                if ((ULONG)(g_c.at / g_c.part) != part) for (i = 0; i < ARRAYSIZE(g_c.ev); i++) if (g_c.ev[i]) KeSetEvent(g_c.ev[i], IO_SOUND_INCREMENT, FALSE);
            }
            KeReleaseSpinLock(&g_c.lock, q);
            InterlockedOr(&g_c.give, 1 << no);
            KeSetEvent(&g_work_ev, IO_SOUND_INCREMENT, FALSE);
        }
    } else if (n >= 24) {
        KeAcquireSpinLock(&g_ans_lock, &q);
        if (g_ans_token && w[4] == g_ans_token) {
            g_ans_n = (ULONG)min(n / 4, ARRAYSIZE(g_ans));
            RtlCopyMemory(g_ans, w, g_ans_n * 4);
            g_ans_token = 0;
            KeSetEvent(&g_ans_ev, IO_NO_INCREMENT, FALSE);
        }
        KeReleaseSpinLock(&g_ans_lock, q);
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
}
static BOOLEAN on_intent_req(PVOID h, const VOID* priv, SIZE_T n)
{
    UNREFERENCED_PARAMETER(priv);
    if (n > RX_MAX || InterlockedIncrement(&g_extra) > 16) return FALSE;
    return g_if.queue_rx_intent(h, &g_priv, RX_MAX) == 0;
}
static VOID on_intent(PVOID h, const VOID* priv, SIZE_T n) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(priv); UNREFERENCED_PARAMETER(n); }

static BOOLEAN wait_state(LONG want, ULONG ms)
{
    ULONG i;
    for (i = 0; i <= ms / 10; i++) { if (g_state == want) return TRUE; pause_ms(10); }
    return FALSE;
}
static BOOLEAN send(const words_t* m)
{
    ULONG i;
    if (!g_h || g_state != 2 || m->n > MSG_WORDS) return FALSE;
    for (i = 0; i < TX_SLOTS; i++) {
        slot_t* s = &g_tx[i];
        if (InterlockedCompareExchange(&s->busy, 1, 0)) continue;
        s->n = m->n * 4;
        RtlCopyMemory(s->w, m->w, s->n);
        if (g_if.tx(g_h, s, s->w, s->n, 1) == 0) return TRUE;
        InterlockedExchange(&s->busy, 0);
        return FALSE;
    }
    return FALSE;
}
/* waits for something while the blocks of playing and recording go on: whoever holds g_hw must not let them run dry */
static VOID feed(VOID);
static VOID rec_feed(VOID);
static BOOLEAN serve(PKEVENT e, ULONG ms)
{
    PVOID o[2] = { e, &g_work_ev };
    ULONGLONG end = KeQueryInterruptTime() + 10000ULL * ms, now;
    BOOLEAN worked = FALSE, got = FALSE;
    while ((now = KeQueryInterruptTime()) < end) {
        LARGE_INTEGER d;
        NTSTATUS st;
        d.QuadPart = -(LONGLONG)(end - now);
        st = KeWaitForMultipleObjects(2, o, WaitAny, Executive, KernelMode, FALSE, &d, NULL);
        if (st == STATUS_WAIT_0) { got = TRUE; break; }
        if (st != STATUS_WAIT_1) break;
        worked = TRUE;
        feed();
        rec_feed();
    }
    if (worked) KeSetEvent(&g_work_ev, IO_NO_INCREMENT, FALSE);                      /* the thread has more to do with it than this */
    return got;
}
static VOID hold(ULONG ms) { if (ms < 5) wait_ms(ms); else (VOID)serve(&g_never, ms); }

/* the message in g_m as a command; the answer is in g_ans */
static BOOLEAN ask(ULONG ms, BOOLEAN command)
{
    KIRQL q;
    BOOLEAN got;
    if (++g_token >= TOKEN_DATA) g_token = 0x100;
    if (!msg_end(&g_m, g_token, command)) return FALSE;
    KeAcquireSpinLock(&g_ans_lock, &q);
    KeClearEvent(&g_ans_ev);
    g_ans_n = 0;
    g_ans_token = g_token;
    KeReleaseSpinLock(&g_ans_lock, q);
    got = send(&g_m) && serve(&g_ans_ev, ms);
    KeAcquireSpinLock(&g_ans_lock, &q);
    g_ans_token = 0;
    KeReleaseSpinLock(&g_ans_lock, q);
    return got && g_ans_n >= 6;
}
static BOOLEAN ask_ok(PCSTR what)
{
    if (!ask(4000, TRUE)) { say("%s: no answer from the audio processor", what); return FALSE; }
    if (is_ok((const unsigned int*)g_ans, g_ans_n)) return TRUE;
    say("%s: refused, %08X %u", what, g_ans[5], g_ans_n >= 8 ? g_ans[7] : 0);
    return FALSE;
}
static NTSTATUS find_glink(VOID)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Device\\GLINK");
    PDEVICE_OBJECT dev;
    IO_STATUS_BLOCK io = {};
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
    if (closed) { g_state = 0; g_voted = FALSE; g_handle = 0; }
    return closed;
}
static BOOLEAN channel_open(VOID)
{
    glink_cfg_t k;
    NTSTATUS st;
    ULONG i;
    int e;
    if (g_stuck) return FALSE;
    if (g_h && !channel_close()) return FALSE;
    st = find_glink();
    if (!NT_SUCCESS(st)) return FALSE;
    for (i = 0; i < TX_SLOTS; i++) g_tx[i].busy = 0;
    RtlZeroMemory(&k, sizeof(k));
    k.transport = "SMEM"; k.remote = "lpass"; k.name = "adsp_apps"; k.priv = &g_priv;
    k.on_rx = on_rx; k.on_tx_done = on_tx_done; k.on_state = on_state; k.on_intent_req = on_intent_req; k.on_intent = on_intent;
    k.on_rx_abort = on_rx_abort; k.on_tx_abort = on_tx_abort;
    g_extra = 0;
    g_state = 1;
    e = g_if.open(&k, &g_h);
    if (e) { g_h = NULL; g_state = 0; say("the channel does not open: %d", e); return FALSE; }
    if (!wait_state(2, 5000)) { say("the audio processor does not take the channel, state %d", g_state); return FALSE; }
    for (i = 0; i < RX_BUFS; i++) if (g_if.queue_rx_intent(g_h, &g_priv, RX_MAX)) break;
    return TRUE;
}
static VOID forget(VOID);
/* channel, sound part ready, hardware requested, memory shared */
static BOOLEAN dsp_ready(VOID)
{
    ULONG i;
    if (g_away) return FALSE;
    if (g_state != 2) { forget(); if (!channel_open()) return FALSE; }
    if (!g_voted) {
        for (i = 0;; i++) {
            msg_begin(&g_m, PORT_APM, PORT_APM, OP_SPF_STATE, 0);
            if (ask(2000, FALSE) && g_ans[5] == RSP_SPF_STATE && g_ans_n >= 7 && g_ans[6] == 1) break;
            if (i >= 3) { say("the sound part of the audio processor is not ready"); (VOID)channel_close(); return FALSE; }
            pause_ms(300);
        }
        for (i = 1; i <= 2; i++) {
            msg_hw(&g_m, OP_HW_REQUEST, i);
            if (!ask(4000, TRUE) || g_ans[5] != RSP_HW_REQUEST || g_ans_n < 8 || g_ans[7]) { say("the sound hardware %u is not given, %08X %u", i, g_ans_n >= 6 ? g_ans[5] : 0, g_ans_n >= 8 ? g_ans[7] : 0); return FALSE; }
            if (!g_handle) say("sound hardware %u: given, %08X", i, g_ans[6]);
        }
        g_voted = TRUE;
        g_quiet = KeQueryInterruptTime();
    }
    if (!g_handle) {
        ULONGLONG at = (ULONGLONG)MmGetPhysicalAddress(g_mem).QuadPart | (1ULL << 32);  /* number of the stream in front, as Linux does */
        msg_map(&g_m, at, MEM_SIZE);
        g_mem_lent = TRUE;
        if (!ask(5000, FALSE) || g_ans[5] != RSP_MAP || g_ans_n < 7) { say("the memory is not taken: %08X", g_ans_n >= 6 ? g_ans[5] : 0); return FALSE; }
        g_handle = g_ans[6];
        say("ready: memory shared, %u dB below the amplifiers' full level", g_down);
    }
    return TRUE;
}

/* ------------------------------------------------ pins and the amplifiers' bus ------------------------------------------------
 * The bus runs at about 100 kHz, driven by hand on the pins of the I2C block SE11 (44 data, 45 clock). A real driver for that block can replace it. */
static VOID reg_w(volatile ULONG* r, ULONG v) { WRITE_REGISTER_ULONG(r, v); (VOID)READ_REGISTER_ULONG(r); }
static VOID let(ULONG i) { reg_w(g_pin[i].r, 3); }                                   /* input with pull-up */
static VOID low(ULONG i) { reg_w(g_pin[i].r + 1, 0); reg_w(g_pin[i].r, 0x203); }
static ULONG level(ULONG i) { return READ_REGISTER_ULONG(g_pin[i].r + 1) & 1; }
static VOID tick(VOID) { KeStallExecutionProcessor(3); }
static VOID clk_up(VOID) { ULONG i; let(1); for (i = 0; i < 100 && !level(1); i++) KeStallExecutionProcessor(1); tick(); }
static VOID bus_start(VOID) { let(0); clk_up(); low(0); tick(); low(1); tick(); }
static VOID bus_stop(VOID) { low(0); tick(); clk_up(); let(0); tick(); }
static BOOLEAN bus_put(ULONG b)
{
    ULONG i, no;
    for (i = 0; i < 8; i++) { if (b & (0x80 >> i)) let(0); else low(0); tick(); clk_up(); low(1); tick(); }
    let(0); tick(); clk_up();
    no = level(0);
    low(1); tick();
    return !no;
}
static ULONG bus_get(BOOLEAN more)
{
    ULONG i, v = 0;
    let(0);
    for (i = 0; i < 8; i++) { tick(); clk_up(); v = v * 2 + level(0); low(1); tick(); }
    if (more) low(0); else let(0);
    tick(); clk_up(); low(1); tick(); let(0);
    return v;
}
static BOOLEAN amp_rd(const amp_t* a, ULONG reg, ULONG* v)
{
    ULONG t, hi = 0, lo = 0;
    for (t = 0; t < 3; t++) {
        BOOLEAN ok;
        bus_start();
        ok = bus_put(a->addr * 2) && bus_put(reg);
        if (ok) { let(0); tick(); bus_start(); ok = bus_put(a->addr * 2 + 1); }
        if (ok) { hi = bus_get(TRUE); lo = bus_get(FALSE); }
        bus_stop();
        if (ok) { *v = hi * 256 + lo; return TRUE; }
    }
    *v = 0;
    return FALSE;
}
static BOOLEAN amp_wr(const amp_t* a, ULONG reg, ULONG v)
{
    ULONG t;
    for (t = 0; t < 3; t++) {
        BOOLEAN ok;
        bus_start();
        ok = bus_put(a->addr * 2) && bus_put(reg) && bus_put((v >> 8) & 0xFF) && bus_put(v & 0xFF);
        bus_stop();
        if (ok) return TRUE;
    }
    return FALSE;
}
static BOOLEAN amp_bits(const amp_t* a, ULONG reg, ULONG clear, ULONG set)
{
    ULONG v;
    return amp_rd(a, reg, &v) && amp_wr(a, reg, (v & ~clear) | set);
}
static VOID pin_out(ULONG i, BOOLEAN high)
{   /* bit 11: the audio processor can have this pin as well, bit 12 gives it to us (as Linux pinctrl-msm) */
    reg_w(g_pin[i].r + 1, high ? 2 : 0);
    reg_w(g_pin[i].r, g_pin[i].was_c & 0x800 ? 0x1200 : 0x200);
}
/* off in the order of Linux aw88261.c: mute, then the amplifier, then the chip */
static VOID amp_off(amp_t* a)
{
    if (!a->tuned) return;
    (VOID)amp_bits(a, 4, 0, 0x4000);
    wait_ms(1);
    (VOID)amp_bits(a, 4, 0, 0x0100);
    (VOID)amp_bits(a, 4, 0, 2);
    if (!amp_bits(a, 4, 0, 1)) { pin_out(a->rst, FALSE); a->tuned = FALSE; } /* does not listen: the reset pin always works */
    a->on = FALSE;
}
static VOID amps_reset(VOID)
{
    ULONG i;
    for (i = 0; i < 2; i++) { amp_off(&g_amp[i]); pin_out(g_amp[i].rst, FALSE); g_amp[i].tuned = g_amp[i].on = FALSE; }
}
/* where the volume has to go: the amplifier's full level, our distance to it, Windows' volume */
static ULONG amp_want(const amp_t* a)
{
    ULONG v;
    if (a->way == EAR) return 0;                                                     /* only ultrasound: Xiaomi's level */
    if (g_mute) return VOL_SILENT;
    v = 8 * g_down + vol_from_windows(g_vol[a - g_amp]);
    return min(v, VOL_SILENT);
}
/* some steps towards it; TRUE while there is more to do */
static BOOLEAN amps_volume(VOID)
{
    ULONG i;
    BOOLEAN more = FALSE;
    for (i = 0; i < 2; i++) {
        amp_t* a = &g_amp[i];
        ULONG n;
        for (n = 0; a->on && n < 4 && a->vol != amp_want(a); n++) {
            ULONG v = vol_step(a->vol, amp_want(a));
            if (!amp_wr(a, 5, vol_reg(a->base, v))) return FALSE;
            a->vol = v;
        }
        if (a->on && a->vol != amp_want(a)) more = TRUE;
    }
    return more;
}
static BOOLEAN amp_tune(amp_t* a, ULONG way)
{
    const tune_t* t = &a->tune[way];
    ULONG i, v, id = 0, h4, l4, h3, l3, bad = 0, vol = 0;
    if (a->tuned && a->way == way) return TRUE;
    if (!t->n) return FALSE;
    a->tuned = FALSE;
    a->way = way;
    pin_out(2, way == EAR);                                                              /* speaker switch: 0 = speaker, 1 = earpiece */
    pin_out(a->rst, FALSE); wait_ms(2); pin_out(a->rst, TRUE); wait_ms(5);
    if (!amp_rd(a, 0, &id) || id != 0x2113) { say("amplifier %02X: wrong answer %04X", a->addr, id); goto fail; }
    if (!amp_wr(a, 0, 0x55AA)) goto fail;
    wait_ms(2);
    for (i = 0; i < t->n; i++) {
        ULONG r = t->reg[i];
        v = t->val[i];
        if (r == 0x50) continue;                                                     /* the chip's own calibration, below */
        if (r == 0x04) { ULONG now; if (!amp_rd(a, 4, &now)) goto fail; v |= (now & 0x0103) | 0x4000; } /* stays off and muted */
        if (r == 0x05) { a->base = v; a->vol = VOL_SILENT; vol = v = vol_reg(v, VOL_SILENT); }  /* silent until it is switched on */
        if (r == 0x08) v &= ~0x40u;                                                  /* its measured values stay off the line */
        if (!amp_wr(a, r, v)) goto fail;
    }
    if (!amp_rd(a, 0x78, &h4) || !amp_rd(a, 0x7C, &l4) || !amp_rd(a, 0x79, &h3) || !amp_rd(a, 0x7D, &l3)) goto fail;
    if (!amp_wr(a, 0x50, tune_cal(h4, l4, h3, l3))) goto fail;
    if (((h3 & l3) & 0x7C00) == 0) {                                                 /* old chips, aw88261_reg_force_set */
        if (!amp_bits(a, 0x62, 0x1000, 0x1000) || !amp_bits(a, 0x64, 7, 4) || !amp_bits(a, 0x65, 3, 2) || !amp_bits(a, 0x66, 0xC000, 0x8000) ||
            !amp_bits(a, 0x67, 8, 0) || !amp_bits(a, 0x68, 0x380, 0x100)) goto fail;
    }
    for (i = 0; i < t->n; i++) {
        ULONG r = t->reg[i];
        if (r != 0x05 && r != 0x06 && r != 0x07 && r != 0x54 && r != 0x55 && r != 0x60 && r != 0x61) continue;
        if (!amp_rd(a, r, &v) || v != (r == 0x05 ? vol : t->val[i])) bad++;
    }
    if (bad) { say("amplifier %02X: %u values not taken", a->addr, bad); goto fail; }
    a->tuned = TRUE;
    a->low = FALSE;
    say("amplifier %02X: tuned%s", a->addr, way == EAR ? " as earpiece" : "");
    return TRUE;
fail:
    pin_out(a->rst, FALSE);
    say("amplifier %02X: tuning failed", a->addr);
    return FALSE;
}
/* the line's clock has to run */
static BOOLEAN amp_on(amp_t* a, ULONG way)
{
    ULONG i, st = 0;
    if (a->failed || !amp_tune(a, way)) return FALSE;
    if (!amp_bits(a, 4, 1, 0)) goto fail;
    for (i = 0; i < 15; i++) { wait_ms(2); if (amp_rd(a, 1, &st) && (st & 0x11) == 0x11) break; }
    if ((st & 0x11) != 0x11) { say("amplifier %02X: no clock, state %04X", a->addr, st); goto fail; }
    if (!amp_bits(a, 4, 2, 0)) goto fail;
    for (i = 0; i < 15; i++) { wait_ms(1); if (amp_rd(a, 1, &st) && (st & 0x4B3B) == 0x0311) break; }
    if ((st & 0x4B3B) != 0x0311) { say("amplifier %02X: not ready, state %04X", a->addr, st); goto fail; }
    a->vol = amp_want(a);
    if (!amp_wr(a, 5, vol_reg(a->base, a->vol))) goto fail;
    if (!amp_bits(a, 4, 0x4000, 0) || !amp_bits(a, 4, 0x0100, 0)) goto fail;
    (VOID)amp_rd(a, 2, &st); (VOID)amp_rd(a, 2, &st);                                /* old messages */
    a->on = TRUE;
    return TRUE;
fail:
    amp_off(a);
    return FALSE;
}
static VOID amp_stop(amp_t* a, const CHAR* why, ULONG v)
{
    amp_off(a);
    a->failed = TRUE;                                                                /* stays off until the next stream */
    say("amplifier %02X switched off: %s %X", a->addr, why, v);
}
/* one value of one amplifier each time: the bus is slow, and the next block of sound must not wait for it */
static VOID amps_watch(VOID)
{
    static const UCHAR reg[4] = { 0x01, 0x22, 0x21, 0x25 };                          /* state, temperature, battery, output voltage */
    ULONG n = g_watch++ % 8, r = reg[n / 2], v = 0;
    amp_t* a = &g_amp[n & 1];
    ULONGLONG t = KeQueryInterruptTime();
    if (!a->on) return;
    if (!amp_rd(a, r, &v)) { if (r == 0x01 || r == 0x22) amp_stop(a, "no answer, register", r); return; }
    if (r == 0x01 && (v & 0x480A)) amp_stop(a, "state", v);
    if (r == 0x22) { if (v >= HOT) amp_stop(a, "temperature", v); else if (v > g_hot) g_hot = v; }
    if (r == 0x21 && (v = batt_mv(v)) != 0) {                                        /* weak battery: Xiaomi's lower current limit, so that loud sound does not pull it down */
        BOOLEAN low = (BOOLEAN)batt_low(a->low, v);
        if (v < g_batt_min) g_batt_min = v;
        if (low != a->low && amp_bits(a, 0x61, 0xF000, low ? 0x5000 : 0x7000)) { a->low = low; say("amplifier %02X: battery %u mV, current limit %s", a->addr, v, low ? "low" : "normal"); }
    }
    if (r == 0x25) { v = v & 0x8000 ? 0x10000 - v : v; if (v > g_volt[n & 1]) g_volt[n & 1] = v; }
    t = KeQueryInterruptTime() - t;
    if (t > g_bus) g_bus = (ULONG)t;
}
#include "mic_hw.h"
#include "power.h"

/* ------------------------------------------------ the stream ------------------------------------------------ */
static VOID line_pins(BOOLEAN on)
{   /* sound pins 6..9 as Android sets them (lpi_config_set): second function, 8 mA, no pull, output */
    ULONG i;
    for (i = 0; i < 4; i++) {
        if (on) { reg_w(g_lpi[i], (g_lpi_was[i][0] & 0xFFFFFC00) | 0x2C8); reg_w(g_lpi[i] + 1, 2); }
        else { reg_w(g_lpi[i] + 1, g_lpi_was[i][1]); reg_w(g_lpi[i], g_lpi_was[i][0]); }
    }
}
/* gives the sound hardware back, so that the audio processor can sleep; the channel and the shared memory stay. dsp_ready takes it again */
static VOID dsp_rest(VOID)
{
    ULONG i, r[2] = { 0, 0 };
    if (!g_voted || g_s.on || g_c.on || g_us_on || g_line || g_mic_up || g_state != 2) return;
    if (g_lpi_was[0][0]) line_pins(FALSE);                                           /* first: their registers are part of that hardware */
    for (i = 2; i >= 1; i--) {
        msg_hw(&g_m, OP_HW_RELEASE, i);
        r[i - 1] = ask(4000, TRUE) && g_ans[5] == RSP_HW_RELEASE && g_ans_n >= 8 ? g_ans[7] : 0xFFFFFFFF;
    }
    g_voted = FALSE;
    say("sound hardware let go: 2 %s, 1 %s", r[1] ? "NOT" : "ok", r[0] ? "NOT" : "ok");
}
static VOID us_way(VOID);
/* the speaker line: pins, clock, its graph. It stays as long as somebody needs it */
static VOID line_off(VOID)
{
    if (g_line_open) {
        msg_graph_op(&g_m, ID_LINE, OP_GRAPH_STOP); (VOID)ask_ok("line stop");
        msg_graph_op(&g_m, ID_LINE, OP_GRAPH_CLOSE); (VOID)ask_ok("line close");
        g_line_open = FALSE;
    }
    if (g_clock) { msg_clock(&g_m, 0); if (!ask(4000, TRUE)) say("line clock off: no answer"); g_clock = FALSE; }
    g_line = FALSE;
}
static BOOLEAN line_on(VOID)
{
    ULONG i;
    if (g_line) return TRUE;
    if (!g_lpi_was[0][0]) for (i = 0; i < 4; i++) { g_lpi_was[i][0] = READ_REGISTER_ULONG(g_lpi[i]); g_lpi_was[i][1] = READ_REGISTER_ULONG(g_lpi[i] + 1); }
    line_pins(TRUE);
    msg_clock(&g_m, 1);
    if (!ask(4000, TRUE) || g_ans[5] != RSP_HW_REQUEST) { say("the line's clock is not given"); return FALSE; }
    g_clock = TRUE;
    msg_line(&g_m);
    if (!ask_ok("line open")) goto fail;
    g_line_open = TRUE;
    for (i = 0; msg_line_setting(&g_m, i); i++) if (!ask_ok("line setting")) { say("line setting %u", i); goto fail; }
    msg_graph_op(&g_m, ID_LINE, OP_GRAPH_PREPARE);
    if (!ask_ok("line prepare")) goto fail;
    msg_graph_op(&g_m, ID_LINE, OP_GRAPH_START);
    if (!ask_ok("line start")) goto fail;
    g_line = TRUE;
    return TRUE;
fail:
    line_off();
    return FALSE;
}
static VOID stream_off(VOID)
{
    KIRQL q;
    ULONG i;
    KeAcquireSpinLock(&g_s.lock, &q);
    g_s.run = FALSE;
    KeReleaseSpinLock(&g_s.lock, q);
    for (i = 0; i < 2; i++) amp_off(&g_amp[i]);
    if (g_opened) {
        msg_graph_op(&g_m, ID_GRAPH, OP_GRAPH_STOP); (VOID)ask_ok("stop");
        msg_graph_op(&g_m, ID_GRAPH, OP_GRAPH_CLOSE); (VOID)ask_ok("close");
        g_opened = FALSE;
    }
    if (!g_us_on) line_off();
    else if (g_state == 2 && g_voted) { g_amp[0].failed = FALSE; (VOID)amp_on(&g_amp[0], EAR); us_way(); }
    KeAcquireSpinLock(&g_s.lock, &q);
    g_s.epoch++;                                                                     /* what still comes back belongs to the old one */
    g_s.back = g_s.sent;
    KeReleaseSpinLock(&g_s.lock, q);
    if (g_s.on) say("off: %u blocks, %u times nothing waiting, longest time between two %u us; highest level %u of 32768, volume %d dB%s, voltage %u %u, battery at least %u mV, up to %u C, longest reading %u us", g_s.count, g_s.dry, (ULONG)(g_s.gap / 10), g_level, g_vol[0] / 65536, g_mute ? " muted" : "", g_volt[0], g_volt[1], g_batt_min == 0xFFFF ? 0 : g_batt_min, g_hot, g_bus / 10);
    g_level = g_volt[0] = g_volt[1] = g_hot = g_bus = 0; g_batt_min = 0xFFFF; g_looked = 0;
    RtlZeroMemory((PVOID)g_peak, sizeof(g_peak));
    g_s.count = g_s.dry = 0; g_s.gap = 0;
    g_quiet = KeQueryInterruptTime();
    g_s.on = FALSE;
}
static BOOLEAN stream_on(VOID)
{
    ULONGLONG t0 = KeQueryInterruptTime();
    ULONG i, n = 0;
    if (!dsp_ready() || !line_on()) return FALSE;
    msg_graph(&g_m);
    if (!ask_ok("open")) goto fail;
    g_opened = TRUE;
    for (i = 0; msg_setting(&g_m, i, RATE, g_s.bits); i++) if (!ask_ok("setting")) { say("setting %u", i); goto fail; }
    msg_join(&g_m, ID_MFC, 1, ID_MIX, MIX_SOUND);
    if (!ask_ok("link to the line")) goto fail;
    msg_graph_op(&g_m, ID_GRAPH, OP_GRAPH_PREPARE);
    if (!ask_ok("prepare")) goto fail;
    msg_graph_op(&g_m, ID_GRAPH, OP_GRAPH_START);
    if (!ask_ok("start")) goto fail;
    for (i = 0; i < 2; i++) { g_amp[i].failed = FALSE; if (g_amp[i].way != LOUD) amp_off(&g_amp[i]); n += amp_on(&g_amp[i], LOUD); }
    us_way();
    g_s.on = TRUE;
    say("on: %u bit, %u amplifiers, %u ms", g_s.bits, n, (ULONG)((KeQueryInterruptTime() - t0) / 10000));
    if (n) return TRUE;
fail:
    stream_off();
    return FALSE;
}
static VOID feed(VOID)
{
    KIRQL q;
    while (g_s.on && g_s.blocks) {
        ULONGLONG no;
        BOOLEAN more;
        KeAcquireSpinLock(&g_s.lock, &q);
        more = g_s.run && g_s.sent - g_s.back < DEPTH;
        no = g_s.sent;
        if (more) g_s.sent++;
        KeReleaseSpinLock(&g_s.lock, q);
        if (!more) return;
        msg_write(&g_m, ((ULONGLONG)MmGetPhysicalAddress(g_mem).QuadPart | (1ULL << 32)) + (no % g_s.blocks) * g_s.block, g_handle, g_s.block);
        (VOID)msg_end(&g_m, TOKEN_DATA | ((g_s.epoch & 0xFF) << 20) | (ULONG)(no & 0xFFFFF), 0);
        if (!send(&g_m)) {
            KeAcquireSpinLock(&g_s.lock, &q);
            g_s.sent--;
            KeReleaseSpinLock(&g_s.lock, q);
            return; /* the thread comes back */
        }
    }
}
/* ------------------------------------------------ recording ------------------------------------------------ */
static ULONGLONG mem_at(ULONG off) { return ((ULONGLONG)MmGetPhysicalAddress(g_mem).QuadPart | (1ULL << 32)) + off; }
static VOID rec_feed(VOID)
{
    ULONG i;
    if (!g_c.on) return;
    for (i = 0; i < PIECES; i++) {
        if (!(InterlockedAnd(&g_c.give, ~(1L << i)) & (1L << i))) continue;
        msg_read(&g_m, mem_at(RING_AT + i * PIECE), g_handle, PIECE);
        (VOID)msg_end(&g_m, TOKEN_READ | i, 0);
        if (!send(&g_m)) { InterlockedOr(&g_c.give, 1L << i); return; }              /* the thread comes back */
    }
}
static VOID rec_off(VOID)
{
    KIRQL q;
    KeAcquireSpinLock(&g_c.lock, &q);
    g_c.run = FALSE;
    KeReleaseSpinLock(&g_c.lock, q);
    if (g_rec_open) {
        msg_graph_op(&g_m, ID_REC, OP_GRAPH_STOP); (VOID)ask_ok("recording stop");
        msg_graph_op(&g_m, ID_REC, OP_GRAPH_CLOSE); (VOID)ask_ok("recording close");
        g_rec_open = FALSE;
    }
    (VOID)mics(g_mic & ~MIC_REC);
    if (g_c.on) say("recording off: %u blocks, longest time between two %u us, highest level %u %u of 32768", g_c.count, (ULONG)(g_c.gap / 10), g_c.peak[0], g_c.peak[1]);
    g_c.count = g_c.peak[0] = g_c.peak[1] = 0; g_c.gap = 0;
    g_c.on = FALSE;
    g_quiet = KeQueryInterruptTime();
}
static BOOLEAN rec_on(VOID)
{
    ULONGLONG t0 = KeQueryInterruptTime();
    ULONG i;
    if (!dsp_ready()) return FALSE;
    if (!mics(g_mic | MIC_REC)) { say("the microphones do not come up"); goto fail; }
    msg_rec(&g_m);
    if (!ask_ok("recording open")) goto fail;
    g_rec_open = TRUE;
    for (i = 0; msg_rec_setting(&g_m, i); i++) {
        if (i == REC_MAY_FAIL) { (VOID)ask(4000, TRUE); continue; }
        if (!ask_ok("recording setting")) { say("recording setting %u", i); goto fail; }
    }
    msg_graph_op(&g_m, ID_REC, OP_GRAPH_PREPARE);
    if (!ask_ok("recording prepare")) goto fail;
    msg_graph_op(&g_m, ID_REC, OP_GRAPH_START);
    if (!ask_ok("recording start")) goto fail;
    g_c.give = (1 << PIECES) - 1;
    g_c.on = TRUE;
    rec_feed();
    say("recording on: %u ms", (ULONG)((KeQueryInterruptTime() - t0) / 10000));
    return TRUE;
fail:
    rec_off();
    return FALSE;
}
static NTSTATUS rec_apply(VOID)
{
    KIRQL q;
    BOOLEAN want_on = g_d0 && !g_away && g_c.used && g_c.want >= KSSTATE_ACQUIRE;
    if (g_c.on && !want_on) rec_off();
    if (!g_c.on && want_on && !rec_on()) return STATUS_DEVICE_NOT_READY;
    KeAcquireSpinLock(&g_c.lock, &q);
    if (g_c.on && g_c.want == KSSTATE_RUN && g_c.size) { if (!g_c.run) { g_c.run = TRUE; g_c.t_last = KeQueryInterruptTime(); } }
    else g_c.run = FALSE;
    if (g_c.want == KSSTATE_STOP) g_c.at = 0;
    KeReleaseSpinLock(&g_c.lock, q);
    return STATUS_SUCCESS;
}
/* ------------------------------------------------ ultrasound: is something close to the upper edge? ------------------------------------------------
 * Xiaomi's way (Elliptic Labs): the upper speaker plays at 27 kHz, the upper microphone hears the echo, two modules in the audio processor compare. The
 * modules come from the phone's own Android (f6rpc hands the files over), the path and its values from Xiaomi's calibration file */
/* the listening module has to know when the sound goes to another place; it starts with the earpiece */
static VOID us_way(VOID)
{
    unsigned int v = g_amp[0].way == LOUD ? 0xA3000001u : 0xA3000000u;
    if (!g_us_on || !g_ultra) return;
    msg_par(&g_m, g_ultra[5], PAR_COMMAND, &v, 1);
    (VOID)ask_ok("ultrasound way");
}
static BOOLEAN us_list(ULONG kind)
{
    ULONG i, at = ULTRA_HEAD;
    for (i = 0; i < g_ultra[8]; i++) {
        ULONG n = g_ultra[at + 1];
        if (g_ultra[at] == kind) {
            RtlCopyMemory(g_mem + LIST_AT, &g_ultra[at + 2], n);
            msg_list(&g_m, kind == U_LOAD ? OP_LOAD : OP_UNLOAD, mem_at(LIST_AT), g_handle, n);
            return ask(9000, FALSE) && is_ok((const unsigned int*)g_ans, g_ans_n);
        }
        at += 2 + n / 4;
    }
    return FALSE;
}
static VOID us_forget_list(VOID) { if (g_us_listed && g_state == 2 && g_handle) (VOID)us_list(U_UNLOAD); g_us_listed = FALSE; }
static VOID us_off(VOID)
{
    ULONG i;
    BOOLEAN was = g_us_on;
    if (!g_s.on) amp_off(&g_amp[0]);
    for (i = 3; i > 0; i--) if (g_us_open & (1 << (i - 1))) { msg_graph_op(&g_m, g_ultra[1 + i], OP_GRAPH_STOP); (VOID)ask(4000, TRUE); }
    for (i = 3; i > 0; i--) if (g_us_open & (1 << (i - 1))) { msg_graph_op(&g_m, g_ultra[1 + i], OP_GRAPH_CLOSE); (VOID)ask_ok("ultrasound close"); }
    g_us_open = 0;
    g_us_on = FALSE;
    if (!g_s.on) line_off();
    (VOID)mics(g_mic & ~MIC_ULTRA);
    InterlockedExchange(&g_near, 0);
    g_quiet = KeQueryInterruptTime();
    if (was) say("ultrasound off");
}
static ULONG near_setting(VOID);
static BOOLEAN us_on(VOID)
{
    static const ULONG order[2] = { OP_GRAPH_PREPARE, OP_GRAPH_START };
    ULONGLONG t0 = KeQueryInterruptTime();
    ULONG i, k, at = ULTRA_HEAD, graph = 0;
    if (!dsp_ready()) return FALSE;
    if (!g_us_listed) {
        (VOID)us_list(U_UNLOAD);                                                     /* left over from a driver before this one */
        if (!us_list(U_LOAD)) { say("ultrasound: the modules are not taken (%08X %u)", g_ans_n >= 6 ? g_ans[5] : 0, g_ans_n >= 8 ? g_ans[7] : 0); return FALSE; }
        g_us_listed = TRUE;
    }
    if (!line_on()) return FALSE;
    if (!mics(g_mic | MIC_ULTRA)) { say("ultrasound: no microphone"); goto fail; }
    for (i = 0; i < g_ultra[8]; i++) {
        ULONG kind = g_ultra[at], n = g_ultra[at + 1] / 4;
        if (kind == U_OPEN || kind == U_SET) {
            msg_raw(&g_m, kind == U_OPEN ? OP_GRAPH_OPEN : OP_SET_CFG, (const unsigned int*)&g_ultra[at + 2], n);
            if (!ask_ok("ultrasound")) { say("ultrasound: record %u", i); goto fail; }
            if (kind == U_OPEN && graph < 3) {
                g_us_open |= 1 << graph;                                             /* the first three open the three graphs, the rest are links */
                if (graph++ == 0) { msg_join(&g_m, g_ultra[6], g_ultra[7], ID_MIX, MIX_ULTRA); if (!ask_ok("ultrasound link")) goto fail; }
            }
        }
        at += 2 + n;
    }
    msg_tell(&g_m, g_ultra[5], EV_NEAR);
    if (!ask_ok("ultrasound messages")) goto fail;
    for (i = 0; i < 3; i++) { msg_graph_op(&g_m, g_ultra[2 + i], order[0]); if (!ask_ok("ultrasound prepare")) goto fail; }
    if (!g_s.on) { g_amp[0].failed = FALSE; if (!amp_on(&g_amp[0], EAR)) goto fail; }
    for (k = 0; k < 3; k++) { msg_graph_op(&g_m, g_ultra[2 + k], order[1]); if (!ask_ok("ultrasound start")) goto fail; }
    g_us_on = TRUE;
    g_us_try = near_setting() == 2;
    if (g_amp[0].way == LOUD) us_way();
    say("ultrasound on: %u ms", (ULONG)((KeQueryInterruptTime() - t0) / 10000));
    return TRUE;
fail:
    us_off();
    return FALSE;
}
static VOID us_apply(VOID)
{
    BOOLEAN want = g_d0 && !g_away && g_us_want && g_ultra;
    if (g_us_on && !want) us_off();
    if (!g_us_on && want && KeQueryInterruptTime() > g_us_tried) {
        if (!us_on()) g_us_tried = KeQueryInterruptTime() + 100000000ULL;            /* again in 10 s */
    }
}
/* f6sns says whether a program wants the sensor; it is told what was found */
static CALLBACK_FUNCTION on_near;
static VOID on_near(PVOID ctx, PVOID what, PVOID v)
{
    UNREFERENCED_PARAMETER(ctx);
    if ((ULONG_PTR)what == 4 && g_started && g_ultra) ExNotifyCallback(g_us_cb, (PVOID)3, (PVOID)1);
    if ((ULONG_PTR)what != 1) return;
    g_us_tried = 0;
    InterlockedExchange(&g_us_want, v != NULL);
    KeSetEvent(&g_work_ev, IO_NO_INCREMENT, FALSE);
}
static VOID us_say(VOID)
{
    LONG v = g_us_try && g_us_on ? 1 + (LONG)(KeQueryInterruptTime() / 20000000ULL & 1) : g_near;
    if (v == g_near_said) return;
    g_near_said = v;
    if (v) say("ultrasound: %s", v == 1 ? "near" : "far");
    if (g_us_cb) ExNotifyCallback(g_us_cb, (PVOID)2, (PVOID)(ULONG_PTR)v);
}
/* for the log: how loud was the block that has just been played (Windows writes the next sound into it from now on) */
static VOID look(VOID)
{
    ULONGLONG back = g_s.back;
    const UCHAR* p;
    ULONG i, side = 0;
    if (!back || back == g_looked || !g_s.blocks) return;
    g_looked = back;
    p = g_mem + ((back - 1) % g_s.blocks) * g_s.block;
    g_peak[0][back % 8] = g_peak[1][back % 8] = 0;
    for (i = 0; i + 4 <= g_s.block; i += g_s.bits / 8) {
        LONG v = g_s.bits == 16 ? *(const SHORT*)(p + i) : *(const LONG*)(p + i) >> 16;
        ULONG a = (ULONG)(v < 0 ? -v : v);
        if (a > g_level) g_level = a;
        if ((LONG)a > g_peak[side][back % 8]) g_peak[side][back % 8] = (LONG)a;
        side ^= 1;
    }
}
/* brings the hardware to what Windows wants; under g_hw */
static NTSTATUS apply(VOID)
{
    KIRQL q;
    BOOLEAN want_on = g_d0 && !g_away && g_s.used && g_s.want >= KSSTATE_ACQUIRE;
    if (g_s.on && !want_on) stream_off();
    if (!g_s.on && want_on && !stream_on()) return STATUS_DEVICE_NOT_READY;
    KeAcquireSpinLock(&g_s.lock, &q);
    if (g_s.on && g_s.want == KSSTATE_RUN && g_s.blocks) {
        if (!g_s.run) { g_s.run = TRUE; g_s.t_back = KeQueryInterruptTime(); }
    } else g_s.run = FALSE;
    if (g_s.want == KSSTATE_STOP) g_s.sent = g_s.back = g_s.last = 0;
    KeReleaseSpinLock(&g_s.lock, q);
    feed();
    return STATUS_SUCCESS;
}
/* the audio processor was started anew: nothing of before counts */
static VOID forget(VOID)
{
    g_voted = g_opened = g_clock = g_line = g_line_open = g_rec_open = FALSE;
    g_handle = 0;
    g_amp[0].tuned = g_amp[1].tuned = FALSE;
    mic_forget();
    g_us_on = g_us_listed = FALSE;
    g_us_open = 0;
    InterlockedExchange(&g_near, 0);
}
static VOID worker(PVOID ctx)
{
    PVOID ev[2] = { &g_stop_ev, &g_work_ev };
    ULONGLONG watch = 0, tried = 0;
    UNREFERENCED_PARAMETER(ctx);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY + 2);
    for (;;) {
        LARGE_INTEGER d;
        ULONGLONG now;
        d.QuadPart = -5000000LL;
        if (KeWaitForMultipleObjects(2, ev, WaitAny, Executive, KernelMode, FALSE, &d, NULL) == STATUS_WAIT_0) break;
        now = KeQueryInterruptTime();
        hw_lock();
        if (InterlockedCompareExchange(&g_away, 0, 2) == 2) {
            g_deep = FALSE;
            forget();
            tried = 0;
            say("the system is back");
            (VOID)apply();
            (VOID)rec_apply();
        }
        us_apply();
        us_say();
        if (g_us_on && !g_s.on && now - watch > 450000ULL) { watch = now; amps_watch(); if (!g_amp[0].on) { us_off(); g_us_tried = now + 100000000ULL; } }
        if (g_s.on) {
            look();
            feed();
            if (amps_volume()) KeSetEvent(&g_work_ev, IO_NO_INCREMENT, FALSE);       /* goes on at once, after the blocks */
            if (now - watch > 450000ULL) { watch = now; amps_watch(); }
        }
        rec_feed();
        mic_later();
        if (g_state != 2 && (g_s.on || g_c.on || g_us_on)) { say("the audio processor has left"); amps_reset(); forget(); if (g_s.on) stream_off(); if (g_c.on) rec_off(); }
        if (g_s.on || g_c.on || g_us_on) ;
        else if (g_d0 && !g_away && !g_handle && now - tried > 100000000ULL && KeQueryInterruptTime() > 200000000ULL) {
            tried = now;                                                             /* every 10 s until it is there the first time */
            (VOID)dsp_ready();
        } else if (g_voted && g_rest && now > g_quiet && now - g_quiet > g_rest * 10000000ULL) dsp_rest();
        hw_free();
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ------------------------------------------------ hardware found and given back ------------------------------------------------ */
static volatile ULONG* map(ULONGLONG pa, ULONG n)
{
    PHYSICAL_ADDRESS a;
    a.QuadPart = (LONGLONG)pa;
    return (volatile ULONG*)MmMapIoSpaceEx(a, n, PAGE_READWRITE | PAGE_NOCACHE);
}
/* did our UEFI give the audio processor's two streams a way to the memory? (SMMU: ID0, SMR, S2CR; reads only) */
static BOOLEAN streams_there(VOID)
{
    volatile ULONG* b = map(0x15000000, 0x1000);
    ULONG i, n, found = 0;
    if (!b) return FALSE;
    n = READ_REGISTER_ULONG(b + 0x20 / 4) & 0xFF;
    for (i = 0; i < n; i++) {
        ULONG s = READ_REGISTER_ULONG(b + 0x800 / 4 + i);
        if (!(s >> 31) || (READ_REGISTER_ULONG(b + 0xC00 / 4 + i) >> 16) & 3) continue;
        if ((s & 0x7FFF) == 0x1001) found |= 1;
        if ((s & 0x7FFF) == 0x1061) found |= 2;
    }
    MmUnmapIoSpace((PVOID)b, 0x1000);
    return found == 3;
}
static NTSTATUS tune_load(VOID)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"aw882xx_acf.bin");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    LARGE_INTEGER at = {};
    HANDLE dir, h;
    UCHAR* b;
    NTSTATUS st = IoGetDriverDirectory(g_drv, DriverDirectoryImage, 0, &dir);
    if (!NT_SUCCESS(st)) return st;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, dir, NULL);
    st = ZwOpenFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, FILE_SHARE_READ, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    ZwClose(dir);
    if (!NT_SUCCESS(st)) return st;
    b = (UCHAR*)ExAllocatePool2(POOL_FLAG_PAGED, 16384, TAG);
    if (!b) st = STATUS_INSUFFICIENT_RESOURCES;
    else {
        st = ZwReadFile(h, NULL, NULL, NULL, &io, b, 16384, &at, NULL);
        if (NT_SUCCESS(st) && (!tune_read(b, (ULONG)io.Information, 0, "Music", &g_amp[0].tune[LOUD]) || !tune_read(b, (ULONG)io.Information, 1, "Music", &g_amp[1].tune[LOUD]) || !tune_read(b, (ULONG)io.Information, 0, "Receiver", &g_amp[0].tune[EAR]))) st = STATUS_FILE_CORRUPT_ERROR;
        ExFreePoolWithTag(b, TAG);
    }
    ZwClose(h);
    return st;
}
/* Xiaomi's ultrasound path; without the file (or with a wrong one) everything but the proximity works */
static VOID ultra_load(VOID)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"ultra.bin");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    LARGE_INTEGER at = {};
    HANDLE dir, h;
    NTSTATUS st;
    if (g_ultra || !NT_SUCCESS(IoGetDriverDirectory(g_drv, DriverDirectoryImage, 0, &dir))) return;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, dir, NULL);
    st = ZwOpenFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, FILE_SHARE_READ, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    ZwClose(dir);
    if (!NT_SUCCESS(st)) return;
    g_ultra = (ULONG*)ExAllocatePool2(POOL_FLAG_NON_PAGED, 8192, TAG);
    if (g_ultra) {
        st = ZwReadFile(h, NULL, NULL, NULL, &io, g_ultra, 8192, &at, NULL);
        if (!NT_SUCCESS(st) || !ultra_ok((const unsigned int*)g_ultra, (ULONG)io.Information / 4)) { say("ultra.bin is not in order"); ExFreePoolWithTag(g_ultra, TAG); g_ultra = NULL; }
    }
    ZwClose(h);
}
static ULONG near_setting(VOID)
{   /* for tests: 1 = the ultrasound always runs, 2 = near and far in turns */
    RTL_QUERY_REGISTRY_TABLE t[2] = {};
    ULONG v = 0;
    t[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    t[0].Name = (PWSTR)L"Near";
    t[0].EntryContext = &v;
    t[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    (VOID)RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, L"f6snd\\Parameters", t, NULL, NULL);
    return v;
}
static VOID read_setting(VOID)
{
    RTL_QUERY_REGISTRY_TABLE t[2] = {};
    ULONG v = DOWN_DEFAULT;
    t[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    t[0].Name = (PWSTR)L"Down";
    t[0].EntryContext = &v;
    t[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    (VOID)RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, L"f6snd\\Parameters", t, NULL, NULL);
    g_down = min(v, 60);
    v = REST_DEFAULT;
    t[0].Name = (PWSTR)L"Rest";
    (VOID)RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, L"f6snd\\Parameters", t, NULL, NULL);
    g_rest = min(v, 3600);
    if (near_setting() == 1) InterlockedExchange(&g_us_want, 1);
}
static VOID mem_back(VOID)
{
    if (g_state != 2 || !g_handle) return;
    msg_begin(&g_m, PORT_US, PORT_APM, OP_UNMAP, 0);
    put(&g_m, g_handle);
    if (ask(4000, FALSE) && is_ok((const unsigned int*)g_ans, g_ans_n)) { g_handle = 0; g_mem_lent = FALSE; }
}
/* Windows tells everybody before the first device goes down and after the last one is back. qcglink goes down without asking its users, and this
 * device has no place in the order of the two; a channel that is open then, or used before qcglink is back, crashes or hangs the phone */
static CALLBACK_FUNCTION on_system;
static VOID on_system(PVOID ctx, PVOID what, PVOID arg)
{
    UNREFERENCED_PARAMETER(ctx);
    if ((ULONG_PTR)what != PO_CB_SYSTEM_STATE_LOCK) return;
    if (!arg) {
        BOOLEAN closed = TRUE;
        InterlockedExchange(&g_away, 1);
        if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
        hw_lock();
        if (g_started) {
            if (g_s.on) stream_off();
            if (g_c.on) rec_off();
            if (g_us_on) us_off();
            us_forget_list();
            amps_reset();
            if (g_rest) dsp_rest();
            mem_back();
            closed = channel_close();
            say("the system goes down: channel closed %u, memory back %u", closed, !g_mem_lent);
        }
        hw_free();
    } else if (g_away) {
        /* the audio processor may have been started anew: nothing of before counts. The thread opens the channel and brings a waiting stream back */
        InterlockedExchange(&g_away, 2);
        KeSetEvent(&g_work_ev, IO_NO_INCREMENT, FALSE);
    }
}
static VOID hw_stop(VOID)
{
    ULONG i;
    if (g_thread) {
        KeSetEvent(&g_stop_ev, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(g_thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_thread);
        g_thread = NULL;
    }
    hw_lock();
    if (g_s.on) stream_off();
    if (g_c.on) rec_off();
    if (g_us_on) us_off();
    us_say();
    us_forget_list();
    if (g_started) {
        amps_reset();
        for (i = 0; i < ARRAYSIZE(g_pin); i++) { reg_w(g_pin[i].r + 1, g_pin[i].was_io & 2); reg_w(g_pin[i].r, g_pin[i].was_c); }
        if (g_rest) dsp_rest();
        mem_back();
        say("stopped: channel closed %u, memory back %u", channel_close(), !g_mem_lent);
    }
    g_started = FALSE;
    hw_free();
    for (i = 0; i < ARRAYSIZE(g_pin); i++) if (g_pin[i].r) { MmUnmapIoSpace((PVOID)g_pin[i].r, 0x1000); g_pin[i].r = NULL; }
    for (i = 0; i < 4; i++) if (g_lpi[i]) { MmUnmapIoSpace((PVOID)g_lpi[i], 0x1000); g_lpi[i] = NULL; }
    mic_unmap();
    if (g_file && !g_stuck) {
        if (g_if.head.InterfaceDereference) g_if.head.InterfaceDereference(g_if.head.Context);
        ObDereferenceObject(g_file);
        g_file = NULL;
    }
    if (g_mem && !g_mem_lent) { MmFreeContiguousMemory(g_mem); g_mem = NULL; }       /* never given back while the audio processor may still use it */
}
/* Has the firmware divided the shared cache (F6AdspDxe, CacheSetup)? Without its slice 12 the audio processor hangs in the first light sleep after
 * the sound hardware was let go. Android's setup clears the slice's bit in this register, after a reset all are set; read only */
static BOOLEAN cache_there(VOID)
{
    volatile ULONG* b = map(0x25821000, 0x1000);
    ULONG v;
    if (!b) return FALSE;
    v = READ_REGISTER_ULONG(b + 0xF30 / 4);
    MmUnmapIoSpace((PVOID)b, 0x1000);
    return !(v & (1u << 12));
}
static NTSTATUS hw_start(VOID)
{
    PHYSICAL_ADDRESS lo, hi;
    HANDLE th;
    NTSTATUS st;
    ULONG i;
    if (g_started) return STATUS_SUCCESS;
    if (!streams_there()) { say("not started: this firmware gives the audio processor no way to the memory"); return STATUS_DEVICE_CONFIGURATION_ERROR; }
    st = tune_load();
    if (!NT_SUCCESS(st)) { say("not started: tuning file %08X", st); return st; }
    read_setting();
    ultra_load();
    if (g_rest && !cache_there()) { g_rest = 0; say("this firmware has not set up the shared cache: the sound hardware is never let go"); }
    lo.QuadPart = 0; hi.QuadPart = 0xFFFFFFFF;
    if (!g_mem) g_mem = (UCHAR*)MmAllocateContiguousMemorySpecifyCache(MEM_SIZE, lo, hi, lo, MmCached);
    if (!g_mem) return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(g_mem, MEM_SIZE);
    for (i = 0; i < ARRAYSIZE(g_pin); i++) {
        g_pin[i].r = map(0x0F100000ULL + 0x1000 * g_pin[i].no, 0x1000);
        if (!g_pin[i].r) return STATUS_INSUFFICIENT_RESOURCES;
        g_pin[i].was_c = READ_REGISTER_ULONG(g_pin[i].r);
        g_pin[i].was_io = READ_REGISTER_ULONG(g_pin[i].r + 1);
    }
    for (i = 0; i < 4; i++) { g_lpi[i] = map(0x06E86000ULL + 0x1000 * i, 0x1000); if (!g_lpi[i]) return STATUS_INSUFFICIENT_RESOURCES; }
    st = mic_map(map);
    if (!NT_SUCCESS(st)) return st;
    KeClearEvent(&g_stop_ev);
    st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, worker, NULL);
    if (!NT_SUCCESS(st)) return st;
    st = ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, &g_thread, NULL);
    if (!NT_SUCCESS(st)) { KeSetEvent(&g_stop_ev, IO_NO_INCREMENT, FALSE); (VOID)ZwWaitForSingleObject(th, FALSE, NULL); g_thread = NULL; }
    ZwClose(th);
    if (NT_SUCCESS(st)) { g_started = TRUE; if (g_us_cb) ExNotifyCallback(g_us_cb, (PVOID)3, (PVOID)(ULONG_PTR)(g_ultra != NULL)); say("---- started, %u + %u tuning values", g_amp[0].tune[LOUD].n, g_amp[1].tune[LOUD].n); }
    return st;
}

/* ------------------------------------------------ what Windows sees ------------------------------------------------ */
#define NO_COPY_COUNT(name) \
    LONG refs = 1; \
    STDMETHODIMP_(ULONG) AddRef() { return (ULONG)InterlockedIncrement(&refs); } \
    STDMETHODIMP_(ULONG) Release() { LONG n = InterlockedDecrement(&refs); if (!n) { gone(); ExFreePoolWithTag(this, TAG); } return (ULONG)n; }

inline PVOID __cdecl operator new(size_t, PVOID at) noexcept { return at; }
template <class T> static T* make() { PVOID p = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(T), TAG); return p ? new (p) T() : NULL; }

class Stream : public IMiniportWaveRTStreamNotification {
public:
    NO_COPY_COUNT(Stream)
    VOID gone()
    {
        hw_lock();
        g_s.want = KSSTATE_STOP;
        (VOID)apply();
        g_s.used = FALSE;
        hw_free();
    }
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID iid, PVOID* out)
    {
        if (IsEqualGUIDAligned(iid, IID_IUnknown)) *out = PVOID(PUNKNOWN(PMINIPORTWAVERTSTREAM(this)));
        else if (IsEqualGUIDAligned(iid, IID_IMiniportWaveRTStream)) *out = PVOID(PMINIPORTWAVERTSTREAM(this));
        else if (IsEqualGUIDAligned(iid, IID_IMiniportWaveRTStreamNotification)) *out = PVOID(static_cast<IMiniportWaveRTStreamNotification*>(this));
        else { *out = NULL; return STATUS_INVALID_PARAMETER; }
        AddRef();
        return STATUS_SUCCESS;
    }
    STDMETHODIMP_(NTSTATUS) SetFormat(PKSDATAFORMAT) { return STATUS_NOT_SUPPORTED; }
    STDMETHODIMP_(NTSTATUS) SetState(KSSTATE state)
    {
        NTSTATUS st;
        hw_lock();
        g_s.want = state;
        st = apply();
        hw_free();
        return state == KSSTATE_STOP ? STATUS_SUCCESS : st;
    }
    STDMETHODIMP_(NTSTATUS) GetPosition(PKSAUDIO_POSITION p)
    {
        KIRQL q;
        ULONGLONG at;
        KeAcquireSpinLock(&g_s.lock, &q);
        at = where(g_s.back, g_s.sent, g_s.block, KeQueryInterruptTime() - g_s.t_back, g_s.bytes_s);
        if (at < g_s.last) at = g_s.last;
        g_s.last = at;
        p->PlayOffset = g_s.size ? at % g_s.size : 0;
        p->WriteOffset = g_s.size ? (at + g_s.block) % g_s.size : 0;
        KeReleaseSpinLock(&g_s.lock, q);
        return STATUS_SUCCESS;
    }
    NTSTATUS buffer(ULONG parts, ULONG want, PMDL* mdl, ULONG* actual, ULONG* offset, MEMORY_CACHING_TYPE* cache)
    {
        ULONG ten_ms = g_s.bytes_s / 100, blocks, block, per = 0;
        PMDL m;
        if (!want || g_s.on) return STATUS_INVALID_PARAMETER;
        want = min(want, MEM_PLAY);
        if (parts) { per = parts >= 2 ? 1 : 2; blocks = parts * per; }               /* with one message per round the buffer still goes in halves */
        else blocks = max(want / ten_ms, 2);
        if (blocks > 64) blocks = 64;
        block = (want / blocks + 63) & ~63u;
        if (block * blocks > MEM_PLAY) block -= 64;
        if (block < 192) return STATUS_INVALID_PARAMETER;                            /* 1 ms of 16 bit stereo */
        m = IoAllocateMdl(g_mem, block * blocks, FALSE, FALSE, NULL);
        if (!m) return STATUS_INSUFFICIENT_RESOURCES;
        MmBuildMdlForNonPagedPool(m);
        RtlZeroMemory(g_mem, MEM_PLAY);
        hw_lock();
        g_s.block = block; g_s.blocks = blocks; g_s.size = block * blocks; g_s.per_event = per;
        g_s.sent = g_s.back = g_s.last = 0;
        hw_free();
        *mdl = m; *actual = block * blocks; *offset = 0; *cache = MmCached;
        say("buffer: %u wanted, %u blocks of %u bytes, %u parts", want, blocks, block, parts);
        return STATUS_SUCCESS;
    }
    VOID unbuffer(PMDL mdl)
    {
        hw_lock();
        if (g_s.on) stream_off();
        g_s.blocks = g_s.size = g_s.block = g_s.per_event = 0;
        hw_free();
        if (mdl) IoFreeMdl(mdl);
    }
    STDMETHODIMP_(NTSTATUS) AllocateAudioBuffer(ULONG want, PMDL* mdl, ULONG* actual, ULONG* offset, MEMORY_CACHING_TYPE* cache) { return buffer(0, want, mdl, actual, offset, cache); }
    STDMETHODIMP_(VOID) FreeAudioBuffer(PMDL mdl, ULONG) { unbuffer(mdl); }
    STDMETHODIMP_(NTSTATUS) AllocateBufferWithNotification(ULONG parts, ULONG want, PMDL* mdl, ULONG* actual, ULONG* offset, MEMORY_CACHING_TYPE* cache)
    {
        return parts < 1 || parts > 2 ? STATUS_INVALID_PARAMETER : buffer(parts, want, mdl, actual, offset, cache);
    }
    STDMETHODIMP_(VOID) FreeBufferWithNotification(PMDL mdl, ULONG) { unbuffer(mdl); }
    STDMETHODIMP_(NTSTATUS) RegisterNotificationEvent(PKEVENT e)
    {
        NTSTATUS st = STATUS_INSUFFICIENT_RESOURCES;
        KIRQL q;
        ULONG i;
        KeAcquireSpinLock(&g_s.lock, &q);
        for (i = 0; i < ARRAYSIZE(g_s.ev); i++) if (!g_s.ev[i]) { g_s.ev[i] = e; st = STATUS_SUCCESS; break; }
        KeReleaseSpinLock(&g_s.lock, q);
        return st;
    }
    STDMETHODIMP_(NTSTATUS) UnregisterNotificationEvent(PKEVENT e)
    {
        NTSTATUS st = STATUS_NOT_FOUND;
        KIRQL q;
        ULONG i;
        KeAcquireSpinLock(&g_s.lock, &q);
        for (i = 0; i < ARRAYSIZE(g_s.ev); i++) if (g_s.ev[i] == e) { g_s.ev[i] = NULL; st = STATUS_SUCCESS; break; }
        KeReleaseSpinLock(&g_s.lock, q);
        return st;
    }
    STDMETHODIMP_(VOID) GetHWLatency(KSRTAUDIO_HWLATENCY* l) { l->FifoSize = 0; l->ChipsetDelay = 0; l->CodecDelay = 50000; }
    STDMETHODIMP_(NTSTATUS) GetPositionRegister(KSRTAUDIO_HWREGISTER*) { return STATUS_NOT_SUPPORTED; }
    STDMETHODIMP_(NTSTATUS) GetClockRegister(KSRTAUDIO_HWREGISTER*) { return STATUS_NOT_SUPPORTED; }
};

/* the same for recording */
class Rec : public IMiniportWaveRTStreamNotification {
public:
    NO_COPY_COUNT(Rec)
    VOID gone()
    {
        hw_lock();
        g_c.want = KSSTATE_STOP;
        (VOID)rec_apply();
        g_c.used = FALSE;
        hw_free();
    }
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID iid, PVOID* out)
    {
        if (IsEqualGUIDAligned(iid, IID_IUnknown)) *out = PVOID(PUNKNOWN(PMINIPORTWAVERTSTREAM(this)));
        else if (IsEqualGUIDAligned(iid, IID_IMiniportWaveRTStream)) *out = PVOID(PMINIPORTWAVERTSTREAM(this));
        else if (IsEqualGUIDAligned(iid, IID_IMiniportWaveRTStreamNotification)) *out = PVOID(static_cast<IMiniportWaveRTStreamNotification*>(this));
        else { *out = NULL; return STATUS_INVALID_PARAMETER; }
        AddRef();
        return STATUS_SUCCESS;
    }
    STDMETHODIMP_(NTSTATUS) SetFormat(PKSDATAFORMAT) { return STATUS_NOT_SUPPORTED; }
    STDMETHODIMP_(NTSTATUS) SetState(KSSTATE state)
    {
        NTSTATUS st;
        hw_lock();
        g_c.want = state;
        st = rec_apply();
        hw_free();
        return state == KSSTATE_STOP ? STATUS_SUCCESS : st;
    }
    STDMETHODIMP_(NTSTATUS) GetPosition(PKSAUDIO_POSITION p)
    {
        KIRQL q;
        KeAcquireSpinLock(&g_c.lock, &q);
        p->PlayOffset = p->WriteOffset = g_c.size ? g_c.at % g_c.size : 0;
        KeReleaseSpinLock(&g_c.lock, q);
        return STATUS_SUCCESS;
    }
    NTSTATUS buffer(ULONG parts, ULONG want, PMDL* mdl, ULONG* actual, ULONG* offset, MEMORY_CACHING_TYPE* cache)
    {
        PMDL m;
        KIRQL q;
        ULONG n = max(parts, 1);
        if (!want || g_c.on) return STATUS_INVALID_PARAMETER;
        want = min(max(want, 2 * 1920u), REC_SIZE) / (4 * n) * (4 * n);
        m = IoAllocateMdl(g_mem + REC_AT, want, FALSE, FALSE, NULL);
        if (!m) return STATUS_INSUFFICIENT_RESOURCES;
        MmBuildMdlForNonPagedPool(m);
        RtlZeroMemory(g_mem + REC_AT, REC_SIZE);
        KeAcquireSpinLock(&g_c.lock, &q);
        g_c.size = want; g_c.part = want / n; g_c.at = 0;
        KeReleaseSpinLock(&g_c.lock, q);
        *mdl = m; *actual = want; *offset = 0; *cache = MmCached;
        say("recording buffer: %u bytes, %u parts", want, parts);
        return STATUS_SUCCESS;
    }
    VOID unbuffer(PMDL mdl)
    {
        KIRQL q;
        hw_lock();
        if (g_c.on) rec_off();
        KeAcquireSpinLock(&g_c.lock, &q);
        g_c.size = 0;
        KeReleaseSpinLock(&g_c.lock, q);
        hw_free();
        if (mdl) IoFreeMdl(mdl);
    }
    STDMETHODIMP_(NTSTATUS) AllocateAudioBuffer(ULONG want, PMDL* mdl, ULONG* actual, ULONG* offset, MEMORY_CACHING_TYPE* cache) { return buffer(0, want, mdl, actual, offset, cache); }
    STDMETHODIMP_(VOID) FreeAudioBuffer(PMDL mdl, ULONG) { unbuffer(mdl); }
    STDMETHODIMP_(NTSTATUS) AllocateBufferWithNotification(ULONG parts, ULONG want, PMDL* mdl, ULONG* actual, ULONG* offset, MEMORY_CACHING_TYPE* cache)
    {
        return parts < 1 || parts > 2 ? STATUS_INVALID_PARAMETER : buffer(parts, want, mdl, actual, offset, cache);
    }
    STDMETHODIMP_(VOID) FreeBufferWithNotification(PMDL mdl, ULONG) { unbuffer(mdl); }
    NTSTATUS event(PKEVENT was, PKEVENT is)
    {
        NTSTATUS st = STATUS_NOT_FOUND;
        KIRQL q;
        ULONG i;
        KeAcquireSpinLock(&g_c.lock, &q);
        for (i = 0; i < ARRAYSIZE(g_c.ev); i++) if (g_c.ev[i] == was) { g_c.ev[i] = is; st = STATUS_SUCCESS; break; }
        KeReleaseSpinLock(&g_c.lock, q);
        return st;
    }
    STDMETHODIMP_(NTSTATUS) RegisterNotificationEvent(PKEVENT e) { return event(NULL, e); }
    STDMETHODIMP_(NTSTATUS) UnregisterNotificationEvent(PKEVENT e) { return event(e, NULL); }
    STDMETHODIMP_(VOID) GetHWLatency(KSRTAUDIO_HWLATENCY* l) { l->FifoSize = 0; l->ChipsetDelay = 0; l->CodecDelay = 50000; }
    STDMETHODIMP_(NTSTATUS) GetPositionRegister(KSRTAUDIO_HWREGISTER*) { return STATUS_NOT_SUPPORTED; }
    STDMETHODIMP_(NTSTATUS) GetClockRegister(KSRTAUDIO_HWREGISTER*) { return STATUS_NOT_SUPPORTED; }
};

#define RANGE(bits) { { sizeof(KSDATARANGE_AUDIO), 0, 0, 0, STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO), STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM), \
                        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX) }, 2, bits, bits, RATE, RATE }
static KSDATARANGE_AUDIO r_pcm[2] = { RANGE(16), RANGE(32) };
static PKSDATARANGE r_pcm_list[2] = { PKSDATARANGE(&r_pcm[0]), PKSDATARANGE(&r_pcm[1]) };
static KSDATARANGE r_wire = { sizeof(KSDATARANGE), 0, 0, 0, STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO), STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG), STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE) };
static PKSDATARANGE r_wire_list[1] = { &r_wire };

static PCPIN_DESCRIPTOR wave_pins[2] = {
    { 1, 1, 0, NULL, { 0, NULL, 0, NULL, 2, r_pcm_list, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_SINK, &KSCATEGORY_AUDIO, NULL, 0 } },
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, r_wire_list, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 } } };
static PCNODE_DESCRIPTOR wave_nodes[1] = { { 0, NULL, &KSNODETYPE_DAC, NULL } };
static PCCONNECTION_DESCRIPTOR wave_con[2] = { { PCFILTER_NODE, 0, 0, 1 }, { 0, 0, PCFILTER_NODE, 1 } };
static GUID wave_cat[3] = { STATICGUIDOF(KSCATEGORY_AUDIO), STATICGUIDOF(KSCATEGORY_RENDER), STATICGUIDOF(KSCATEGORY_REALTIME) };
static PCFILTER_DESCRIPTOR wave_desc = { 0, NULL, sizeof(PCPIN_DESCRIPTOR), 2, wave_pins, sizeof(PCNODE_DESCRIPTOR), 1, wave_nodes, 2, wave_con, 3, wave_cat };
static PCPIN_DESCRIPTOR topo_pins[2] = {
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, r_wire_list, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 } },
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, r_wire_list, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSNODETYPE_SPEAKER, NULL, 0 } } };
/* the microphones: out of the wall, through the converter, to Windows */
static PCPIN_DESCRIPTOR rec_pins[2] = {
    { 1, 1, 0, NULL, { 0, NULL, 0, NULL, 1, r_pcm_list, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_SINK, &KSCATEGORY_AUDIO, NULL, 0 } },
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, r_wire_list, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 } } };
static PCNODE_DESCRIPTOR rec_nodes[1] = { { 0, NULL, &KSNODETYPE_ADC, NULL } };
static PCCONNECTION_DESCRIPTOR rec_con[2] = { { PCFILTER_NODE, 1, 0, 1 }, { 0, 0, PCFILTER_NODE, 0 } };
static GUID rec_cat[3] = { STATICGUIDOF(KSCATEGORY_AUDIO), STATICGUIDOF(KSCATEGORY_CAPTURE), STATICGUIDOF(KSCATEGORY_REALTIME) };
static PCFILTER_DESCRIPTOR rec_desc = { 0, NULL, sizeof(PCPIN_DESCRIPTOR), 2, rec_pins, sizeof(PCNODE_DESCRIPTOR), 1, rec_nodes, 2, rec_con, 3, rec_cat };
static PCPIN_DESCRIPTOR mic_pins[2] = {
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, r_wire_list, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSNODETYPE_MICROPHONE, NULL, 0 } },
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, 1, r_wire_list, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, NULL, 0 } } };
/* volume, mute and level meter for Windows; the amplifiers do the first two themselves */
#define SIDES 2u
static NTSTATUS answer_support(PPCPROPERTY_REQUEST r, ULONG access, ULONG type, LONG lo, LONG hi, ULONG step)
{
    ULONG full = sizeof(KSPROPERTY_DESCRIPTION) + (step ? sizeof(KSPROPERTY_MEMBERSHEADER) + SIDES * sizeof(KSPROPERTY_STEPPING_LONG) : 0), i;
    if (!r->ValueSize) { r->ValueSize = full; return STATUS_BUFFER_OVERFLOW; }
    if (r->ValueSize >= sizeof(KSPROPERTY_DESCRIPTION)) {
        PKSPROPERTY_DESCRIPTION d = (PKSPROPERTY_DESCRIPTION)r->Value;
        RtlZeroMemory(d, sizeof(*d));
        d->AccessFlags = access;
        d->DescriptionSize = full;
        d->PropTypeSet.Set = KSPROPTYPESETID_General;
        d->PropTypeSet.Id = type;
        d->MembersListCount = step ? 1 : 0;
        if (step && r->ValueSize >= full) {
            PKSPROPERTY_MEMBERSHEADER m = (PKSPROPERTY_MEMBERSHEADER)(d + 1);
            PKSPROPERTY_STEPPING_LONG s = (PKSPROPERTY_STEPPING_LONG)(m + 1);
            m->MembersFlags = KSPROPERTY_MEMBER_STEPPEDRANGES;
            m->MembersSize = sizeof(KSPROPERTY_STEPPING_LONG);
            m->MembersCount = SIDES;
            m->Flags = KSPROPERTY_MEMBER_FLAG_BASICSUPPORT_MULTICHANNEL;
            for (i = 0; i < SIDES; i++) { s[i].SteppingDelta = step; s[i].Reserved = 0; s[i].Bounds.SignedMinimum = lo; s[i].Bounds.SignedMaximum = hi; }
            r->ValueSize = full;
        } else r->ValueSize = sizeof(KSPROPERTY_DESCRIPTION);
        return STATUS_SUCCESS;
    }
    if (r->ValueSize >= sizeof(ULONG)) { *(ULONG*)r->Value = access; r->ValueSize = sizeof(ULONG); return STATUS_SUCCESS; }
    return STATUS_BUFFER_TOO_SMALL;
}
#define GET_SET (KSPROPERTY_TYPE_BASICSUPPORT | KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET)
static NTSTATUS on_property(PPCPROPERTY_REQUEST r)
{
    ULONG id = r->PropertyItem->Id;
    LONG side = r->InstanceSize >= sizeof(LONG) ? *(LONG*)r->Instance : -1, v;          /* -1 = both */
    BOOLEAN get = (r->Verb & KSPROPERTY_TYPE_GET) != 0, set = (r->Verb & KSPROPERTY_TYPE_SET) != 0;
    if (r->Verb & KSPROPERTY_TYPE_BASICSUPPORT) {
        if (id == KSPROPERTY_AUDIO_VOLUMELEVEL) return answer_support(r, GET_SET, VT_I4, VOL_MIN, 0, VOL_STEP);
        if (id == KSPROPERTY_AUDIO_MUTE) return answer_support(r, GET_SET, VT_BOOL, 0, 0, 0);
        return answer_support(r, KSPROPERTY_TYPE_BASICSUPPORT | KSPROPERTY_TYPE_GET, VT_I4, MINLONG, MAXLONG, 0x1000);
    }
    if (!get && !set) return STATUS_INVALID_DEVICE_REQUEST;
    if (!r->ValueSize && get) { r->ValueSize = sizeof(LONG); return STATUS_BUFFER_OVERFLOW; }
    if (r->ValueSize < sizeof(LONG)) return STATUS_BUFFER_TOO_SMALL;
    if (side < -1 || side >= (LONG)SIDES) return STATUS_INVALID_PARAMETER;
    if (id == KSPROPERTY_AUDIO_VOLUMELEVEL) {
        if (get) *(LONG*)r->Value = g_vol[side < 0 ? 0 : side];
        else {
            v = *(LONG*)r->Value;
            v = v > 0 ? 0 : v < VOL_MIN ? VOL_MIN : v;
            if (side <= 0) InterlockedExchange(&g_vol[0], v);
            if (side) InterlockedExchange(&g_vol[1], v);
        }
    } else if (id == KSPROPERTY_AUDIO_MUTE) {
        if (get) *(BOOL*)r->Value = g_mute != 0; else InterlockedExchange(&g_mute, *(BOOL*)r->Value != 0);
    } else if (get) {
        ULONG i;
        for (v = 0, i = 0; i < 8 && g_s.run; i++) {
            if (side != 1) v = max(v, g_peak[0][i]);
            if (side) v = max(v, g_peak[1][i]);
        }
        *(LONG*)r->Value = v >= 32767 ? MAXLONG : v << 16;
    } else return STATUS_INVALID_DEVICE_REQUEST;
    r->ValueSize = get ? sizeof(LONG) : 0;
    if (set) KeSetEvent(&g_work_ev, IO_NO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}
static NTSTATUS on_mic_volume(PPCPROPERTY_REQUEST r)
{
    LONG side = r->InstanceSize >= sizeof(LONG) ? *(LONG*)r->Instance : -1;             /* -1 = both */
    if (r->Verb & KSPROPERTY_TYPE_BASICSUPPORT) return answer_support(r, GET_SET, VT_I4, MIC_MIN, MIC_MAX, 65536);
    if (!(r->Verb & (KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET))) return STATUS_INVALID_DEVICE_REQUEST;
    if (!r->ValueSize && (r->Verb & KSPROPERTY_TYPE_GET)) { r->ValueSize = sizeof(LONG); return STATUS_BUFFER_OVERFLOW; }
    if (r->ValueSize < sizeof(LONG)) return STATUS_BUFFER_TOO_SMALL;
    if (side < -1 || side >= (LONG)SIDES) return STATUS_INVALID_PARAMETER;
    if (r->Verb & KSPROPERTY_TYPE_GET) { *(LONG*)r->Value = g_mic_vol[side < 0 ? 0 : side]; r->ValueSize = sizeof(LONG); return STATUS_SUCCESS; }
    {
        LONG v = *(LONG*)r->Value;
        v = v > MIC_MAX ? MIC_MAX : v < MIC_MIN ? MIC_MIN : v;
        if (side <= 0) InterlockedExchange(&g_mic_vol[0], v);
        if (side) InterlockedExchange(&g_mic_vol[1], v);
    }
    r->ValueSize = 0;
    KeSetEvent(&g_work_ev, IO_NO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}
static PCPROPERTY_ITEM p_mic[1] = { { &KSPROPSETID_Audio, KSPROPERTY_AUDIO_VOLUMELEVEL, GET_SET, on_mic_volume } };
DEFINE_PCAUTOMATION_TABLE_PROP(a_mic, p_mic);
static PCNODE_DESCRIPTOR mic_nodes[1] = { { 0, &a_mic, &KSNODETYPE_VOLUME, &KSAUDFNAME_MIC_VOLUME } };
static PCCONNECTION_DESCRIPTOR mic_con[2] = { { PCFILTER_NODE, 0, 0, 1 }, { 0, 0, PCFILTER_NODE, 1 } };
static GUID mic_cat[2] = { STATICGUIDOF(KSCATEGORY_AUDIO), STATICGUIDOF(KSCATEGORY_TOPOLOGY) };
static PCFILTER_DESCRIPTOR mic_desc = { 0, NULL, sizeof(PCPIN_DESCRIPTOR), 2, mic_pins, sizeof(PCNODE_DESCRIPTOR), 1, mic_nodes, 2, mic_con, 2, mic_cat };
static PCPROPERTY_ITEM p_vol[1] = { { &KSPROPSETID_Audio, KSPROPERTY_AUDIO_VOLUMELEVEL, GET_SET, on_property } };
static PCPROPERTY_ITEM p_mute[1] = { { &KSPROPSETID_Audio, KSPROPERTY_AUDIO_MUTE, GET_SET, on_property } };
static PCPROPERTY_ITEM p_peak[1] = { { &KSPROPSETID_Audio, KSPROPERTY_AUDIO_PEAKMETER2, KSPROPERTY_TYPE_BASICSUPPORT | KSPROPERTY_TYPE_GET, on_property } };
DEFINE_PCAUTOMATION_TABLE_PROP(a_vol, p_vol);
DEFINE_PCAUTOMATION_TABLE_PROP(a_mute, p_mute);
DEFINE_PCAUTOMATION_TABLE_PROP(a_peak, p_peak);
static PCNODE_DESCRIPTOR topo_nodes[3] = { { 0, &a_vol, &KSNODETYPE_VOLUME, &KSAUDFNAME_MASTER_VOLUME }, { 0, &a_mute, &KSNODETYPE_MUTE, &KSAUDFNAME_MASTER_MUTE }, { 0, &a_peak, &KSNODETYPE_PEAKMETER, NULL } };
static PCCONNECTION_DESCRIPTOR topo_con[4] = { { PCFILTER_NODE, 0, 0, 1 }, { 0, 0, 1, 1 }, { 1, 0, 2, 1 }, { 2, 0, PCFILTER_NODE, 1 } };
static GUID topo_cat[2] = { STATICGUIDOF(KSCATEGORY_AUDIO), STATICGUIDOF(KSCATEGORY_TOPOLOGY) };
static PCFILTER_DESCRIPTOR topo_desc = { 0, NULL, sizeof(PCPIN_DESCRIPTOR), 2, topo_pins, sizeof(PCNODE_DESCRIPTOR), 3, topo_nodes, 4, topo_con, 2, topo_cat };

/* 48 kHz stereo PCM, 16 or 32 bit; gives the bits per sample or 0 */
static ULONG format_bits(PKSDATAFORMAT f)
{
    const WAVEFORMATEX* w = (const WAVEFORMATEX*)(f + 1);
    if (f->FormatSize < sizeof(KSDATAFORMAT) + sizeof(WAVEFORMATEX) || !IsEqualGUIDAligned(f->MajorFormat, KSDATAFORMAT_TYPE_AUDIO) ||
        !IsEqualGUIDAligned(f->SubFormat, KSDATAFORMAT_SUBTYPE_PCM) || !IsEqualGUIDAligned(f->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)) return 0;
    if (w->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const WAVEFORMATEXTENSIBLE* x = (const WAVEFORMATEXTENSIBLE*)w;
        GUID sub;
        if (f->FormatSize < sizeof(KSDATAFORMAT) + sizeof(*x)) return 0;
        RtlCopyMemory(&sub, &x->SubFormat, sizeof(sub));
        if (!IsEqualGUIDAligned(sub, KSDATAFORMAT_SUBTYPE_PCM)) return 0;
    } else if (w->wFormatTag != WAVE_FORMAT_PCM) return 0;
    if (w->nChannels != 2 || w->nSamplesPerSec != RATE || (w->wBitsPerSample != 16 && w->wBitsPerSample != 32) || w->nBlockAlign != w->wBitsPerSample / 4) return 0;
    return w->wBitsPerSample;
}

class Wave : public IMiniportWaveRT {
public:
    NO_COPY_COUNT(Wave)
    BOOLEAN rec = FALSE;                                                             /* the recording side */
    VOID gone() { }
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID iid, PVOID* out)
    {
        if (IsEqualGUIDAligned(iid, IID_IUnknown)) *out = PVOID(PUNKNOWN(PMINIPORTWAVERT(this)));
        else if (IsEqualGUIDAligned(iid, IID_IMiniport)) *out = PVOID(PMINIPORT(this));
        else if (IsEqualGUIDAligned(iid, IID_IMiniportWaveRT)) *out = PVOID(PMINIPORTWAVERT(this));
        else { *out = NULL; return STATUS_INVALID_PARAMETER; }
        AddRef();
        return STATUS_SUCCESS;
    }
    STDMETHODIMP_(NTSTATUS) GetDescription(PPCFILTER_DESCRIPTOR* d) { *d = rec ? &rec_desc : &wave_desc; return STATUS_SUCCESS; }
    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(ULONG, PKSDATARANGE, PKSDATARANGE, ULONG, PVOID, PULONG) { return STATUS_NOT_IMPLEMENTED; }
    STDMETHODIMP_(NTSTATUS) Init(PUNKNOWN, PRESOURCELIST, PPORTWAVERT) { return STATUS_SUCCESS; }
    STDMETHODIMP_(NTSTATUS) GetDeviceDescription(PDEVICE_DESCRIPTION d)
    {
        RtlZeroMemory(d, sizeof(*d));
        d->Version = DEVICE_DESCRIPTION_VERSION1;
        d->Master = TRUE; d->ScatterGather = TRUE; d->Dma32BitAddresses = TRUE;
        d->InterfaceType = PCIBus; d->MaximumLength = MEM_SIZE;
        return STATUS_SUCCESS;
    }
    STDMETHODIMP_(NTSTATUS) NewStream(PMINIPORTWAVERTSTREAM* out, PPORTWAVERTSTREAM, ULONG pin, BOOLEAN capture, PKSDATAFORMAT f)
    {
        ULONG bits = format_bits(f);
        NTSTATUS st = STATUS_SUCCESS;
        Stream* s;
        *out = NULL;
        if (pin || !capture != !rec) return STATUS_INVALID_PARAMETER;
        if (!bits || (rec && bits != 16)) return STATUS_NO_MATCH;
        if (rec) {
            Rec* c;
            hw_lock();
            if (g_c.used) st = STATUS_DEVICE_BUSY;
            else { g_c.used = TRUE; g_c.want = KSSTATE_STOP; }
            hw_free();
            if (!NT_SUCCESS(st)) return st;
            c = make<Rec>();
            if (!c) { g_c.used = FALSE; return STATUS_INSUFFICIENT_RESOURCES; }
            *out = PMINIPORTWAVERTSTREAM(c);
            return STATUS_SUCCESS;
        }
        hw_lock();
        if (g_s.used) st = STATUS_DEVICE_BUSY;
        else { g_s.used = TRUE; g_s.want = KSSTATE_STOP; g_s.bits = bits; g_s.bytes_s = RATE * bits / 4; }
        hw_free();
        if (!NT_SUCCESS(st)) return st;
        s = make<Stream>();
        if (!s) { g_s.used = FALSE; return STATUS_INSUFFICIENT_RESOURCES; }
        *out = PMINIPORTWAVERTSTREAM(s);
        return STATUS_SUCCESS;
    }
};
class Topo : public IMiniportTopology {
public:
    NO_COPY_COUNT(Topo)
    BOOLEAN rec = FALSE;
    VOID gone() { }
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID iid, PVOID* out)
    {
        if (IsEqualGUIDAligned(iid, IID_IUnknown)) *out = PVOID(PUNKNOWN(PMINIPORTTOPOLOGY(this)));
        else if (IsEqualGUIDAligned(iid, IID_IMiniport)) *out = PVOID(PMINIPORT(this));
        else if (IsEqualGUIDAligned(iid, IID_IMiniportTopology)) *out = PVOID(PMINIPORTTOPOLOGY(this));
        else { *out = NULL; return STATUS_INVALID_PARAMETER; }
        AddRef();
        return STATUS_SUCCESS;
    }
    STDMETHODIMP_(NTSTATUS) GetDescription(PPCFILTER_DESCRIPTOR* d) { *d = rec ? &mic_desc : &topo_desc; return STATUS_SUCCESS; }
    STDMETHODIMP_(NTSTATUS) DataRangeIntersection(ULONG, PKSDATARANGE, PKSDATARANGE, ULONG, PVOID, PULONG) { return STATUS_NOT_IMPLEMENTED; }
    STDMETHODIMP_(NTSTATUS) Init(PUNKNOWN, PRESOURCELIST, PPORTTOPOLOGY) { return STATUS_SUCCESS; }
};
/* sleep: everything off before, and back on afterwards if a stream is still there */
class Power : public IAdapterPowerManagement {
public:
    NO_COPY_COUNT(Power)
    VOID gone() { }
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID iid, PVOID* out)
    {
        if (IsEqualGUIDAligned(iid, IID_IUnknown)) *out = PVOID(PUNKNOWN(this));
        else if (IsEqualGUIDAligned(iid, IID_IAdapterPowerManagement)) *out = PVOID(PADAPTERPOWERMANAGEMENT(this));
        else { *out = NULL; return STATUS_INVALID_PARAMETER; }
        AddRef();
        return STATUS_SUCCESS;
    }
    STDMETHODIMP_(VOID) PowerChangeState(POWER_STATE to)
    {
        BOOLEAN d0 = to.DeviceState == PowerDeviceD0;
        if (!g_started) return;
        hw_lock();
        if (d0 != g_d0) {
            g_d0 = d0;
            if (d0 && g_deep) {                                                      /* the audio processor was started anew */
                g_deep = FALSE;
                forget();
            }
            (VOID)apply();
            (VOID)rec_apply();
            us_apply();
            if (!d0) { amps_reset(); if (g_rest) dsp_rest(); }
        }
        hw_free();
        say("power: %s", d0 ? "on" : "off");
    }
    STDMETHODIMP_(NTSTATUS) QueryPowerChangeState(POWER_STATE) { return STATUS_SUCCESS; }
    STDMETHODIMP_(NTSTATUS) QueryDeviceCapabilities(PDEVICE_CAPABILITIES) { return STATUS_SUCCESS; }
};

static NTSTATUS add_part(PDEVICE_OBJECT dev, PIRP irp, REFCLSID port_class, PCWSTR name, PUNKNOWN mini, PRESOURCELIST res, PUNKNOWN* port_out)
{
    PPORT port = NULL;
    NTSTATUS st = PcNewPort(&port, port_class);
    if (!NT_SUCCESS(st)) return st;
    st = port->Init(dev, irp, mini, NULL, res);
    if (NT_SUCCESS(st)) st = PcRegisterSubdevice(dev, (PWSTR)name, port);
    if (NT_SUCCESS(st)) st = port->QueryInterface(IID_IUnknown, (PVOID*)port_out);
    port->Release();
    return st;
}
static NTSTATUS start_device(PDEVICE_OBJECT dev, PIRP irp, PRESOURCELIST res)
{
    PUNKNOWN w_port = NULL, t_port = NULL, wm_port = NULL, tm_port = NULL;
    Wave *w = NULL, *wm = NULL;
    Topo *t = NULL, *tm = NULL;
    Power* p = NULL;
    NTSTATUS st = hw_start();
    if (!NT_SUCCESS(st)) goto done;
    st = STATUS_INSUFFICIENT_RESOURCES;
    w = make<Wave>(); t = make<Topo>(); wm = make<Wave>(); tm = make<Topo>(); p = make<Power>();
    if (!w || !t || !wm || !tm || !p) goto done;
    wm->rec = tm->rec = TRUE;
    st = add_part(dev, irp, CLSID_PortTopology, L"Topology", PUNKNOWN(PMINIPORTTOPOLOGY(t)), res, &t_port);
    if (NT_SUCCESS(st)) st = add_part(dev, irp, CLSID_PortWaveRT, L"Wave", PUNKNOWN(PMINIPORTWAVERT(w)), res, &w_port);
    if (NT_SUCCESS(st)) st = PcRegisterPhysicalConnection(dev, w_port, 1, t_port, 0);
    if (NT_SUCCESS(st)) st = add_part(dev, irp, CLSID_PortTopology, L"MicTopology", PUNKNOWN(PMINIPORTTOPOLOGY(tm)), res, &tm_port);
    if (NT_SUCCESS(st)) st = add_part(dev, irp, CLSID_PortWaveRT, L"MicWave", PUNKNOWN(PMINIPORTWAVERT(wm)), res, &wm_port);
    if (NT_SUCCESS(st)) st = PcRegisterPhysicalConnection(dev, tm_port, 1, wm_port, 1);
    if (NT_SUCCESS(st)) st = PcRegisterAdapterPowerManagement(PUNKNOWN(p), dev);
    say("sound and microphones for Windows: %08X", st);
done:
    if (w_port) w_port->Release();
    if (t_port) t_port->Release();
    if (wm_port) wm_port->Release();
    if (tm_port) tm_port->Release();
    if (w) w->Release();
    if (t) t->Release();
    if (wm) wm->Release();
    if (tm) tm->Release();
    if (p) p->Release();
    if (!NT_SUCCESS(st)) hw_stop();
    return st;
}
extern "C" DRIVER_ADD_DEVICE add_device;
extern "C" NTSTATUS add_device(PDRIVER_OBJECT drv, PDEVICE_OBJECT pdo) { power_hand_in(); return PcAddAdapterDevice(drv, pdo, start_device, 4, 0); }

_Dispatch_type_(IRP_MJ_PNP) static DRIVER_DISPATCH pnp;
static NTSTATUS pnp(PDEVICE_OBJECT dev, PIRP irp)
{
    UCHAR minor = IoGetCurrentIrpStackLocation(irp)->MinorFunction;
    if (minor == IRP_MN_REMOVE_DEVICE || minor == IRP_MN_STOP_DEVICE) {
        (VOID)PcUnregisterAdapterPowerManagement(dev);
        hw_stop();
    }
    return PcDispatchIrp(dev, irp);
}
_Dispatch_type_(IRP_MJ_POWER) static DRIVER_DISPATCH power;
static NTSTATUS power(PDEVICE_OBJECT dev, PIRP irp)
{
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(irp);
    if (s->MinorFunction == IRP_MN_SET_POWER && s->Parameters.Power.Type == SystemPowerState && s->Parameters.Power.State.SystemState >= PowerSystemHibernate) g_deep = TRUE;
    return PcDispatchIrp(dev, irp);
}
static DRIVER_UNLOAD unload;
static VOID unload(PDRIVER_OBJECT drv)
{
    if (g_pow_cb) { ExUnregisterCallback(g_pow_cb); g_pow_cb = NULL; }
    if (g_us_reg) { ExUnregisterCallback(g_us_reg); g_us_reg = NULL; }
    if (g_us_cb) { ObDereferenceObject(g_us_cb); g_us_cb = NULL; }
    if (g_pc_unload) g_pc_unload(drv);
    if (g_stuck) { ObReferenceObject(drv); return; }    /* qcglink may still call into this code: it stays in memory until the restart */
    if (g_tx) ExFreePoolWithTag(g_tx, TAG);
    if (g_ultra) ExFreePoolWithTag(g_ultra, TAG);
}
extern "C" DRIVER_INITIALIZE DriverEntry;
extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    NTSTATUS st;
    g_drv = drv;
    KeInitializeMutex(&g_hw, 0);
    KeInitializeSpinLock(&g_s.lock);
    KeInitializeSpinLock(&g_ans_lock);
    KeInitializeEvent(&g_ans_ev, NotificationEvent, FALSE);
    KeInitializeEvent(&g_never, NotificationEvent, FALSE);
    KeInitializeSpinLock(&g_c.lock);
    KeInitializeEvent(&g_work_ev, SynchronizationEvent, FALSE);
    KeInitializeEvent(&g_stop_ev, NotificationEvent, FALSE);
    g_tx = (slot_t*)ExAllocatePool2(POOL_FLAG_NON_PAGED, TX_SLOTS * sizeof(slot_t), TAG);
    if (!g_tx) return STATUS_INSUFFICIENT_RESOURCES;
    st = PcInitializeAdapterDriver(drv, reg, add_device);
    if (!NT_SUCCESS(st)) { ExFreePoolWithTag(g_tx, TAG); return st; }
    {
        UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Callback\\PowerState");
        OBJECT_ATTRIBUTES oa;
        PCALLBACK_OBJECT cb;
        InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
        if (NT_SUCCESS(ExCreateCallback(&cb, &oa, FALSE, TRUE))) { g_pow_cb = ExRegisterCallback(cb, on_system, NULL); ObDereferenceObject(cb); }
        if (!g_pow_cb) say("Windows does not tell when the system goes down");
        RtlInitUnicodeString(&name, L"\\Callback\\F6Proximity");
        InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
        if (NT_SUCCESS(ExCreateCallback(&g_us_cb, &oa, TRUE, TRUE))) g_us_reg = ExRegisterCallback(g_us_cb, on_near, NULL); else g_us_cb = NULL;
    }
    g_pc_unload = drv->DriverUnload;
    drv->DriverUnload = unload;
    drv->MajorFunction[IRP_MJ_PNP] = pnp;
    drv->MajorFunction[IRP_MJ_POWER] = power;
    return st;
}
