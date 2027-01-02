/* f6touch: touch screen of the Poco F6 (peridot, SM8635), exposed as a HID touch screen. The phone was built with two touch
 * chips, on the same lines and supplies: FocalTech FT3683G and Goodix GT9916R. The driver takes the one that answers.
 *
 * Lower filter below mshidkmdf on ACPI\F6WA0002 (\_SB.TCH0 in our ACPI table). One thread does everything:
 *   1. Supplies. They belong to the power manager (f6pep): \_SB.PEP0.TPMD describes 1.8 V for the signals (ldob23) and
 *      3.3 V for the chip (ldob13), and Windows has them switched on before this driver starts. Here they are only read
 *      back from the PMIC. Without the right voltages the chip is kept in reset and nothing is sent.
 *   2. Reset (gpio128) and the question which chip it is (FocalTech: ID 0x56 0x72, Goodix: keeps what is written to it).
 *   3. Finger data. The chip pulses gpio129 for every frame. The pin's own edge latch catches the pulse and the thread
 *      looks at it every 4 ms (10 ms when idle).
 *
 * The SPI port (SE4 0xA90000) has its FIFO mode switched off by the firmware (GENI_IF_DISABLE_RO 0xA90064 = 1): it only
 * works through the GPI DMA engine. So the four lines are driven as plain pins: gpio16 in, 17 out, 18 clock, 19 select,
 * SPI mode 0. A 91 byte frame takes well below a millisecond and is only read while the screen is touched.
 *
 * FocalTech, from the phone's own focaltech_touch.ko: read = reg, 0xA0, lenH, lenL, 3 dummy, data, CRC16 (0x8408).
 * Goodix "Berlin D", from Linux' goodix_berlin_core.c / goodix_berlin_spi.c (GPL-2.0-or-later), checked against the phone's own
 * goodix_core.ko: read = 0xF1, address (4 bytes, high first), 3 dummy, data; write = 0xF0, address, data. Checksums are plain sums.
 * Register numbers: live.dtb, pinctrl-cliffs.ko. Log: C:\f6dev\logs\f6touch.log
 */
#include <ntddk.h>
#include <wdf.h>
#include <hidport.h>
#include <ntstrsafe.h>
#include "../common/pmic_bus.h"

NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(HANDLE h, BOOLEAN alertable, PLARGE_INTEGER timeout); /* ntifs.h only */

/* ---------------- hardware ---------------- */
#define TLMM_PHYS(n) (0x0F100000ull + 0x1000ull * (n)) /* +0 config, +4 in/out, +8 interrupt config, +0xC interrupt status */
#define PIN_MISO 16u
#define PIN_RESET 128u
#define PIN_IRQ 129u
#define CFG_OUT_6MA 0x280u /* gpio, output, 6 mA, no pull */
#define CFG_IN 0x080u      /* gpio, input, no pull */
#define INTR_MASK 0x1Fu    /* enable, polarity, detection (2 bits), raw status enable */
#define INTR_FALLING 0x1Au /* latch falling edges in the status register, no CPU interrupt */

#define SPMI_CORE_PHYS 0x0C400000ull
#define SPMI_CORE_LEN 0x3000u
#define SPMI_OBS_PHYS 0x0C440000ull /* EE 0, 0x20 per APID, read only */
#define SPMI_OBS_LEN 0x8000u

/* ---------------- touch chip ---------------- */
#define FT_REG_DATA 0x01
#define FT_REG_FWVER 0xA6
#define FT_REG_ID 0xA3
#define FT_REG_ID2 0x9F
#define FT_DATA_LEN 91u
#define FT_HEAD 7u

#define GT_BOOT 0x10000u    /* keeps what is written to it while the chip starts: "are you there" */
#define GT_VERSION 0x10014u /* 28 bytes: rom id 6, rom version 3, 1, patch id 8, patch version 4, 1, sensor 1, 2, checksum */
#define GT_VERSION_LEN 28u
#define GT_INFO 0x10070u    /* description of the chip, begins with its length */
#define GT_INFO_MAX 1023u
#define GT_READ_HEAD 8u
#define GT_WRITE_HEAD 5u
#define GT_EVENT_HEAD 8u    /* state, request, fingers, 3, checksum; then 8 bytes per finger and a checksum over them */
#define GT_EVENT_TOUCH 0x80u
#define GT_EVENT_REQUEST 0x40u
#define GT_REQUEST_RESET 3u

/* ---------------- HID ---------------- */
#define MAX_CONTACTS 10
#define REPORT_TRIES 20 /* 50 us apart: Windows gets time to ask again */
#define RID_TOUCH 1
#define RID_MAXCOUNT 2
#define LX 9759 /* 1220 x 2712 pixels, 1/8 pixel units (the chip counts in 1/16) */
#define LY 21695
#define PX 695 /* 6.67 inch panel, 0.01 cm */
#define PY 1545
#pragma pack(push, 1)
typedef struct { UCHAR tip; UCHAR cid; USHORT x; USHORT y; } contact_t;
typedef struct { UCHAR rid; contact_t c[MAX_CONTACTS]; USHORT scan; UCHAR count; } touch_report_t;
#pragma pack(pop)
#define FINGER_COLL \
    0x05,0x0D, 0x09,0x22, 0xA1,0x02, \
      0x09,0x42, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x01, 0x81,0x02, \
      0x95,0x07, 0x81,0x03, \
      0x09,0x51, 0x75,0x08, 0x95,0x01, 0x25,0x0F, 0x81,0x02, \
      0x05,0x01, 0x75,0x10, 0x55,0x0E, 0x65,0x11, \
      0x09,0x30, 0x26,(LX & 0xFF),(LX >> 8), 0x46,(PX & 0xFF),(PX >> 8), 0x81,0x02, \
      0x09,0x31, 0x26,(LY & 0xFF),(LY >> 8), 0x46,(PY & 0xFF),(PY >> 8), 0x81,0x02, \
      0x55,0x00, 0x65,0x00, 0x35,0x00, 0x45,0x00, \
    0xC0
