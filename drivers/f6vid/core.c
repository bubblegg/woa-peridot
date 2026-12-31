/* f6vid: starting and stopping the video unit, messages, interrupt. Order of the steps and registers: Linux iris_vpu_common.c / iris_vpu3x.c (vpu33) and this phone's msm_video.ko. */
#include "f6vid.h"

#define INTR_CLEAR 0xA001Cu
#define CTRL_INIT 0xA0048u
#define CTRL_STATUS 0xA004Cu
#define QTBL_INFO 0xA0050u
#define QTBL_ADDR 0xA0054u
#define SCIACMDARG3 0xA0058u
#define SFR_ADDR 0xA005Cu
#define REGION_ADDR 0xA0064u
#define REGION_SIZE 0xA0068u
#define H2X_ENABLE 0xA0148u
#define H2X_BELL 0xA0150u
#define BRIDGE_RESET 0xA0160u
#define X2RPMH 0xA0168u
#define WRAP_INTR_STATUS 0xB000Cu
#define WRAP_INTR_MASK 0xB0010u
#define DEBUG_LPI 0xB0054u
#define DEBUG_LPI_STATUS 0xB0058u
#define CPU_NOC_LPI 0xB005Cu
#define CPU_NOC_LPI_STATUS 0xB0060u
#define CORE_POWER 0xB0080u
#define CORE_CLOCK 0xB0088u
#define TZ_AXI_CLOCK 0xC0014u
#define TZ_FIFO_RESET 0xC0018u
#define AON_LPI 0xE0000u
#define AON_LPI_STATUS 0xE0004u
#define VCODEC_IDLE 0x70u
#define PIPES 2u /* cliffs has 2 (firmware vpu30_2v) */
#define BIT_MESSAGE 4u
#define BIT_WATCHDOG 8u
#define BIT_IDLE 0x40000000u
#define CP_SIZE 0x25800000ull
#define NONPIXEL_START 0x01000000ull
#define NONPIXEL_SIZE 0x24800000ull

static const GUID PIL_TZ = { 0xe2eb84c1, 0x4068, 0x4994, { 0xa4, 0x8f, 0xf3, 0xac, 0x0d, 0x38, 0xdc, 0x29 } };
static const GUID SECURE_CALLS = { 0x41c66d2a, 0xa9f1, 0x40ca, { 0xa3, 0x29, 0xae, 0x09, 0x6c, 0x03, 0xee, 0x68 } };
static const GUID VIDEO_IMAGE = { 0xa5fa4c42, 0x185d, 0x48e8, { 0xbf, 0x69, 0x50, 0xce, 0xaa, 0x8e, 0x0d, 0x82 } };
#define PIL_LOAD 0x9C41241Cu
#define PIL_STOP 0x9C412408u
#define SECURE_CALL 0xC35140DCu
typedef struct { GUID image; ULONG number; WCHAR path[260]; } load_t;

static ULONG rd(dev_t* d, ULONG at) { return READ_REGISTER_ULONG((volatile ULONG*)(d->reg + at)); }
static VOID wr(dev_t* d, ULONG at, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG*)(d->reg + at), v); }
static VOID barrier(void) { KeMemoryBarrier(); }
static VOID ms(ULONG n) { LARGE_INTEGER t; t.QuadPart = -10000LL * n; (VOID)KeDelayExecutionThread(KernelMode, FALSE, &t); }

static BOOLEAN wait_bits(dev_t* d, ULONG at, ULONG mask, ULONG want, ULONG us)
{
    ULONG k;
    for (k = 0; k <= us; k += 20) { if ((rd(d, at) & mask) == want) return TRUE; KeStallExecutionProcessor(20); }
    return FALSE;
}

static BOOLEAN wait_event(PKEVENT e, ULONG n)
{
    LARGE_INTEGER t;
    t.QuadPart = -10000LL * n;
    return KeWaitForSingleObject(e, Executive, KernelMode, FALSE, &t) == STATUS_SUCCESS;
}

