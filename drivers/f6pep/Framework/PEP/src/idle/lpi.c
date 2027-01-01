#if defined(PEP_TARGET_8250)
#define PEP_CPU_DEFAULT_ENABLE 0u /* SM8250: no SCMI/CPUCP; CPU perf/idle off unless opted in */
#else
#define PEP_CPU_DEFAULT_ENABLE 1u
#endif
#include "lpi.h"
#include "acpi.h"
#include "cpu_device.h"
#include "soc_transport.h"
#include "hw_backend_windows_wdf.h"
#include "hw_backend.h"
#include <pepfx.h>
#include "trace.h"
#include "lpi.tmh"

#define LPI_PROCESSORS 64u
#define LPI_STATES 32u
#define LPI_CONFIG ((LONG64)MINLONGLONG)
#define LPI_READER ((LONG64)1 << 32)
#define LPI_IO_CLOSED 0x40000000L

typedef struct lpi_dependency {
    ULONG processor;
    ULONG options;
} lpi_dependency_t;

typedef struct lpi_state {
    BOOLEAN enabled;
    ULONG dependencies;
    lpi_dependency_t dependency[LPI_PROCESSORS];
    ULONGLONG processors;
    volatile LONG phase;
    BOOLEAN platform;
    BOOLEAN owns_io;
    uint64_t backend_serial;
    ULONGLONG start;
    ULONGLONG requests;
    ULONGLONG elapsed;
} lpi_state_t;

typedef struct lpi_catalog {
    ULONG count;
    lpi_state_t states[LPI_STATES];
} lpi_catalog_t;

static volatile LONG enabled;
static volatile LONG advertised;
static volatile LONG firmware_ready;
static volatile LONG firmware_initialized;
static KMUTEX configuration_lock;
static volatile LONG io_users;
static volatile LONG64 sessions;
static ULONG processor_count;
static ULONG processor_states[LPI_PROCESSORS];
static lpi_catalog_t* catalog;
static volatile LONG rejected_entries;
static volatile LONG ignored_completions;
static volatile LONG resume_failures;
#if defined(PEP_TARGET_8635)
static volatile LONG64 gic_done, gic_late, gic_empty; /* core sign-offs, see gic_sign_off_and_on; ends without interrupt */
#endif

BOOLEAN lpi_ready(VOID)
{
    return InterlockedCompareExchange(&enabled, 0, 0) != 0;
}

BOOLEAN lpi_io_enter(VOID)
{
    LONG value = InterlockedCompareExchange(&io_users, 0, 0);
    for (;;) {
        if (value < 0 || value >= LPI_IO_CLOSED - 1)
            return FALSE;
        LONG prior = InterlockedCompareExchange(&io_users, value + 1, value);
        if (prior == value)
            return TRUE;
        value = prior;
    }
}

VOID lpi_io_leave(VOID)
{
    InterlockedDecrement(&io_users);
}

BOOLEAN lpi_io_exclusive(VOID)
{
    return InterlockedCompareExchange(&io_users, 0, 0) == LPI_IO_CLOSED;
}

VOID lpi_io_acquire(VOID)
{
    LARGE_INTEGER delay;
    delay.QuadPart = -10000;
    while (!lpi_io_enter())
        (VOID) KeDelayExecutionThread(KernelMode, FALSE, &delay);
}

VOID lpi_mutex_acquire(PKMUTEX mutex)
{
    lpi_io_acquire();
    (VOID) KeWaitForSingleObject(mutex, Executive, KernelMode, FALSE, NULL);
}

VOID lpi_mutex_release(PKMUTEX mutex)
{
    (VOID) KeReleaseMutex(mutex, FALSE);
    lpi_io_leave();
}

#if defined(PEP_TARGET_8635)
/* The interrupt controller the phone's hypervisor shows leaves it to the system to say "this core goes to sleep" and "awake again" (GICD_CTLR.DS is
 * set, GICR_WAKER). Linux does that around every deep sleep (irq-gic-v3.c, gic_cpu_pm_notifier), Windows never does. Without it the hypervisor now and
 * then keeps a core in a state in which it ends every deep sleep after some 10 us without any interrupt, up to 65,000 times per second (seen on core 4
 * after pulling the cable, 2027-01-01; on cores 0 and 1 from the start on, see F6GicDxe), and the chip never rests.
 * The whole handshake is done at once, on the core that goes to sleep last, right before it does: Windows reports the end of a shared sleep on the
 * core that wakes FIRST, so a core left signed off here could stay deaf for ever. Parameters\CoreSignOff = 0 switches it off.
 * That alone misses a stuck core that is never the last one (core 4 again, 155,000 empty ends in 100 s while core 0 went last): such a core always is
 * the one that ends the shared sleep, and Windows calls complete() on it. It does the same there, but only when no interrupt waits for it. */
