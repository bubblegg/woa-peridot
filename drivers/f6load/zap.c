/* f6load, part 2: firmware that only the secure world may start: the protected 3D firmware ("zap") of the graphics chip, number 13, and the
 * firmware of the video unit, number 9 (vpu30_2v.mbn, live.dts video_region@9899c000, 0x800000; msm_video.ko fw_load: the same calls).
 *
 * Same calls in the same order as Linux and this phone's Android (msm_kgsl.ko kgsl_zap_shader_load: qcom_mdt_load, then
 * qcom_scm_pas_auth_and_reset): signed description -> memory area -> copy -> check and start. The secure world checks Xiaomi's
 * signature; a wrong file is refused. Nothing is written permanently. The graphics driver asks when the chip has power.
 * Memory area: live.dts gpu_microcode_region@9899a000, 0x2000, kept free by the phone's firmware. After the check the area belongs
 * to the secure world: it must not be touched until the firmware is stopped again (PAS_SHUTDOWN).
 *
 * Request 0x9C41241C, input 0x21C bytes: GUID, processor number, path of the file (260 characters). Output 8 bytes: handle (not used by the caller).
 * Request 0x9C412408, input 16 bytes: GUID. Stops the firmware. Request 0x9C412410, 4 bytes in and out: asked after loading, only its status counts. */
#include <ntddk.h>
#include <ntstrsafe.h>
#include "f6load.h"

#define SCM_BOOT 0x01u
#define SCM_PIL 0x02u
#define SCM_INFO 0x06u
#define SCM_GPU 0x28u
#define INFO_IS_CALL_AVAIL 0x01u
#define GPU_INIT_REGS 0x01u
#define SET_REMOTE_STATE 0x0Au
#define SCM_MP 0x0Cu
#define MP_VIDEO_VAR 0x08u
#define SIP_CALL(svc, cmd) (0x02000000ull | ((ULONG64)(svc) << 8) | (cmd))
#define PAS_INIT_IMAGE 0x01u
#define PAS_MEM_SETUP 0x02u
#define PAS_AUTH_AND_RESET 0x05u
#define PAS_SHUTDOWN 0x06u
#define PAS_IS_SUPPORTED 0x07u
#define ARGS_VALUES(n) (n)
#define ARGS_ID_BUFFER 0x82u /* two arguments, the second is a buffer that is read and written */

#define SCM_INTERRUPTED 1
#define SCM_EBUSY (-12)

/* What the secure world has to open up in the graphics chip: bit 0 = always, bit 1 = the battery current limiter (BCL). Android asks for exactly
 * these two on this chip (msm_kgsl.ko gen7_scm_gpu_init_cx_regs, features 0x238C6 of gen7_11_0) and leaves the limiter off when the call fails. */
#define GPU_REGS_WANTED 0x3u

#define TAG 'pzLF'

/* regs[0..7] = x0..x7, back: x0..x7 */
VOID scm_smc(_Inout_updates_(8) ULONG64* regs);

typedef struct { ULONG type, offset, vaddr, paddr, filesz, memsz, flags, align; } phdr_t;

typedef struct {
    ULONG number;
    PCSTR name;
    ULONG64 area;
    ULONG area_size, max_file;
    BOOLEAN running;
    PVOID meta; /* the secure world may still look at it: kept while the firmware runs */
    ULONG meta_len;
} fw_t;
static fw_t g_fw[] = { { ZAP_NUMBER, "3D firmware", 0x9899A000ull, 0x2000u, 0x10000u, FALSE, NULL, 0 },
                       { VIDEO_NUMBER, "video firmware", 0x9899C000ull, 0x800000u, 0x400000u, FALSE, NULL, 0 } };
static KEVENT g_lock; /* one request at a time, at passive level */

static fw_t* fw_of(ULONG number)
{
    ULONG i;
    for (i = 0; i < RTL_NUMBER_OF(g_fw); ++i) if (g_fw[i].number == number) return &g_fw[i];
    return NULL;
}

VOID zap_init(VOID) { KeInitializeEvent(&g_lock, SynchronizationEvent, TRUE); }

