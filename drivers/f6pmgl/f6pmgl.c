/* f6pmgl: Windows' connection to the ADSP firmware of the Poco F6 (peridot, SM8635). ACPI\F6WA0007 (\_SB.PMGL).
 *
 * On this phone the ADSP owns the USB-C port, power delivery, the charger and the battery (device tree: qcom,pmic_glink with
 * ucsi and battery_charger). Our UEFI starts it (F6AdspDxe). This driver is the other end of the line:
 *
 *   SMEM    shared memory 0x81D00000: table at the end, private area for hosts 0 (this processor) and 2 (ADSP) with the item
 *           478 = positions (ours tail, head, theirs tail, head), 479 = ring we write, 480 = ring the ADSP writes
 *   IPCC    0x406000: doorbell to the ADSP (client 3, signal 0) and its doorbell to us, interrupt SPI 229
 *   GLINK   small packets in the rings: versions, channels by name, receive buffers ("intents"), data. As in Linux
 *           qcom_glink_native.c / qcom_glink_smem.c
 *   SMP2P   a few state bits each way (items 429 ours, 443 theirs, doorbell signal 2), as in Linux smp2p.c: we tell the ADSP that we
 *           are here ("master-kernel") and awake ("sleepstate", smp2p_sleepstate.c), it tells us that it is up or has crashed
 *           ("slave-kernel"). The ADSP waits for our side after its start
 *   channel PMIC_RTR_ADSP_APPS: messages {owner, type, opcode, ...}: owner 32778 battery and charger, 32779 USB-C (UCSI)
 *
 * All this holds as long as ACPI gives the driver the shared memory, the doorbell and its interrupt. Without them the line belongs to
 * Qualcomm's connection driver, which the Wi-Fi drivers need, and glink_if.c is used; everything above the line is the same.
 *
 * One thread does everything; the interrupt only wakes it. System sleep: the UEFI starts the ADSP anew each time, so every D0
 * entry begins from the first greeting. When only the driver stops (update, disable), the channel stays open, because the ADSP
 * never offers it again after a close; the state of the line goes to the next start through a volatile registry key.
 *
 * Log: C:\f6dev\logs\f6pmgl.log
 */
#include "f6pmgl.h"
#include <bcrypt.h>
#include "batt_key.h" /* owner/make_batt_key.py */

#define SMEM_LEN 0x200000u
#define SMEM_TOC (SMEM_LEN - 0x1000u)
#define TOC_MAGIC 0x434F5424u /* "$TOC" */
#define PRT_MAGIC 0x54525024u /* "$PRT" */
#define ITEM_POS 478u
#define ITEM_TX 479u
#define ITEM_RX 480u

#define IPCC_SEND 0x0C
#define IPCC_RECV 0x10
#define IPCC_ENABLE 0x14
#define IPCC_DISABLE 0x18
#define IPCC_CLEAR 0x1C
#define IPCC_NONE 0xFFFFFFFFu
#define ADSP_GLINK 0x00030000u /* client 3 (LPASS), signal 0 (GLINK) */
#define ADSP_SMP2P 0x00030002u /* signal 2 (SMP2P) */

#define ITEM_SMP2P_OUT 429u
#define ITEM_SMP2P_IN 443u
#define ITEM_CRASH_NOTE 423u   /* common area, text */
#define SMP2P_MAGIC 0x504D5324u /* "$SMP" */
#define SMP2P_ENTRIES 16u
#define SMP2P_SIZE (20u + SMP2P_ENTRIES * 20u) /* header; entries of 16 bytes name and 4 bytes value */
#define SMEM_MUTEX 0x01F43000ull /* tcsr mutex 3: protects the shared memory's tables */
#define MUTEX_US 1u              /* this processor's number there */

enum { G_VERSION, G_VERSION_ACK, G_OPEN, G_CLOSE, G_OPEN_ACK, G_INTENT, G_RX_DONE, G_INTENT_REQ, G_INTENT_REQ_ACK, G_DATA,
       G_CLOSE_ACK = 11, G_DATA_CONT, G_READ_NOTIF, G_RX_DONE_REUSE, G_SIGNALS };
#define FEATURE_REUSE 1u

#define LCID 1u        /* our number for the channel */
#define ANSWER_MS 1000u
#define LOG_LCID 2u
#define LOG_MAX 8192u    /* one answer: 12 bytes + this, always full length */
#define LOG_MS 500u
#define OP_LOG_GET 0x18u
#define OP_LOG_SET 0x19u

#define OWNER_BATT 32778u
#define OWNER_UCSI 32779u
#define TYPE_REQ 1u
#define OP_BATT_NOTIFY 0x07u
#define OP_BATT_GET 0x30u
#define OP_BATT_SET 0x31u
#define OP_USB_GET 0x32u
#define OP_USB_SET 0x33u
#define OP_XM_GET 0x50u /* Xiaomi's own properties, numbers in device_info\xm_charger_props.json */
#define OP_XM_SET 0x51u
#define HEAT_MS 2000u    /* as Android; the numbers in heat[] belong to this time */
#define HEAT_REPEAT_MS 30000u
#define XM_AUTHENTIC 4u  /* 1 = the battery is genuine; the ADSP charges with at most 2 A before ("fcc: BattAuth-2000") */
#define XM_DIGEST 1u     /* question to and answer from the battery's gauge chip */
#define AUTH_TRIES 5u
#define AUTH_WAIT_MS 1400u /* as Android */
#define AUTH_START_MS 4000u /* the port comes first */
#define SDP 1u           /* U_TYPE: port of a computer */
#define SDP_UA 500000u   /* what USB 2 grants a configured device; before that 100 mA ("icl: i_sdp-100") */
#define HOLD_UA 100000u  /* the ADSP holds a new supply here until its check is over ("icl: SIC-100") */
#define XM_CHECKING 19u  /* verify_process: 1 = the supply is being checked, 0 = check over: the hold ends */
#define XM_SUPPLY_OK 31u /* pd_verifed: 1 = passed Xiaomi's own check */
#define XM_GAUGE_TEMP 115u /* battery temperature, 0.1 C; asking has the gauge chip read anew */
#define XM_SCREEN_OFF 116u /* 0 = on; setting it runs the battery manager's round at once */
#define XM_BOARD_TEMP 9u   /* thermal_board_temp, 0.1 C */
#define XM_SMART_CHG 128u  /* bit 0 = on or off, bits 1..15 = which function (one of them), above its value */
#define LOWFAST_OFF 8u     /* function bit 3, "low battery fast charge"; Android's MiuiBatteryIntelligence sends 9 = on, 8 = off */
#define GAUGE_MS 10000u  /* as Android with the screen on */
#define GAUGE_READ_MS 300u
#define XM_VDM_CMD 20u   /* + 0..7: questions to a Xiaomi supply: version, voltage, temperature, session seed, authentication, verified, remove compensation */
#define XM_VDM_AUTH (XM_VDM_CMD + 4)
#define XM_PD_STATE 28u  /* state of the PD contract, 32 = ready */
#define XM_ADAPTER_ID 29u
#define XM_ADAPTER_SVID 30u
#define XM_VDM_STATE 33u /* number of the question answered last, 9 = ready for the first, 0 = no such supply */
#define SVID_XIAOMI 0x2717u
#define CHECK_GAP_MS 1000u /* from the contract to the role swap, as Android on the peridot */
#define CHECK_POLL_MS 20u
#define CHECK_FIND_MS 2000u
#define CHECK_PORT_MS 10000u
#define CHECK_AGAIN_MS 10000u
#define CHECK_TRIES 3u
#define OP_UCSI_READ 0x11u
#define OP_UCSI_WRITE 0x12u
#define OP_UCSI_NOTIFY 0x13u

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD evt_add;
EVT_WDF_DEVICE_PREPARE_HARDWARE evt_prepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE evt_release;
EVT_WDF_DEVICE_D0_ENTRY evt_d0_entry;
EVT_WDF_DEVICE_D0_ENTRY_POST_INTERRUPTS_ENABLED evt_d0_post;
EVT_WDF_DEVICE_D0_EXIT_PRE_INTERRUPTS_DISABLED evt_d0_pre;
EVT_WDF_INTERRUPT_ISR evt_isr;
EVT_WDF_INTERRUPT_DPC evt_dpc;
KSTART_ROUTINE line_thread;

/* ---------------- log ---------------- */
#define LOG_CAP (1024 * 1024) /* bytes, then the file begins anew */
ULONG g_verbose;              /* Parameters\Verbose = 1: also the battery every minute and the firmware's own texts, a few every 10 s for ever */
VOID say(_In_z_ _Printf_format_string_ PCSTR fmt, ...)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\??\\C:\\f6dev\\logs\\f6pmgl.log");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    CHAR line[400];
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

VOID say_hex(_In_z_ PCSTR what, _In_reads_(n) const UCHAR* p, ULONG n)
{
    CHAR t[3 * 64 + 1];
    ULONG i;
    if (n > 64) n = 64;
    t[0] = 0;
    for (i = 0; i < n; i++) (VOID)RtlStringCbPrintfA(t + 3 * i, sizeof(t) - 3 * i, "%02X ", p[i]);
    say("%s %s", what, t);
}

/* ---------------- shared memory: 32 bit accesses only ---------------- */
static __forceinline ULONG rd(const dev_ctx_t* c, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG*)(c->smem + o)); }
static __forceinline VOID wr(const dev_ctx_t* c, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG*)(c->smem + o), v); }

/* the ADSP's crash note in the area common to all processors */
static ULONG find_note(dev_ctx_t* c, ULONG area, ULONG len)
{
    ULONG o, end;
    if ((area & 3) || len < 0x100 || len > SMEM_LEN || area > SMEM_LEN - len) return 0;
    end = rd(c, area + 12);
    if (end > len) return 0;
    for (o = 32; o + 16 <= end;) {
        ULONG a = rd(c, area + o), sz = rd(c, area + o + 4), at = o + 16 + (rd(c, area + o + 8) >> 16);
        if ((a & 0xFFFF) != 0xA5A5 || sz > end || at + sz > end) return 0;
        if ((a >> 16) == ITEM_CRASH_NOTE && sz >= 64) return area + at;
        o = at + sz;
    }
    return 0;
}

