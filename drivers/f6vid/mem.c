/* f6vid: memory for the video unit. Its two open streams (0x1940 commands and bitstream, 0x1947 pictures) share one address space, as in Linux; the address space is made with
 * Qualcomm's memory unit driver (f6iommu), whose table of functions was read out of it. */
#include "f6vid.h"

/* {36079AE4-78E8-452D-AF50-0CFF78B2F1CA}, {C178BD17-15DC-4145-A907-61327EC6284D} */
static const GUID IMM_DEVICE = { 0x36079ae4, 0x78e8, 0x452d, { 0xaf, 0x50, 0x0c, 0xff, 0x78, 0xb2, 0xf1, 0xca } };
static const GUID IMM_TABLE = { 0xc178bd17, 0x15dc, 0x4145, { 0xa9, 0x07, 0x61, 0x32, 0x7e, 0xc6, 0x28, 0x4d } };
#define FN(d, off, type) (*(type*)((d)->table + (off)))
#define CTX(d) (((PINTERFACE)(d)->table)->Context)
typedef struct { ULONG64 count; struct { UCHAR number; PVOID id; ULONG kind; } e[24]; } streams_t; /* the lower driver only fills half of it */
C_ASSERT(sizeof(streams_t) == 0x248);
typedef ULONG (*newer_t)(void);                                                    /* +180: 1 = the layer above (qciommu) answers, 0 = the unit's driver itself (here) */
typedef NTSTATUS (*list_t)(PVOID ctx, ULONG client, streams_t* out);                /* +30 */
typedef NTSTATUS (*list_newer_t)(PVOID ctx, ULONG client, PVOID cookie, streams_t* out); /* +170 */
typedef NTSTATUS (*on_fault_t)(PVOID ctx, ULONG client, PVOID cb, PVOID cookie);
typedef NTSTATUS (*off_fault_t)(PVOID ctx, ULONG client);
typedef PVOID (*domain_new_t)(ULONG64 base, ULONG64 size, ULONG flags);
typedef PVOID (*map_new_t)(PVOID domain, ULONG64 size, ULONG align, ULONG attributes);
typedef NTSTATUS (*map_t)(PVOID map, PMDL mdl);
typedef NTSTATUS (*handle_t)(PVOID h);
typedef PVOID (*attach_new_t)(PVOID domain, PVOID id, ULONG flags);
typedef ULONG64 (*address_t)(PVOID map);
typedef NTSTATUS (*vote_t)(PVOID ctx, ULONG on, ULONG client);
#define CLIENT_VIDEO 4u
#define BASE 0x25800000ull          /* the only part Android gives the command stream */
#define END 0xE0000000ull
#define ATTR_RW 0x1E0u
#define ATTR_UNCACHED 0x1u
#define ATTR_COHERENT 0x20000u      /* Android: dma-coherent */

static NTSTATUS on_fault(ULONG64 a, ULONG64 b, ULONG64 c, ULONG64 e)
{
    extern dev_t* g_dev;
    dev_t* d = g_dev;
    if (d && InterlockedIncrement(&d->faults) == 1) { d->fault[0] = a; d->fault[1] = b; d->fault[2] = c; d->fault[3] = e; }
    return STATUS_SUCCESS;
}