static VOID lock(VOID)
{
    KeEnterCriticalRegion();
    (VOID)KeWaitForSingleObject(&g_lock, Executive, KernelMode, FALSE, NULL);
}

static VOID unlock(VOID)
{
    (VOID)KeSetEvent(&g_lock, IO_NO_INCREMENT, FALSE);
    KeLeaveCriticalRegion();
}

/* One call into the secure world, 64-bit convention, interruptible as in Linux (__scm_smc_call). Returns x0, *result = x1. */
static LONG64 scm(ULONG svc, ULONG cmd, ULONG info, ULONG64 a, ULONG64 b, ULONG64 c, ULONG64 d4, ULONG64* result)
{
    ULONG64 r[8];
    ULONG busy, again;
    *result = 0;
    for (busy = 0; ; ++busy) {
        LARGE_INTEGER d;
        ULONG64 id = 0x42000000ull | (svc << 8) | cmd, session = 0;
        for (again = 0; again < 100000; ++again) {
            r[0] = id; r[1] = info; r[2] = a; r[3] = b; r[4] = c; r[5] = d4; r[6] = session; r[7] = 0;
            scm_smc(r);
            if ((LONG64)r[0] != SCM_INTERRUPTED) break;
            id = r[0]; /* go on with the interrupted call */
            session = r[6];
        }
        if ((LONG)r[0] != SCM_EBUSY || busy >= 20) break;
        d.QuadPart = -300000; /* 30 ms */
        KeDelayExecutionThread(KernelMode, FALSE, &d);
    }
    *result = r[1];
    return (LONG64)r[0];
}

static NTSTATUS read_file(PCWSTR path, ULONG most, PUCHAR* data, ULONG* len)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    FILE_STANDARD_INFORMATION info;
    LARGE_INTEGER at = { 0 };
    HANDLE h;
    NTSTATUS st;
    *data = NULL;
    RtlInitUnicodeString(&name, path);
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, 0, FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    st = ZwQueryInformationFile(h, &io, &info, sizeof(info), FileStandardInformation);
    if (NT_SUCCESS(st) && (info.EndOfFile.QuadPart < 0x100 || info.EndOfFile.QuadPart > most)) st = STATUS_INVALID_IMAGE_FORMAT;
    if (NT_SUCCESS(st)) {
        *len = info.EndOfFile.LowPart;
        *data = ExAllocatePool2(POOL_FLAG_NON_PAGED, *len, TAG);
        st = *data ? ZwReadFile(h, NULL, NULL, NULL, &io, *data, *len, &at, NULL) : STATUS_INSUFFICIENT_RESOURCES;
        if (NT_SUCCESS(st) && io.Information != *len) st = STATUS_END_OF_FILE;
    }
    ZwClose(h);
    if (!NT_SUCCESS(st) && *data) { ExFreePoolWithTag(*data, TAG); *data = NULL; }
    return st;
}

static VOID free_meta(fw_t* w)
{
    if (w->meta) MmFreeContiguousMemorySpecifyCache(w->meta, w->meta_len, MmNonCached);
    w->meta = NULL;
}

static NTSTATUS stop_locked(fw_t* w)
{
    ULONG64 res;
    LONG64 st;
    if (!w->running) return STATUS_SUCCESS;
    st = scm(SCM_PIL, PAS_SHUTDOWN, ARGS_VALUES(1), w->number, 0, 0, 0, &res);
    say("%s: stop %lld, %llu", w->name, st, res);
    if (st || res) return STATUS_UNSUCCESSFUL; /* still running as far as the secure world is concerned */
    w->running = FALSE;
    free_meta(w);
    return STATUS_SUCCESS;
}

NTSTATUS zap_stop(ULONG number)
{
    fw_t* w = fw_of(number);
    NTSTATUS st;
    if (!w) return STATUS_NOT_SUPPORTED;
    lock();
    st = stop_locked(w);
    unlock();
    return st;
}

/* The graphics driver switches the current limiter on at every start of the chip once the protected firmware is loaded (f6gfx 4a3e28). Without this
 * call the limiter never answers: the chip's own controller stops in PwrLimitsExitIdleState and no wake-up works. The chip has power here. */
