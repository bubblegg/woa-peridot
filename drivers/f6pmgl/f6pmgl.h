/* f6pmgl: shared declarations. f6pmgl.c = line to the ADSP, UCSI, thread, device; glink_if.c = the line through Qualcomm's driver;
 * port.c = USB-C connector; battery.c = battery */
#pragma once
#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <ucm/1.0/UcmCx.h>
#include "../common/pmic_bus.h"

NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(HANDLE h, BOOLEAN alertable, PLARGE_INTEGER timeout); /* ntifs.h only */

#define MAX_INTENTS 16u
#define RX_BUFS 5u /* receive buffers we offer, as Linux does by default */
#define RX_LEN 1024u
#define UCSI_LEN 48u
#define LOG_BUFS 2u
#define LOG_LEN 8704u
#define LOG_INTENTS 8u
#define CHANNEL "PMIC_RTR_ADSP_APPS"
#define LOG_CHANNEL "PMIC_LOGS_ADSP_APPS" /* the firmware's full log, development only: opened when asked for (dev_control) */

typedef struct { ULONG id, size; BOOLEAN used; } intent_t;

/* properties of the ADSP's battery service, numbers of the phone's own qti_battery_charger.ko (micro units, percent and degrees x 100) */
enum { B_STATUS, B_HEALTH, B_PRESENT, B_CHG_TYPE, B_CAPACITY, B_SOH, B_VOLT_OCV, B_VOLT_NOW, B_VOLT_MAX, B_CURR_NOW, B_CONST_CURR = 12, B_TEMP = 13, B_CHARGE_NOW = 15,
       B_CYCLES, B_FULL_DESIGN, B_FULL, N_BATT };
enum { U_ONLINE, U_VOLT_NOW, U_VOLT_MAX, U_CURR_NOW, U_CURR_MAX, U_INPUT_LIMIT, U_TYPE, U_ADAPTER, N_USB };

#define N_BOARD 6u /* heat sensors on the board */

typedef enum { ROLE_NONE, ROLE_HOST, ROLE_DEVICE } role_t; /* what WE are */

/* qcglink7280's interfaces (glink_if.c) */
typedef struct { const CHAR *transport, *remote; ULONG state; } glink_link_state_t;
typedef struct { ULONG version; const CHAR *transport, *remote; VOID (*on_link)(const glink_link_state_t* s, PVOID priv); PVOID handle; } glink_link_t;
typedef struct {
    const CHAR *transport, *remote, *name;
    ULONG options;
    const VOID* priv;
    VOID (*on_rx)(PVOID h, const VOID* priv, const VOID* pkt, const VOID* p, SIZE_T n, SIZE_T buffer);
    PVOID on_rx_tracer, on_rxv;
    VOID (*on_tx_done)(PVOID h, const VOID* priv, const VOID* pkt, const VOID* p, SIZE_T n);
    VOID (*on_state)(PVOID h, const VOID* priv, ULONG event); /* 0 open, 1 closed by us, 2 closed by the other side */
    BOOLEAN (*on_intent_req)(PVOID h, const VOID* priv, SIZE_T n);
    VOID (*on_intent)(PVOID h, const VOID* priv, SIZE_T n);
    PVOID on_sigs;
    VOID (*on_rx_abort)(PVOID h, const VOID* priv, const VOID* pkt);
    VOID (*on_tx_abort)(PVOID h, const VOID* priv, const VOID* pkt);
    ULONG intent_ms;
    PVOID alloc, release; /* only with option bit 1 */
} glink_cfg_t;
typedef struct { /* 0 = done, below 0 = error */
    INTERFACE head;
    int (*link_register)(glink_link_t* reg, PVOID priv);
    int (*link_deregister)(PVOID link);
    int (*open)(const glink_cfg_t* cfg, PVOID* h);
    int (*close)(PVOID h);
    int (*tx)(PVOID h, const VOID* pkt, const VOID* p, SIZE_T n, ULONG options);
    PVOID txv;
    int (*queue_rx_intent)(PVOID h, const VOID* pkt, SIZE_T n);
    int (*rx_done)(PVOID h, const VOID* p, BOOLEAN reuse);
    PVOID more[12];
} glink_if_t;
typedef struct {
    INTERFACE head;
    int (*open)(PVOID* h, int host, const CHAR* name);
    int (*write)(PVOID h, ULONG value);
    int (*write_bits)(PVOID h, ULONG mask, ULONG value);
    PVOID in[5];
    int (*close)(PVOID h);
    PVOID more;
} smp2p_if_t;