static BOOLEAN find_items(dev_ctx_t* c)
{
    ULONG n, i, area = 0, len = 0, o, end;
    c->pos = c->tx = c->rx = c->area = c->p2p_in = c->p2p_out = c->note = 0;
    if (rd(c, SMEM_TOC) != TOC_MAGIC) return FALSE;
    n = rd(c, SMEM_TOC + 8);
    for (i = 0; i < n && i < 64; i++) {
        ULONG e = SMEM_TOC + 32 + 48 * i, hosts = rd(c, e + 12);
        if (hosts == 0x00020000u || hosts == 0x00000002u) { area = rd(c, e); len = rd(c, e + 4); }
        if (hosts == 0xFFFEFFFEu && rd(c, e + 4)) c->note = find_note(c, rd(c, e), rd(c, e + 4));
    }
    if (!area || (area & 3) || len < 0x100 || len > SMEM_LEN || area > SMEM_LEN - len || rd(c, area) != PRT_MAGIC) return FALSE;
    end = rd(c, area + 12);
    if (end > len) return FALSE;
    for (o = 32; o + 16 <= end;) {
        ULONG a = rd(c, area + o), sz = rd(c, area + o + 4), x = rd(c, area + o + 8), at = o + 16 + (x >> 16), use = sz - (x & 0xFFFF);
        if ((a & 0xFFFF) != 0xA5A5 || sz > end || (x & 0xFFFF) > sz || at + sz > end) return FALSE;
        if ((a >> 16) == ITEM_POS && use == 32) c->pos = area + at;
        if ((a >> 16) == ITEM_TX) { c->tx = area + at; c->tx_len = use; }
        if ((a >> 16) == ITEM_RX) { c->rx = area + at; c->rx_len = use; }
        if ((a >> 16) == ITEM_SMP2P_IN && use >= SMP2P_SIZE) c->p2p_in = area + at;
        if ((a >> 16) == ITEM_SMP2P_OUT && use >= SMP2P_SIZE) c->p2p_out = area + at;
        o = at + sz;
    }
    c->area = area;
    return c->pos && c->tx && c->rx && !(c->tx_len & 7) && !(c->rx_len & 7) && c->tx_len >= 256 && c->rx_len >= 256;
}

/* ---------------- rings ---------------- */
static ULONG rx_avail(dev_ctx_t* c)
{
    ULONG tail = rd(c, c->pos + 8), head = rd(c, c->pos + 12);
    if (tail >= c->rx_len || head >= c->rx_len) { c->broken = TRUE; return 0; }
    return head >= tail ? head - tail : c->rx_len - tail + head;
}

static VOID rx_peek(dev_ctx_t* c, ULONG skip, _Out_writes_bytes_(n) PVOID out, ULONG n)
{
    ULONG o = rd(c, c->pos + 8) + skip, i, w;
    KeMemoryBarrier();
    for (i = 0; i < n; i += 4) {
        ULONG k = n - i < 4 ? n - i : 4;
        w = rd(c, c->rx + (o + i) % c->rx_len);
        RtlCopyMemory((PUCHAR)out + i, &w, k);
    }
}

static VOID rx_advance(dev_ctx_t* c, ULONG n)
{
    KeMemoryBarrier();
    wr(c, c->pos + 8, (rd(c, c->pos + 8) + n) % c->rx_len);
}

static VOID kick(const dev_ctx_t* c)
{
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((volatile ULONG*)(c->ipcc + IPCC_SEND), ADSP_GLINK);
}

/* header and data as one packet, padded to 8 bytes; FALSE when the ADSP does not make room */
static BOOLEAN tx(dev_ctx_t* c, const VOID* head, ULONG hn, const VOID* data, ULONG dn)
{
    ULONG total = (hn + dn + 7) & ~7u, tail, h, i, tries;
    if (hn & 3 || total > c->tx_len / 2) return FALSE;
    for (tries = 0;; tries++) {
        ULONG used;
        LARGE_INTEGER t;
        tail = rd(c, c->pos);
        h = rd(c, c->pos + 4);
        if (tail >= c->tx_len || h >= c->tx_len) { c->broken = TRUE; return FALSE; }
        used = h >= tail ? h - tail : c->tx_len - tail + h;
        if (c->tx_len - used >= total + 16) break; /* never quite full, as Linux */
        if (tries == 100) { say("the ADSP does not empty its mailbox"); c->broken = TRUE; return FALSE; }
        t.QuadPart = -10 * 10000LL;
        KeDelayExecutionThread(KernelMode, FALSE, &t);
    }
    for (i = 0; i < total; i += 4) {
        ULONG w = 0;
        if (i < hn) RtlCopyMemory(&w, (const UCHAR*)head + i, 4);
        else if (i - hn < dn) RtlCopyMemory(&w, (const UCHAR*)data + (i - hn), dn - (i - hn) < 4 ? dn - (i - hn) : 4);
        wr(c, c->tx + (h + i) % c->tx_len, w);
    }
    KeMemoryBarrier();
    wr(c, c->pos + 4, (h + total) % c->tx_len);
    kick(c);
    return TRUE;
}

static BOOLEAN cmd(dev_ctx_t* c, USHORT op, USHORT p1, ULONG p2)
{
    ULONG m[2];
    m[0] = op | ((ULONG)p1 << 16);
    m[1] = p2;
    return tx(c, m, 8, NULL, 0);
}

/* ---------------- SMP2P: state bits ---------------- */
/* makes our item in the private area, as Linux qcom_smem_alloc_private: at the end of the first list, under the hardware lock */
static BOOLEAN p2p_make_item(dev_ctx_t* c)
{
    PHYSICAL_ADDRESS pa;
    volatile ULONG* lock;
    ULONG tries, end, need = 16 + ((SMP2P_SIZE + 7) & ~7u), i;
    BOOLEAN ok = FALSE;
    pa.QuadPart = SMEM_MUTEX;
    lock = (volatile ULONG*)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!lock) return FALSE;
    for (tries = 0; tries < 100; tries++) {
        LARGE_INTEGER d;
        WRITE_REGISTER_ULONG(lock, MUTEX_US);
        if (READ_REGISTER_ULONG(lock) == MUTEX_US) break;
        d.QuadPart = -10 * 10000LL;
        KeDelayExecutionThread(KernelMode, FALSE, &d);
    }
    if (tries < 100) {
        end = rd(c, c->area + 12);
        if (!(end & 7) && end + need <= rd(c, c->area + 16)) {
            ULONG h = c->area + end;
            for (i = 16; i < need; i += 4) wr(c, h + i, 0);
            wr(c, h, 0xA5A5u | (ITEM_SMP2P_OUT << 16));
            wr(c, h + 4, need - 16);
            wr(c, h + 8, need - 16 - SMP2P_SIZE);
            wr(c, h + 12, 0);
            KeMemoryBarrier();
            wr(c, c->area + 12, end + need);
            c->p2p_out = h + 16;
            ok = TRUE;
        }
        KeMemoryBarrier();
        WRITE_REGISTER_ULONG(lock, 0);
    }
    MmUnmapIoSpace((PVOID)lock, 0x1000);
    return ok;
}

static VOID p2p_entry(dev_ctx_t* c, ULONG n, _In_reads_(16) const CHAR* name, ULONG value)
{
    ULONG i, w;
    for (i = 0; i < 16; i += 4) { RtlCopyMemory(&w, name + i, 4); wr(c, c->p2p_out + 20 + 20 * n + i, w); }
    wr(c, c->p2p_out + 20 + 20 * n + 16, value);
}

static VOID p2p_start(dev_ctx_t* c)
{
    static const CHAR names[3][16] = { "master-kernel", "sleepstate", "rdbg" };
    if (c->p2p_out) return; /* made by an earlier start of this driver */
    if (!p2p_make_item(c)) { say("smp2p: no room or no lock"); return; }
    p2p_entry(c, 0, names[0], 0);        /* bit 0: stop */
    p2p_entry(c, 1, names[1], 1u << 12); /* bit 12: awake */
    p2p_entry(c, 2, names[2], 0);
    wr(c, c->p2p_out, SMP2P_MAGIC);
    wr(c, c->p2p_out + 8, 2u << 16);               /* from host 0 to host 2 */
    wr(c, c->p2p_out + 12, SMP2P_ENTRIES | (3u << 16));
    wr(c, c->p2p_out + 16, 0);
    KeMemoryBarrier();
    wr(c, c->p2p_out + 4, 1 | (1u << 8));          /* version 1, feature 1 (restart confirmation) */
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((volatile ULONG*)(c->ipcc + IPCC_SEND), ADSP_SMP2P);
    say("smp2p: our side is up");
}

/* logs what the ADSP reports about itself */
static VOID p2p_look(dev_ctx_t* c)
{
    ULONG n, i, k, w;
    if (!c->p2p_in || rd(c, c->p2p_in) != SMP2P_MAGIC) return;
    n = rd(c, c->p2p_in + 12) >> 16;
    for (i = 0; i < n && i < SMP2P_ENTRIES; i++) {
        CHAR name[17];
        ULONG v = rd(c, c->p2p_in + 20 + 20 * i + 16);
        for (k = 0; k < 16; k += 4) { w = rd(c, c->p2p_in + 20 + 20 * i + k); RtlCopyMemory(name + k, &w, 4); }
        name[16] = 0;
        if (i < c->p2p_seen && v == c->p2p_val[i]) continue;
        c->p2p_val[i] = v;
        say("the ADSP's state \"%s\" = %08X", name, v);
        if (!strcmp(name, "slave-kernel") && (v & 1) && c->note) {
            CHAR text[129];
            for (k = 0; k < 128; k += 4) { w = rd(c, c->note + k); RtlCopyMemory(text + k, &w, 4); }
            text[128] = 0;
            say("THE ADSP HAS CRASHED: %s", text);
            c->broken = TRUE;
        }
    }
    c->p2p_seen = i;
}

/* ---------------- packets from the ADSP ---------------- */
VOID on_message(dev_ctx_t* c, const UCHAR* p, ULONG n)
{
    ULONG h[3];
    if (n < 12 || n > RX_LEN) return;
    RtlCopyMemory(h, p, 12);
    if (h[0] == OWNER_BATT && h[2] == OP_XM_GET && n > 17) { /* property 0x55: the firmware's own debug texts */
        ULONG prop;
        RtlCopyMemory(&prop, p + 12, 4);
        if (prop == 0x55) {
            CHAR text[240];
            ULONG len = n - 17 < sizeof(text) - 1 ? n - 17 : sizeof(text) - 1;
            RtlCopyMemory(text, p + 17, len);
            text[len] = 0;
            if (g_verbose) say("fw: %s", text);
            return;
        }
    }
    if (h[0] == c->want_owner && h[2] == c->want_op && !c->got) {
        RtlCopyMemory(c->ans, p, n);
        c->ans_len = n;
        c->got = TRUE;
        return;
    }
    if (h[0] == OWNER_UCSI && h[2] == OP_UCSI_NOTIFY && n >= 16) {
        ULONG cci;
        RtlCopyMemory(&cci, p + 12, 4);
        if (cci & 0xFE) c->port_event = TRUE;
        return;
    }
    if (h[0] == OWNER_BATT && h[2] == OP_BATT_NOTIFY) { InterlockedExchange(&c->batt_event, 1); return; }
    say("message from the ADSP: owner %u type %u opcode 0x%X, %u bytes", h[0], h[1], h[2], n);
    say_hex("   ", p + 12, n - 12);
}