static const UCHAR g_report_desc[] = {
    0x05,0x0D, 0x09,0x04, 0xA1,0x01, 0x85,RID_TOUCH,
    FINGER_COLL, FINGER_COLL, FINGER_COLL, FINGER_COLL, FINGER_COLL,
    FINGER_COLL, FINGER_COLL, FINGER_COLL, FINGER_COLL, FINGER_COLL,
    0x05,0x0D, 0x55,0x0C, 0x66,0x01,0x10, 0x47,0xFF,0xFF,0x00,0x00, 0x27,0xFF,0xFF,0x00,0x00,
    0x75,0x10, 0x95,0x01, 0x09,0x56, 0x81,0x02,
    0x55,0x00, 0x66,0x00,0x00, 0x45,0x00,
    0x09,0x54, 0x15,0x00, 0x25,0x7F, 0x75,0x08, 0x95,0x01, 0x81,0x02,
    0x85,RID_MAXCOUNT, 0x09,0x55, 0x25,MAX_CONTACTS, 0x75,0x08, 0x95,0x01, 0xB1,0x02,
    0xC0
};
static const HID_DESCRIPTOR g_hid_desc = { sizeof(HID_DESCRIPTOR), 0x21, 0x0100, 0x00, 0x01, { 0x22, sizeof(g_report_desc) } };

typedef enum { CHIP_UNKNOWN, CHIP_FOCALTECH, CHIP_GOODIX } chip_t;
typedef struct { touch_report_t rep; ULONG n; BOOLEAN seen[MAX_CONTACTS]; } frame_t;