#define GIC_DIST 0x17100000ull
#define GIC_REDIST 0x17180000ull
#define GIC_REDIST_STRIDE 0x40000u
#define GIC_CORES 8u
#define GIC_IGRPEN1 ARM64_SYSREG(3, 0, 12, 12, 7)
#define GIC_HPPIR1 ARM64_SYSREG(3, 0, 12, 12, 2)
#define GIC_NOTHING 1023u
static volatile UCHAR* gic_redist;

static VOID gic_map(ULONG processors)
{
    PHYSICAL_ADDRESS at;
    volatile UCHAR* p;
    ULONG control, i;
    if (gic_redist || processors != GIC_CORES || registry_query_u_long(L"CoreSignOff", 1u) != 1u)
        return;
    at.QuadPart = GIC_DIST;
    p = (volatile UCHAR*)MmMapIoSpaceEx(at, 0x1000u, PAGE_READONLY | PAGE_NOCACHE);
    if (!p)
        return;
    control = READ_REGISTER_ULONG((volatile ULONG*)p);
    MmUnmapIoSpace((PVOID)p, 0x1000u);
    if (!(control & 0x40u)) /* the firmware does it itself */
        return;
    at.QuadPart = GIC_REDIST;
    p = (volatile UCHAR*)MmMapIoSpaceEx(at, GIC_CORES * GIC_REDIST_STRIDE, PAGE_READWRITE | PAGE_NOCACHE);
    if (!p)
        return;
    for (i = 0u; i < GIC_CORES; ++i) /* GICR_TYPER, upper half: whose part this is */
        if (READ_REGISTER_ULONG((volatile ULONG*)(p + i * GIC_REDIST_STRIDE + 0xCu)) != i << 8) {
            MmUnmapIoSpace((PVOID)p, GIC_CORES * GIC_REDIST_STRIDE);
            return;
        }
    gic_redist = p;
}

static BOOLEAN gic_wait(volatile ULONG* waker, ULONG want)
{
    for (ULONG n = 0u; n < 1000u; ++n) {
        if ((READ_REGISTER_ULONG(waker) & 4u) == want)
            return TRUE;
        KeStallExecutionProcessor(1u);
    }
    return FALSE;
}

/* Interrupts are off already; kept off here in any case. */
static VOID gic_sign_off_and_on(VOID)
{
    ULONG64 daif, group, mpidr = (ULONG64)_ReadStatusReg(ARM64_SYSREG(3, 0, 0, 0, 5));
    ULONG core = (ULONG)(mpidr >> 8) & 0xFFu, v;
    volatile ULONG* waker;
    BOOLEAN ok;
    if (!gic_redist || core >= GIC_CORES)
        return;
    waker = (volatile ULONG*)(gic_redist + core * GIC_REDIST_STRIDE + 0x14u);
    daif = (ULONG64)_ReadStatusReg(ARM64_SYSREG(3, 3, 4, 2, 1));
    _disable();
    group = (ULONG64)_ReadStatusReg(GIC_IGRPEN1);
    _WriteStatusReg(GIC_IGRPEN1, 0);
    __isb(_ARM64_BARRIER_SY);
    v = READ_REGISTER_ULONG(waker);
    WRITE_REGISTER_ULONG(waker, v | 2u);
    ok = gic_wait(waker, 4u);
    WRITE_REGISTER_ULONG(waker, v & ~2u);
    ok = gic_wait(waker, 0u) && ok;
    _WriteStatusReg(GIC_IGRPEN1, (__int64)group);
    __isb(_ARM64_BARRIER_SY);
    _WriteStatusReg(ARM64_SYSREG(3, 3, 4, 2, 1), (__int64)daif);
    InterlockedIncrement64(&gic_done);
    if (!ok)
        InterlockedIncrement64(&gic_late);
}
#endif