NTSTATUS mem_start(dev_t* d)
{
    streams_t* s;
    ULONG i;
    NTSTATUS st;
    if (d->domain) return mem_connect(d);
    st = open_interface(d, &IMM_DEVICE, L"#QCOM0C09#0#", &d->imm); /* unit 0; the graphics chip's unit has a name of its own */
    if (!NT_SUCCESS(st)) { say("memory unit driver not found: %08X", st); return st; }
    if (!((PINTERFACE)d->table)->Size) {
        st = WdfIoTargetQueryForInterface(d->imm, &IMM_TABLE, (PINTERFACE)d->table, sizeof(d->table), 2, NULL);
        if (!NT_SUCCESS(st)) { RtlZeroMemory(d->table, sizeof(d->table)); say("memory unit driver, table: %08X", st); return st; }
    }
    s = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*s), TAG);
    if (!s) return STATUS_INSUFFICIENT_RESOURCES;
    d->newer = FN(d, 0x180, newer_t)() != 0;
    st = d->newer ? FN(d, 0x170, list_newer_t)(CTX(d), CLIENT_VIDEO, d, s) : FN(d, 0x30, list_t)(CTX(d), CLIENT_VIDEO, s);
    say("memory unit: %llu video streams, %08X, table of the %s driver", s->count, st, d->newer ? "upper" : "lower");
    if (!NT_SUCCESS(st) || !s->count || s->count > RTL_NUMBER_OF(s->e)) { ExFreePoolWithTag(s, TAG); return NT_SUCCESS(st) ? STATUS_NOT_FOUND : st; }
    (VOID)FN(d, 0x198, vote_t)(CTX(d), 1, CLIENT_VIDEO);
    d->domain = FN(d, 0x50, domain_new_t)(BASE, END - BASE, 0);
    st = d->domain ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
    for (i = 0; NT_SUCCESS(st) && i < s->count; ++i) {
        PVOID a;
        say("  stream %u, kind %X", s->e[i].number, s->e[i].kind);
        if (s->e[i].kind >= 8u || d->attached == RTL_NUMBER_OF(d->attach)) continue; /* 8 and above: the protected ones, not ours */
        a = FN(d, 0xA0, attach_new_t)(d->domain, s->e[i].id, 0);
        if (!a) { st = STATUS_UNSUCCESSFUL; break; }
        d->attach[d->attached++] = a;
    }
    ExFreePoolWithTag(s, TAG);
    if (NT_SUCCESS(st) && !d->attached) st = STATUS_NOT_FOUND;
    for (i = 0; NT_SUCCESS(st) && i < d->attached; ++i) st = FN(d, 0xB0, handle_t)(d->attach[i]);
    d->connected = NT_SUCCESS(st);
    if (NT_SUCCESS(st)) (VOID)FN(d, d->newer ? 0x178 : 0x38, on_fault_t)(CTX(d), CLIENT_VIDEO, (PVOID)on_fault, d);
    (VOID)FN(d, 0x198, vote_t)(CTX(d), 0, CLIENT_VIDEO);
    if (NT_SUCCESS(st)) st = mem_alloc(d, &d->queues, REGION_BYTES, VID_NO_CPU | VID_UNCACHED, FALSE);
    if (NT_SUCCESS(st)) {
        d->qmem = MmMapLockedPagesSpecifyCache(d->queues.mdl, KernelMode, MmWriteCombined, NULL, FALSE, NormalPagePriority | MdlMappingNoExecute);
        if (!d->qmem) st = STATUS_INSUFFICIENT_RESOURCES;
    }
    say("memory unit: %u streams connected, queues at %08X: %08X", d->attached, d->queues.dev, st);
    if (!NT_SUCCESS(st)) mem_stop(d);
    return st;
}

/* Hibernation switches the phone off: the memory unit forgets our streams, and firmware that starts then reaches into nothing, which ends in a hard reset of the phone (2026-12-26).
 * So the streams are taken off before and put back afterwards; the address space with everything in it stays. */
VOID mem_disconnect(dev_t* d)
{
    ULONG i;
    WdfWaitLockAcquire(d->link, NULL);
    if (d->domain && d->connected) {
        (VOID)FN(d, 0x198, vote_t)(CTX(d), 1, CLIENT_VIDEO);
        for (i = d->attached; i--;) (VOID)FN(d, 0xB8, handle_t)(d->attach[i]);
        (VOID)FN(d, 0x198, vote_t)(CTX(d), 0, CLIENT_VIDEO);
        d->connected = FALSE;
        say("memory unit: streams taken off");
    }
    WdfWaitLockRelease(d->link);
}

NTSTATUS mem_connect(dev_t* d)
{
    ULONG i;
    NTSTATUS st = STATUS_SUCCESS;
    WdfWaitLockAcquire(d->link, NULL);
    if (d->domain && !d->connected && d->sleeping) st = STATUS_DEVICE_NOT_READY;
    else if (d->domain && !d->connected) {
        (VOID)FN(d, 0x198, vote_t)(CTX(d), 1, CLIENT_VIDEO);
        for (i = 0; NT_SUCCESS(st) && i < d->attached; ++i) st = FN(d, 0xB0, handle_t)(d->attach[i]);
        if (NT_SUCCESS(st)) d->connected = TRUE;
        else for (; i > 1; --i) (VOID)FN(d, 0xB8, handle_t)(d->attach[i - 2]);
        (VOID)FN(d, 0x198, vote_t)(CTX(d), 0, CLIENT_VIDEO);
        say("memory unit: streams put back: %08X", st);
    }
    WdfWaitLockRelease(d->link);
    return st;
}