typedef struct dev_ctx {
    PUCHAR spi;  /* gpio16..19 */
    PUCHAR gpio; /* gpio128..129 */
    PUCHAR core, obs;
    pmic_bus_t bus;
    WDFQUEUE read_q;
    PKTHREAD thread;
    KEVENT stop;
    PEX_TIMER timer;
    UCHAR down[MAX_CONTACTS], owed[MAX_CONTACTS]; /* owed: lifted, but Windows did not take the message */
    USHORT lx[MAX_CONTACTS], ly[MAX_CONTACTS];
    ULONG ndown, fail_run, raw_logged, down_logged;
    USHORT scan;
    ULONGLONG last_scan;
    ULONG n_edges, n_low, n_frames, n_bad, n_reports, n_dropped, n_format, max_x, max_y;
    chip_t chip;      /* stays once it is known */
    ULONG gt_data;    /* Goodix: where the finger data is */
    BOOLEAN gt_reset; /* Goodix: the chip asks for a reset */
    UCHAR gt_info[GT_INFO_MAX + 1], tx[GT_READ_HEAD + GT_INFO_MAX + 1], rx[GT_READ_HEAD + GT_INFO_MAX + 1]; /* only used by the thread */
} dev_ctx_t;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(dev_ctx_t, get_ctx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD ft_device_add;
EVT_WDF_DEVICE_PREPARE_HARDWARE ft_prepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE ft_release;
EVT_WDF_DEVICE_D0_ENTRY ft_d0_entry;
EVT_WDF_DEVICE_D0_EXIT ft_d0_exit;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL ft_ioctl;
KSTART_ROUTINE ft_thread;

/* ---------------- log ---------------- */
static volatile LONG g_lines;
static VOID ft_log(_In_z_ _Printf_format_string_ PCSTR fmt, ...)
{
    CHAR line[320];
    size_t n = 0;
    va_list ap;
    LARGE_INTEGER now;
    TIME_FIELDS tf;
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\??\\C:\\f6dev\\logs\\f6touch.log");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || InterlockedIncrement(&g_lines) > 800) return;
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

/* ---------------- helpers ---------------- */
static __forceinline ULONG rd(_In_ PUCHAR b, _In_ ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static __forceinline VOID wr(_In_ PUCHAR b, _In_ ULONG o, _In_ ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }

static VOID sleep_ms(_In_ ULONG ms)
{
    LARGE_INTEGER t;
    t.QuadPart = -(LONGLONG)ms * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

static PUCHAR map(_In_ ULONGLONG pa, _In_ SIZE_T len)
{
    PHYSICAL_ADDRESS p;
    p.QuadPart = (LONGLONG)pa;
    return (PUCHAR)MmMapIoSpaceEx(p, len, PAGE_READWRITE | PAGE_NOCACHE);
}

/* TRUE when the driver is to stop. */
static BOOLEAN wait_stop(_Inout_ dev_ctx_t *c, _In_ ULONG ms)
{
    LARGE_INTEGER t;
    t.QuadPart = -(LONGLONG)ms * 10000;
    return KeWaitForSingleObject(&c->stop, Executive, KernelMode, FALSE, &t) == STATUS_SUCCESS;
}

/* ---------------- supplies ---------------- */
static BOOLEAN pmic_try(_In_ dev_ctx_t *c, _In_ ULONG ppid, _In_ ULONG off, _In_ ULONG n, _Out_ ULONG *val)
{
    ULONG i, count = rd(c->core, 4) & 0x7FF, ch, st = 0;
    *val = 0;
    if ((rd(c->core, 0) >> 28) != 7) return FALSE; /* only arbiter version 7 is known here */
    if (count > 1024) count = 1024;
    for (i = 0; i < count; i++) {
        ULONG v = rd(c->core, 0x2000 + 4 * i);
        if (v && ((v >> 8) & 0xFFF) == ppid) break;
    }
    if (i == count) return FALSE;
    ch = 0x20 * i;
    if (!pmic_bus_take(&c->bus)) return FALSE;
    wr(c->obs, ch, (1u << 27) | (off << 4) | (n - 1));
    for (i = 0; i < 1000 && !(st & 0xF); i++) {
        st = rd(c->obs, ch + 8);
        KeStallExecutionProcessor(1);
    }
    if ((st & 0xF) == 1) *val = rd(c->obs, ch + 0x18);
    pmic_bus_give(&c->bus);
    return (BOOLEAN)((st & 0xF) == 1);
}

/* a command can get lost when a program outside our lock uses the bus: try a few times */
static BOOLEAN pmic_read(_In_ dev_ctx_t *c, _In_ ULONG ppid, _In_ ULONG off, _In_ ULONG n, _Out_ ULONG *val)
{
    ULONG i;
    for (i = 0; i < 5; i++) if (pmic_try(c, ppid, off, n, val)) return TRUE;
    return FALSE;
}

static BOOLEAN supply_read(_In_ dev_ctx_t *c, _In_ ULONG ppid, _Out_ ULONG *mv, _Out_ BOOLEAN *on)
{
    ULONG v, e;
    *mv = 0;
    *on = FALSE;
    if (!pmic_read(c, ppid, 0x42, 2, &v) || !pmic_read(c, ppid, 0x46, 1, &e)) return FALSE;
    *mv = v & 0xFFFF;
    *on = (BOOLEAN)((e & 0x80) != 0);
    return TRUE;
}

static BOOLEAN supply_ok(_In_ dev_ctx_t *c, _In_ PCSTR name, _In_ ULONG ppid, _In_ ULONG want)
{
    ULONG mv;
    BOOLEAN on, ok;
    if (!supply_read(c, ppid, &mv, &on)) { ft_log("supply %s: cannot read the PMIC", name); return FALSE; }
    ok = (BOOLEAN)(on && mv + 8 >= want && mv <= want + 8);
    ft_log("supply %s: %lu mV, %s%s", name, mv, on ? "on" : "off", ok ? "" : " - NOT as described to the power manager, the chip stays in reset");
    return ok;
}

/* ---------------- SPI over pins ---------------- */
#define G_IN 0x0004u
#define G_OUT 0x1004u
#define G_CLK 0x2004u
#define G_CS 0x3004u

static VOID spi_pins(_In_ dev_ctx_t *c)
{
    wr(c->spi, G_CS, 2);
    wr(c->spi, G_CLK, 0);
    wr(c->spi, G_OUT, 0);
    wr(c->spi, 0x3000, CFG_OUT_6MA);
    wr(c->spi, 0x2000, CFG_OUT_6MA);
    wr(c->spi, 0x1000, CFG_OUT_6MA);
    wr(c->spi, 0x0000, CFG_IN);
}

/* Reset held and every line low, so that nothing flows into the chip while its supplies are off or changing. */
static VOID chip_off(_In_ dev_ctx_t *c)
{
    wr(c->gpio, 0x0004, 0);
    wr(c->gpio, 0x0000, CFG_OUT_6MA);
    wr(c->spi, G_CS, 0);
    wr(c->spi, G_CLK, 0);
    wr(c->spi, G_OUT, 0);
    wr(c->spi, 0x3000, CFG_OUT_6MA);
    wr(c->spi, 0x2000, CFG_OUT_6MA);
    wr(c->spi, 0x1000, CFG_OUT_6MA);
    wr(c->spi, 0x0000, CFG_IN);
    (VOID)rd(c->gpio, 0x0004);
}

static VOID spi_xfer(_In_ dev_ctx_t *c, _In_reads_(len) const UCHAR *tx, _Out_writes_(len) UCHAR *rx, _In_ ULONG len)
{
    ULONG n;
    LONG b;
    wr(c->spi, G_CS, 0);
    (VOID)rd(c->spi, G_IN);
    for (n = 0; n < len; n++) {
        ULONG v = 0;
        for (b = 7; b >= 0; b--) {
            wr(c->spi, G_OUT, ((tx[n] >> b) & 1u) << 1);
            (VOID)rd(c->spi, G_IN); /* the read makes sure the writes have arrived: data settles, clock low long enough */
            wr(c->spi, G_CLK, 2);
            v = (v << 1) | (rd(c->spi, G_IN) & 1u);
            wr(c->spi, G_CLK, 0);
        }
        rx[n] = (UCHAR)v;
    }
    wr(c->spi, G_CS, 2);
    (VOID)rd(c->spi, G_IN);
}

static USHORT crc16(_In_reads_(n) const UCHAR *d, _In_ ULONG n)
{
    USHORT crc = 0xFFFF;
    ULONG i, j;
    for (i = 0; i < n; i++) {
        crc ^= d[i];
        for (j = 0; j < 8; j++) crc = (crc & 1) ? (USHORT)((crc >> 1) ^ 0x8408) : (USHORT)(crc >> 1);
    }
    return crc;
}

static NTSTATUS ft_read(_In_ dev_ctx_t *c, _In_ UCHAR reg, _Out_writes_(n) UCHAR *out, _In_ ULONG n)
{
    UCHAR tx[FT_HEAD + FT_DATA_LEN + 2], rx[FT_HEAD + FT_DATA_LEN + 2];
    ULONG i, total = FT_HEAD + n + 2;
    NTSTATUS st = STATUS_UNSUCCESSFUL;
    RtlZeroMemory(out, n);
    if (!n || total > sizeof(tx)) return STATUS_INVALID_PARAMETER;
    for (i = 0; i < 3; i++) {
        RtlZeroMemory(tx, sizeof(tx));
        tx[0] = reg;
        tx[1] = 0xA0; /* read with checksum */
        tx[2] = (UCHAR)(n >> 8);
        tx[3] = (UCHAR)n;
        spi_xfer(c, tx, rx, total);
        if (rx[3] & 0xA0) st = STATUS_DEVICE_BUSY;
        else if (crc16(&rx[FT_HEAD], n) != (USHORT)((rx[FT_HEAD + n + 1] << 8) | rx[FT_HEAD + n])) st = STATUS_CRC_ERROR;
        else { RtlCopyMemory(out, &rx[FT_HEAD], n); return STATUS_SUCCESS; }
        KeStallExecutionProcessor(50);
    }
    return st;
}

/* ---------------- Goodix ---------------- */
static VOID gt_head(_Out_writes_(5) UCHAR *tx, _In_ UCHAR dir, _In_ ULONG addr)
{
    tx[0] = dir;
    tx[1] = (UCHAR)(addr >> 24);
    tx[2] = (UCHAR)(addr >> 16);
    tx[3] = (UCHAR)(addr >> 8);
    tx[4] = (UCHAR)addr;
}

static VOID gt_read(_Inout_ dev_ctx_t *c, _In_ ULONG addr, _Out_writes_(n) UCHAR *out, _In_ ULONG n)
{
    RtlZeroMemory(out, n);
    if (n > sizeof(c->tx) - GT_READ_HEAD) return;
    RtlZeroMemory(c->tx, GT_READ_HEAD + n);
    gt_head(c->tx, 0xF1, addr);
    c->tx[5] = c->tx[6] = c->tx[7] = 0xFF;
    spi_xfer(c, c->tx, c->rx, GT_READ_HEAD + n);
    RtlCopyMemory(out, c->rx + GT_READ_HEAD, n);
}

static VOID gt_write(_Inout_ dev_ctx_t *c, _In_ ULONG addr, _In_reads_(n) const UCHAR *data, _In_ ULONG n)
{
    if (n > sizeof(c->tx) - GT_WRITE_HEAD) return;
    gt_head(c->tx, 0xF0, addr);
    RtlCopyMemory(c->tx + GT_WRITE_HEAD, data, n);
    spi_xfer(c, c->tx, c->rx, GT_WRITE_HEAD + n);
}

static ULONG le16(_In_reads_(2) const UCHAR *d) { return d[0] | (ULONG)d[1] << 8; }

/* The last two bytes are the sum of all before them. A dead line (all 00 or all FF) is no data, although zeros would fit. */
static BOOLEAN gt_sum_ok(_In_reads_(n) const UCHAR *d, _In_ ULONG n)
{
    ULONG i, sum = 0;
    BOOLEAN dead = TRUE;
    for (i = 0; i < n; i++) {
        if (d[i] != 0x00 && d[i] != 0xFF) dead = FALSE;
        if (i + 2 < n) sum += d[i];
    }
    return (BOOLEAN)(!dead && (sum & 0xFFFF) == le16(d + n - 2));
}

static BOOLEAN gt_present(_Inout_ dev_ctx_t *c)
{
    UCHAR v[8], r[8];
    RtlFillMemory(v, sizeof(v), 0xAA);
    gt_write(c, GT_BOOT, v, sizeof(v));
    gt_read(c, GT_BOOT, r, sizeof(r));
    return (BOOLEAN)(RtlCompareMemory(v, r, sizeof(v)) == sizeof(v));
}

static BOOLEAN gt_version(_Inout_ dev_ctx_t *c, _Out_writes_(GT_VERSION_LEN) UCHAR *v)
{
    gt_read(c, GT_VERSION, v, GT_VERSION_LEN);
    return gt_sum_ok(v, GT_VERSION_LEN);
}

/* Finds the address of the finger data in the chip's description: length 2, identity 16, features 10, numbers of lines 4, five lists
 * of frequencies (number, 2 bytes each), then a block of addresses and lengths, in it the finger data at 44. */
static BOOLEAN gt_describe(_Inout_ dev_ctx_t *c)
{
    UCHAR *d = c->gt_info;
    ULONG n, i, at = 32;
    c->gt_data = 0;
    gt_read(c, GT_INFO, d, 2);
    n = le16(d);
    if (n < at + 5 + 48 + 2 || n > GT_INFO_MAX) { ft_log("goodix: length of the chip description %lu", n); return FALSE; }
    gt_read(c, GT_INFO, d, n);
    if (!gt_sum_ok(d, n)) { ft_log("goodix: chip description (%lu bytes) damaged", n); return FALSE; }
    for (i = 0; i < 5; i++) {
        if (at >= n || d[at] > (i ? 10 : 5)) break;
        at += 1 + 2 * d[at];
    }
    if (i == 5 && at + 48 + 2 <= n) c->gt_data = le16(d + at + 44) | le16(d + at + 46) << 16;
    if (!c->gt_data) {
        ft_log("goodix: chip description of an unknown form, %lu bytes, list %lu at %lu", n, i, at);
        for (i = 0; i + 16 <= n && i < 192; i += 16)
            ft_log("  %03lu: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X", i, d[i], d[i + 1], d[i + 2], d[i + 3], d[i + 4], d[i + 5],
                   d[i + 6], d[i + 7], d[i + 8], d[i + 9], d[i + 10], d[i + 11], d[i + 12], d[i + 13], d[i + 14], d[i + 15]);
        return FALSE;
    }
    return TRUE;
}

static BOOLEAN gt_start(_Inout_ dev_ctx_t *c)
{
    UCHAR v[GT_VERSION_LEN];
    CHAR id[9];
    ULONG i;
    for (i = 0; i < 3 && !gt_version(c, v); i++) if (wait_stop(c, 20)) return FALSE;
    if (i == 3) { ft_log("goodix: no valid firmware version"); return FALSE; }
    for (i = 0; i < 8; i++) id[i] = (CHAR)(v[10 + i] >= ' ' && v[10 + i] < 0x7F ? v[10 + i] : 0);
    id[8] = 0;
    for (i = 0; i < 3 && !gt_describe(c); i++) if (wait_stop(c, 20)) return FALSE;
    if (i == 3) return FALSE;
    c->gt_reset = FALSE;
    ft_log("goodix %s firmware %02X %02X %02X %02X, finger data at %08X", id, v[18], v[19], v[20], v[21], c->gt_data);
    return TRUE;
}

/* ---------------- HID reports ---------------- */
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

/* gives a report to the next waiting request */
static BOOLEAN hand_over(_Inout_ dev_ctx_t *c, _In_ const touch_report_t *rep, _In_ ULONG tries)
{
    WDFREQUEST r;
    ULONG i;
    for (i = 0; i < tries; i++) {
        if (i) KeStallExecutionProcessor(50);
        if (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(c->read_q, &r))) {
            WdfRequestComplete(r, copy_out(r, rep, sizeof(*rep)));
            return TRUE;
        }
    }
    return FALSE;
}

static VOID send_report(_Inout_ dev_ctx_t *c, _Inout_ touch_report_t *rep, _In_ ULONG count, _In_ ULONG tries)
{
    ULONG i;
    BOOLEAN ok;
    ULONGLONG now = KeQueryInterruptTime(), d = (now - c->last_scan) / 1000; /* 100 us units */
    c->last_scan = now;
    c->scan = (USHORT)(c->scan + (d < 1 ? 1 : d > 60000 ? 60000 : d));
    rep->rid = RID_TOUCH;
    rep->count = (UCHAR)count;
    rep->scan = c->scan;
    ok = hand_over(c, rep, tries);
    if (ok) c->n_reports++; else c->n_dropped++;
    for (i = 0; i < count; i++) { /* a lost "finger lifted" would leave a stuck finger: settle() sends it again */
        if (ok) c->owed[rep->c[i].cid] = 0;
        else if (!rep->c[i].tip) c->owed[rep->c[i].cid] = 1;
    }
}

/* Lifted fingers that Windows does not know of yet, together with those still down. Looked at every few ms, so without waiting. */
static VOID settle(_Inout_ dev_ctx_t *c)
{
    touch_report_t rep;
    ULONG k, m = 0, owed = 0;
    for (k = 0; k < MAX_CONTACTS; k++) owed += c->owed[k];
    if (!owed) return;
    RtlZeroMemory(&rep, sizeof(rep));
    for (k = 0; k < MAX_CONTACTS; k++)
        if (c->down[k] || c->owed[k]) {
            rep.c[m].tip = c->down[k];
            rep.c[m].cid = (UCHAR)k;
            rep.c[m].x = c->lx[k];
            rep.c[m].y = c->ly[k];
            m++;
        }
    send_report(c, &rep, m, 1);
}

static VOID lift_all(_Inout_ dev_ctx_t *c)
{
    touch_report_t rep;
    ULONG k, m = 0;
    RtlZeroMemory(&rep, sizeof(rep));
    for (k = 0; k < MAX_CONTACTS; k++)
        if (c->down[k]) {
            rep.c[m].cid = (UCHAR)k;
            rep.c[m].x = c->lx[k];
            rep.c[m].y = c->ly[k];
            m++;
            c->down[k] = 0;
        }
    c->ndown = 0;
    if (m) send_report(c, &rep, m, REPORT_TRIES);
}

/* One finger of a frame, in 1/16 pixels as both chips count. */
static VOID add_finger(_Inout_ dev_ctx_t *c, _Inout_ frame_t *f, _In_ ULONG id, _In_ ULONG x, _In_ ULONG y, _In_ BOOLEAN lifted)
{
    contact_t *t;
    if (id >= MAX_CONTACTS || f->seen[id] || f->n >= MAX_CONTACTS) return;
    x >>= 1;
    y >>= 1;
    if (x > c->max_x) c->max_x = x;
    if (y > c->max_y) c->max_y = y;
    if (x > LX) x = LX;
    if (y > LY) y = LY;
    f->seen[id] = TRUE;
    t = &f->rep.c[f->n];
    if (lifted) {
        if (!c->down[id] && !c->owed[id]) return;
        c->down[id] = 0;
    } else {
        if (!c->down[id] && c->down_logged < 40) { c->down_logged++; ft_log("finger %lu down x=%lu y=%lu", id, x, y); }
        c->down[id] = 1;
        c->lx[id] = (USHORT)x;
        c->ly[id] = (USHORT)y;
        t->tip = 1;
    }
    t->cid = (UCHAR)id;
    t->x = (USHORT)x;
    t->y = (USHORT)y;
    f->n++;
}

static VOID end_frame(_Inout_ dev_ctx_t *c, _Inout_ frame_t *f)
{
    ULONG i;
    for (i = 0; i < MAX_CONTACTS && f->n < MAX_CONTACTS; i++)
        if ((c->down[i] || c->owed[i]) && !f->seen[i]) { /* no longer listed: lifted */
            f->rep.c[f->n].cid = (UCHAR)i;
            f->rep.c[f->n].x = c->lx[i];
            f->rep.c[f->n].y = c->ly[i];
            f->n++;
            c->down[i] = 0;
        }
    for (c->ndown = 0, i = 0; i < MAX_CONTACTS; i++) c->ndown += c->down[i];
    if (f->n) send_report(c, &f->rep, f->n, REPORT_TRIES);
}

/* Reads one frame and reports it. FALSE if the frame could not be read. */
static BOOLEAN gt_service(_Inout_ dev_ctx_t *c)
{
    UCHAR d[GT_EVENT_HEAD + 8 * MAX_CONTACTS + 2], zero = 0;
    frame_t f;
    ULONG i, pts, sum = 0;
    BOOLEAN ok = TRUE;
    gt_read(c, c->gt_data, d, GT_EVENT_HEAD + 2 * 8 + 2); /* enough for two fingers, as Android does it */
    c->n_frames++;
    if (!d[0]) return TRUE; /* nothing new */
    for (i = 0; i < GT_EVENT_HEAD - 2; i++) sum += d[i];
    if (sum != le16(d + GT_EVENT_HEAD - 2)) { c->n_bad++; return FALSE; } /* not taken back: the chip offers it again */
    if (c->raw_logged < 16 && (d[2] & 0x0F)) {
        c->raw_logged++;
        ft_log("raw %02X %02X %02X %02X %02X %02X %02X %02X | %02X %02X %02X %02X %02X %02X %02X %02X", d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], d[8], d[9],
               d[10], d[11], d[12], d[13], d[14], d[15]);
    }
    pts = d[2] & 0x0F;
    if (d[0] & GT_EVENT_TOUCH) {
        if (pts > MAX_CONTACTS) { c->n_format++; pts = 0; ok = FALSE; }
        if (pts > 2) gt_read(c, c->gt_data + GT_EVENT_HEAD + 2 * 8, d + GT_EVENT_HEAD + 2 * 8, (pts - 2) * 8 + 2);
        if (pts && !gt_sum_ok(d + GT_EVENT_HEAD, pts * 8 + 2)) ok = FALSE;
        if (ok) {
            RtlZeroMemory(&f, sizeof(f));
            for (i = 0; i < pts; i++) {
                const UCHAR *p = d + GT_EVENT_HEAD + 8 * i;
                if ((p[0] & 0x0D) == 1) continue; /* a pen */
                add_finger(c, &f, p[0] >> 4, le16(p + 2), le16(p + 4), FALSE);
            }
            end_frame(c, &f);
        } else c->n_bad++;
    }
    if ((d[0] & GT_EVENT_REQUEST) && d[2] == GT_REQUEST_RESET) c->gt_reset = TRUE;
    gt_write(c, c->gt_data, &zero, 1); /* taken: the chip may put the next one there */
    return ok;
}

/* Reads one frame and reports it. FALSE if the frame could not be read. */
static BOOLEAN ft_service(_Inout_ dev_ctx_t *c)
{
    UCHAR d[FT_DATA_LEN];
    frame_t f;
    ULONG i, pts, fmt;
    NTSTATUS st = ft_read(c, FT_REG_DATA, d, sizeof(d));
    c->n_frames++;
    if (!NT_SUCCESS(st)) { c->n_bad++; return FALSE; }
    if (d[1] == 0xFF && d[2] == 0xFF && d[3] == 0xFF && d[4] == 0xFF) { c->n_bad++; return FALSE; } /* the chip lost its state */
    if (c->raw_logged < 16 && (d[1] & 0x0F)) {
        c->raw_logged++;
        ft_log("raw %02X %02X %02X %02X | %02X %02X %02X %02X %02X %02X %02X %02X | %02X %02X %02X %02X %02X %02X %02X %02X", d[0], d[1], d[2], d[3],
               d[4], d[5], d[6], d[7], d[8], d[9], d[10], d[11], d[12], d[13], d[14], d[15], d[16], d[17], d[18], d[19]);
    }
    fmt = d[1] >> 4;
    pts = d[1] & 0x0F;
    if ((fmt != 0 && fmt != 2) || pts > MAX_CONTACTS) { c->n_format++; return TRUE; }
    RtlZeroMemory(&f, sizeof(f));
    for (i = 0; i < pts; i++) {
        const UCHAR *p = d + 4 + (fmt == 2 ? 8 : 6) * i;
        ULONG x = ((ULONG)(p[0] & 0x0F) << 8) | p[1], y = ((ULONG)(p[2] & 0x0F) << 8) | p[3];
        if (fmt == 2) { x = (x << 4) | (p[4] >> 4); y = (y << 4) | (p[4] & 0x0F); }
        else { x <<= 4; y <<= 4; }
        add_finger(c, &f, p[2] >> 4, x, y, (BOOLEAN)(p[0] >> 6 == 1));
    }
    end_frame(c, &f);
    return TRUE;
}

static BOOLEAN service(_Inout_ dev_ctx_t *c) { return c->chip == CHIP_GOODIX ? gt_service(c) : ft_service(c); }

static BOOLEAN still_there(_Inout_ dev_ctx_t *c, _Out_ UCHAR *id)
{
    UCHAR v[GT_VERSION_LEN];
    *id = 0;
    if (c->chip == CHIP_GOODIX) return gt_version(c, v);
    return (BOOLEAN)(NT_SUCCESS(ft_read(c, FT_REG_ID, id, 1)) && *id == 0x56);
}

/* ---------------- start and main loop ---------------- */
static BOOLEAN bring_up(_Inout_ dev_ctx_t *c)
{
    UCHAR id = 0, id2 = 0, fw = 0;
    ULONG i;
    NTSTATUS st = STATUS_SUCCESS;
    chip_off(c);
    if (!supply_ok(c, "ldob23", 0x1D7, 1800) || !supply_ok(c, "ldob13", 0x1CD, 3300)) return FALSE;
    spi_pins(c);
    wr(c->gpio, 0x1000, CFG_IN);
    if (wait_stop(c, 10)) return FALSE;
    wr(c->gpio, 0x0004, 2);
    if (wait_stop(c, 200)) return FALSE;
    for (i = 0; i < 5; i++) {
        if (c->chip != CHIP_GOODIX) {
            st = ft_read(c, FT_REG_ID, &id, 1);
            if (NT_SUCCESS(st)) st = ft_read(c, FT_REG_ID2, &id2, 1);
            if (NT_SUCCESS(st) && id == 0x56 && id2 == 0x72) { c->chip = CHIP_FOCALTECH; break; }
        }
        /* the question to a Goodix chip writes something: a FocalTech chip gets time to answer first */
        if (c->chip == CHIP_GOODIX || (c->chip == CHIP_UNKNOWN && i >= 2)) {
            if (gt_present(c)) { c->chip = CHIP_GOODIX; break; }
        }
        if (wait_stop(c, 200)) return FALSE;
    }
    if (i == 5) { ft_log("no touch chip answers (%02X %02X, %08X)", id, id2, st); return FALSE; }
    if (c->chip == CHIP_GOODIX) {
        if (!gt_start(c)) return FALSE;
    } else {
        (VOID)ft_read(c, FT_REG_FWVER, &fw, 1);
        ft_log("chip %02X %02X firmware %02X, %08X after %lu tries", id, id2, fw, st, i + 1);
    }
    wr(c->gpio, 0x1008, (rd(c->gpio, 0x1008) & ~INTR_MASK) | INTR_FALLING);
    wr(c->gpio, 0x100C, 0);
    ft_log("frame pin config %08X state %lu", rd(c->gpio, 0x1008), rd(c->gpio, 0x1004) & 1);
    c->fail_run = 0;
    return TRUE;
}

_Use_decl_annotations_
VOID ft_thread(PVOID arg)
{
    dev_ctx_t *c = arg;
    PVOID objs[2];
    ULONGLONG now, last_touch = 0, last_frame = 0, last_check, last_log;
    ULONG tries = 0, logs = 0;
    BOOLEAN ready = FALSE;

    ft_log("---- f6touch 1.3.0.1 started");
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    objs[0] = &c->stop;
    objs[1] = c->timer;
    last_check = last_log = KeQueryInterruptTime();
    for (;;) {
        BOOLEAN edge, low;
        if (!ready) {
            if (tries >= 5) { /* does not answer, or answers and then sends nothing that can be read */
                if (tries == 5) ft_log("not ready after %lu tries, from now on once a minute", tries);
                if (wait_stop(c, 60000)) break;
            }
            tries++;
            ready = bring_up(c);
            if (!ready) { if (tries < 5 && wait_stop(c, 2000)) break; continue; }
            last_check = KeQueryInterruptTime();
        }
        now = KeQueryInterruptTime();
        ExSetTimer(c->timer, (c->ndown || now - last_touch < 20000000) ? -40000 : -100000, 0, NULL);
        if (KeWaitForMultipleObjects(2, objs, WaitAny, Executive, KernelMode, FALSE, NULL, NULL) == STATUS_WAIT_0) break;
        now = KeQueryInterruptTime();
        settle(c);
        edge = (BOOLEAN)(rd(c->gpio, 0x100C) & 1);
        low = (BOOLEAN)!(rd(c->gpio, 0x1004) & 1);
        if (edge) { wr(c->gpio, 0x100C, 0); c->n_edges++; }
        if (low) c->n_low++;
        if (edge || low || (c->ndown && now - last_frame > 500000)) { /* with a finger down also look again after 50 ms */
            last_frame = last_touch = now;
            if (service(c)) { c->fail_run = 0; tries = 0; }
            else if (++c->fail_run >= 50) { ft_log("50 unreadable frames: starting the chip again"); lift_all(c); ready = FALSE; continue; }
            if (c->gt_reset) { ft_log("goodix asks for a reset"); lift_all(c); ready = FALSE; continue; }
        } else if (now - last_check > 50000000 && now - last_touch > 50000000) { /* idle: is the chip still there? */
            UCHAR id = 0;
            last_check = now;
            if (!still_there(c, &id)) {
                if (++c->fail_run >= 3) { ft_log("chip does not answer (%02X): starting it again", id); ready = FALSE; }
            } else c->fail_run = tries = 0;
        }
        if (now - last_log > 300000000 && c->n_frames && logs < 200) {
            last_log = now;
            logs++;
            ft_log("30 s: edges %lu low %lu frames %lu bad %lu reports %lu dropped %lu other formats %lu max x %lu y %lu", c->n_edges, c->n_low,
                   c->n_frames, c->n_bad, c->n_reports, c->n_dropped, c->n_format, c->max_x, c->max_y);
            c->n_edges = c->n_low = c->n_frames = c->n_bad = c->n_reports = c->n_dropped = c->n_format = 0;
        }
    }
    if (ready) lift_all(c);
    ft_log("stopped");
    PsTerminateSystemThread(STATUS_SUCCESS);
}

_Use_decl_annotations_
VOID ft_ioctl(WDFQUEUE q, WDFREQUEST r, size_t out_len, size_t in_len, ULONG code)
{
    dev_ctx_t *c = get_ctx(WdfIoQueueGetDevice(q));
    NTSTATUS st;
    UNREFERENCED_PARAMETER(out_len);
    UNREFERENCED_PARAMETER(in_len);
    switch (code) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR: st = copy_out(r, &g_hid_desc, sizeof(g_hid_desc)); break;
    case IOCTL_HID_GET_REPORT_DESCRIPTOR: st = copy_out(r, g_report_desc, sizeof(g_report_desc)); break;
    case IOCTL_HID_GET_DEVICE_ATTRIBUTES: {
        HID_DEVICE_ATTRIBUTES a = { sizeof(a), 0x2808 /* FocalTech */, 0x3683, 0x0001 };
        st = copy_out(r, &a, sizeof(a));
        break; }
    case IOCTL_HID_READ_REPORT:
        st = WdfRequestForwardToIoQueue(r, c->read_q);
        if (NT_SUCCESS(st)) return;
        break;
    case IOCTL_HID_GET_FEATURE: {
        WDFMEMORY m;
        UCHAR *b;
        size_t n;
        st = WdfRequestRetrieveOutputMemory(r, &m);
        if (NT_SUCCESS(st)) {
            b = (UCHAR *)WdfMemoryGetBuffer(m, &n);
            if (n >= 2 && b[0] == RID_MAXCOUNT) { b[1] = MAX_CONTACTS; WdfRequestSetInformation(r, 2); }
            else st = STATUS_INVALID_PARAMETER;
        }
        break; }
    case IOCTL_HID_GET_STRING: {
        static const WCHAR name[] = L"Poco F6 Touch Screen";
        st = copy_out(r, name, sizeof(name));
        break; }
    case IOCTL_HID_SET_FEATURE:
    case IOCTL_HID_ACTIVATE_DEVICE:
    case IOCTL_HID_DEACTIVATE_DEVICE: st = STATUS_SUCCESS; break;
    default: st = STATUS_NOT_SUPPORTED; break;
    }
    WdfRequestComplete(r, st);
}

static VOID unmap_all(_Inout_ dev_ctx_t *c)
{
    if (c->spi) MmUnmapIoSpace(c->spi, 0x4000);
    if (c->gpio) MmUnmapIoSpace(c->gpio, 0x2000);
    if (c->core) MmUnmapIoSpace(c->core, SPMI_CORE_LEN);
    if (c->obs) MmUnmapIoSpace(c->obs, SPMI_OBS_LEN);
    c->spi = c->gpio = c->core = c->obs = NULL;
    pmic_bus_close(&c->bus);
}

_Use_decl_annotations_
NTSTATUS ft_prepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST xl)
{
    dev_ctx_t *c = get_ctx(dev);
    NTSTATUS st;
    UNREFERENCED_PARAMETER(raw);
    UNREFERENCED_PARAMETER(xl);
    st = pmic_bus_open(&c->bus);
    if (!NT_SUCCESS(st)) return st;
    c->spi = map(TLMM_PHYS(PIN_MISO), 0x4000);
    c->gpio = map(TLMM_PHYS(PIN_RESET), 0x2000);
    c->core = map(SPMI_CORE_PHYS, SPMI_CORE_LEN);
    c->obs = map(SPMI_OBS_PHYS, SPMI_OBS_LEN);
    if (!c->spi || !c->gpio || !c->core || !c->obs) { unmap_all(c); return STATUS_INSUFFICIENT_RESOURCES; }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS ft_release(WDFDEVICE dev, WDFCMRESLIST xl)
{
    UNREFERENCED_PARAMETER(xl);
    unmap_all(get_ctx(dev));
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS ft_d0_entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE prev)
{
    dev_ctx_t *c = get_ctx(dev);
    HANDLE th;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(prev);
    KeClearEvent(&c->stop);
    c->timer = ExAllocateTimer(NULL, NULL, EX_TIMER_HIGH_RESOLUTION);
    if (!c->timer) return STATUS_INSUFFICIENT_RESOURCES;
    st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, ft_thread, c);
    if (NT_SUCCESS(st)) {
        st = ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, &c->thread, NULL);
        if (!NT_SUCCESS(st)) {
            c->thread = NULL;
            KeSetEvent(&c->stop, IO_NO_INCREMENT, FALSE);
            (VOID)ZwWaitForSingleObject(th, FALSE, NULL);
        }
        ZwClose(th);
    }
    if (!NT_SUCCESS(st)) { (VOID)ExDeleteTimer(c->timer, TRUE, TRUE, NULL); c->timer = NULL; }
    return st;
}