VOID lpi_init(ULONG processors)
{
#if defined(PEP_TARGET_8635)
    gic_map(processors);
#endif
    if (processors && processors <= LPI_PROCESSORS &&
        registry_query_u_long(L"CpuIdleEnable", PEP_CPU_DEFAULT_ENABLE) == 1u) {
        processor_count = processors;
        KeInitializeMutex(&configuration_lock, 0);
        InterlockedExchange(&enabled, 1);
    }
}

NTSTATUS lpi_firmware_init(WDFDEVICE device)
{
    NTSTATUS status;
    if (!lpi_ready())
        return STATUS_SUCCESS;
    if (!device || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    InterlockedExchange(&firmware_ready, 0);
    if (!hw_backend_ready())
        return STATUS_DEVICE_NOT_READY;
    status = acpi_lpi_init(device);
    if (!NT_SUCCESS(status)) {
        TraceEvents(TRACE_LEVEL_WARNING, TRACE_PPM, "lpi: acpi_lpi_init failed status=%08X", status);
        return status;
    }
    InterlockedExchange(&firmware_initialized, 1);
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_PPM, "lpi: firmware initialization acknowledged");
    status = hw_backend_win_sleep_bind(device);
    if (NT_SUCCESS(status))
        InterlockedExchange(&firmware_ready, 1);
    else
        TraceEvents(TRACE_LEVEL_WARNING, TRACE_PPM, "lpi: sleep bind failed status=%08X", status);
    return status;
}

VOID lpi_firmware_resume(WDFDEVICE device)
{
    if (InterlockedCompareExchange(&firmware_initialized, 0, 0)) {
        NTSTATUS status = lpi_firmware_init(device);
        if (!NT_SUCCESS(status))
            TraceEvents(TRACE_LEVEL_WARNING, TRACE_PPM,
                        "lpi: D0 initialization failed status=%08X", status);
    }
}

static BOOLEAN read_enter(VOID)
{
    LONG64 value = InterlockedCompareExchange64(&sessions, 0, 0);
    for (;;) {
        if (value < 0 || (value >> 32) >= 0x10000)
            return FALSE;
        LONG64 prior = InterlockedCompareExchange64(&sessions, value + LPI_READER, value);
        if (prior == value)
            return TRUE;
        value = prior;
    }
}

static VOID read_leave(VOID)
{
    InterlockedAdd64(&sessions, -LPI_READER);
}

static VOID release_states(ULONG mask)
{
    InterlockedAnd64(&sessions, ~(LONG64)mask);
}

static BOOLEAN configure_begin(VOID)
{
    (VOID) KeWaitForSingleObject(&configuration_lock, Executive, KernelMode, FALSE, NULL);
    if (InterlockedCompareExchange64(&sessions, LPI_CONFIG, 0) == 0)
        return TRUE;
    (VOID) KeReleaseMutex(&configuration_lock, FALSE);
    return FALSE;
}

static VOID configure_end(VOID)
{
    InterlockedExchange64(&sessions, 0);
    (VOID) KeReleaseMutex(&configuration_lock, FALSE);
}

/* The ACPI dependency options retain OS state indices, including empty menus. */
static BOOLEAN coverage(lpi_catalog_t* data, ULONG index, ULONG visiting, ULONG* done)
{
    lpi_state_t* state = &data->states[index];
    ULONG bit = 1u << index;
    if (*done & bit)
        return TRUE;
    if (visiting & bit)
        return FALSE;
    for (ULONG i = 0u; i < state->dependencies; ++i) {
        const lpi_dependency_t* dep = &state->dependency[i];
        if (dep->processor != MAXULONG) {
            state->processors |= (ULONGLONG)1 << dep->processor;
            continue;
        }
        for (ULONG j = 0u; j < data->count; ++j) {
            if (!(dep->options & (1u << j)))
                continue;
            if (!coverage(data, j, visiting | bit, done))
                return FALSE;
            state->processors |= data->states[j].processors;
        }
    }
    *done |= bit;
    return TRUE;
}

static BOOLEAN processor_description(ULONG cpu, PPEP_PPM_LPI_PROCESSOR_STATES data)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || cpu >= processor_count ||
        !data->Count || data->Count > LPI_STATES || !configure_begin()) {
        TraceEvents(TRACE_LEVEL_WARNING, TRACE_PPM, "lpi: processor %lu states=%lu rejected", cpu,
                    data->Count);
        return FALSE;
    }
    /* Windows owns the entry registers, architectural flags and context restoration. */
    processor_states[cpu] = data->Count;
    configure_end();
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_PPM, "lpi: processor %lu states=%lu accepted", cpu,
                data->Count);
    return TRUE;
}