VOID mem_stop(dev_t* d)
{
    if (!d->domain) return;
    WdfWaitLockAcquire(d->rx_one, NULL);
    if (d->qmem) { MmUnmapLockedPages(d->qmem, d->queues.mdl); d->qmem = NULL; }
    WdfWaitLockRelease(d->rx_one);
    mem_free(d, &d->queues);
    (VOID)FN(d, 0x198, vote_t)(CTX(d), 1, CLIENT_VIDEO);
    (VOID)FN(d, 0x40, off_fault_t)(CTX(d), CLIENT_VIDEO);
    while (d->attached) {
        PVOID a = d->attach[--d->attached];
        if (d->connected) (VOID)FN(d, 0xB8, handle_t)(a);
        (VOID)FN(d, 0xA8, handle_t)(a);
    }
    d->connected = FALSE;
    (VOID)FN(d, 0x58, handle_t)(d->domain);
    (VOID)FN(d, 0x198, vote_t)(CTX(d), 0, CLIENT_VIDEO);
    d->domain = NULL;
}

NTSTATUS mem_alloc(dev_t* d, buf_t* b, ULONG size, ULONG flags, BOOLEAN user)
{
    PHYSICAL_ADDRESS lo = { 0 }, hi, skip = { 0 };
    ULONG attr = ATTR_RW | ((flags & VID_UNCACHED) ? ATTR_UNCACHED : ATTR_COHERENT);
    MEMORY_CACHING_TYPE cache = (flags & VID_UNCACHED) ? MmWriteCombined : MmCached;
    ULONG64 at;
    NTSTATUS st;
    b->mdl = NULL; b->map = NULL; b->user = NULL; b->dev = 0;
    b->busy = b->dead = FALSE;
    b->size = (size + 0xFFFu) & ~0xFFFu;
    if (!size || b->size < size) return STATUS_INVALID_PARAMETER;
    hi.QuadPart = ~0ull >> 1;
    b->mdl = MmAllocatePagesForMdlEx(lo, hi, skip, b->size, cache, MM_ALLOCATE_FULLY_REQUIRED); /* comes filled with zeros */
    if (!b->mdl) return STATUS_INSUFFICIENT_RESOURCES;
    (VOID)FN(d, 0x198, vote_t)(CTX(d), 1, CLIENT_VIDEO);
    b->map = FN(d, 0x68, map_new_t)(d->domain, b->size, b->size >= 0x100000u ? 10u : 2u, attr); /* 1 KB << n: a megabyte or a page */
    st = b->map ? FN(d, 0x90, map_t)(b->map, b->mdl) : STATUS_INSUFFICIENT_RESOURCES;
    if (NT_SUCCESS(st)) {
        at = FN(d, 0xC0, address_t)(b->map);
        if (at < BASE || at >= END || (at & 0xFFF)) { say("memory unit: strange address %llX", at); st = STATUS_UNSUCCESSFUL; (VOID)FN(d, 0x98, handle_t)(b->map); }
        else b->dev = (ULONG)at;
    }
    if (!NT_SUCCESS(st) && b->map) { (VOID)FN(d, 0x78, handle_t)(b->map); b->map = NULL; }
    (VOID)FN(d, 0x198, vote_t)(CTX(d), 0, CLIENT_VIDEO);
    if (NT_SUCCESS(st) && user) {
        __try {
            b->user = MmMapLockedPagesSpecifyCache(b->mdl, UserMode, cache, NULL, FALSE, NormalPagePriority | MdlMappingNoExecute);
        } __except (EXCEPTION_EXECUTE_HANDLER) { b->user = NULL; }
        if (!b->user) st = STATUS_INSUFFICIENT_RESOURCES;
    }
    if (!NT_SUCCESS(st)) mem_free(d, b);
    return st;
}

VOID mem_user_unmap(buf_t* b, PEPROCESS owner)
{
    KAPC_STATE apc;
    BOOLEAN other = PsGetCurrentProcess() != owner;
    if (!b->user) return;
    if (other) KeStackAttachProcess(owner, &apc);
    MmUnmapLockedPages(b->user, b->mdl);
    if (other) KeUnstackDetachProcess(&apc);
    b->user = NULL;
}

VOID mem_free(dev_t* d, buf_t* b)
{
    if (b->map && d->domain) { /* without the address space its parts are gone too */
        (VOID)mem_connect(d); /* after waking up a program may give back its old buffers before anybody starts the unit */
        (VOID)FN(d, 0x198, vote_t)(CTX(d), 1, CLIENT_VIDEO);
        (VOID)FN(d, 0x98, handle_t)(b->map);
        (VOID)FN(d, 0x78, handle_t)(b->map);
        (VOID)FN(d, 0x198, vote_t)(CTX(d), 0, CLIENT_VIDEO);
    }
    b->map = NULL;
    if (b->user) { say("buffer %u still visible to the program", b->id); return; } /* rather lose it than leave a hole */
    if (b->mdl) { MmFreePagesFromMdl(b->mdl); ExFreePool(b->mdl); b->mdl = NULL; }
    b->dev = 0;
}