static VOID open_registers(VOID)
{
    ULONG64 known, res;
    LONG64 r = scm(SCM_INFO, INFO_IS_CALL_AVAIL, ARGS_VALUES(1), SIP_CALL(SCM_GPU, GPU_INIT_REGS), 0, 0, 0, &known);
    if (r || !known) { say("graphics chip: the secure world does not know the register call: %lld, %llu", r, known); return; }
    r = scm(SCM_GPU, GPU_INIT_REGS, ARGS_VALUES(1), GPU_REGS_WANTED, 0, 0, 0, &res);
    say("graphics chip: registers and current limiter opened (%X): %lld, %llu%s", GPU_REGS_WANTED, r, res, r ? ", FAILED" : "");
}

static NTSTATUS load_locked(fw_t* w, PCWSTR path)
{
    PUCHAR f = NULL, area;
    ULONG len = 0, n, i, hash = 0, low = ~0u, high = 0, size;
    phdr_t* ph;
    PHYSICAL_ADDRESS lo = { 0 }, hi, none = { 0 }, pa;
    ULONG64 res;
    LONG64 r;
    NTSTATUS st = stop_locked(w);
    if (!NT_SUCCESS(st)) return st;
    st = read_file(path, w->max_file, &f, &len);
    if (!NT_SUCCESS(st)) { say("%s: file %ws: %08X", w->name, path, st); return st; }

    /* 32-bit ELF: segment 0 = header (flags type 7), one with the check sums and signature (type 2), the program */
    st = STATUS_INVALID_IMAGE_FORMAT;
    if (*(ULONG*)f != 0x464C457Fu || f[4] != 1 || *(USHORT*)(f + 42) != sizeof(phdr_t)) goto out;
    n = *(USHORT*)(f + 44);
    if (n < 2 || n > 32 || len < n * sizeof(phdr_t) || *(ULONG*)(f + 28) > len - n * sizeof(phdr_t)) goto out;
    ph = (phdr_t*)(f + *(ULONG*)(f + 28));
    for (i = 0; i < n; ++i) {
        if (ph[i].offset > len || ph[i].filesz > len - ph[i].offset || (ph[i].type == 1 && ph[i].filesz > ph[i].memsz)) goto out;
        if (i && ((ph[i].flags >> 24) & 7) == 2) { if (hash) goto out; hash = i; continue; }
        if (ph[i].type != 1 || !ph[i].memsz) continue;
        if (ph[i].paddr > 0x10000000 || ph[i].memsz > w->area_size || !(ph[i].flags & (1u << 27))) goto out; /* must be movable */
        low = min(low, ph[i].paddr);
        high = max(high, ph[i].paddr + ph[i].memsz);
    }
    if (!hash || high <= low || !ph[0].filesz || ph[0].offset) goto out;
    low &= ~0xFFFu;
    size = (high - low + 0xFFFu) & ~0xFFFu;
    if (size > w->area_size) goto out;

    r = scm(SCM_PIL, PAS_IS_SUPPORTED, ARGS_VALUES(1), w->number, 0, 0, 0, &res);
    say("%s: %u bytes, program %X-%X; number %u known to the secure world: %lld, %llu", w->name, len, low, high, w->number, r, res);
    st = STATUS_NOT_SUPPORTED;
    if (r || !res) goto out;

    /* 1: the signed description = header and check sums behind each other */
    free_meta(w);
    hi.QuadPart = 0xFFFFFFFF;
    w->meta_len = ph[0].filesz + ph[hash].filesz;
    w->meta = MmAllocateContiguousMemorySpecifyCache(w->meta_len, lo, hi, none, MmNonCached);
    st = STATUS_INSUFFICIENT_RESOURCES;
    if (!w->meta) goto out;
    RtlCopyMemory(w->meta, f, ph[0].filesz);
    RtlCopyMemory((PUCHAR)w->meta + ph[0].filesz, f + ph[hash].offset, ph[hash].filesz);
    KeMemoryBarrier();
    pa = MmGetPhysicalAddress(w->meta);
    r = scm(SCM_PIL, PAS_INIT_IMAGE, ARGS_ID_BUFFER, w->number, (ULONG64)pa.QuadPart, 0, 0, &res);
    say("%s: description (%u bytes) %lld, %llu", w->name, w->meta_len, r, res);
    st = STATUS_INVALID_IMAGE_HASH;
    if (r || res) goto out;

    /* 2: the area, 3: the program into it */
    r = scm(SCM_PIL, PAS_MEM_SETUP, ARGS_VALUES(3), w->number, w->area, size, 0, &res);
    say("%s: area %llX, %X: %lld, %llu", w->name, w->area, size, r, res);
    st = STATUS_UNSUCCESSFUL;
    if (r || res) goto out;
    pa.QuadPart = (LONGLONG)w->area;
    area = MmMapIoSpaceEx(pa, size, PAGE_READWRITE | PAGE_NOCACHE);
    if (!area) { st = STATUS_INSUFFICIENT_RESOURCES; goto out; }
    for (i = 0; i < size; i += 4) WRITE_REGISTER_ULONG((ULONG*)(area + i), 0);
    for (i = 0; i < n; ++i) {
        ULONG k;
        if (i == hash || ph[i].type != 1) continue;
        for (k = 0; k < ph[i].filesz; k += 4) { /* whole words: device memory */
            ULONG word = 0;
            RtlCopyMemory(&word, f + ph[i].offset + k, min(4u, ph[i].filesz - k));
            WRITE_REGISTER_ULONG((ULONG*)(area + ph[i].paddr - low + k), word);
        }
    }
    KeMemoryBarrier();
    MmUnmapIoSpace(area, size);

    /* 4: check the signature and start */
    r = scm(SCM_PIL, PAS_AUTH_AND_RESET, ARGS_VALUES(1), w->number, 0, 0, 0, &res);
    say("%s: checked and started: %lld, %llu", w->name, r, res);
    if (r || res) goto out;
    w->running = TRUE;
    if (w->number == ZAP_NUMBER) open_registers();
    st = STATUS_SUCCESS;
out:
    ExFreePoolWithTag(f, TAG);
    if (!NT_SUCCESS(st) && !w->running) {
        free_meta(w);
        say("%s: NOT loaded, %08X", w->name, st);
    }
    return st;
}