static VOID set_powered(dev_t* d, BOOLEAN on) { WdfInterruptAcquireLock(d->irq); d->powered = on; WdfInterruptReleaseLock(d->irq); }

/* ---- firmware */
static NTSTATUS request(WDFIOTARGET t, ULONG code, PVOID in, ULONG n, PVOID out, ULONG m)
{
    WDF_MEMORY_DESCRIPTOR i, o;
    WDF_REQUEST_SEND_OPTIONS opt;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&i, in, n);
    if (m) WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&o, out, m);
    WDF_REQUEST_SEND_OPTIONS_INIT(&opt, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    opt.Timeout = WDF_REL_TIMEOUT_IN_SEC(10);
    return WdfIoTargetSendIoctlSynchronously(t, NULL, code, &i, m ? &o : NULL, &opt, NULL);
}

static NTSTATUS firmware_load(dev_t* d)
{
    DECLARE_CONST_UNICODE_STRING(file, L"f6vid_fw.mbn");
    UNICODE_STRING me;
    load_t* l;
    ULONG64 out[4], call[11];
    USHORT i;
    NTSTATUS st = open_interface(d, &PIL_TZ, NULL, &d->pil);
    if (NT_SUCCESS(st)) st = open_interface(d, &SECURE_CALLS, NULL, &d->secure);
    if (!NT_SUCCESS(st)) { say("firmware loader not found: %08X", st); return st; }
    st = IoQueryFullDriverPath(WdfDriverWdmGetDriverObject(WdfDeviceGetDriver(d->dev)), &me);
    if (!NT_SUCCESS(st)) return st;
    l = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*l), TAG);
    if (!l) { ExFreePool(me.Buffer); return STATUS_INSUFFICIENT_RESOURCES; }
    for (i = me.Length / sizeof(WCHAR); i && me.Buffer[i - 1] != L'\\'; --i) ;
    l->image = VIDEO_IMAGE;
    l->number = 9;
    st = (ULONG)i + file.Length / sizeof(WCHAR) >= RTL_NUMBER_OF(l->path) ? STATUS_NAME_TOO_LONG : STATUS_SUCCESS;
    if (NT_SUCCESS(st)) {
        RtlCopyMemory(l->path, me.Buffer, i * sizeof(WCHAR));
        RtlCopyMemory(l->path + i, file.Buffer, file.Length);
        st = request(d->pil, PIL_LOAD, l, sizeof(*l), out, sizeof(ULONG64));
    }
    ExFreePool(me.Buffer);
    ExFreePoolWithTag(l, TAG);
    if (!NT_SUCCESS(st)) { say("firmware not loaded: %08X", st); return st; }
    RtlZeroMemory(call, sizeof(call));
    call[0] = 0x02000C08;
    call[2] = CP_SIZE;
    call[3] = NONPIXEL_START;
    call[4] = NONPIXEL_SIZE;
    st = request(d->secure, SECURE_CALL, call, sizeof(call), out, sizeof(out));
    if (NT_SUCCESS(st) && !out[0]) st = STATUS_UNSUCCESSFUL;
    if (!NT_SUCCESS(st)) say("address ranges not set: %08X", st);
    return st;
}

static VOID firmware_stop(dev_t* d)
{
    GUID g = VIDEO_IMAGE;
    if (d->pil) { NTSTATUS st = request(d->pil, PIL_STOP, &g, sizeof(g), NULL, 0); if (!NT_SUCCESS(st)) say("firmware not stopped: %08X", st); }
}

/* ---- messages */
static NTSTATUS send_locked(dev_t* d, ULONG session, const vid_item_t* it, const VOID* data)
{
    ULONG n = packet_build(d->cmd, sizeof(d->cmd), session, ++d->next_packet, it, data);
    if (!n) return STATUS_INVALID_PARAMETER;
    if (!d->powered || d->broken) return STATUS_DEVICE_NOT_READY;
    if (!queue_put(d->qmem, Q_COMMAND, d->cmd, n / 4, barrier)) return STATUS_DEVICE_BUSY;
    wr(d, H2X_BELL, 1);
    return STATUS_SUCCESS;
}