#define LINE_FIFO 32u /* more than there are receive buffers */
enum { CHAN_MAIN, CHAN_LOG, LINE_CHANS };
enum { CHAN_NONE, CHAN_WAIT, CHAN_OPEN, CHAN_CLOSED, CHAN_LEFT };
typedef struct {
    struct dev_ctx* c;
    PVOID h;
    volatile LONG state, tx_busy, extra;
    BOOLEAN ready;                   /* open and with receive buffers */
    BOOLEAN stuck;                   /* closing it was not confirmed: qcglink may still call us */
    ULONG len, bufs;
    DECLSPEC_ALIGN(8) UCHAR tx[96];  /* the message on its way */
} line_chan_t;
typedef struct { line_chan_t* ch; const VOID* p; SIZE_T n; } line_rx_t;
typedef struct {
    WDFIOTARGET target;
    glink_if_t g;
    smp2p_if_t p;
    glink_link_t reg;
    PVOID bit[2];
    BOOLEAN ready, have_g, have_p, linked, up, warned;
    volatile LONG link;              /* news about the ADSP's side: 1 up, -1 down */
    ULONGLONG opened_at;
    line_chan_t ch[LINE_CHANS];
    KSPIN_LOCK lock;                 /* the received messages */
    line_rx_t fifo[LINE_FIFO];
    ULONG at, n, lost;
} line_t;

typedef struct dev_ctx {
    WDFDEVICE dev;
    WDFINTERRUPT irq;
    BOOLEAN shared;                  /* the line belongs to qcglink, ln; otherwise ours, smem and ipcc */
    line_t ln;
    PUCHAR smem, ipcc;
    ULONG pos, tx, rx, tx_len, rx_len; /* offsets in smem */
    ULONG area, p2p_in, p2p_out, note, p2p_seen, p2p_val[16];
    PVOID thread;
    KEVENT stop, wake;

    /* line */
    BOOLEAN remote_open, acked, broken, opened, asked_intent;
    ULONG rcid, features;
    intent_t intents[MAX_INTENTS];
    UCHAR rxb[RX_BUFS][RX_LEN];
    ULONG rxn[RX_BUFS];
    ULONG want_owner, want_op, ans_len; /* waiting for one answer */
    BOOLEAN got;
    UCHAR ans[RX_LEN];

    /* USB-C port */
    BOOLEAN services_up;             /* UCSI and battery set up since the channel opened */
    BOOLEAN ucsi_ok, port_event;
    UCHAR ucsi[UCSI_LEN];
    UCHAR cs[9];                     /* last connector status */
    UCMCONNECTOR connector;
    role_t role, want;               /* reported to Windows / read from the port */
    BOOLEAN want_known, woke;
    volatile LONG off_bus;           /* open handles to the interface "OffBus": no device role as long as there is one */
    UCM_TYPEC_CURRENT adv;
    UCM_CHARGING_STATE chg;
    ULONGLONG slow_since;            /* 0 = the supply is not weak */
    volatile LONG swap_to;           /* role Windows asked for, 0 = none */
    ULONGLONG started, vbus_until;
    volatile UCHAR *gcc, *qs, *dwc, *phy, *phy_bcr;

    /* battery */
    PVOID batt_class;
    WDFWAITLOCK batt_lock;           /* class handle */
    FAST_MUTEX val_lock;             /* values below */
    ULONG batt[N_BATT], usb[N_USB];
    BOOLEAN batt_valid;
    volatile LONG batt_event;
    ULONGLONG batt_time, batt_logged, icl_next, gauge_next;

    /* battery check */
    enum { AUTH_DUE, AUTH_ASKED, AUTH_DONE } auth;
    ULONG auth_tries;
    ULONGLONG auth_at;               /* next step not before */
    UCHAR auth_q[32];

    /* check of a USB PD supply */
    enum { CHK_DUE, CHK_BEGUN, CHK_FIND, CHK_ASK, CHK_WAIT, CHK_OVER, CHK_DONE } chk;
    BOOLEAN chk_ok;                  /* one of Xiaomi's, right answer */
    ULONG chk_tries, chk_step, chk_key;
    ULONGLONG chk_at, chk_until;     /* next step not before; answer not after */
    UCHAR chk_q[16]; PCSTR chk_why;

    /* charging current by temperature */
    ULONG fcc_ma, fcc_now, fcc_said, heat_step; /* sent last, 0 = nothing yet; worked out; written to the log */
    BOOLEAN fast_warm, fast_hot;     /* fast_current */
    BOOLEAN fcc_supply, heat_seen;   /* sent with a supply there; heat_last is valid */
    LONG heat_last, heat_said;       /* 0.01 C; the latter written to the log */
    BOOLEAN heat_ok_said;
    ULONGLONG heat_next, fcc_next;
    ULONG lowfast;                   /* sent last, 0 = nothing yet */
    LONG board_sent;                 /* 0.1 C */
    ULONGLONG board_next;
    PVOID display;                   /* registration for the state of the screen */
    volatile LONG screen_off; LONG screen_sent; /* the latter -1 = nothing yet */
    pmic_bus_t bus;
    volatile UCHAR *adc_rd, *adc_wr; /* the converter's channel in the arbiter */
    ULONG adc_rd_off, adc_bus, adc_fails; /* last bad state of the bus */
    LONG board[N_BOARD];             /* last values, Android's 0.001 C */
    PCSTR board_bad;                 /* the sensor that did not answer */

    /* development: the firmware's full log */
    BOOLEAN log_on, log_new, log_opened, log_acked, log_asked, log_wait, log_more, icl_hands_off;
    ULONG log_rcid, log_cat[2], log_level, logn[LOG_BUFS];
    ULONGLONG log_sent;
    intent_t log_int[LOG_INTENTS];
    UCHAR logb[LOG_BUFS][LOG_LEN];

    /* development: one raw question to the ADSP from the SYSTEM account (IOCTL_F6PMGL_ASK) */
    WDFWAITLOCK dev_lock;
    KEVENT dev_done;
    volatile LONG dev_req;
    ULONG dev_owner, dev_op, dev_n, dev_len;
    UCHAR dev_buf[RX_LEN];
} dev_ctx_t;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(dev_ctx_t, get_ctx)