_Use_decl_annotations_
NTSTATUS ft_d0_exit(WDFDEVICE dev, WDF_POWER_DEVICE_STATE target)
{
    dev_ctx_t *c = get_ctx(dev);
    UNREFERENCED_PARAMETER(target);
    if (c->thread) {
        KeSetEvent(&c->stop, IO_NO_INCREMENT, FALSE);
        (VOID)KeWaitForSingleObject(c->thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(c->thread);
        c->thread = NULL;
    }
    if (c->timer) { (VOID)ExDeleteTimer(c->timer, TRUE, TRUE, NULL); c->timer = NULL; }
    chip_off(c); /* the power manager may switch the supplies off from here on */
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS ft_device_add(WDFDRIVER drv, PWDFDEVICE_INIT init)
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
    pnp.EvtDevicePrepareHardware = ft_prepare;
    pnp.EvtDeviceReleaseHardware = ft_release;
    pnp.EvtDeviceD0Entry = ft_d0_entry;
    pnp.EvtDeviceD0Exit = ft_d0_exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, dev_ctx_t);
    st = WdfDeviceCreate(&init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;
    c = get_ctx(dev);
    KeInitializeEvent(&c->stop, NotificationEvent, FALSE);
    WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual);
    qc.PowerManaged = WdfFalse;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &c->read_q);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoInternalDeviceControl = ft_ioctl;
    return WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &q);
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, ft_device_add);
    return WdfDriverCreate(drv, path, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