NTSTATUS core_send(dev_t* d, ULONG session, const vid_item_t* it, const VOID* data)
{
    NTSTATUS st;
    WdfWaitLockAcquire(d->tx, NULL);
    st = send_locked(d, session, it, data);
    WdfWaitLockRelease(d->tx);
    return st;
}

typedef struct { vid_packet_t k; ULONG v; } value_packet_t;
C_ASSERT(sizeof(value_packet_t) == 0x24);

static NTSTATUS send_system(dev_t* d)
{
    static const ULONG tiling[7] = { 8, 32, 16, 0, 1, 1, 1 }; /* memory layout of compressed pictures: channels, access length, highest bank bit, swizzle 1-3, spreading */
    struct { hfi_header_t h; value_packet_t p[8]; } m;
    vid_item_t it;
    ULONG i, one = 1;
    NTSTATUS st;
    RtlZeroMemory(&m, sizeof(m));
    m.h.size = sizeof(m);
    m.h.id = ++d->next_packet;
    m.h.packets = 8;
    for (i = 0; i < 8; ++i) {
        m.p[i].k.size = sizeof(m.p[i]);
        m.p[i].k.type = i ? PROP_UBWC_FIRST + i - 1 : CMD_INIT;
        m.p[i].k.flags = i ? 0 : HOST_RESPONSE_REQUIRED | HOST_INTR_REQUIRED | HOST_NON_DISCARDABLE;
        m.p[i].k.payload_info = PAYLOAD_U32;
        m.p[i].k.id = ++d->next_packet;
        m.p[i].v = i ? tiling[i - 1] : 1; /* INIT: 1 = the kind of host Android is */
    }
    if (!queue_put(d->qmem, Q_COMMAND, (const ULONG*)&m, sizeof(m) / 4, barrier)) return STATUS_DEVICE_BUSY;
    wr(d, H2X_BELL, 1);
    RtlZeroMemory(&it, sizeof(it));
    it.type = PROP_IMAGE_VERSION;
    it.flags = HOST_RESPONSE_REQUIRED | HOST_INTR_REQUIRED | HOST_GET_PROPERTY;
    st = send_locked(d, 0, &it, NULL);
    it.type = PROP_IFPC;
    it.flags = 0;
    it.payload_info = PAYLOAD_U32;
    it.size = 4;
    return NT_SUCCESS(st) ? send_locked(d, 0, &it, &one) : st;
}

VOID core_broken(dev_t* d, PCSTR why)
{
    if (d->broken) return;
    d->broken = TRUE;
    ++d->failures;
    say("video unit FAILED: %s (status %08X, bits %08X, memory faults %d: %llX %llX %llX %llX)", why, d->powered ? rd(d, CTRL_STATUS) : 0, d->irq_bits, d->faults, d->fault[0], d->fault[1], d->fault[2], d->fault[3]);
    if (d->qmem) {
        CHAR text[121];
        ULONG i;
        for (i = 0; i < 120; ++i) { CHAR c = ((volatile CHAR*)d->qmem)[Q_REGION_BYTES + 4 + i]; text[i] = c >= 32 && c < 127 ? c : c ? '.' : 0; if (!c) break; }
        text[i] = 0;
        say("  reason of the firmware: %s", text);
    }
    session_all_lost(d);
}