NTSTATUS zap_load(ULONG number, PCWSTR path)
{
    fw_t* w = fw_of(number);
    NTSTATUS st;
    if (!w) return STATUS_NOT_SUPPORTED;
    lock();
    st = load_locked(w, path);
    unlock();
    return st;
}

/* The graphics driver's own two calls for the video unit (f6gfx 5015f0, 501810), same numbers as in Linux: 0200010A = let the video processor sleep or
 * go on (state, number), 02000C08 = which address ranges are protected (start, size, start, size). Nothing else is passed on. */
NTSTATUS video_call(const ULONG64* in, ULONG64* out)
{
    static ULONG told;
    ULONG id = (ULONG)in[0], args;
    ULONG64 res;
    LONG64 r;
    if (id == SIP_CALL(SCM_BOOT, SET_REMOTE_STATE)) { args = 2; if (in[1] > 1 || in[2]) return STATUS_INVALID_PARAMETER; }
    else if (id == SIP_CALL(SCM_MP, MP_VIDEO_VAR)) { args = 4; if ((in[1] | in[2] | in[3] | in[4]) >> 32) return STATUS_INVALID_PARAMETER; }
    else { say("secure call %08X: not passed on", id); return STATUS_NOT_SUPPORTED; }
    r = scm((id >> 8) & 0xFF, id & 0xFF, ARGS_VALUES(args), in[1], in[2], args > 2 ? in[3] : 0, args > 2 ? in[4] : 0, &res);
    if (r || told < 6) { ++told; say("video: secure call %08X (%llX %llX %llX %llX): %lld, %llu", id, in[1], in[2], in[3], in[4], r, res); }
    out[0] = r == 0;   /* the driver wants 1 here and a result without the top bit there */
    out[1] = r ? (ULONG64)r : res;
    out[2] = out[3] = 0;
    return STATUS_SUCCESS;
}