static BOOLEAN coordinated_description(PPEP_PPM_LPI_COORDINATED_STATES data)
{
    lpi_catalog_t* next;
    lpi_catalog_t* previous;
    ULONG done = 0u;
    BOOLEAN valid = FALSE;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || data->Count > LPI_STATES)
        return FALSE;
    next = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*next), POOL_TAG);
    if (!next)
        return FALSE;
    if (!configure_begin()) {
        ExFreePool(next);
        return FALSE;
    }
    next->count = data->Count;
    for (ULONG i = 0u; i < next->count; ++i) {
        PPEP_PPM_COORDINATED_LPI_STATE source = &data->LpiStates[i];
        lpi_state_t* state = &next->states[i];
        if (source->DependencyCount > LPI_PROCESSORS ||
            (source->DependencyCount && !source->Dependencies))
            goto done;
        state->enabled = source->Flags.Enabled != 0u;
        state->dependencies = source->DependencyCount;
        for (ULONG j = 0u; j < source->DependencyCount; ++j) {
            PPEP_PPM_LPI_COORDINATED_DEPENDENCY input = &source->Dependencies[j];
            lpi_dependency_t* dep = &state->dependency[j];
            dep->processor = input->TargetProcessor
                                 ? cpu_device_dependency(input->TargetProcessor)
                                 : MAXULONG;
            if ((input->TargetProcessor && dep->processor >= processor_count) ||
                input->OptionCount > LPI_STATES || (input->OptionCount && !input->Options))
                goto done;
            ULONG count = input->TargetProcessor ? processor_states[dep->processor] : next->count;
            for (ULONG k = 0u; k < input->OptionCount; ++k) {
                ULONG option = input->Options[k];
                if (option >= count || (dep->options & (1u << option)))
                    goto done;
                dep->options |= 1u << option;
            }
        }
    }
    for (ULONG i = 0u; i < next->count; ++i) {
        if (!coverage(next, i, 0u, &done))
            goto done;
        ULONGLONG all = MAXULONGLONG >> (64u - processor_count);
        next->states[i].platform = next->states[i].processors == all;
    }
    previous = catalog;
    catalog = next;
    next = previous;
    valid = TRUE;
done:
    configure_end();
    if (next)
        ExFreePool(next);
    TraceEvents(valid ? TRACE_LEVEL_INFORMATION : TRACE_LEVEL_WARNING, TRACE_PPM,
                "lpi: coordinated description states=%lu accepted=%u", data->Count, valid);
    return valid;
}

/* r49 observation counters: how often Windows announces an LPI entry and with how many coordinated
 * states. Traced every 65536 announcements; cheap enough for the idle path. */
static volatile LONG64 pre_total;
static volatile LONG64 pre_coordinated;
static volatile LONG64 pre_platform_mask_hits[4];

static VOID observe_pre_execute(PPEP_PPM_LPI_PRE_EXECUTE request)
{
    LONG64 n = InterlockedIncrement64(&pre_total);
    if (request->CoordinatedStateCount) {
        InterlockedIncrement64(&pre_coordinated);
        if (request->CoordinatedStates && request->CoordinatedStates[0] < 4u)
            InterlockedIncrement64(&pre_platform_mask_hits[request->CoordinatedStates[0]]);
    }
#if defined(PEP_TARGET_8635)
    if (n <= 4 || !(n & 0xFF))
        TraceEvents(TRACE_LEVEL_WARNING, TRACE_PPM, "lpi: %I64d shared entries, signed off and on %I64d times, %I64d of them late, %I64d empty ends", n, gic_done, gic_late, gic_empty);
#endif
    if (n <= 4 || !(n & 0xFFFF))
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_PPM,
                    "lpi: pre-execute total=%I64d coordinated=%I64d first=[%I64d %I64d %I64d] "
                    "rejected=%ld", n, pre_coordinated, pre_platform_mask_hits[0],
                    pre_platform_mask_hits[1], pre_platform_mask_hits[2], rejected_entries);
}