static VOID system_message(dev_t* d, ULONG words)
{
    const vid_packet_t* k = NULL;
    ULONG n = 0;
    while ((k = packet_next(d->rx, words, k, &n)) != NULL) {
        if (k->flags & FW_SYSTEM_ERROR) { core_broken(d, "the firmware reports a failure of the whole unit"); return; }
        if (k->type == CMD_INIT) { d->init_flags = k->flags; KeSetEvent(&d->init_done, 0, FALSE); }
        else if (k->type == PROP_IMAGE_VERSION) {
            ULONG i, m = min(k->size - (ULONG)sizeof(*k), (ULONG)sizeof(d->firmware) - 1);
            for (i = 0; i < m; ++i) { CHAR c = ((const CHAR*)(k + 1))[i]; d->firmware[i] = c >= 32 && c < 127 ? c : c ? '.' : ' '; }
            while (m && d->firmware[m - 1] == ' ') --m;
            d->firmware[m] = 0;
            KeSetEvent(&d->version_done, 0, FALSE);
        }
    }
}

VOID core_messages(dev_t* d) /* from the interrupt's work item, which Windows may start anew while the last one still runs: the lock lets one read at a time */
{
    int n;
    ULONG bits = (ULONG)InterlockedExchange(&d->irq_bits, 0);
    WdfWaitLockAcquire(d->rx_one, NULL);
    if (!d->qmem) { WdfWaitLockRelease(d->rx_one); return; }
    while ((n = queue_get(d->qmem, Q_MESSAGE, d->rx, RTL_NUMBER_OF(d->rx), barrier)) != 0) {
        if (n < 0 || n * 4 < (int)sizeof(hfi_header_t)) { say("damaged message"); continue; }
        if (((hfi_header_t*)d->rx)->session) session_message(d, d->rx, (ULONG)n);
        else system_message(d, (ULONG)n);
    }
    while (queue_get(d->qmem, Q_DEBUG, d->rx, RTL_NUMBER_OF(d->rx) - 1, barrier) > 0) {
        static LONG told;
        PCHAR t = (PCHAR)d->rx + 16; /* size, level, two unused; then text */
        ((PCHAR)d->rx)[min(d->rx[0], (ULONG)sizeof(d->rx) - 4)] = 0;
        if (InterlockedIncrement(&told) < 200) say("  firmware: %.150s", t);
    }
    WdfWaitLockRelease(d->rx_one);
    if (bits & BIT_WATCHDOG) core_broken(d, "watchdog");
}

_Use_decl_annotations_
BOOLEAN core_isr(WDFINTERRUPT irq, ULONG id)
{
    dev_t* d = get_dev(WdfInterruptGetDevice(irq));
    ULONG bits;
    UNREFERENCED_PARAMETER(id);
    if (!d->powered) return FALSE;
    bits = rd(d, WRAP_INTR_STATUS);
    if (!(bits & (BIT_MESSAGE | BIT_WATCHDOG | BIT_IDLE))) return FALSE;
    wr(d, INTR_CLEAR, 1);
    InterlockedOr(&d->irq_bits, (LONG)bits);
    (VOID)WdfInterruptQueueWorkItemForIsr(irq);
    return TRUE;
}

_Use_decl_annotations_
VOID core_irq_work(WDFINTERRUPT irq, WDFOBJECT dev)
{
    UNREFERENCED_PARAMETER(irq);
    core_messages(get_dev((WDFDEVICE)dev));
}

