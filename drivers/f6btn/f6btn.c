/* f6btn: power and volume buttons of the Poco F6 (peridot, SM8635) as a HID device.
 *
 * Lower filter below mshidkmdf on ROOT\F6WA0003 (or ACPI\F6WA0003). The buttons are wired to the power chips (live.dtb):
 *   power        pmk8550 (SID 0) pon_hlos 0x1300, status 0x10 bit7 = pressed
 *   volume down  the same block, "resin", bit6 = pressed
 *   volume up    pmxr2230 (SID 1) gpio6 0x8D00, status 0x08 bit0 = 0 when pressed (pull-up)
 * As ACPI\F6WA0003 the driver has the interrupt line of the SPMI arbiter (GSIV 513: PDC pin 1 = SPI 481, live.dtb spmi@c42d000
 * "periph_irq"). The three button interrupts are set up as Linux does it (spmi-pmic-arb.c: both edges, latched), and the thread
 * waits without any timer until one fires. That is what lets a button wake the phone: in its deep standby Windows holds
 * timers back, and version 1.0.0.2, which looked every 20 ms, noticed nothing (2026-12-24). While a button is down, and until
 * it has been up for three looks, the thread reads the state every 18 ms.
 * As ROOT\F6WA0003 (firmware without the ACPI entry) there is no line and the thread looks all the time, as before.
 * Only the two channels of the buttons are touched: reading that of another one (592) stops the phone with bug check 0x124.
 * Volume is reported as consumer control, power as system control, so Windows does not take the phone for one with a keyboard.
 *
 * Log: C:\f6dev\logs\f6btn.log
 */
#include <ntddk.h>
#include <wdf.h>
#include <hidport.h>
#include <ntstrsafe.h>
#include "../common/pmic_bus.h"

NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(HANDLE h, BOOLEAN alertable, PLARGE_INTEGER timeout); /* ntifs.h only */

#define SPMI_CORE_PHYS 0x0C400000ull
#define SPMI_CORE_LEN 0x3000u
#define SPMI_OBS_PHYS 0x0C440000ull /* EE 0, 0x20 per APID, read only */
#define SPMI_OBS_LEN 0x8000u
#define SPMI_CNFG_PHYS 0x0C42D000ull /* owner of each channel, bits 0-2; 0 = us */
#define SPMI_CNFG_LEN 0x1000u
#define SPMI_CHN_PHYS 0x0C500000ull /* 0x1000 per APID: commands (0), status (8), data (0x10), interrupts (0x100 on, 0x104 status, 0x108 clear) */
#define CHN_ACC_ENABLE 0x100u
#define CHN_IRQ_STATUS 0x104u
#define CHN_IRQ_CLEAR 0x108u
/* registers of every block in the power chips */
#define INT_SET_TYPE 0x11u /* 11 edge, 12 rising, 13 falling: one after the other */
#define INT_LATCHED_CLR 0x14u
#define INT_EN_SET 0x15u
#define INT_EN_CLR 0x16u
#define INT_LATCHED_STS 0x18u
#define PON_BITS 0xC0u /* 7 power, 6 volume down */
#define UP_BITS 0x01u
#define STRAY_MAX 2000 /* interrupts in a row that are not ours */
#define PPID_PON 0x013u
#define PPID_VOLUP 0x18Du
#define NO_CHANNEL 0xFFFFFFFFu

#define BTN_POWER 1u
#define BTN_UP 2u
#define BTN_DOWN 4u

#define RID_VOLUME 1
#define RID_POWER 2
static const UCHAR g_report_desc[] = {
    0x05,0x0C, 0x09,0x01, 0xA1,0x01, 0x85,RID_VOLUME, /* consumer control: volume up, volume down */
    0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x02, 0x09,0xE9, 0x09,0xEA, 0x81,0x02, 0x95,0x06, 0x81,0x03, 0xC0,
    0x05,0x01, 0x09,0x80, 0xA1,0x01, 0x85,RID_POWER, /* system control: power */
    0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x01, 0x09,0x81, 0x81,0x02, 0x95,0x07, 0x81,0x03, 0xC0
};
static const HID_DESCRIPTOR g_hid_desc = { sizeof(HID_DESCRIPTOR), 0x21, 0x0100, 0x00, 0x01, { 0x22, sizeof(g_report_desc) } };