/* ---------------- the firmware's full log (as Android's charger-ulog-glink.ko) ---------------- */
VOID log_text(dev_ctx_t* c, const UCHAR* p, ULONG len)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\??\\C:\\f6dev\\logs\\f6fw.log");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE f;
    ULONG op = 0, n = 0;
    const CHAR* text = (const CHAR*)p + 12;
    if (len >= 12) {
        RtlCopyMemory(&op, p + 8, 4);
        while (n < len - 12 && text[n]) n++;
        if (op == OP_LOG_SET) say("log: categories and level set");
        else if (op == OP_LOG_GET && n) {
            CHAR stamp[32];
            LARGE_INTEGER now;
            TIME_FIELDS tf;
            size_t sn = 0;
            KeQuerySystemTime(&now);
            ExSystemTimeToLocalTime(&now, &now);
            RtlTimeToTimeFields(&now, &tf);
            (VOID)RtlStringCbPrintfA(stamp, sizeof(stamp), "\r\n@%02u:%02u:%02u.%03u\r\n", tf.Hour, tf.Minute, tf.Second, tf.Milliseconds);
            (VOID)RtlStringCbLengthA(stamp, sizeof(stamp), &sn);
            InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
            if (NT_SUCCESS(ZwCreateFile(&f, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                        FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
                (VOID)ZwWriteFile(f, NULL, NULL, NULL, &io, stamp, (ULONG)sn, NULL, NULL);
                (VOID)ZwWriteFile(f, NULL, NULL, NULL, &io, (PVOID)text, n, NULL, NULL);
                ZwClose(f);
            }
        }
        c->log_wait = FALSE;
        c->log_more = op == OP_LOG_GET && n > LOG_MAX / 8; /* the ADSP drops the oldest lines when nobody fetches them: at once again */
    }
}

static VOID log_data(dev_ctx_t* c, const ULONG* h)
{
    ULONG b = h[1] - 1, chunk = h[2];
    if (b >= LOG_BUFS || chunk > LOG_LEN || c->logn[b] + chunk > LOG_LEN) { say("log: buffer %u, %u bytes: does not fit, dropped", h[1], chunk); return; }
    rx_peek(c, 16, c->logb[b] + c->logn[b], chunk);
    c->logn[b] += chunk;
    if (h[3]) return;
    log_text(c, c->logb[b], c->logn[b]);
    c->logn[b] = 0;
}

/* one request, the answer comes to log_data; FALSE = the ADSP has given no buffer yet */
static BOOLEAN log_send(dev_ctx_t* c, ULONG op, const ULONG* body, ULONG n)
{
    ULONG m[4], msg[8], i;
    if (n > sizeof(msg) - 12) return FALSE;
    msg[0] = OWNER_BATT; msg[1] = TYPE_REQ; msg[2] = op;
    RtlCopyMemory(msg + 3, body, n);
    if (c->shared) {
        c->log_wait = TRUE;
        c->log_sent = now_ms();
        return shared_send(c, CHAN_LOG, msg, 12 + n);
    }
    for (i = 0; i < LOG_INTENTS; i++) if (c->log_int[i].size >= 12 + n && !c->log_int[i].used) break;
    if (i == LOG_INTENTS) {
        if (!c->log_asked) c->log_asked = cmd(c, G_INTENT_REQ, LOG_LCID, 12 + n);
        return FALSE;
    }
    c->log_int[i].used = TRUE;
    m[0] = G_DATA | (LOG_LCID << 16); m[1] = c->log_int[i].id; m[2] = 12 + n; m[3] = 0;
    c->log_wait = TRUE;
    c->log_sent = now_ms();
    return tx(c, m, 16, msg, 12 + n);
}

static VOID log_run(dev_ctx_t* c)
{
    ULONG i, m[4];
    if (!c->log_on || (!c->log_rcid && !c->shared)) return;
    if (!c->log_opened) {
        c->log_opened = TRUE;
        if (c->shared) { if (!shared_log_open(c)) c->log_on = c->log_opened = FALSE; return; }
        (VOID)cmd(c, G_OPEN_ACK, (USHORT)c->log_rcid, 0);
        m[0] = G_OPEN | (LOG_LCID << 16);
        m[1] = sizeof(LOG_CHANNEL);
        (VOID)tx(c, m, 8, LOG_CHANNEL, sizeof(LOG_CHANNEL));
        for (i = 0; i < LOG_BUFS; i++) {
            c->logn[i] = 0;
            m[0] = G_INTENT | (LOG_LCID << 16); m[1] = 1; m[2] = LOG_LEN; m[3] = i + 1;
            (VOID)tx(c, m, 16, NULL, 0);
        }
        return;
    }
    if (!c->log_acked || (c->log_wait && now_ms() - c->log_sent < 3000)) return;
    if (c->log_new) {
        ULONG q[5];
        q[0] = 0; q[1] = c->log_cat[0]; q[2] = c->log_cat[1]; q[3] = c->log_level; q[4] = 0; /* filler, 64 bit categories, level */
        if (log_send(c, OP_LOG_SET, q, sizeof(q))) c->log_new = FALSE;
    } else if (c->log_more || now_ms() - c->log_sent >= LOG_MS / 5) {
        ULONG max = LOG_MAX;
        (VOID)log_send(c, OP_LOG_GET, &max, 4);
    }
}

/* development access, owner 0: 1 = log on {categories low, high, level}, 2 = log off, 3 = {1 = the driver leaves the input limit alone} */
static VOID dev_control(dev_ctx_t* c)
{
    ULONG v[4];
    RtlZeroMemory(v, sizeof(v));
    RtlCopyMemory(v, c->dev_buf, c->dev_n < sizeof(v) ? c->dev_n : sizeof(v));
    if (c->dev_op == 1) { c->log_cat[0] = v[0]; c->log_cat[1] = v[1]; c->log_level = v[2]; c->log_on = c->log_new = TRUE; }
    else if (c->dev_op == 2) c->log_on = FALSE;
    else if (c->dev_op == 3) { c->icl_hands_off = v[0] != 0; c->icl_next = 0; }
    say("development: log %u (channel %u, open %u), input limit left alone %u", c->log_on, c->log_rcid, c->log_acked, c->icl_hands_off);
    v[0] = c->log_on; v[1] = c->log_rcid; v[2] = c->log_acked; v[3] = c->icl_hands_off;
    RtlCopyMemory(c->dev_buf, v, sizeof(v));
    c->dev_len = sizeof(v);
}

static VOID open_ours(dev_ctx_t* c)
{
    ULONG m[2];
    if (c->opened) return;
    c->opened = TRUE;
    m[0] = G_OPEN | (LCID << 16);
    m[1] = sizeof(CHANNEL);
    (VOID)tx(c, m, 8, CHANNEL, sizeof(CHANNEL));
}

static VOID on_open(dev_ctx_t* c, ULONG rcid, ULONG len)
{
    CHAR name[40];
    ULONG i, m[4];
    RtlZeroMemory(name, sizeof(name));
    rx_peek(c, 8, name, len < sizeof(name) - 1 ? len : sizeof(name) - 1);
    say("the ADSP offers channel %u \"%s\"", rcid, name);
    if (!strcmp(name, LOG_CHANNEL)) c->log_rcid = rcid; /* opened only when asked for */
    if (strcmp(name, CHANNEL) || c->remote_open) return; /* the others belong to services we do not have */
    c->rcid = rcid;
    c->remote_open = TRUE;
    (VOID)cmd(c, G_OPEN_ACK, (USHORT)rcid, 0);
    open_ours(c);
    for (i = 0; i < RX_BUFS; i++) {
        c->rxn[i] = 0;
        m[0] = G_INTENT | (LCID << 16);
        m[1] = 1;
        m[2] = RX_LEN;
        m[3] = i + 1;
        (VOID)tx(c, m, 16, NULL, 0);
    }
}

static VOID on_data(dev_ctx_t* c, const ULONG* h, ULONG avail)
{
    ULONG id = h[1], chunk = h[2], left = h[3], b = id - 1, cid = h[0] >> 16;
    UNREFERENCED_PARAMETER(avail);
    if (!c->remote_open || cid != c->rcid || b >= RX_BUFS || chunk > RX_LEN || c->rxn[b] + chunk > RX_LEN) {
        say("data for channel %u buffer %u, %u bytes: not ours, dropped", cid, id, chunk);
        return;
    }
    rx_peek(c, 16, c->rxb[b] + c->rxn[b], chunk);
    c->rxn[b] += chunk;
    if (left) return;
    on_message(c, c->rxb[b], c->rxn[b]);
    c->rxn[b] = 0;
}

static VOID drain(dev_ctx_t* c)
{
    ULONG guard;
    if (c->shared) { shared_drain(c); return; }
    if (!c->rx) return;
    p2p_look(c);
    for (guard = 0; guard < 2000 && !c->broken; guard++) {
        ULONG n = rx_avail(c), h[4], op, p1, p2, size = 8, done = 0, i;
        if (n < 8) return;
        rx_peek(c, 0, h, 8);
        op = h[0] & 0xFFFF; p1 = h[0] >> 16; p2 = h[1];
        switch (op) {
        case G_VERSION:
            say("the ADSP greets: version %u, features 0x%X", p1, p2);
            c->features = p2 & FEATURE_REUSE;
            (VOID)cmd(c, G_VERSION_ACK, 1, c->features);
            break;
        case G_VERSION_ACK:
            say("the ADSP accepts version %u, features 0x%X", p1, p2);
            break;
        case G_OPEN:
            size = 8 + (((p2 & 0xFFFF) + 7) & ~7u);
            if (n < size) return;
            on_open(c, p1, p2 & 0xFFFF);
            break;
        case G_OPEN_ACK:
            if (p1 == LCID) { c->acked = TRUE; say("channel open"); }
            else if (p1 == LOG_LCID) c->log_acked = TRUE;
            break;
        case G_CLOSE:
            say("the ADSP closes channel %u", p1);
            (VOID)cmd(c, G_CLOSE_ACK, (USHORT)p1, 0);
            if (c->log_rcid && p1 == c->log_rcid) c->log_rcid = 0, c->log_on = c->log_opened = c->log_acked = FALSE;
            if (c->remote_open && p1 == c->rcid) { if (c->opened) (VOID)cmd(c, G_CLOSE, LCID, 0); c->remote_open = c->acked = c->opened = c->services_up = FALSE; RtlZeroMemory(c->intents, sizeof(c->intents)); }
            break;
        case G_INTENT:
            if (p2 > 64) { c->broken = TRUE; return; }
            size = 8 + 8 * p2;
            if (n < size) return;
            for (; done < p2; done++) {
                rx_peek(c, 8 + 8 * done, h, 8);
                for (i = 0; c->log_opened && p1 == c->log_rcid && i < LOG_INTENTS; i++)
                    if (!c->log_int[i].size) { c->log_int[i].size = h[0]; c->log_int[i].id = h[1]; c->log_int[i].used = FALSE; break; }
                for (i = 0; p1 == c->rcid && i < MAX_INTENTS; i++)
                    if (!c->intents[i].size) { c->intents[i].size = h[0]; c->intents[i].id = h[1]; c->intents[i].used = FALSE; break; }
            }
            if (c->log_opened && p1 == c->log_rcid) c->log_asked = FALSE; else c->asked_intent = FALSE;
            break;
        case G_RX_DONE:
        case G_RX_DONE_REUSE:
            for (i = 0; c->log_opened && p1 == c->log_rcid && i < LOG_INTENTS; i++)
                if (c->log_int[i].size && c->log_int[i].id == p2) { if (op == G_RX_DONE) c->log_int[i].size = 0; c->log_int[i].used = FALSE; }
            for (i = 0; p1 == c->rcid && i < MAX_INTENTS; i++)
                if (c->intents[i].size && c->intents[i].id == p2) { if (op == G_RX_DONE) c->intents[i].size = 0; c->intents[i].used = FALSE; }
            break;
        case G_INTENT_REQ:
            (VOID)cmd(c, G_INTENT_REQ_ACK, c->log_opened && p1 == c->log_rcid ? LOG_LCID : LCID, 0); /* our buffers are fixed and large enough for every known message */
            say("the ADSP wants a buffer of %u bytes: refused", p2);
            break;
        case G_DATA:
        case G_DATA_CONT: {
            ULONG id;
            if (n < 16) return;
            rx_peek(c, 0, h, 16);
            if (h[2] > c->rx_len) { c->broken = TRUE; return; }
            size = 16 + ((h[2] + 7) & ~7u);
            if (n < size) return;
            id = h[1];
            if (c->log_opened && p1 == c->log_rcid) {
                log_data(c, h);
                rx_advance(c, size);
                if (!h[3]) {
                    (VOID)cmd(c, (USHORT)(c->features & FEATURE_REUSE ? G_RX_DONE_REUSE : G_RX_DONE), LOG_LCID, id);
                    if (!(c->features & FEATURE_REUSE)) { ULONG m[4]; m[0] = G_INTENT | (LOG_LCID << 16); m[1] = 1; m[2] = LOG_LEN; m[3] = id; (VOID)tx(c, m, 16, NULL, 0); }
                }
                continue;
            }
            on_data(c, h, n);
            rx_advance(c, size);
            if (!h[3] && c->remote_open && p1 == c->rcid) (VOID)cmd(c, (USHORT)(c->features & FEATURE_REUSE ? G_RX_DONE_REUSE : G_RX_DONE), LCID, id);
            if (!h[3] && !(c->features & FEATURE_REUSE) && id - 1 < RX_BUFS) {
                ULONG m[4];
                m[0] = G_INTENT | (LCID << 16); m[1] = 1; m[2] = RX_LEN; m[3] = id;
                (VOID)tx(c, m, 16, NULL, 0);
            }
            continue;
        }
        case G_READ_NOTIF:
            rx_advance(c, 8);
            kick(c);
            continue;
        case G_INTENT_REQ_ACK:
        case G_CLOSE_ACK:
        case G_SIGNALS:
            break;
        default:
            say("unknown packet %u (%08X %08X): stopping", op, h[0], h[1]);
            c->broken = TRUE;
            return;
        }
        rx_advance(c, size);
    }
}

/* ---------------- handing the open line to the next start of this driver ---------------- */
typedef struct { ULONG magic, tx_head, rx_tail, rcid, features; intent_t intents[MAX_INTENTS]; } saved_t;
#define SAVED_MAGIC 0x31473650u

static HANDLE state_key(void)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\f6pmgl\\State");
    OBJECT_ATTRIBUTES oa;
    HANDLE k;
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    return NT_SUCCESS(ZwCreateKey(&k, KEY_READ | KEY_WRITE, &oa, 0, NULL, REG_OPTION_VOLATILE, NULL)) ? k : NULL;
}