/* ---- start and stop, with d->core held */
static VOID stop(dev_t* d)
{
    ULONG i, n;
    BOOLEAN ok;
    if (!d->powered) return;
    d->running = FALSE;
    WdfWaitLockAcquire(d->tx, NULL); /* nobody sends any more */
    wr(d, WRAP_INTR_MASK, rd(d, WRAP_INTR_MASK) | BIT_MESSAGE | BIT_WATCHDOG);
    wr(d, INTR_CLEAR, 1);
    set_powered(d, FALSE);
    WdfWaitLockRelease(d->tx);
    ms(1);
    firmware_stop(d);
    power_hw_control(d, FALSE);
    if (rd(d, CORE_POWER) & 2u) {
        if (rd(d, CORE_CLOCK)) wr(d, CORE_CLOCK, 0);
        for (i = 0, ok = TRUE; ok && i < PIPES; ++i) ok = wait_bits(d, VCODEC_IDLE + 4 * i, 0x400000, 0x400000, 20000);
        if (!ok) say("stop: a pipe is not idle");
        if (ok) {
            for (n = 0; n < 1000; ++n) {
                ULONG v;
                wr(d, AON_LPI, 1);
                KeStallExecutionProcessor(15);
                v = rd(d, AON_LPI_STATUS);
                if ((v & 1u) || !(v & 6u)) break;
                wr(d, AON_LPI, 0);
                KeStallExecutionProcessor(15);
            }
            ok = wait_bits(d, AON_LPI_STATUS, 1, 1, 2000);
            if (!ok) say("stop: the bus of the core does not rest");
        }
        if (ok) { wr(d, AON_LPI, 0); wr(d, BRIDGE_RESET, 3); wr(d, BRIDGE_RESET, 2); wr(d, BRIDGE_RESET, 0); }
    }
    wr(d, X2RPMH, 3);
    wr(d, CPU_NOC_LPI, 1);
    ok = wait_bits(d, CPU_NOC_LPI_STATUS, 1, 1, 2000);
    if (ok) { wr(d, DEBUG_LPI, 0); ok = wait_bits(d, DEBUG_LPI_STATUS, ~0u, 0, 2000); }
    if (ok) { wr(d, TZ_AXI_CLOCK, 3); wr(d, TZ_FIFO_RESET, 1); wr(d, TZ_FIFO_RESET, 0); wr(d, TZ_AXI_CLOCK, 0); }
    else say("stop: the bus of the controller does not rest");
    power_off(d);
    say("video unit stopped");
}

static NTSTATUS start(dev_t* d)
{
    ULONG i, v = 0;
    LARGE_INTEGER f, a, b;
    NTSTATUS st = mem_start(d);
    if (!NT_SUCCESS(st)) return st;
    a = KeQueryPerformanceCounter(&f);
    ++d->starts;
    d->broken = FALSE;
    d->faults = 0;
    d->irq_bits = 0;
    d->firmware[0] = 0;
    d->speed = 0;
    KeClearEvent(&d->init_done);
    KeClearEvent(&d->version_done);
    WdfWaitLockAcquire(d->rx_one, NULL);
    queues_setup(d->qmem, d->queues.dev);
    WdfWaitLockRelease(d->rx_one);
    barrier();
    power_on(d);
    v = rd(d, 0xB0000u);
    if (!v || v == ~0u) { say("the unit has no power: version %08X", v); power_off(d); return STATUS_DEVICE_POWER_FAILURE; }
    say("video unit version %08X, core power %X", v, rd(d, CORE_POWER));
    wr(d, CORE_CLOCK, 0);
    wr(d, WRAP_INTR_MASK, rd(d, WRAP_INTR_MASK) & ~(BIT_MESSAGE | BIT_WATCHDOG));
    set_powered(d, TRUE);
    st = firmware_load(d);
    if (!NT_SUCCESS(st)) goto fail;
    wr(d, REGION_ADDR, d->queues.dev);
    wr(d, REGION_SIZE, REGION_BYTES);
    wr(d, QTBL_ADDR, d->queues.dev);
    wr(d, QTBL_INFO, 1);
    wr(d, SFR_ADDR, d->queues.dev + Q_REGION_BYTES);
    wr(d, CTRL_INIT, 1);
    wr(d, SCIACMDARG3, 1);
    for (i = 0; i < 1000 && !(v = rd(d, CTRL_STATUS)); ++i) KeStallExecutionProcessor(100);
    if (!v || (v & 0xFEu)) { say("firmware does not start: status %08X after %u", v, i); st = STATUS_IO_TIMEOUT; goto fail; }
    wr(d, H2X_ENABLE, 1);
    wr(d, X2RPMH, 0);
    wr(d, BRIDGE_RESET, 3);
    wr(d, BRIDGE_RESET, 2);
    wr(d, BRIDGE_RESET, 0);
    power_hw_control(d, TRUE);
    WdfWaitLockAcquire(d->tx, NULL);
    st = send_system(d);
    WdfWaitLockRelease(d->tx);
    if (!NT_SUCCESS(st)) goto fail;
    if (!wait_event(&d->init_done, 1000) || !(d->init_flags & FW_SUCCESS)) { say("no good answer to the first command: flags %X, status %08X", d->init_flags, rd(d, CTRL_STATUS)); core_broken(d, "no answer"); st = STATUS_IO_TIMEOUT; goto fail; }
    (VOID)wait_event(&d->version_done, 200);
    d->running = TRUE;
    b = KeQueryPerformanceCounter(NULL);
    d->start_us = (ULONG)((b.QuadPart - a.QuadPart) * 1000000 / f.QuadPart);
    say("video unit runs after %u us, firmware %s", d->start_us, d->firmware);
    return STATUS_SUCCESS;
fail:
    ++d->failures;
    stop(d);
    return st;
}

