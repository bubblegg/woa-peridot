/* f6load, part 3: hands the graphics driver its parts of the shared cache (LLCC), in place of Qualcomm's driver for it.
 *
 * The graphics driver waits for a device with the interface SYSCACHE_DEVICE, opens it and asks for SYSCACHE_FUNCTIONS (IRP_MN_QUERY_INTERFACE,
 * 0x40 bytes, version 0; qcdxkm8380 458728, 458380). It uses three functions: which part belongs to a use (43b360), switch on, switch off (43b540).
 * Uses as in Qualcomm's code (4870f8): 7 = the graphics chip's data, 6 = its page tables.
 *
 * The parts and their sizes were set up at the start by our firmware (F6AdspDxe CacheSetup) with the table of this phone's Android
 * (llcc-qcom.ko, cliffs_data): 9 = graphics, 0xC80 KB; 11 = graphics page tables, 0x100 KB. Here they are only switched on and off, with the
 * register sequence of Android's llcc_update_act_ctrl. The driver itself writes the part's number into the graphics chip, as Android's gen7_start does.
 *
 * The graphics driver switches both parts on when the chip starts working and off when it rests, often several times in a few seconds:
 * logged are only the first time and failures.
 *
 * After hibernation the firmware has set the cache up anew with these parts off: cache_wake switches them on again when they were on. */
#include <ntddk.h>
#include <wdf.h>
#include "f6load.h"

#define CACHE_ALL 0x25800000ull     /* all banks at once */
#define CACHE_INFO 0x2503400Cull    /* bits 28-31: number of banks */
#define NOTE 0xD4B000E0ull          /* record of our firmware */
#define NOTE_MAGIC 0x43434C4Cul     /* "LLCC" */
#define NOTE_THROUGH 3ul
#define BANKS 4ul

#define CTRL 0x0                    /* bit 0: take over, bit 1: switch on, bit 2: switch off */
#define STATUS 0x4                  /* bit 4: taken over, bit 1: still off, bit 0: still on */
#define CLEAR 0x8
#define TAKEN 0x10ul
#define WAIT_US 100000              /* as in Android */

/* {48192C45-CCE1-4A40-864A-CBC9F78E10D8} and {1643D540-05DC-46A9-AC5C-FCB5900E0AD8} */
static const GUID SYSCACHE_DEVICE = { 0x48192c45, 0xcce1, 0x4a40, { 0x86, 0x4a, 0xcb, 0xc9, 0xf7, 0x8e, 0x10, 0xd8 } };
static const GUID SYSCACHE_FUNCTIONS = { 0x1643d540, 0x05dc, 0x46a9, { 0xac, 0x5c, 0xfc, 0xb5, 0x90, 0x0e, 0x0a, 0xd8 } };

typedef struct { ULONG use, size, part; } part_info_t;
typedef struct {
    INTERFACE head;
    NTSTATUS (*unknown)(PVOID ctx);                       /* the graphics driver never calls it */
    NTSTATUS (*info)(PVOID ctx, part_info_t* p);
    NTSTATUS (*on)(PVOID ctx, ULONG use);
    NTSTATUS (*off)(PVOID ctx, ULONG use);
} functions_t;
C_ASSERT(sizeof(functions_t) == 0x40);
C_ASSERT(FIELD_OFFSET(functions_t, info) == 0x28);

typedef struct { ULONG use, part, size_kb; volatile UCHAR* regs; BOOLEAN on, told; } part_t;
static part_t parts[] = { { 7, 9, 0xC80, NULL, FALSE, FALSE }, { 6, 11, 0x100, NULL, FALSE, FALSE } };
static FAST_MUTEX lock;

static part_t* find(ULONG use)
{
    ULONG i;
    for (i = 0; i < RTL_NUMBER_OF(parts); i++) if (parts[i].use == use) return parts[i].regs ? &parts[i] : NULL;
    return NULL;
}

static BOOLEAN wait_for(const part_t* p, ULONG mask, ULONG want, ULONG* last)
{
    ULONG us;
    for (us = 0;; us += 2) {
        *last = READ_REGISTER_ULONG((volatile ULONG*)(p->regs + STATUS));
        if ((*last & mask) == want) return TRUE;
        if (us >= WAIT_US) return FALSE;
        KeStallExecutionProcessor(2);
    }
}

/* lock held */
static NTSTATUS turn(part_t* p, BOOLEAN on)
{
    ULONG s = 0, op = on ? 2ul : 4ul;
    BOOLEAN ok;
    WRITE_REGISTER_ULONG((volatile ULONG*)(p->regs + CTRL), op | 1ul);
    WRITE_REGISTER_ULONG((volatile ULONG*)(p->regs + CTRL), op);
    ok = wait_for(p, TAKEN, TAKEN, &s);
    if (ok) {
        ok = wait_for(p, on ? 2ul : 1ul, 0, &s);
        WRITE_REGISTER_ULONG((volatile ULONG*)(p->regs + CLEAR), 1);
    }
    if (ok) p->on = on;
    return ok ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
}