static NTSTATUS prepare(PPEP_PPM_LPI_PRE_EXECUTE request)
{
    observe_pre_execute(request);
    /* One core going to sleep alone: Windows and the firmware do all of it, no shared resource is
     * involved. Such an entry must not depend on the list of coordinated states, which does not exist
     * while the firmware tables describe core states only. */
    if (!request->CoordinatedStateCount)
        return lpi_ready() ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
    ULONG mask = 0u;
    ULONG root = MAXULONG;
    LONG64 value;
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    BOOLEAN fenced = FALSE;
    uint64_t serial = 0u;
    if (!read_enter())
        return STATUS_DEVICE_BUSY;
    if (!InterlockedCompareExchange(&enabled, 0, 0)) {
        status = STATUS_DEVICE_NOT_READY;
        goto done;
    }
    if (!catalog || request->CoordinatedStateCount > catalog->count ||
        (request->CoordinatedStateCount && !request->CoordinatedStates))
        goto done;
    for (ULONG i = 0u; i < request->CoordinatedStateCount; ++i) {
        ULONG index = request->CoordinatedStates[i];
        if (index >= catalog->count || !catalog->states[index].enabled ||
            (mask & (1u << index)))
            goto done;
        mask |= 1u << index;
        if (catalog->states[index].platform) {
            if (root != MAXULONG)
                goto done;
            root = index;
        }
    }
    if (root != MAXULONG && !InterlockedCompareExchange(&firmware_ready, 0, 0)) {
        status = STATUS_DEVICE_NOT_READY;
        goto done;
    }
    value = InterlockedCompareExchange64(&sessions, 0, 0);
    for (;;) {
        if ((ULONG)value & mask) {
            status = STATUS_DEVICE_BUSY;
            goto done;
        }
        LONG64 prior = InterlockedCompareExchange64(&sessions, value | mask, value);
        if (prior == value)
            break;
        value = prior;
    }
    if (root != MAXULONG) {
        if (InterlockedCompareExchange(&io_users, LPI_IO_CLOSED, 0) != 0) {
            status = STATUS_DEVICE_BUSY;
            goto rollback;
        }
        fenced = TRUE;
        if (!hw_backend_idle_begin(&serial) || !hw_backend_win_idle_quiescent() ||
            !molokai_transport_idle_begin()) {
            status = STATUS_DEVICE_BUSY;
            goto rollback;
        }
#if defined(PEP_TARGET_8635)
        hw_backend_win_sleep_level(root > 0u); /* the firmware's shared levels: L3Cluster.D4, then Chip.E3 and Chip.F1, if it has them */
#endif
        if (!hw_backend_win_sleep_enter()) {
            molokai_transport_idle_end();
            status = STATUS_DEVICE_BUSY;
            goto rollback;
        }
    }
    for (ULONG i = 0u; i < catalog->count; ++i) {
        if (!(mask & (1u << i)))
            continue;
        lpi_state_t* state = &catalog->states[i];
        state->start = KeQueryInterruptTime();
        state->owns_io = i == root;
        state->backend_serial = state->owns_io ? serial : 0u;
        ++state->requests;
        InterlockedExchange(&state->phase, 1);
    }
#if defined(PEP_TARGET_8635)
    gic_sign_off_and_on();
#endif
    status = STATUS_SUCCESS;
    goto done;
rollback:
    if (serial && !hw_backend_idle_end(serial))
        InterlockedExchange(&enabled, 0);
    if (fenced)
        InterlockedExchange(&io_users, 0);
    release_states(mask);
done:
    if (!NT_SUCCESS(status)) {
        LONG n = InterlockedIncrement(&rejected_entries);
        if (n <= 16)
            TraceEvents(TRACE_LEVEL_WARNING, TRACE_PPM,
                        "lpi: entry #%ld rejected status=%08X count=%lu mask=%lX root=%lX", n, status,
                        request->CoordinatedStateCount, mask, root);
    }
    read_leave();
    return status;
}