NTSTATUS core_use(dev_t* d)
{
    NTSTATUS st = STATUS_SUCCESS;
    (VOID)WdfTimerStop(d->rest, FALSE);
    WdfWaitLockAcquire(d->core, NULL);
    if (d->sleeping || !d->fx) st = STATUS_DEVICE_NOT_READY;
    else if (d->running && d->broken) {
        if (d->users) st = STATUS_DEVICE_HARDWARE_ERROR; /* the others have to let go first */
        else stop(d);
    }
    if (NT_SUCCESS(st) && !d->running) st = start(d);
    if (NT_SUCCESS(st)) ++d->users;
    WdfWaitLockRelease(d->core);
    return st;
}

NTSTATUS core_memory(dev_t* d) /* only connects the memory unit, the video unit stays as it is */
{
    NTSTATUS st;
    WdfWaitLockAcquire(d->core, NULL);
    st = d->sleeping ? STATUS_DEVICE_NOT_READY : mem_start(d);
    WdfWaitLockRelease(d->core);
    return st;
}

VOID core_release(dev_t* d)
{
    BOOLEAN last;
    WdfWaitLockAcquire(d->core, NULL);
    last = !--d->users;
    if (last && d->broken) stop(d);
    WdfWaitLockRelease(d->core);
    if (last) (VOID)WdfTimerStart(d->rest, WDF_REL_TIMEOUT_IN_SEC(15)); /* as Android: a new start needs half a second, nearly all of it for checking the firmware's signature */
}

VOID core_halt(dev_t* d) /* after a failure: the unit must stand still before memory is taken from it */
{
    WdfWaitLockAcquire(d->core, NULL);
    if (d->broken) stop(d);
    WdfWaitLockRelease(d->core);
}

VOID core_rest(dev_t* d)
{
    WdfWaitLockAcquire(d->core, NULL);
    if (!d->users) stop(d);
    WdfWaitLockRelease(d->core);
}

VOID core_sleep(dev_t* d)
{
    WdfWaitLockAcquire(d->core, NULL);
    d->sleeping = TRUE;
    if (d->powered) { if (d->users) { d->broken = TRUE; session_all_lost(d); } stop(d); }
    WdfWaitLockRelease(d->core);
}

VOID core_set_speed(dev_t* d)
{
    ULONG best = SPEEDS - 1;
    PLIST_ENTRY e;
    WdfWaitLockAcquire(d->core, NULL);
    WdfWaitLockAcquire(d->list, NULL);
    for (e = d->sessions.Flink; e != &d->sessions; e = e->Flink) best = min(best, CONTAINING_RECORD(e, session_t, link)->speed);
    WdfWaitLockRelease(d->list);
    if (d->running && !d->broken && best != d->speed) { power_speed(d, best); d->speed = best; }
    WdfWaitLockRelease(d->core);
}