static NTSTATUS change(ULONG use, BOOLEAN on)
{
    part_t* p = find(use);
    NTSTATUS st = STATUS_SUCCESS;
    BOOLEAN tell;
    if (!p) return STATUS_NOT_SUPPORTED;
    ExAcquireFastMutex(&lock);
    if (p->on != on) st = turn(p, on);
    tell = !p->told || !NT_SUCCESS(st);
    p->told = TRUE;
    ExReleaseFastMutex(&lock);
    if (tell) say("shared cache: part %u switched %s, %08X", p->part, on ? "on" : "off", st);
    return st;
}

static NTSTATUS fn_unknown(PVOID ctx) { UNREFERENCED_PARAMETER(ctx); return STATUS_NOT_SUPPORTED; }
static NTSTATUS fn_on(PVOID ctx, ULONG use) { UNREFERENCED_PARAMETER(ctx); return change(use, TRUE); }
static NTSTATUS fn_off(PVOID ctx, ULONG use) { UNREFERENCED_PARAMETER(ctx); return change(use, FALSE); }
static NTSTATUS fn_info(PVOID ctx, part_info_t* i)
{
    part_t* p = find(i->use);
    UNREFERENCED_PARAMETER(ctx);
    if (!p) { say("shared cache: asked for use %u, there is no part for it", i->use); return STATUS_NOT_SUPPORTED; }
    i->size = p->size_kb;
    i->part = p->part;
    say("shared cache: use %u gets part %u, %u KB", p->use, p->part, p->size_kb);
    return STATUS_SUCCESS;
}

static ULONG peek(ULONG64 pa, ULONG n, _Out_writes_all_(n) ULONG* out)
{
    PHYSICAL_ADDRESS a;
    volatile ULONG* m;
    ULONG i;
    for (i = 0; i < n; i++) out[i] = 0;
    a.QuadPart = (LONGLONG)pa;
    m = MmMapIoSpaceEx(a, n * sizeof(ULONG), PAGE_READONLY | PAGE_NOCACHE);
    if (!m) return 0;
    for (i = 0; i < n; i++) out[i] = READ_REGISTER_ULONG(m + i);
    MmUnmapIoSpace((PVOID)m, n * sizeof(ULONG));
    return n;
}

/* Only when our firmware has divided the cache in this start; otherwise there is no interface and the graphics driver works without it. */
NTSTATUS cache_start(WDFDEVICE dev)
{
    WDF_QUERY_INTERFACE_CONFIG qc;
    functions_t f;
    ULONG note[2], info, i;
    NTSTATUS st;
    ExInitializeFastMutex(&lock);
    if (peek(NOTE, 2, note) != 2 || note[0] != NOTE_MAGIC || note[1] != NOTE_THROUGH) { say("shared cache: not set up by the firmware (%08X %u)", note[0], note[1]); return STATUS_NOT_SUPPORTED; }
    if (peek(CACHE_INFO, 1, &info) != 1 || (info >> 28) != BANKS) { say("shared cache: %08X, not the one of this chip", info); return STATUS_NOT_SUPPORTED; }
    for (i = 0; i < RTL_NUMBER_OF(parts); i++) {
        PHYSICAL_ADDRESS a;
        a.QuadPart = (LONGLONG)(CACHE_ALL + ((ULONG64)parts[i].part << 12));
        parts[i].regs = MmMapIoSpaceEx(a, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
        if (!parts[i].regs) { cache_stop(); return STATUS_INSUFFICIENT_RESOURCES; }
    }
    RtlZeroMemory(&f, sizeof(f));
    f.head.Size = sizeof(f);
    f.head.Version = 0;
    f.head.Context = dev;
    f.head.InterfaceReference = WdfDeviceInterfaceReferenceNoOp;
    f.head.InterfaceDereference = WdfDeviceInterfaceDereferenceNoOp;
    f.unknown = fn_unknown;
    f.info = fn_info;
    f.on = fn_on;
    f.off = fn_off;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&qc, (PINTERFACE)&f, &SYSCACHE_FUNCTIONS, NULL);
    st = WdfDeviceAddQueryInterface(dev, &qc);
    if (NT_SUCCESS(st)) st = WdfDeviceCreateDeviceInterface(dev, &SYSCACHE_DEVICE, NULL);
    say("shared cache: offered to the graphics driver, %08X", st);
    if (!NT_SUCCESS(st)) cache_stop();
    return st;
}

VOID cache_stop(VOID)
{
    ULONG i;
    for (i = 0; i < RTL_NUMBER_OF(parts); i++) {
        if (!parts[i].regs) continue;
        if (parts[i].on) (VOID)change(parts[i].use, FALSE);
        MmUnmapIoSpace((PVOID)parts[i].regs, 0x1000);
        parts[i].regs = NULL;
    }
}

VOID cache_wake(VOID)
{
    ULONG i;
    for (i = 0; i < RTL_NUMBER_OF(parts); i++) {
        NTSTATUS st = STATUS_SUCCESS;
        BOOLEAN was;
        if (!parts[i].regs) continue;
        ExAcquireFastMutex(&lock);
        was = parts[i].on;
        if (was) st = turn(&parts[i], TRUE);
        ExReleaseFastMutex(&lock);
        if (was) say("shared cache: part %u on again after waking, %08X", parts[i].part, st);
    }
}