typedef struct dev_ctx {
    PUCHAR core, obs, cnfg;
    PUCHAR chn[2]; /* 0 power and volume down, 1 volume up; only with an interrupt */
    WDFINTERRUPT irq;
    KEVENT kick;
    volatile LONG stray, storm;
    pmic_bus_t bus;
    WDFQUEUE read_q;
    PKTHREAD thread;
    KEVENT stop;
    ULONG ch_pon, ch_up;
} dev_ctx_t;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(dev_ctx_t, get_ctx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD bt_device_add;
EVT_WDF_DEVICE_PREPARE_HARDWARE bt_prepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE bt_release;
EVT_WDF_DEVICE_D0_ENTRY bt_d0_entry;
EVT_WDF_DEVICE_D0_EXIT bt_d0_exit;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL bt_ioctl;
KSTART_ROUTINE bt_thread;
EVT_WDF_INTERRUPT_ISR bt_isr;
EVT_WDF_INTERRUPT_DPC bt_dpc;

static volatile LONG g_lines;
static VOID bt_log(_In_z_ _Printf_format_string_ PCSTR fmt, ...)
{
    CHAR line[200];
    size_t n = 0;
    va_list ap;
    LARGE_INTEGER now;
    TIME_FIELDS tf;
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\??\\C:\\f6dev\\logs\\f6btn.log");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || InterlockedIncrement(&g_lines) > 300) return;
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

static __forceinline ULONG rd(_In_ PUCHAR b, _In_ ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static __forceinline VOID wr(_In_ PUCHAR b, _In_ ULONG o, _In_ ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }

static BOOLEAN wait_stop(_Inout_ dev_ctx_t *c, _In_ ULONG ms)
{
    LARGE_INTEGER t;
    t.QuadPart = -(LONGLONG)ms * 10000;
    return KeWaitForSingleObject(&c->stop, Executive, KernelMode, FALSE, &t) == STATUS_SUCCESS;
}

/* ---------------- power chip ---------------- */
static ULONG find_channel(_In_ dev_ctx_t *c, _In_ ULONG ppid)
{
    ULONG i, count = rd(c->core, 4) & 0x7FF;
    if ((rd(c->core, 0) >> 28) != 7) return NO_CHANNEL; /* only arbiter version 7 is known here */
    if (count > 1024) count = 1024;
    for (i = 0; i < count; i++) {
        ULONG v = rd(c->core, 0x2000 + 4 * i);
        if (v && ((v >> 8) & 0xFFF) == ppid) return i;
    }
    return NO_CHANNEL;
}

static BOOLEAN read_byte(_In_ dev_ctx_t *c, _In_ ULONG channel, _In_ ULONG off, _Out_ UCHAR *val)
{
    ULONG ch = 0x20 * channel, st = 0, i;
    *val = 0;
    if (!pmic_bus_take(&c->bus)) return FALSE;
    wr(c->obs, ch, (1u << 27) | (off << 4));
    for (i = 0; i < 500 && !(st & 0xF); i++) {
        KeStallExecutionProcessor(1);
        st = rd(c->obs, ch + 8);
    }
    if ((st & 0xF) == 1) *val = (UCHAR)rd(c->obs, ch + 0x18);
    pmic_bus_give(&c->bus);
    return (st & 0xF) == 1;
}

static BOOLEAN read_buttons(_In_ dev_ctx_t *c, _Out_ ULONG *b)
{
    UCHAR pon, up;
    *b = 0;
    if (!read_byte(c, c->ch_pon, 0x10, &pon) || !read_byte(c, c->ch_up, 0x08, &up)) return FALSE;
    if (pon & 0x80) *b |= BTN_POWER;
    if (pon & 0x40) *b |= BTN_DOWN;
    if ((up & 0x81) == 0x80) *b |= BTN_UP; /* bit7: the pin is enabled */
    return TRUE;
}

/* ---------------- interrupts ---------------- */
static const UCHAR g_bits[2] = { PON_BITS, UP_BITS };

static BOOLEAN write_regs(_In_ dev_ctx_t *c, _In_ ULONG k, _In_ ULONG off, _In_ ULONG data, _In_ ULONG bytes)
{
    ULONG st = 0, i;
    if (!pmic_bus_take(&c->bus)) return FALSE;
    wr(c->chn[k], 0x10, data);
    wr(c->chn[k], 0, (off << 4) | (bytes - 1)); /* opcode 0: extended write, long address */
    for (i = 0; i < 500 && !(st & 0xF); i++) {
        KeStallExecutionProcessor(1);
        st = rd(c->chn[k], 8);
    }
    pmic_bus_give(&c->bus);
    return (st & 0xF) == 1;
}

/* a command can get lost when a program outside our lock uses the bus: try a few times */
static BOOLEAN write_sure(_In_ dev_ctx_t *c, _In_ ULONG k, _In_ ULONG off, _In_ ULONG data, _In_ ULONG bytes)
{
    ULONG i;
    for (i = 0; i < 5; i++) if (write_regs(c, k, off, data, bytes)) return TRUE;
    return FALSE;
}

static BOOLEAN read_sure(_In_ dev_ctx_t *c, _In_ ULONG k, _In_ ULONG off, _Out_ UCHAR *v)
{
    ULONG i;
    for (i = 0; i < 5; i++) if (read_byte(c, k ? c->ch_up : c->ch_pon, off, v)) return TRUE;
    return FALSE;
}

static VOID irq_off(_In_ dev_ctx_t *c)
{
    ULONG k;
    for (k = 0; k < 2; k++) {
        wr(c->chn[k], CHN_ACC_ENABLE, 0);
        (VOID)write_sure(c, k, INT_EN_CLR, g_bits[k], 1);
    }
}

/* both edges, latched, then on; other interrupts of the same blocks stay as they are */
static BOOLEAN irq_setup(_In_ dev_ctx_t *c)
{
    ULONG k, i, all;
    UCHAR t[3], en = 0;
    for (k = 0; k < 2; k++) {
        wr(c->chn[k], CHN_ACC_ENABLE, 0);
        all = 0;
        for (i = 0; i < 3; i++) {
            if (!read_sure(c, k, INT_SET_TYPE + i, &t[i])) return FALSE;
            all |= (ULONG)(t[i] | g_bits[k]) << (8 * i);
        }
        if (!write_sure(c, k, INT_SET_TYPE, all, 3) || !write_sure(c, k, INT_LATCHED_CLR, g_bits[k], 1) ||
            !write_sure(c, k, INT_EN_SET, g_bits[k], 1) || !read_sure(c, k, INT_EN_SET, &en)) return FALSE;
        if ((en & g_bits[k]) != g_bits[k]) return FALSE;
    }
    return TRUE;
}

/* forget what is over and let the next change through */
static VOID irq_arm(_In_ dev_ctx_t *c)
{
    ULONG k;
    for (k = 0; k < 2; k++) {
        wr(c->chn[k], CHN_IRQ_CLEAR, g_bits[k]);
        (VOID)write_sure(c, k, INT_LATCHED_CLR, g_bits[k], 1);
        wr(c->chn[k], CHN_ACC_ENABLE, 1);
    }
}

/* buttons that were pressed since the last irq_arm(), even if they are up again */
static ULONG irq_latched(_In_ dev_ctx_t *c)
{
    UCHAR v;
    ULONG b = 0;
    if (read_sure(c, 0, INT_LATCHED_STS, &v)) {
        if (v & 0x80) b |= BTN_POWER;
        if (v & 0x40) b |= BTN_DOWN;
    }
    if (read_sure(c, 1, INT_LATCHED_STS, &v) && (v & UP_BITS)) b |= BTN_UP;
    return b;
}

_Use_decl_annotations_
BOOLEAN bt_isr(WDFINTERRUPT irq, ULONG msg)
{
    dev_ctx_t *c = get_ctx(WdfInterruptGetDevice(irq));
    BOOLEAN mine = FALSE;
    ULONG k;
    UNREFERENCED_PARAMETER(msg);
    for (k = 0; k < 2; k++) {
        if ((rd(c->chn[k], CHN_ACC_ENABLE) & 1) && rd(c->chn[k], CHN_IRQ_STATUS)) {
            wr(c->chn[k], CHN_ACC_ENABLE, 0); /* the line falls; the thread does the rest and opens it again */
            mine = TRUE;
        }
    }
    if (mine) {
        c->stray = 0;
        WdfInterruptQueueDpcForIsr(irq);
    } else if (++c->stray == STRAY_MAX) { /* somebody else holds the line: give it up rather than hang */
        InterlockedExchange(&c->storm, 1);
        WdfInterruptQueueDpcForIsr(irq);
    }
    return mine;
}

_Use_decl_annotations_
VOID bt_dpc(WDFINTERRUPT irq, WDFOBJECT obj)
{
    UNREFERENCED_PARAMETER(obj);
    KeSetEvent(&get_ctx(WdfInterruptGetDevice(irq))->kick, IO_NO_INCREMENT, FALSE);
}

/* FALSE = stop */
static BOOLEAN wait_kick(_Inout_ dev_ctx_t *c)
{
    PVOID o[2];
    o[0] = &c->stop;
    o[1] = &c->kick;
    return KeWaitForMultipleObjects(2, o, WaitAny, Executive, KernelMode, FALSE, NULL, NULL) != STATUS_WAIT_0;
}

/* ---------------- HID ---------------- */
static NTSTATUS copy_out(_In_ WDFREQUEST r, _In_reads_bytes_(len) const VOID *src, _In_ size_t len)
{
    WDFMEMORY m;
    size_t cap;
    NTSTATUS st = WdfRequestRetrieveOutputMemory(r, &m);
    if (!NT_SUCCESS(st)) return st;
    WdfMemoryGetBuffer(m, &cap);
    if (cap < len) return STATUS_INVALID_BUFFER_SIZE;
    st = WdfMemoryCopyFromBuffer(m, 0, (PVOID)src, len);
    if (NT_SUCCESS(st)) WdfRequestSetInformation(r, len);
    return st;
}

static BOOLEAN send_report(_Inout_ dev_ctx_t *c, _In_ UCHAR id, _In_ UCHAR bits)
{
    UCHAR rep[2];
    WDFREQUEST r;
    ULONG i;
    rep[0] = id;
    rep[1] = bits;
    for (i = 0; i < 20; i++) {
        if (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(c->read_q, &r))) {
            WdfRequestComplete(r, copy_out(r, rep, sizeof(rep)));
            return TRUE;
        }
        KeStallExecutionProcessor(50);
    }
    return FALSE;
}

_Use_decl_annotations_
VOID bt_thread(PVOID arg)
{
    dev_ctx_t *c = arg;
    ULONG last = 0, seen = 0, now, sent = 0, fails = 0, quiet = 0, tap = 0, wakes = 0;
    BOOLEAN line = FALSE;

    bt_log("---- f6btn 1.1.0.0 started");
    if (c->ch_pon == NO_CHANNEL || c->ch_up == NO_CHANNEL) {
        bt_log("buttons not found (%08X %08X)", c->ch_pon, c->ch_up);
        (VOID)KeWaitForSingleObject(&c->stop, Executive, KernelMode, FALSE, NULL);
        PsTerminateSystemThread(STATUS_SUCCESS);
    }
    if (c->irq) {
        line = irq_setup(c);
        if (line) bt_log("waiting for the buttons' interrupt (channels %lu, %lu)", c->ch_pon, c->ch_up);
        else { irq_off(c); bt_log("interrupts could not be set up, looking all the time instead"); }
    } else bt_log("no interrupt line, looking all the time");
    for (;;) {
        if (line && c->storm) {
            irq_off(c);
            WdfInterruptDisable(c->irq);
            line = FALSE;
            bt_log("the line is held by something else: switched off, looking all the time instead");
        }
        if (line && !last && quiet >= 3) {
            irq_arm(c);
            tap = 0;
            if (read_buttons(c, &now) && !now) { /* pressed between the last look and irq_arm(): do not wait */
                if (!wait_kick(c)) break;
                KeClearEvent(&c->kick);
                if (c->storm) continue;
                tap = irq_latched(c);
                if (++wakes <= 20) bt_log("interrupt %lu: %lX", wakes, tap);
            }
            quiet = 0;
            if (!read_buttons(c, &now)) now = 0;
            now |= tap;     /* the interrupt is the proof of the press: report it at once, a timer might not run now */
            seen = now;
        } else {
            if (wait_stop(c, 18)) break;
            if (!read_buttons(c, &now)) {
                if (++fails == 100) bt_log("100 failed reads in a row");
                if (fails >= 100 && wait_stop(c, 2000)) break;
                continue;
            }
            fails = 0;
            if (now != seen) { seen = now; quiet = 0; continue; } /* debounce: two equal readings */
        }
        if (now == last) { if (!now) quiet++; continue; }
        quiet = 0;
        if ((now ^ last) & (BTN_UP | BTN_DOWN)) {
            if (!send_report(c, RID_VOLUME, (UCHAR)(((now & BTN_UP) ? 1 : 0) | ((now & BTN_DOWN) ? 2 : 0)))) continue; /* try again next time */
            last = (last & BTN_POWER) | (now & (BTN_UP | BTN_DOWN));
            sent++;
        }
        if ((now ^ last) & BTN_POWER) {
            if (!send_report(c, RID_POWER, (UCHAR)((now & BTN_POWER) ? 1 : 0))) continue;
            last = now;
            sent++;
        }
        bt_log("power %u volume up %u volume down %u (report %lu)", (now & BTN_POWER) != 0, (now & BTN_UP) != 0, (now & BTN_DOWN) != 0, sent);
    }
    if (line) irq_off(c);
    if (last & (BTN_UP | BTN_DOWN)) (VOID)send_report(c, RID_VOLUME, 0);
    if (last & BTN_POWER) (VOID)send_report(c, RID_POWER, 0);
    bt_log("stopped");
    PsTerminateSystemThread(STATUS_SUCCESS);
}

_Use_decl_annotations_
VOID bt_ioctl(WDFQUEUE q, WDFREQUEST r, size_t out_len, size_t in_len, ULONG code)
{
    dev_ctx_t *c = get_ctx(WdfIoQueueGetDevice(q));
    NTSTATUS st;
    UNREFERENCED_PARAMETER(out_len);
    UNREFERENCED_PARAMETER(in_len);
    switch (code) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR: st = copy_out(r, &g_hid_desc, sizeof(g_hid_desc)); break;
    case IOCTL_HID_GET_REPORT_DESCRIPTOR: st = copy_out(r, g_report_desc, sizeof(g_report_desc)); break;
    case IOCTL_HID_GET_DEVICE_ATTRIBUTES: {
        HID_DEVICE_ATTRIBUTES a = { sizeof(a), 0x05C6 /* Qualcomm */, 0xF6B1, 0x0001 };
        st = copy_out(r, &a, sizeof(a));
        break; }
    case IOCTL_HID_READ_REPORT:
        st = WdfRequestForwardToIoQueue(r, c->read_q);
        if (NT_SUCCESS(st)) return;
        break;
    case IOCTL_HID_GET_STRING: {
        static const WCHAR name[] = L"Poco F6 Buttons";
        st = copy_out(r, name, sizeof(name));
        break; }
    case IOCTL_HID_ACTIVATE_DEVICE:
    case IOCTL_HID_DEACTIVATE_DEVICE: st = STATUS_SUCCESS; break;
    default: st = STATUS_NOT_SUPPORTED; break;
    }
    WdfRequestComplete(r, st);
}

static VOID unmap_all(_Inout_ dev_ctx_t *c)
{
    if (c->core) MmUnmapIoSpace(c->core, SPMI_CORE_LEN);
    if (c->obs) MmUnmapIoSpace(c->obs, SPMI_OBS_LEN);
    if (c->cnfg) MmUnmapIoSpace(c->cnfg, SPMI_CNFG_LEN);
    if (c->chn[0]) MmUnmapIoSpace(c->chn[0], 0x1000);
    if (c->chn[1]) MmUnmapIoSpace(c->chn[1], 0x1000);
    c->core = c->obs = c->cnfg = c->chn[0] = c->chn[1] = NULL;
    c->irq = NULL; /* the framework deletes it, its parent resources are gone */
    pmic_bus_close(&c->bus);
}

_Use_decl_annotations_
NTSTATUS bt_prepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST xl)
{
    dev_ctx_t *c = get_ctx(dev);
    PHYSICAL_ADDRESS p;
    NTSTATUS st;
    ULONG i;
    st = pmic_bus_open(&c->bus);
    if (!NT_SUCCESS(st)) return st;
    p.QuadPart = SPMI_CORE_PHYS;
    c->core = (PUCHAR)MmMapIoSpaceEx(p, SPMI_CORE_LEN, PAGE_READWRITE | PAGE_NOCACHE);
    p.QuadPart = SPMI_OBS_PHYS;
    c->obs = (PUCHAR)MmMapIoSpaceEx(p, SPMI_OBS_LEN, PAGE_READWRITE | PAGE_NOCACHE);
    p.QuadPart = SPMI_CNFG_PHYS;
    c->cnfg = (PUCHAR)MmMapIoSpaceEx(p, SPMI_CNFG_LEN, PAGE_READWRITE | PAGE_NOCACHE);
    if (!c->core || !c->obs || !c->cnfg) { unmap_all(c); return STATUS_INSUFFICIENT_RESOURCES; }
    c->stray = c->storm = 0;
    c->ch_pon = find_channel(c, PPID_PON);
    c->ch_up = find_channel(c, PPID_VOLUP);
    if (c->ch_pon == NO_CHANNEL || c->ch_up == NO_CHANNEL) return STATUS_SUCCESS; /* the thread says so */
    for (i = 0; i < WdfCmResourceListGetCount(xl); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR t = WdfCmResourceListGetDescriptor(xl, i);
        if (t && t->Type == CmResourceTypeInterrupt) {
            WDF_INTERRUPT_CONFIG ic;
            if ((rd(c->cnfg, 4 * c->ch_pon) & 7) || (rd(c->cnfg, 4 * c->ch_up) & 7)) break; /* not ours: only look */
            p.QuadPart = SPMI_CHN_PHYS + 0x1000ull * c->ch_pon;
            c->chn[0] = (PUCHAR)MmMapIoSpaceEx(p, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
            p.QuadPart = SPMI_CHN_PHYS + 0x1000ull * c->ch_up;
            c->chn[1] = (PUCHAR)MmMapIoSpaceEx(p, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
            if (!c->chn[0] || !c->chn[1]) { unmap_all(c); return STATUS_INSUFFICIENT_RESOURCES; }
            wr(c->chn[0], CHN_ACC_ENABLE, 0); /* nothing may come before the thread has set it up */
            wr(c->chn[1], CHN_ACC_ENABLE, 0);
            WDF_INTERRUPT_CONFIG_INIT(&ic, bt_isr, bt_dpc);
            ic.InterruptRaw = WdfCmResourceListGetDescriptor(raw, i);
            ic.InterruptTranslated = t;
            st = WdfInterruptCreate(dev, &ic, WDF_NO_OBJECT_ATTRIBUTES, &c->irq);
            if (!NT_SUCCESS(st)) { unmap_all(c); return st; }
            break;
        }
    }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS bt_release(WDFDEVICE dev, WDFCMRESLIST xl)
{
    UNREFERENCED_PARAMETER(xl);
    unmap_all(get_ctx(dev));
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS bt_d0_entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE prev)
{
    dev_ctx_t *c = get_ctx(dev);
    HANDLE th;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(prev);
    KeClearEvent(&c->stop);
    KeClearEvent(&c->kick);
    st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, bt_thread, c);
    if (!NT_SUCCESS(st)) return st;
    st = ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, &c->thread, NULL);
    if (!NT_SUCCESS(st)) {
        c->thread = NULL;
        KeSetEvent(&c->stop, IO_NO_INCREMENT, FALSE);
        (VOID)ZwWaitForSingleObject(th, FALSE, NULL);
    }
    ZwClose(th);
    return st;
}

_Use_decl_annotations_
NTSTATUS bt_d0_exit(WDFDEVICE dev, WDF_POWER_DEVICE_STATE target)
{
    dev_ctx_t *c = get_ctx(dev);
    UNREFERENCED_PARAMETER(target);
    if (c->thread) {
        KeSetEvent(&c->stop, IO_NO_INCREMENT, FALSE);
        (VOID)KeWaitForSingleObject(c->thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(c->thread);
        c->thread = NULL;
    }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS bt_device_add(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES a;
    WDF_IO_QUEUE_CONFIG qc;
    WDFDEVICE dev;
    WDFQUEUE q;
    dev_ctx_t *c;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(drv);
    WdfFdoInitSetFilter(init);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = bt_prepare;
    pnp.EvtDeviceReleaseHardware = bt_release;
    pnp.EvtDeviceD0Entry = bt_d0_entry;
    pnp.EvtDeviceD0Exit = bt_d0_exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, dev_ctx_t);
    st = WdfDeviceCreate(&init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;
    c = get_ctx(dev);
    KeInitializeEvent(&c->stop, NotificationEvent, FALSE);
    KeInitializeEvent(&c->kick, NotificationEvent, FALSE);
    WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual);
    qc.PowerManaged = WdfFalse;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &c->read_q);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoInternalDeviceControl = bt_ioctl;
    return WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &q);
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, bt_device_add);
    return WdfDriverCreate(drv, path, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