VOID say(_In_z_ _Printf_format_string_ PCSTR fmt, ...);
VOID say_hex(_In_z_ PCSTR what, _In_reads_(n) const UCHAR* p, ULONG n);
ULONGLONG now_ms(void);
BOOLEAN pause(dev_ctx_t* c, ULONG ms);                 /* handles messages while it waits; TRUE = the device is going away */
BOOLEAN ucsi_cmd(dev_ctx_t* c, ULONGLONG control, PCSTR what); /* answer in ucsi[16..31] */

VOID on_message(dev_ctx_t* c, const UCHAR* p, ULONG n);  /* one whole message of the main channel */
VOID log_text(dev_ctx_t* c, const UCHAR* p, ULONG n);    /* one whole message of the log channel */

/* glink_if.c */
BOOLEAN shared_connect(dev_ctx_t* c);                    /* TRUE = the device is going away */
VOID shared_drain(dev_ctx_t* c);
BOOLEAN shared_send(dev_ctx_t* c, ULONG which, const VOID* data, ULONG n);
BOOLEAN shared_log_open(dev_ctx_t* c);
extern ULONG g_verbose;
VOID shared_stop(dev_ctx_t* c);

/* port.c */
NTSTATUS port_create(dev_ctx_t* c);
VOID port_unmap(dev_ctx_t* c);
VOID port_read(dev_ctx_t* c);
BOOLEAN port_apply(dev_ctx_t* c);                      /* TRUE = the device is going away */
VOID port_detach(dev_ctx_t* c);
VOID port_files(PWDFDEVICE_INIT init);                 /* before the device is made */
NTSTATUS port_interface(dev_ctx_t* c);
VOID port_swap(dev_ctx_t* c);
BOOLEAN port_take_host(dev_ctx_t* c);                  /* data role host; port_apply tells Windows */
VOID port_power(dev_ctx_t* c);
BOOLEAN port_configured(dev_ctx_t* c);                 /* a host has configured us */

/* development access: in {owner, opcode, body...}, out: the whole answer */
#define IOCTL_F6PMGL_ASK CTL_CODE(0x8F66, 0x801, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
NTSTATUS dev_ioctl(dev_ctx_t* c, PIRP irp);

/* board_temp.c */
BOOLEAN board_temp(dev_ctx_t* c, LONG battery, _Out_ LONG* mix); /* 0.01 C */
VOID board_temp_unmap(dev_ctx_t* c);

/* battery.c */
NTSTATUS battery_init(PWDFDEVICE_INIT init);
VOID battery_new_values(dev_ctx_t* c, const ULONG* batt, const ULONG* usb);
EVT_WDF_DEVICE_SELF_MANAGED_IO_INIT battery_start;
EVT_WDF_DEVICE_SELF_MANAGED_IO_CLEANUP battery_stop;