static VOID save_line(const dev_ctx_t* c, BOOLEAN valid)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"Line");
    saved_t s;
    HANDLE k = state_key();
    if (!k) return;
    RtlZeroMemory(&s, sizeof(s));
    if (valid) {
        s.magic = SAVED_MAGIC;
        s.tx_head = rd(c, c->pos + 4);
        s.rx_tail = rd(c, c->pos + 8);
        s.rcid = c->rcid;
        s.features = c->features;
        RtlCopyMemory(s.intents, c->intents, sizeof(s.intents));
    }
    (VOID)ZwSetValueKey(k, &name, 0, REG_BINARY, &s, sizeof(s));
    ZwClose(k);
}

/* valid only when the rings stand exactly where the last start left them */
static BOOLEAN take_line(dev_ctx_t* c)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"Line");
    ULONG buf[(sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(saved_t)) / 4 + 2], n;
    PKEY_VALUE_PARTIAL_INFORMATION v = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    saved_t s;
    HANDLE k = state_key();
    NTSTATUS st;
    if (!k) return FALSE;
    st = ZwQueryValueKey(k, &name, KeyValuePartialInformation, v, sizeof(buf), &n);
    ZwClose(k);
    if (!NT_SUCCESS(st) || v->DataLength != sizeof(s)) return FALSE;
    RtlCopyMemory(&s, v->Data, sizeof(s));
    save_line(c, FALSE); /* good for one start */
    if (s.magic != SAVED_MAGIC || s.tx_head != rd(c, c->pos + 4) || s.rx_tail != rd(c, c->pos + 8)) return FALSE;
    c->rcid = s.rcid;
    c->features = s.features;
    RtlCopyMemory(c->intents, s.intents, sizeof(s.intents));
    c->remote_open = c->acked = c->opened = TRUE;
    return TRUE;
}

/* ---------------- the thread ---------------- */
/* waits for the doorbell or the time; TRUE = the device is going away */
BOOLEAN pause(dev_ctx_t* c, ULONG ms)
{
    PVOID o[2];
    LARGE_INTEGER t;
    NTSTATUS st;
    o[0] = &c->stop;
    o[1] = &c->wake;
    t.QuadPart = -10000LL * ms;
    st = KeWaitForMultipleObjects(2, o, WaitAny, Executive, KernelMode, FALSE, &t, NULL);
    if (st == STATUS_WAIT_0) return TRUE;
    if (!c->broken) drain(c);
    return FALSE;
}

/* sends one message and waits for its answer (in ans); FALSE = no answer or going away */
static BOOLEAN ask(dev_ctx_t* c, ULONG owner, ULONG op, const VOID* body, ULONG n)
{
    ULONG m[4 + 3], i, need = 12 + n;
    UCHAR msg[12 + 64];
    LARGE_INTEGER f, t0, t;
    intent_t* it = NULL;
    if (n > 64 || !c->acked || c->broken) return FALSE;
    t0 = KeQueryPerformanceCounter(&f);
    while (!c->shared) {
        for (i = 0; i < MAX_INTENTS && !it; i++)
            if (c->intents[i].size >= need && !c->intents[i].used) it = &c->intents[i];
        if (it) break;
        if (!c->asked_intent) { c->asked_intent = TRUE; if (!cmd(c, G_INTENT_REQ, LCID, need)) return FALSE; }
        t = KeQueryPerformanceCounter(NULL);
        if ((t.QuadPart - t0.QuadPart) * 1000 / f.QuadPart > ANSWER_MS) { c->asked_intent = FALSE; say("the ADSP gives no buffer for %u bytes", need); return FALSE; }
        if (pause(c, 50)) return FALSE;
        if (!c->acked || c->broken) return FALSE;
    }
    ((ULONG*)msg)[0] = owner; ((ULONG*)msg)[1] = TYPE_REQ; ((ULONG*)msg)[2] = op;
    if (n) RtlCopyMemory(msg + 12, body, n);
    c->want_owner = owner; c->want_op = op; c->got = FALSE;
    if (it) {
        it->used = TRUE;
        m[0] = G_DATA | (LCID << 16); m[1] = it->id; m[2] = need; m[3] = 0;
        if (!tx(c, m, 16, msg, need)) return FALSE;
    } else if (!shared_send(c, CHAN_MAIN, msg, need)) { c->want_op = 0; return FALSE; }
    t0 = KeQueryPerformanceCounter(&f);
    while (!c->got) {
        t = KeQueryPerformanceCounter(NULL);
        if ((t.QuadPart - t0.QuadPart) * 1000 / f.QuadPart > ANSWER_MS) { c->want_op = 0; say("no answer: owner %u opcode 0x%X", owner, op); return FALSE; }
        if (pause(c, 50) || c->broken || !c->acked) { c->want_op = 0; return FALSE; }
    }
    c->want_op = 0;
    return TRUE;
}

static BOOLEAN read_props(dev_ctx_t* c, ULONG op, _Inout_updates_(count) ULONG* v, ULONG count)
{
    ULONG i, q[3], a[3];
    for (i = 0; i < count; i++) {
        q[0] = 0; q[1] = i; q[2] = 0;
        if (!ask(c, OWNER_BATT, op, q, 12)) return FALSE;
        if (c->ans_len < 24) continue;
        RtlCopyMemory(a, c->ans + 12, 12); /* property, value, result */
        if (a[0] == i && !a[2]) v[i] = a[1];
    }
    return TRUE;
}

static BOOLEAN get_prop(dev_ctx_t* c, ULONG op, ULONG prop, _Out_ ULONG* v)
{
    ULONG q[3], a[3];
    q[0] = 0; q[1] = prop; q[2] = 0;
    *v = 0;
    if (!ask(c, OWNER_BATT, op, q, 12) || c->ans_len < 24) return FALSE;
    RtlCopyMemory(a, c->ans + 12, 12); /* property, value, result */
    *v = a[1];
    return a[0] == prop && !a[2];
}

static BOOLEAN set_prop(dev_ctx_t* c, ULONG op, ULONG prop, ULONG v)
{
    ULONG q[3];
    q[0] = 0; q[1] = prop; q[2] = v;
    return ask(c, OWNER_BATT, op, q, 12);
}

/* the right answer of a genuine battery or supply: HMAC-SHA256 over the question */
static BOOLEAN right_answer(_In_reads_(32) const UCHAR* key, _In_reads_(n) const UCHAR* q, ULONG n, _Out_writes_(32) UCHAR* a)
{
    BCRYPT_ALG_HANDLE alg;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    RtlZeroMemory(a, 32);
    if (!NT_SUCCESS(st)) { say("check: no hash, %08X", st); return FALSE; }
    st = BCryptHash(alg, (PUCHAR)key, 32, (PUCHAR)q, n, a, 32);
    (VOID)BCryptCloseAlgorithmProvider(alg, 0);
    if (!NT_SUCCESS(st)) say("check: hash, %08X", st);
    return NT_SUCCESS(st);
}