static VOID complete(PPEP_PPM_LPI_COMPLETE request)
{
    BOOLEAN ended = FALSE;
    if (!request->CoordinatedStateCount)
        return; /* one core alone: prepare() took nothing */
    if (!read_enter())
        return;
    if (!catalog || request->CoordinatedStateCount > catalog->count ||
        (request->CoordinatedStateCount && !request->CoordinatedStates)) {
        InterlockedIncrement(&ignored_completions);
        goto done;
    }
    for (ULONG i = 0u; i < request->CoordinatedStateCount; ++i) {
        ULONG index = request->CoordinatedStates[i];
        if (index >= catalog->count) {
            InterlockedIncrement(&ignored_completions);
            continue;
        }
        lpi_state_t* state = &catalog->states[index];
        if (InterlockedCompareExchange(&state->phase, 2, 1) != 1) {
            /* Completions after a declined entry have no active resource lease. */
            InterlockedIncrement(&ignored_completions);
            continue;
        }
        if (state->owns_io) {
            ended = TRUE;
            BOOLEAN restored = hw_backend_win_sleep_exit();
            BOOLEAN quiescent = hw_backend_win_idle_quiescent();
            BOOLEAN reopened = hw_backend_idle_end(state->backend_serial) != 0;
            molokai_transport_idle_end();
            if (!restored || !quiescent || !reopened) {
                InterlockedIncrement(&resume_failures);
                InterlockedExchange(&enabled, 0);
            }
            state->backend_serial = 0u;
            state->owns_io = FALSE;
            InterlockedExchange(&io_users, 0);
        }
        /* This measures the callback interval, not hardware DRIPS residency. */
        state->elapsed += KeQueryInterruptTime() - state->start;
        InterlockedExchange(&state->phase, 0);
        release_states(1u << index);
    }
done:
    read_leave();
#if defined(PEP_TARGET_8635)
    if (ended && ((ULONG)_ReadStatusReg(GIC_HPPIR1) & 0xFFFFFFu) == GIC_NOTHING) {
        InterlockedIncrement64(&gic_empty);
        gic_sign_off_and_on();
    }
#else
    UNREFERENCED_PARAMETER(ended);
#endif
}

BOOLEAN lpi_notify(PVOID processor, ULONG notification, PVOID data, BOOLEAN* accepted)
{
    if (!accepted)
        return FALSE;
    *accepted = FALSE;
    switch (notification) {
        case PEP_NOTIFY_PPM_LPI_SUPPORTED:
        case PEP_NOTIFY_PPM_LPI_PROCESSOR_STATES:
        case PEP_NOTIFY_PPM_LPI_COORDINATED_STATES:
        case PEP_NOTIFY_PPM_LPI_PRE_EXECUTE:
        case PEP_NOTIFY_PPM_LPI_COMPLETE:
            break;
        default:
            return FALSE;
    }
    if (data && notification == PEP_NOTIFY_PPM_LPI_PRE_EXECUTE &&
        InterlockedCompareExchange(&advertised, 0, 0) && !lpi_ready()) {
        ((PPEP_PPM_LPI_PRE_EXECUTE)data)->Status = STATUS_DEVICE_NOT_READY;
        *accepted = TRUE;
        return TRUE;
    }
    if (!data || (!InterlockedCompareExchange(&enabled, 0, 0) &&
                  notification != PEP_NOTIFY_PPM_LPI_COMPLETE))
        return TRUE;
    switch (notification) {
        case PEP_NOTIFY_PPM_LPI_SUPPORTED:
            ((PPEP_PPM_LPI_SUPPORTED)data)->OverrideLpiStates = FALSE;
            InterlockedExchange(&advertised, 1);
            *accepted = TRUE;
            break;
        case PEP_NOTIFY_PPM_LPI_PROCESSOR_STATES:
            *accepted = processor_description(cpu_device_index(processor), data);
            break;
        case PEP_NOTIFY_PPM_LPI_COORDINATED_STATES:
            *accepted = coordinated_description(data);
            break;
        case PEP_NOTIFY_PPM_LPI_PRE_EXECUTE:
            ((PPEP_PPM_LPI_PRE_EXECUTE)data)->Status = prepare(data);
            *accepted = TRUE;
            break;
        case PEP_NOTIFY_PPM_LPI_COMPLETE:
            complete(data);
            *accepted = TRUE;
            break;
    }
    return TRUE;
}

VOID lpi_stop(VOID)
{
    InterlockedExchange(&enabled, 0);
    InterlockedExchange(&firmware_ready, 0);
    InterlockedExchange(&firmware_initialized, 0);
    /* Active firmware transitions retain their resident catalog until completion. */
    if (InterlockedCompareExchange64(&sessions, LPI_CONFIG, 0) == 0) {
        lpi_catalog_t* previous = catalog;
        catalog = NULL;
        if (previous)
            ExFreePool(previous);
        InterlockedExchange64(&sessions, 0);
    }
}