/* Is the battery genuine? As Android's batterysecret: the gauge chip in the battery gets 32 random bytes and has to answer with their
 * HMAC. The ADSP passes both on (property 1 with 32 bytes; ask, wait, fetch) and charges with at most 2 A until it is told "genuine".
 * It is told so only after a right answer: with a foreign battery the limit stays. Runs after every start of the ADSP, in steps,
 * so that the port does not wait for it. */
static VOID check_battery(dev_ctx_t* c)
{
    ULONG m[10], v;
    UCHAR want[32];
    if (c->auth == AUTH_DONE || now_ms() < c->auth_at) return;
    RtlZeroMemory(m, sizeof(m)); /* property, 32 bytes, which battery (0 = the only one) */
    m[0] = XM_DIGEST;
    if (c->auth == AUTH_DUE) {
        if (!c->auth_tries && get_prop(c, OP_XM_GET, XM_AUTHENTIC, &v) && v) { /* only the driver was started anew */
            say("battery check: the ADSP still knows the result");
            c->auth = AUTH_DONE;
            return;
        }
        c->auth_tries++;
        if (NT_SUCCESS(BCryptGenRandom(NULL, c->auth_q, sizeof(c->auth_q), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
            RtlCopyMemory(m + 1, c->auth_q, 32);
            if (ask(c, OWNER_BATT, OP_XM_SET, m, sizeof(m))) { c->auth = AUTH_ASKED; c->auth_at = now_ms() + AUTH_WAIT_MS; return; }
        }
    } else {
        c->auth = AUTH_DUE;
        if (ask(c, OWNER_BATT, OP_XM_GET, m, sizeof(m)) && c->ans_len >= 48 && *(const ULONG*)(c->ans + 12) == XM_DIGEST && right_answer(batt_key, c->auth_q, 32, want) &&
            RtlEqualMemory(want, c->ans + 16, 32)) {
            if (!set_prop(c, OP_XM_SET, XM_AUTHENTIC, 1) || !get_prop(c, OP_XM_GET, XM_AUTHENTIC, &v)) v = 0;
            say("battery check: genuine (try %u), ADSP told: %s", c->auth_tries, v ? "yes" : "NO");
            if (v) { c->auth = AUTH_DONE; return; }
        }
    }
    if (c->auth_tries >= AUTH_TRIES) {
        say("battery check: NOT PASSED in %u tries, charging stays limited to 2 A", c->auth_tries);
        c->auth = AUTH_DONE;
    }
    c->auth_at = now_ms() + 2000;
}
/* How much current the battery may take at which temperature. On Android mi_thermald works this out and sends it as the battery's
 * "constant charge current"; the ADSP calls it SIC. Levels, gains and limits: the phone's own thermal-chg-only.conf, CHG-ONLY-SIC-BAT.
 * Formula: mi_thermald, convert_target_to_output, every 2 s: current += ki * (target - temperature) + ks * (last temperature - temperature),
 * kept between the level's limits; a new supply starts at the upper one. The temperature is Android's mix of the battery and six sensors on the
 * board (board_temp.c). The USB connector is not in it: the ADSP watches that by itself (Anti_Burn: less power from 55 C, more steps from 65 C),
 * as well as the battery, and it has its own limits for supplies that are not Xiaomi's.
 * The first long fast charge was watched under a stricter limit of 10 A (2026-12-26: 31 to 82 % in 17 min, 8 A, battery steady at 37.5 C); since then Android's own limits alone. */
static const struct { LONG up, down, target, ks, ki; ULONG max, min; } heat[] = { /* 0.01 C: level entered at, left below, aimed at; mA per C; mA */
    { 0, 0, 0, 0, 0, 15600, 15600 }, { 3520, 3450, 3720, 6500, 100, 13500, 4600 }, { 3850, 3770, 3950, 6300, 100, 8000, 4500 },
    { 4130, 3900, 4350, 6000, 100, 4500, 2500 }, { 4450, 4400, 4450, 6000, 100, 1000, 1000 }, { 4500, 4450, 4500, 6000, 100, 500, 500 },
    { 4600, 4550, 4600, 6000, 100, 300, 300 } };
#define HEAT_UNKNOWN_MA 1000u /* a sensor does not answer, or nobody watches */

/* The ADSP's own "low battery fast charge" (Android's setting; 20 to 41 %, screen off, table xm_lowfast_cfg) stays off: it would leave the
 * current worked out here aside, and its table is the lower one (see fast[]). The board's temperature is told as on Android. */
static VOID tell_board(dev_ctx_t* c, BOOLEAN ok, LONG t)
{
    if (ok && (t / 10 != c->board_sent || !c->lowfast || now_ms() >= c->board_next)) {
        if (!set_prop(c, OP_XM_SET, XM_BOARD_TEMP, (ULONG)(t / 10))) return; /* again in HEAT_MS */
        c->board_sent = t / 10;
        c->board_next = now_ms() + HEAT_REPEAT_MS;
    }
    if (c->lowfast != LOWFAST_OFF && set_prop(c, OP_XM_SET, XM_SMART_CHG, LOWFAST_OFF)) c->lowfast = LOWFAST_OFF;
}

static VOID tell_screen(dev_ctx_t* c)
{
    LONG off = c->screen_off;
    if (off == c->screen_sent || !set_prop(c, OP_XM_SET, XM_SCREEN_OFF, (ULONG)off)) return;
    c->screen_sent = off;
    say("screen %s", off ? "off" : "on");
}

/* Current by the board's temperature, for every state of charge and with the screen on: the table of the ADSP's "low battery fast charge".
 * Android's thermal-*.conf (heat[]) hold the battery at about 20 W as soon as the board is at 37 C; the charger chip's sensor
 * alone, 10 C warmer after 20 s at 11 A, brings it there while the battery is still at 35 C (2026-12-27).
 * Setting Parameters\FastWarmer = 0 to 3: the whole table that many C higher, so faster and warmer; without it Xiaomi's table as it is.
 * Bounds: heat[] alone from 42 C on the board (with the setting up to 44.5 C) or 42 C in the battery. Never less than heat[] gives. The ADSP's
 * own limits stay: steps by charge, fast charging only up to 47 C in the battery, the connector. */
static const struct { SHORT to; USHORT ma; } fast[] = { { 365, 15600 }, { 370, 15000 }, { 380, 13000 }, { 383, 11000 }, { 385, 10000 }, { 390, 9000 }, { 392, 8000 } }; /* 0.1 C, mA */
#define FAST_WARM 3920 /* 0.01 C: from here 6 A until it is FAST_COOL */
#define FAST_COOL 3800
#define FAST_WARM_MA 6000
#define FAST_HOT 4200  /* from here heat[] alone until FAST_HOT_END */
#define FAST_HOT_MOST 4450 /* the setting moves it no further */
#define FAST_HOT_END 100 /* below FAST_HOT */
#define FAST_WARMER_MOST 3
#define FAST_BATT 4200 /* the same by the battery's own sensor */
#define FAST_BATT_END 4100
static ULONG g_warmer; /* Parameters\FastWarmer, C */

static LONG fast_current(dev_ctx_t* c, LONG t, LONG battery)
{
    ULONG i;
    LONG more = 100 * (LONG)g_warmer, hot = min(FAST_HOT + more, FAST_HOT_MOST);
    if (t >= FAST_WARM + more) c->fast_warm = TRUE; else if (t <= FAST_COOL + more) c->fast_warm = FALSE;
    if (t >= hot || battery >= FAST_BATT) c->fast_hot = TRUE; else if (t <= hot - FAST_HOT_END && battery <= FAST_BATT_END) c->fast_hot = FALSE;
    if (c->fast_hot) return 0;
    if (c->fast_warm) return FAST_WARM_MA;
    for (i = 0; i + 1 < ARRAYSIZE(fast) && t > fast[i].to * 10 + more; i++) {}
    return fast[i].ma;
}

static VOID heat_control(dev_ctx_t* c)
{
    ULONG v, step = c->heat_step;
    BOOLEAN supply = c->usb[U_ONLINE] != 0, ok, news;
    LONG t = 0, x, ma, top;
    if (c->fcc_ma && supply == c->fcc_supply && (!supply || now_ms() < c->heat_next)) return; /* without a supply only once */
    c->heat_next = now_ms() + HEAT_MS;
    ok = get_prop(c, OP_BATT_GET, B_TEMP, &v);
    if (!ok) c->board_bad = "battery";
    else ok = (LONG)v > -4000 && (LONG)v < 12000 && board_temp(c, (LONG)v, &t);
    if (KeReadStateEvent(&c->stop)) return; /* cut off, not broken */
    tell_board(c, ok, t);
    if (ok) {
        while (step + 1 < ARRAYSIZE(heat) && t >= heat[step + 1].up) step++;
        while (step && t < heat[step].down) step--;
        top = (LONG)heat[step].max;
        if (!supply || !c->fcc_supply || !c->heat_seen) ma = top;
        else ma = (LONG)c->fcc_now + (heat[step].ki * (heat[step].target - t) + heat[step].ks * (c->heat_last - t)) / 100;
        ma = min(ma, top);
        ma = max(ma, (LONG)heat[step].min);
        c->heat_last = t;
        c->heat_seen = TRUE;
        c->fcc_now = (ULONG)ma;
        ma = max(ma, fast_current(c, t, (LONG)v));
    } else ma = (LONG)min(heat[step].max, HEAT_UNKNOWN_MA); /* until it answers again; then on from fcc_now */
    if ((ULONG)ma == c->fcc_ma && supply == c->fcc_supply && now_ms() < c->fcc_next) return;
    if (!set_prop(c, OP_BATT_SET, B_CONST_CURR, (ULONG)ma * 1000)) return; /* again in HEAT_MS */
    x = ma - (LONG)c->fcc_said;
    if (!ok && c->heat_ok_said) say("charging: temperature unknown (%s), battery may take %d mA", c->board_bad ? c->board_bad : "battery", ma);
    news = step != c->heat_step || x >= 1000 || x <= -1000 || t - c->heat_said >= 200 || t - c->heat_said <= -200 || !c->heat_ok_said;
    if (ok && news) say("charging: %d.%d C, level %u, battery may take %d mA; battery %d, cpu %d, charger %d, wifi %d, pa %d %d, quiet %d (0.1 C)", t / 100, (t < 0 ? -t : t) / 10 % 10, step, ma,
            (LONG)v / 10, c->board[0] / 100, c->board[1] / 100, c->board[2] / 100, c->board[3] / 100, c->board[4] / 100, c->board[5] / 100);
    if (!ok || news) c->fcc_said = (ULONG)ma;
    if (ok && news) c->heat_said = t;
    c->heat_ok_said = ok;
    c->heat_step = step;
    c->fcc_ma = (ULONG)ma;
    c->fcc_supply = supply;
    c->fcc_next = now_ms() + HEAT_REPEAT_MS;
}
static BOOLEAN pd_supply(const dev_ctx_t* c)
{
    return c->usb[U_ONLINE] && c->usb[U_ADAPTER] >= 6 && c->usb[U_ADAPTER] <= 8; /* PD, PD dual role, PD PPS */
}

/* Is the USB PD supply one of Xiaomi's? As Android's batterysecret does it for every PD supply:
 * Whenever a supply is pulled out the ADSP limits the input to 100 mA for the next one, and the hold ends only when it is told that the
 * check is over. A Xiaomi supply shows only its ordinary 65 W at first; its fast mode opens after the check: we take the data role "host"
 * (only that side may ask), look for Xiaomi's number, send the number of one of ten keys and 16 random bytes, and the supply answers with
 * the first half of their HMAC. "Passed" is reported only after a right answer. Runs in steps, so that everything else goes on. The
 * port's new role is told to Windows afterwards: loading the host side takes seconds.
 * Once for each supply, and again if the hold is back (pulled out and put in too quickly for us to see). */
static const struct { UCHAR cmd; USHORT ms; } vdm[] = { { 1, 300 }, { 2, 300 }, { 3, 300 }, { 4, 5000 }, { 5, 5000 }, { 7, 300 }, { 6, 300 } };

static BOOLEAN check_busy(const dev_ctx_t* c)
{
    return c->chk != CHK_DUE && c->chk != CHK_DONE && pd_supply(c);
}

static ULONG be32(const UCHAR* b) { return ((ULONG)b[0] << 24) | ((ULONG)b[1] << 16) | ((ULONG)b[2] << 8) | b[3]; }

static VOID check_end(dev_ctx_t* c, PCSTR why) { c->chk = CHK_OVER; c->chk_why = why; c->chk_at = 0; }

static VOID check_over(dev_ctx_t* c)
{
    ULONG v;
    c->chk_at = now_ms() + 200;
    if (!set_prop(c, OP_XM_SET, XM_CHECKING, 0) || !set_prop(c, OP_XM_SET, XM_SUPPLY_OK, c->chk_ok ? 1 : 0)) return; /* once more */
    c->chk = CHK_DONE;
    c->chk_tries++;
    c->chk_at = now_ms() + CHECK_AGAIN_MS;
    if (!get_prop(c, OP_USB_GET, U_INPUT_LIMIT, &v)) v = 0;
    say("USB PD supply: %s; check %u over, passed: %s, input limit was %u mA, now %u mA", c->chk_why, c->chk_tries, c->chk_ok ? "yes" : "no", c->usb[U_INPUT_LIMIT] / 1000, v / 1000);
    InterlockedExchange(&c->batt_event, 1);
}

/* the ADSP takes and gives the 16 bytes as four numbers, most significant byte first in the message of the HMAC */
static BOOLEAN vdm_send(dev_ctx_t* c, UCHAR cmd)
{
    ULONG m[5], i;
    UCHAR r[17];
    if (cmd != 4 && cmd != 5) return set_prop(c, OP_XM_SET, XM_VDM_CMD + cmd - 1, cmd == 6 ? c->chk_ok : 0);
    if (!NT_SUCCESS(BCryptGenRandom(NULL, r, sizeof(r), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) return FALSE;
    if (cmd == 4) {
        c->chk_key = r[16] % ARRAYSIZE(pd_seed);
        RtlCopyMemory(r, pd_seed[c->chk_key], 16);
    } else RtlCopyMemory(c->chk_q, r, 16);
    m[0] = XM_VDM_CMD + cmd - 1;
    for (i = 0; i < 4; i++) m[1 + i] = be32(r + 4 * i);
    return ask(c, OWNER_BATT, OP_XM_SET, m, sizeof(m));
}

static VOID vdm_answer(dev_ctx_t* c)
{
    ULONG m[5], i, a, bad = 0;
    UCHAR q[20], want[32];
    RtlZeroMemory(m, sizeof(m));
    m[0] = XM_VDM_AUTH;
    if (!get_prop(c, OP_XM_GET, XM_ADAPTER_ID, &a) || !ask(c, OWNER_BATT, OP_XM_GET, m, sizeof(m)) || c->ans_len < 32 || *(const ULONG*)(c->ans + 12) != XM_VDM_AUTH) { say("supply check: no answer to read"); return; }
    RtlCopyMemory(m + 1, c->ans + 16, 16);
    RtlCopyMemory(q, c->chk_q, 16);
    q[16] = (UCHAR)(a >> 24); q[17] = (UCHAR)(a >> 16); q[18] = (UCHAR)(a >> 8); q[19] = (UCHAR)a;
    if (!right_answer(pd_key[c->chk_key], q, sizeof(q), want)) return;
    for (i = 0; i < 4; i++) bad |= m[1 + i] ^ be32(want + 4 * i);
    c->chk_ok = !bad;
    say("supply check: the answer is %s", bad ? "WRONG" : "right");
}

static VOID check_supply(dev_ctx_t* c)
{
    ULONG v = 0, id = 0;
    if (!pd_supply(c)) { c->chk = CHK_DUE; c->chk_tries = 0; c->chk_at = c->chk_until = 0; c->chk_ok = FALSE; return; }
    if (c->icl_hands_off || now_ms() < c->chk_at) return;
    switch (c->chk) {
    case CHK_DONE:
        if (c->usb[U_INPUT_LIMIT] > HOLD_UA) { c->chk_tries = 0; return; }
        if (c->chk_tries >= CHECK_TRIES) return;
        c->chk = CHK_DUE;
        /* fall through */
    case CHK_DUE:
        c->chk_at = now_ms() + 200;
        if (!c->chk_until) c->chk_until = now_ms() + CHECK_PORT_MS;
        if (!c->want_known || c->want != c->role || c->role == ROLE_NONE) { /* first the port */
            if (now_ms() >= c->chk_until) check_end(c, "the port has no data role");
            return;
        }
        if (get_prop(c, OP_XM_GET, XM_SUPPLY_OK, &v) && v) { /* only the driver was started anew, or another contract of the same supply */
            say("supply check: the ADSP still knows the result");
            c->chk_ok = TRUE;
            c->chk = CHK_DONE;
            c->chk_at = now_ms() + CHECK_AGAIN_MS;
            return;
        }
        c->chk_ok = FALSE;
        if (!set_prop(c, OP_XM_SET, XM_CHECKING, 1)) return;
        c->chk = CHK_BEGUN;
        c->chk_at = now_ms() + CHECK_GAP_MS;
        return;
    case CHK_BEGUN:
        (VOID)get_prop(c, OP_XM_GET, XM_PD_STATE, &v);
        say("supply check: contract state %u, data role %s", v, c->role == ROLE_HOST ? "host" : "device");
        if (c->cs[2] & 0x10) { check_end(c, "we give the power"); return; } /* another phone */
        if (c->role != ROLE_HOST && !port_take_host(c)) { check_end(c, "it does not give us the data role"); return; }
        c->chk = CHK_FIND;
        c->chk_until = now_ms() + CHECK_FIND_MS;
        c->chk_at = now_ms() + CHECK_POLL_MS;
        return;
    case CHK_FIND:
        c->chk_at = now_ms() + CHECK_POLL_MS;
        (VOID)get_prop(c, OP_XM_GET, XM_VDM_STATE, &v);
        if (!v && now_ms() < c->chk_until) return;
        (VOID)get_prop(c, OP_XM_GET, XM_ADAPTER_SVID, &id);
        say("supply check: maker %04X, state %u", id, v);
        if (id != SVID_XIAOMI) { check_end(c, "not one of Xiaomi's"); return; }
        c->chk = CHK_ASK;
        c->chk_step = 0;
        /* fall through */
    case CHK_ASK:
        c->chk_at = now_ms() + CHECK_POLL_MS;
        if (!vdm_send(c, vdm[c->chk_step].cmd)) { check_end(c, "question not sent"); return; }
        c->chk = CHK_WAIT;
        c->chk_until = now_ms() + vdm[c->chk_step].ms;
        return;
    case CHK_WAIT:
        c->chk_at = now_ms() + CHECK_POLL_MS;
        if (!get_prop(c, OP_XM_GET, XM_VDM_STATE, &v)) v = 0;
        if (v != vdm[c->chk_step].cmd) {
            if (now_ms() < c->chk_until) return;
            say("supply check: question %u not answered, state %u", vdm[c->chk_step].cmd, v); /* Android goes on as well */
        } else if (v == 5) vdm_answer(c);
        if (++c->chk_step < ARRAYSIZE(vdm)) c->chk = CHK_ASK;
        else check_end(c, "one of Xiaomi's");
        return;
    case CHK_OVER:
        check_over(c);
        return;
    }
}
/* On a computer's port the ADSP stays at 100 mA ("i_sdp-100") until it is told that the computer has configured us: then 500 mA.
 * With a PD supply it ignores such a request. */
static VOID report_usb_budget(dev_ctx_t* c)
{
    ULONG v, have = c->usb[U_INPUT_LIMIT];
    if (c->icl_hands_off || c->usb[U_TYPE] != SDP || !c->usb[U_ONLINE] || pd_supply(c) || now_ms() < c->icl_next) return;
    if (have >= SDP_UA || !port_configured(c)) return; /* also: not the device */
    c->icl_next = now_ms() + 10000;
    if (!set_prop(c, OP_USB_SET, U_INPUT_LIMIT, SDP_UA) || !get_prop(c, OP_USB_GET, U_INPUT_LIMIT, &v)) v = 0;
    say("configured by a computer: input limit was %u mA, asked for %u mA, now %u mA", have / 1000, SDP_UA / 1000, v / 1000);
    InterlockedExchange(&c->batt_event, 1);
}

/* Without a cable the ADSP looks at the battery only every 8 minutes (its setting dischg-heartbeat-timer-ms): charge and temperature stand
 * still meanwhile. Android therefore asks all the time; so do we. The first question has the gauge read anew, the second message has the
 * battery manager take over what the gauge has. With a cable it does all that by itself. */
static VOID refresh_gauge(dev_ctx_t* c)
{
    ULONG v;
    if (c->usb[U_ONLINE] || now_ms() < c->gauge_next) return;
    c->gauge_next = now_ms() + GAUGE_MS;
    if (!get_prop(c, OP_XM_GET, XM_GAUGE_TEMP, &v) || pause(c, GAUGE_READ_MS)) return;
    if (!set_prop(c, OP_XM_SET, XM_SCREEN_OFF, (ULONG)c->screen_off) || pause(c, GAUGE_READ_MS)) return;
    InterlockedExchange(&c->batt_event, 1);
}

static VOID read_battery(dev_ctx_t* c)
{
    ULONG b[N_BATT], u[N_USB];
    InterlockedExchange(&c->batt_event, 0);
    RtlCopyMemory(b, c->batt, sizeof(b)); /* only this thread writes them */
    RtlCopyMemory(u, c->usb, sizeof(u));
    if (!read_props(c, OP_BATT_GET, b, N_BATT) || !read_props(c, OP_USB_GET, u, N_USB)) return;
    if (!b[B_FULL] || !b[B_FULL_DESIGN] || b[B_CAPACITY] > 10000) { say("battery: values make no sense, ignored"); return; }
    battery_new_values(c, b, u);
    port_power(c);
}

static BOOLEAN read_ucsi(dev_ctx_t* c)
{
    if (!ask(c, OWNER_UCSI, OP_UCSI_READ, NULL, 0)) return FALSE;
    if (c->ans_len < 12 + UCSI_LEN) { say("ucsi: answer of %u bytes", c->ans_len); return FALSE; }
    if (RtlCompareMemory(c->ucsi, c->ans + 12, UCSI_LEN) != UCSI_LEN) {
        RtlCopyMemory(c->ucsi, c->ans + 12, UCSI_LEN);
    }
    return TRUE;
}

ULONGLONG now_ms(void)
{
    LARGE_INTEGER f, n = KeQueryPerformanceCounter(&f);
    return (ULONGLONG)n.QuadPart * 1000 / (ULONGLONG)f.QuadPart;
}

static BOOLEAN ucsi_control(dev_ctx_t* c, ULONGLONG control)
{
    UCHAR b[UCSI_LEN + 4];
    RtlZeroMemory(b, sizeof(b));
    RtlCopyMemory(b + 8, &control, 8);
    return ask(c, OWNER_UCSI, OP_UCSI_WRITE, b, sizeof(b));
}

static BOOLEAN ucsi_wait(dev_ctx_t* c, ULONG bit, ULONG ms, _Out_ ULONG* cci)
{
    ULONGLONG t0 = now_ms();
    LARGE_INTEGER d;
    *cci = 0;
    d.QuadPart = -20 * 10000LL;
    for (;;) {
        if (!read_ucsi(c)) return FALSE;
        RtlCopyMemory(cci, c->ucsi + 4, 4);
        if (*cci & bit) return TRUE;
        if (now_ms() - t0 > ms) return FALSE;
        if (KeWaitForSingleObject(&c->stop, Executive, KernelMode, FALSE, &d) == STATUS_SUCCESS) return FALSE;
        drain(c);
    }
}

/* one UCSI command; the answer is in ucsi[16..31] */
BOOLEAN ucsi_cmd(dev_ctx_t* c, ULONGLONG control, PCSTR what)
{
    ULONG cci, dummy;
    UCHAR in[16];
    BOOLEAN ack = (control & 0xFF) == 4; /* a confirmation has no answer of its own, only "done" */
    if (!ucsi_control(c, control)) return FALSE;
    if (!ucsi_wait(c, ack ? 0x20000000u : 0x80000000u, 5000, &cci)) { say("ucsi %s: not finished, cci %08X", what ? what : "confirmation", cci); return FALSE; }
    if (ack) return TRUE;
    if (cci & 0x40000000u) say("ucsi %s: refused, cci %08X", what, cci);
    RtlCopyMemory(in, c->ucsi + 16, 16);
    if (!ucsi_control(c, 4 | (1ull << 17))) return FALSE; /* ACK_CC_CI: command completed */
    (VOID)ucsi_wait(c, 0x20000000u, 1000, &dummy);
    RtlCopyMemory(c->ucsi + 4, &cci, 4);
    RtlCopyMemory(c->ucsi + 16, in, 16);
    return !(cci & 0x40000000u);
}

static BOOLEAN ucsi_start(dev_ctx_t* c)
{
    ULONG cci;
    if (!ucsi_control(c, 1)) return FALSE; /* PPM_RESET */
    if (!ucsi_wait(c, 0x08000000u, 5000, &cci)) { say("ucsi reset: not finished, cci %08X", cci); return FALSE; }
    return ucsi_cmd(c, 5 | (0xDBE7ull << 16), "SET_NOTIFICATION_ENABLE") && ucsi_cmd(c, 6, "GET_CAPABILITY") &&
           ucsi_cmd(c, 7 | (1ull << 16), "GET_CONNECTOR_CAPABILITY");
}

/* caller: any process; only the SYSTEM account holds this privilege */
NTSTATUS dev_ioctl(dev_ctx_t* c, PIRP irp)
{
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(irp);
    ULONG in = s->Parameters.DeviceIoControl.InputBufferLength, out = s->Parameters.DeviceIoControl.OutputBufferLength, *b = irp->AssociatedIrp.SystemBuffer;
    NTSTATUS st = STATUS_SUCCESS;
    LARGE_INTEGER t;
    irp->IoStatus.Information = 0;
    if (!SeSinglePrivilegeCheck(RtlConvertLongToLuid(SE_TCB_PRIVILEGE), irp->RequestorMode)) st = STATUS_ACCESS_DENIED;
    else if (in < 8 || in > 8 + 64 || (in & 3)) st = STATUS_INVALID_PARAMETER;
    else {
        WdfWaitLockAcquire(c->dev_lock, NULL);
        if (c->dev_req || !c->services_up) st = STATUS_DEVICE_NOT_READY;
        else {
            c->dev_owner = b[0];
            c->dev_op = b[1];
            c->dev_n = in - 8;
            RtlCopyMemory(c->dev_buf, b + 2, in - 8);
            KeClearEvent(&c->dev_done);
            InterlockedExchange(&c->dev_req, 1);
            KeSetEvent(&c->wake, IO_NO_INCREMENT, FALSE);
            t.QuadPart = -6 * 10000000LL;
            if (KeWaitForSingleObject(&c->dev_done, Executive, KernelMode, FALSE, &t) != STATUS_SUCCESS || !c->dev_len) st = STATUS_IO_TIMEOUT;
            else {
                ULONG n = c->dev_len < out ? c->dev_len : out;
                RtlCopyMemory(b, c->dev_buf, n);
                irp->IoStatus.Information = n;
            }
        }
        WdfWaitLockRelease(c->dev_lock);
    }
    irp->IoStatus.Status = st;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return st;
}

/* waits until something is to be done, at most ms (0 = no limit); TRUE = the device is going away */
static BOOLEAN idle(dev_ctx_t* c, ULONG ms)
{
    PVOID o[2];
    LARGE_INTEGER t;
    NTSTATUS st;
    if (c->services_up && !c->broken && (c->port_event || c->batt_event || c->swap_to || c->dev_req)) return KeReadStateEvent(&c->stop) != 0;
    o[0] = &c->stop;
    o[1] = &c->wake;
    t.QuadPart = -10000LL * ms;
    st = KeWaitForMultipleObjects(2, o, WaitAny, Executive, KernelMode, FALSE, ms ? &t : NULL, NULL);
    if (st == STATUS_WAIT_0) return TRUE;
    if (!c->broken) drain(c);
    return FALSE;
}

/* TRUE = the device is going away */
static BOOLEAN connect_line(dev_ctx_t* c)
{
    ULONG tries;
    if (c->shared) return shared_connect(c);
    for (tries = 0; !find_items(c); tries++) { /* the ADSP makes its ring while it starts */
        if (tries == 100) { say("the ADSP has no mailbox: not started by the UEFI?"); c->broken = TRUE; return FALSE; }
        if (pause(c, 100)) return TRUE;
    }
    p2p_start(c);
    say("mailbox: ours tail %u head %u, theirs tail %u head %u", rd(c, c->pos), rd(c, c->pos + 4), rd(c, c->pos + 8), rd(c, c->pos + 12));
    if (rd(c, c->pos + 4) == 0 && rd(c, c->pos + 8) == 0) (VOID)cmd(c, G_VERSION, 1, FEATURE_REUSE);
    else if (take_line(c)) say("line taken over from the last start");
    else { say("line in an unknown state: restart needed"); c->broken = TRUE; return FALSE; }
    drain(c);
    return FALSE;
}

_Use_decl_annotations_
VOID line_thread(PVOID arg)
{
    dev_ctx_t* c = arg;
    BOOLEAN told = FALSE;

    say("---- f6pmgl started, line: %s, fast charging %u C warmer", c->shared ? "qcglink" : "our own", g_warmer);
    if (connect_line(c)) goto out;
    for (;;) {
        BOOLEAN up = c->acked && c->remote_open && !c->broken;
        if (c->broken && !told) { told = TRUE; say("no line to the ADSP: port and battery cannot be read"); }
        if (up && !c->services_up) {
            c->services_up = TRUE;
            c->ucsi_ok = ucsi_start(c);
            c->port_event = c->ucsi_ok;
            InterlockedExchange(&c->batt_event, 1);
        }
        if (up && c->port_event) {
            c->port_event = FALSE;
            port_read(c);
            InterlockedExchange(&c->batt_event, 1); /* another cable, another supply */
        }
        if (!check_busy(c)) {
            if (port_apply(c)) break;
            port_swap(c);
        }
        if (up && c->batt_valid) refresh_gauge(c);
        if (up && c->batt_event) read_battery(c);
        if (up) check_supply(c);
        if (up) report_usb_budget(c);
        if (up) check_battery(c);
        if (up) tell_screen(c);
        if (up && c->batt_valid) heat_control(c);
        if (up && c->dev_req) {
            if (!c->dev_owner) dev_control(c);
            else {
                c->dev_len = ask(c, c->dev_owner, c->dev_op, c->dev_buf, c->dev_n) ? c->ans_len : 0;
                RtlCopyMemory(c->dev_buf, c->ans, c->dev_len);
            }
            InterlockedExchange(&c->dev_req, 0);
            KeSetEvent(&c->dev_done, IO_NO_INCREMENT, FALSE);
        }
        /* a time limit only while there is something to watch: the first word about the port, the battery check, the first minute of the device role */
        if (up && c->usb[U_ONLINE]) port_power(c);
        if (up) log_run(c);
        if (idle(c, up && c->log_on ? LOG_MS / 10 : up && check_busy(c) ? CHECK_POLL_MS : up && pd_supply(c) && c->chk != CHK_DONE && !c->icl_hands_off ? 200 : !c->want_known || (up && c->auth != AUTH_DONE) || now_ms() - c->started < 2500 || (c->role == ROLE_DEVICE && now_ms() < c->vbus_until) ? 1000 : up ? (c->usb[U_ONLINE] ? HEAT_MS : GAUGE_MS) : 0)) break;
    }
out:
    if ((c->pos || c->shared) && c->acked && c->remote_open && !c->broken) {
        if (c->fcc_ma > HEAT_UNKNOWN_MA) (VOID)set_prop(c, OP_BATT_SET, B_CONST_CURR, HEAT_UNKNOWN_MA * 1000); /* sent, the answer is not waited for */
        if (!c->shared) save_line(c, TRUE);
    }
    if (c->shared) shared_stop(c);
    say("stopped");
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ---------------- device ---------------- */
static const GUID display_state = { 0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 } }; /* GUID_CONSOLE_DISPLAY_STATE */
static POWER_SETTING_CALLBACK on_display;

/* called once at registration and then at each change; 0 off, 1 on, 2 dimmed */
_Use_decl_annotations_
static NTSTATUS on_display(LPCGUID setting, PVOID value, ULONG len, PVOID context)
{
    dev_ctx_t* c = context;
    UNREFERENCED_PARAMETER(setting);
    if (!c || !value || len != sizeof(ULONG)) return STATUS_SUCCESS;
    InterlockedExchange(&c->screen_off, *(const ULONG*)value == 0);
    KeSetEvent(&c->wake, IO_NO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}

static VOID watch_display(dev_ctx_t* c)
{
    NTSTATUS st = PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(c->dev), &display_state, on_display, c, &c->display);
    if (!NT_SUCCESS(st)) { c->display = NULL; say("screen state not available: %08X", st); }
}
_Use_decl_annotations_
BOOLEAN evt_isr(WDFINTERRUPT irq, ULONG msg)
{
    dev_ctx_t* c = get_ctx(WdfInterruptGetDevice(irq));
    ULONG v, n;
    BOOLEAN mine = FALSE;
    UNREFERENCED_PARAMETER(msg);
    for (n = 0; n < 32; n++) {
        v = READ_REGISTER_ULONG((volatile ULONG*)(c->ipcc + IPCC_RECV));
        if (v == IPCC_NONE) break;
        mine = TRUE;
        WRITE_REGISTER_ULONG((volatile ULONG*)(c->ipcc + IPCC_CLEAR), v);
        if (v != ADSP_GLINK && v != ADSP_SMP2P) WRITE_REGISTER_ULONG((volatile ULONG*)(c->ipcc + IPCC_DISABLE), v); /* left over from the firmware: nobody listens */
    }
    if (mine) WdfInterruptQueueDpcForIsr(irq);
    return mine;
}

_Use_decl_annotations_
VOID evt_dpc(WDFINTERRUPT irq, WDFOBJECT obj)
{
    UNREFERENCED_PARAMETER(obj);
    KeSetEvent(&get_ctx(WdfInterruptGetDevice(irq))->wake, IO_NO_INCREMENT, FALSE);
}

_Use_decl_annotations_
NTSTATUS evt_prepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST tr)
{
    dev_ctx_t* c = get_ctx(dev);
    ULONG i, n = WdfCmResourceListGetCount(tr);
    NTSTATUS st;
    c->shared = !n;
    if (!c->display) watch_display(c);
    if (c->shared) return port_create(c);
    for (i = 0; i < n; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR t = WdfCmResourceListGetDescriptor(tr, i);
        if (t->Type == CmResourceTypeMemory) {
            PVOID p;
            if (t->u.Memory.Length != (c->smem ? 0x1000u : SMEM_LEN)) return STATUS_DEVICE_CONFIGURATION_ERROR;
            p = MmMapIoSpaceEx(t->u.Memory.Start, t->u.Memory.Length, PAGE_READWRITE | PAGE_NOCACHE);
            if (!p) return STATUS_INSUFFICIENT_RESOURCES;
            if (!c->smem) c->smem = p; else if (!c->ipcc) c->ipcc = p; else { MmUnmapIoSpace(p, t->u.Memory.Length); return STATUS_DEVICE_CONFIGURATION_ERROR; }
        } else if (t->Type == CmResourceTypeInterrupt && !c->irq) {
            WDF_INTERRUPT_CONFIG ic;
            WDF_INTERRUPT_CONFIG_INIT(&ic, evt_isr, evt_dpc);
            ic.InterruptRaw = WdfCmResourceListGetDescriptor(raw, i);
            ic.InterruptTranslated = t;
            st = WdfInterruptCreate(dev, &ic, WDF_NO_OBJECT_ATTRIBUTES, &c->irq);
            if (!NT_SUCCESS(st)) return st;
        }
    }
    return c->smem && c->ipcc && c->irq ? port_create(c) : STATUS_DEVICE_CONFIGURATION_ERROR;
}

_Use_decl_annotations_
NTSTATUS evt_release(WDFDEVICE dev, WDFCMRESLIST tr)
{
    dev_ctx_t* c = get_ctx(dev);
    UNREFERENCED_PARAMETER(tr);
    if (c->display) (VOID)PoUnregisterPowerSettingCallback(c->display);
    c->display = NULL;
    if (c->connector) port_detach(c);
    port_unmap(c);
    board_temp_unmap(c);
    if (c->smem) MmUnmapIoSpace(c->smem, SMEM_LEN);
    if (c->ipcc) MmUnmapIoSpace(c->ipcc, 0x1000);
    c->smem = c->ipcc = NULL;
    c->irq = NULL; /* the framework deletes it */
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS evt_d0_entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE prev)
{
    dev_ctx_t* c = get_ctx(dev);
    c->woke = prev == WdfPowerDeviceD3 || prev == WdfPowerDeviceD2 || prev == WdfPowerDeviceD1; /* back from system sleep */
    c->remote_open = c->acked = c->broken = c->asked_intent = c->opened = c->services_up = c->ucsi_ok = c->port_event = c->want_known = FALSE;
    c->features = c->want_op = c->pos = c->rx = c->tx = c->p2p_in = c->p2p_out = c->p2p_seen = 0;
    c->batt_event = c->swap_to = c->dev_req = 0;
    c->started = now_ms();
    c->icl_next = c->chk_at = c->gauge_next = 0;
    c->chk = CHK_DUE;
    c->chk_tries = 0;
    c->chk_ok = FALSE;
    c->auth = AUTH_DUE;
    c->auth_tries = 0;
    c->fcc_ma = c->fcc_now = c->fcc_said = c->heat_step = 0;
    c->fcc_supply = c->heat_seen = c->fast_warm = c->fast_hot = FALSE;
    c->heat_ok_said = TRUE;
    c->heat_said = 0;
    c->log_on = c->log_opened = c->log_acked = c->log_asked = c->log_wait = c->icl_hands_off = FALSE;
    c->log_rcid = 0;
    RtlZeroMemory(c->log_int, sizeof(c->log_int));
    c->heat_next = c->fcc_next = c->board_next = 0;
    c->lowfast = 0;
    c->screen_sent = -1;
    c->auth_at = c->started + AUTH_START_MS;
    RtlZeroMemory(c->intents, sizeof(c->intents));
    RtlZeroMemory(c->ucsi, sizeof(c->ucsi));
    KeClearEvent(&c->stop);
    KeClearEvent(&c->wake);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS evt_d0_post(WDFDEVICE dev, WDF_POWER_DEVICE_STATE prev)
{
    dev_ctx_t* c = get_ctx(dev);
    HANDLE th;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(prev);
    if (!c->shared) {
        WRITE_REGISTER_ULONG((volatile ULONG*)(c->ipcc + IPCC_ENABLE), ADSP_GLINK);
        WRITE_REGISTER_ULONG((volatile ULONG*)(c->ipcc + IPCC_ENABLE), ADSP_SMP2P);
    }
    st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, line_thread, c);
    if (!NT_SUCCESS(st)) return st;
    st = ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, &c->thread, NULL);
    if (!NT_SUCCESS(st)) {
        KeSetEvent(&c->stop, IO_NO_INCREMENT, FALSE);
        (VOID)ZwWaitForSingleObject(th, FALSE, NULL);
        c->thread = NULL;
    }
    ZwClose(th);
    return st;
}

_Use_decl_annotations_
NTSTATUS evt_d0_pre(WDFDEVICE dev, WDF_POWER_DEVICE_STATE target)
{
    dev_ctx_t* c = get_ctx(dev);
    UNREFERENCED_PARAMETER(target);
    if (c->thread) {
        KeSetEvent(&c->stop, IO_NO_INCREMENT, FALSE);
        (VOID)KeWaitForSingleObject(c->thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(c->thread);
        c->thread = NULL;
    }
    if (!c->shared) {
        WRITE_REGISTER_ULONG((volatile ULONG*)(c->ipcc + IPCC_DISABLE), ADSP_GLINK);
        WRITE_REGISTER_ULONG((volatile ULONG*)(c->ipcc + IPCC_DISABLE), ADSP_SMP2P);
    }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS evt_add(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES a;
    UCM_MANAGER_CONFIG ucm;
    WDFDEVICE dev;
    dev_ctx_t* c;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(drv);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = evt_prepare;
    pnp.EvtDeviceReleaseHardware = evt_release;
    pnp.EvtDeviceD0Entry = evt_d0_entry;
    pnp.EvtDeviceD0EntryPostInterruptsEnabled = evt_d0_post;
    pnp.EvtDeviceD0ExitPreInterruptsDisabled = evt_d0_pre;
    pnp.EvtDeviceSelfManagedIoInit = battery_start;
    pnp.EvtDeviceSelfManagedIoCleanup = battery_stop;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    st = battery_init(init);
    if (!NT_SUCCESS(st)) return st;
    port_files(init);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, dev_ctx_t);
    st = WdfDeviceCreate(&init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;
    c = get_ctx(dev);
    c->dev = dev;
    KeInitializeEvent(&c->stop, NotificationEvent, FALSE);
    KeInitializeEvent(&c->wake, SynchronizationEvent, FALSE);
    ExInitializeFastMutex(&c->val_lock);
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ParentObject = dev;
    st = WdfWaitLockCreate(&a, &c->batt_lock);
    if (!NT_SUCCESS(st)) return st;
    st = WdfWaitLockCreate(&a, &c->dev_lock);
    if (!NT_SUCCESS(st)) return st;
    KeInitializeEvent(&c->dev_done, NotificationEvent, FALSE);
    st = port_interface(c);
    if (!NT_SUCCESS(st)) return st;
    UCM_MANAGER_CONFIG_INIT(&ucm);
    return UcmInitializeDevice(dev, &ucm);
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    WDF_DRIVER_CONFIG cfg;
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(verbose, L"Verbose");
    DECLARE_CONST_UNICODE_STRING(warmer, L"FastWarmer");
    NTSTATUS st;
    WDF_DRIVER_CONFIG_INIT(&cfg, evt_add);
    st = WdfDriverCreate(drv, reg, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
    if (NT_SUCCESS(st) && NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        if (!NT_SUCCESS(WdfRegistryQueryULong(key, &verbose, &g_verbose))) g_verbose = 0;
        if (!NT_SUCCESS(WdfRegistryQueryULong(key, &warmer, &g_warmer))) g_warmer = 0;
        g_warmer = min(g_warmer, FAST_WARMER_MOST);
        WdfRegistryClose(key);
    }
    return st;
}
