/* f6pmgl: the line to the ADSP through Qualcomm's connection driver (qcglink7280, \Device\GLINK) instead of our own (f6pmgl.c).
 *
 * The shared memory and the doorbell can have only one owner. With Wi-Fi that is qcglink, because Qualcomm's Wi-Fi drivers work through
 * it; it then looks after the ADSP as well, and this driver is one of its customers. Which way is taken is decided by the ACPI
 * table: PMGL with memory and interrupt = our own line, PMGL without = this file.
 *
 * Interfaces: read from qcglink7280.sys and from the way qcipcrouter7280.sys uses it; names and meaning as in Qualcomm's published
 * glink.h. The callbacks come at up to DISPATCH_LEVEL: they only note what happened and wake the thread, which does the work in
 * shared_drain. A received message stays in glink's buffer until the thread gives it back.
 */
#include "f6pmgl.h"

#define FIND_MS 500u
#define FIND_TRIES 120u     /* one minute */
#define CLOSE_MS 1000u
#define DOWN_LOOKS 20u      /* of 10 ms: a report that is under way still arrives */
#define OPEN_WARN_MS 10000u
#define TX_WAIT_MS 1000u
#define TX_ASK_BUFFER 1     /* have the other side make a receive buffer when it has none left */
#define EXTRA_MAX 8         /* buffers beyond the first ones, made when the ADSP asks */
#define HOST_ADSP 2         /* SMEM number */

static const GUID IID_GLINK = { 0xdc424aec, 0x4d0f, 0x4a41, { 0x8e, 0xa6, 0xb3, 0x3f, 0x4c, 0xca, 0xdf, 0x28 } };
static const GUID IID_SMP2P = { 0x4a60e393, 0x4254, 0x45e0, { 0xb0, 0xe4, 0x0c, 0xcc, 0xf2, 0x57, 0xc3, 0xbc } };
C_ASSERT(sizeof(glink_if_t) == 0xC0 && FIELD_OFFSET(glink_if_t, open) == 0x30 && FIELD_OFFSET(glink_if_t, rx_done) == 0x58);
C_ASSERT(sizeof(smp2p_if_t) == 0x70 && FIELD_OFFSET(smp2p_if_t, close) == 0x60);
C_ASSERT(sizeof(glink_cfg_t) == 0x90 && FIELD_OFFSET(glink_cfg_t, on_rx) == 0x28 && FIELD_OFFSET(glink_cfg_t, on_state) == 0x48 &&
         FIELD_OFFSET(glink_cfg_t, on_tx_abort) == 0x70 && FIELD_OFFSET(glink_cfg_t, intent_ms) == 0x78);
C_ASSERT(sizeof(glink_link_t) == 0x28 && FIELD_OFFSET(glink_link_t, on_link) == 0x18);

static EVT_WDF_IO_TARGET_QUERY_REMOVE stay;

/* ---------------- callbacks, up to DISPATCH_LEVEL ---------------- */
static __forceinline VOID wake(dev_ctx_t* c) { KeSetEvent(&c->wake, IO_NO_INCREMENT, FALSE); }

static VOID on_link(const glink_link_state_t* s, PVOID priv)
{
    dev_ctx_t* c = priv;
    InterlockedExchange(&c->ln.link, s->state == 0 ? 1 : -1); /* 0 = up, 1 = down */
    wake(c);
}

static VOID on_rx(PVOID h, const VOID* priv, const VOID* pkt, const VOID* p, SIZE_T n, SIZE_T buffer)
{
    line_chan_t* ch = (line_chan_t*)priv;
    line_t* l = &ch->c->ln;
    KIRQL q;
    UNREFERENCED_PARAMETER(h);
    UNREFERENCED_PARAMETER(pkt);
    UNREFERENCED_PARAMETER(buffer);
    KeAcquireSpinLock(&l->lock, &q);
    if (l->n < LINE_FIFO) {
        l->fifo[(l->at + l->n) % LINE_FIFO].ch = ch;
        l->fifo[(l->at + l->n) % LINE_FIFO].p = p;
        l->fifo[(l->at + l->n) % LINE_FIFO].n = n;
        l->n++;
    } else l->lost++; /* cannot happen: there are fewer buffers than places */
    KeReleaseSpinLock(&l->lock, q);
    wake(ch->c);
}

static VOID on_tx_done(PVOID h, const VOID* priv, const VOID* pkt, const VOID* p, SIZE_T n)
{
    line_chan_t* ch = (line_chan_t*)priv;
    UNREFERENCED_PARAMETER(h);
    UNREFERENCED_PARAMETER(pkt);
    UNREFERENCED_PARAMETER(p);
    UNREFERENCED_PARAMETER(n);
    InterlockedExchange(&ch->tx_busy, 0);
    wake(ch->c);
}

static VOID on_tx_abort(PVOID h, const VOID* priv, const VOID* pkt)
{
    on_tx_done(h, priv, pkt, NULL, 0);
}

static VOID on_rx_abort(PVOID h, const VOID* priv, const VOID* pkt)
{
    UNREFERENCED_PARAMETER(h);
    UNREFERENCED_PARAMETER(priv);
    UNREFERENCED_PARAMETER(pkt);
}

static VOID on_state(PVOID h, const VOID* priv, ULONG event)
{
    line_chan_t* ch = (line_chan_t*)priv;
    UNREFERENCED_PARAMETER(h);
    InterlockedExchange(&ch->state, event == 0 ? CHAN_OPEN : event == 1 ? CHAN_CLOSED : CHAN_LEFT);
    wake(ch->c);
}

/* the ADSP wants to send and has no buffer of ours left */
static BOOLEAN on_intent_req(PVOID h, const VOID* priv, SIZE_T n)
{
    line_chan_t* ch = (line_chan_t*)priv;
    if (n > ch->len || InterlockedIncrement(&ch->extra) > EXTRA_MAX) return FALSE;
    return ch->c->ln.g.queue_rx_intent(h, ch, ch->len) == 0;
}

static VOID on_intent(PVOID h, const VOID* priv, SIZE_T n)
{
    UNREFERENCED_PARAMETER(h);
    UNREFERENCED_PARAMETER(priv);
    UNREFERENCED_PARAMETER(n);
}

/* we hold function pointers into qcglink: it must not go while we are here */
_Use_decl_annotations_
static NTSTATUS stay(WDFIOTARGET t)
{
    UNREFERENCED_PARAMETER(t);
    return STATUS_UNSUCCESSFUL;
}

/* ---------------- the thread's side ---------------- */
static BOOLEAN chan_open(dev_ctx_t* c, ULONG which)
{
    static const CHAR* const names[LINE_CHANS] = { CHANNEL, LOG_CHANNEL };
    line_chan_t* ch = &c->ln.ch[which];
    glink_cfg_t k;
    int r;
    ch->c = c;
    ch->len = which == CHAN_MAIN ? RX_LEN : LOG_LEN;
    ch->bufs = which == CHAN_MAIN ? RX_BUFS : LOG_BUFS;
    ch->tx_busy = ch->extra = 0;
    ch->ready = ch->stuck = FALSE;
    ch->state = CHAN_WAIT;
    RtlZeroMemory(&k, sizeof(k));
    k.transport = "SMEM";
    k.remote = "lpass";
    k.name = names[which];
    k.priv = ch;
    k.on_rx = on_rx;
    k.on_tx_done = on_tx_done;
    k.on_state = on_state;
    k.on_intent_req = on_intent_req;
    k.on_intent = on_intent;
    k.on_rx_abort = on_rx_abort;
    k.on_tx_abort = on_tx_abort;
    r = c->ln.g.open(&k, &ch->h);
    if (r) { say("channel \"%s\" cannot be opened: %d", names[which], r); ch->h = NULL; ch->state = CHAN_NONE; }
    return !r;
}

/* what is still unread belongs to a channel that is going away */
static VOID drop_unread(dev_ctx_t* c, const line_chan_t* ch)
{
    line_t* l = &c->ln;
    KIRQL q;
    ULONG i, k = 0;
    KeAcquireSpinLock(&l->lock, &q);
    for (i = 0; i < l->n; i++) {
        ULONG from = (l->at + i) % LINE_FIFO;
        if (l->fifo[from].ch != ch) l->fifo[(l->at + k++) % LINE_FIFO] = l->fifo[from];
    }
    l->n = k;
    KeReleaseSpinLock(&l->lock, q);
}

/* TRUE = closed, no callback comes any more. With the line up the ADSP confirms and qcglink reports "closed"; with the line down (the ADSP
 * has crashed) qcglink takes the channel away at once and reports nothing (glink_close, 0x140001a8c). */
static BOOLEAN chan_close(dev_ctx_t* c, line_chan_t* ch)
{
    ULONGLONG until = now_ms() + CLOSE_MS;
    LARGE_INTEGER d;
    BOOLEAN closed;
    ULONG down = 0;
    int r;
    if (!ch->h) return TRUE;
    if (ch->stuck) return ch->state == CHAN_CLOSED; /* the confirmation may have come after all; never close twice */
    d.QuadPart = -10 * 10000LL;
    while (ch->state == CHAN_OPEN && ch->tx_busy && now_ms() < until) KeDelayExecutionThread(KernelMode, FALSE, &d); /* the last message still goes out */
    r = c->ln.g.close(ch->h);
    until = now_ms() + CLOSE_MS;
    for (;;) {
        closed = !r && (ch->state == CHAN_CLOSED || down > DOWN_LOOKS);
        if (r || closed || now_ms() > until) break;
        if (c->ln.link < 0 || !c->ln.up) down++;
        KeDelayExecutionThread(KernelMode, FALSE, &d);
    }
    drop_unread(c, ch);
    if (!closed) { ch->stuck = TRUE; say("closing a channel: %d, state %d", r, ch->state); return FALSE; }
    ch->h = NULL;
    ch->state = CHAN_NONE;
    return TRUE;
}

static VOID line_down(dev_ctx_t* c, ULONG which)
{
    if (which == CHAN_MAIN) c->remote_open = c->acked = c->opened = c->services_up = FALSE;
    else c->log_opened = c->log_acked = c->log_on = c->log_wait = FALSE;
}

VOID shared_drain(dev_ctx_t* c)
{
    line_t* l = &c->ln;
    LONG link;
    ULONG i, k;
    if (!l->ready) return;
    link = InterlockedExchange(&l->link, 0);
    if (link) { l->up = link > 0; say("qcglink: the ADSP's side is %s", l->up ? "up" : "DOWN"); }
    for (i = 0; i < LINE_CHANS; i++) {
        line_chan_t* ch = &l->ch[i];
        if (ch->h && ch->state == CHAN_OPEN && !ch->ready) {
            for (k = 0; k < ch->bufs; k++) {
                int r = l->g.queue_rx_intent(ch->h, ch, ch->len);
                if (r) { say("receive buffer %u: %d", k, r); break; }
            }
            ch->ready = TRUE;
            if (i == CHAN_MAIN) { c->remote_open = c->acked = TRUE; say("channel open"); } else c->log_acked = TRUE;
        }
        if (ch->h && ch->state == CHAN_LEFT && !ch->stuck) { /* the ADSP has crashed or closed it */
            say("the ADSP has left channel %u", i);
            line_down(c, i);
            if (!chan_close(c, ch)) c->broken = TRUE;
        }
    }
    if (l->up && !c->opened && !c->broken) {
        c->opened = chan_open(c, CHAN_MAIN);
        l->opened_at = now_ms();
        l->warned = FALSE;
        if (!c->opened) c->broken = TRUE;
    }
    if (c->opened && !c->acked && !l->warned && now_ms() - l->opened_at > OPEN_WARN_MS) {
        l->warned = TRUE; /* after a restart of only this driver: the ADSP offers a channel once */
        say("the ADSP does not open its side of the channel: restart needed");
    }
    for (;;) {
        line_rx_t m;
        KIRQL q;
        KeAcquireSpinLock(&l->lock, &q);
        if (!l->n) { KeReleaseSpinLock(&l->lock, q); break; }
        m = l->fifo[l->at];
        l->at = (l->at + 1) % LINE_FIFO;
        l->n--;
        KeReleaseSpinLock(&l->lock, q);
        if (m.n <= m.ch->len) {
            if (m.ch == &l->ch[CHAN_MAIN]) on_message(c, m.p, (ULONG)m.n);
            else log_text(c, m.p, (ULONG)m.n);
        }
        if (m.ch->h) (VOID)l->g.rx_done(m.ch->h, m.p, TRUE); /* the same buffer again */
    }
}

/* the data is copied; the answer comes through shared_drain */
BOOLEAN shared_send(dev_ctx_t* c, ULONG which, const VOID* data, ULONG n)
{
    line_chan_t* ch = &c->ln.ch[which];
    ULONGLONG until = now_ms() + TX_WAIT_MS;
    int r;
    if (n > sizeof(ch->tx) || !ch->ready || ch->state != CHAN_OPEN) return FALSE;
    while (ch->tx_busy) {
        if (now_ms() > until) { say("the ADSP does not take the last message"); return FALSE; }
        if (pause(c, 20) || !ch->ready || ch->state != CHAN_OPEN) return FALSE;
    }
    RtlCopyMemory(ch->tx, data, n);
    InterlockedExchange(&ch->tx_busy, 1);
    r = c->ln.g.tx(ch->h, ch, ch->tx, n, TX_ASK_BUFFER);
    if (r) { InterlockedExchange(&ch->tx_busy, 0); say("message not sent: %d", r); }
    return !r;
}

BOOLEAN shared_log_open(dev_ctx_t* c) { return chan_open(c, CHAN_LOG); }

/* TRUE = the device is going away */
BOOLEAN shared_connect(dev_ctx_t* c)
{
    DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\GLINK");
    static const CHAR bits[2][16] = { "master-kernel", "sleepstate" }; /* as Android; the first stays 0 = do not stop */
    WDF_IO_TARGET_OPEN_PARAMS o;
    line_t* l = &c->ln;
    NTSTATUS st = STATUS_SUCCESS;
    ULONG i;
    int r;
    RtlZeroMemory(l, sizeof(*l));
    KeInitializeSpinLock(&l->lock);
    st = WdfIoTargetCreate(c->dev, WDF_NO_OBJECT_ATTRIBUTES, &l->target);
    if (!NT_SUCCESS(st)) { l->target = NULL; say("qcglink: no target, %08X", st); c->broken = TRUE; return FALSE; }
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&o, &name, STANDARD_RIGHTS_ALL);
    o.ShareAccess = FILE_SHARE_READ | FILE_SHARE_WRITE;
    o.EvtIoTargetQueryRemove = stay;
    for (i = 0;; i++) {
        st = WdfIoTargetOpen(l->target, &o);
        if (NT_SUCCESS(st)) {
            st = WdfIoTargetQueryForInterface(l->target, &IID_GLINK, (PINTERFACE)&l->g, sizeof(l->g), 1, NULL);
            if (NT_SUCCESS(st)) break;
            WdfIoTargetClose(l->target);
        }
        if (!i) say("qcglink is not there yet: %08X", st);
        if (i == FIND_TRIES) { say("qcglink: %08X, given up", st); c->broken = TRUE; return FALSE; }
        if (pause(c, FIND_MS)) return TRUE;
    }
    l->have_g = TRUE;
    say("qcglink found after %u looks", i + 1);
    st = WdfIoTargetQueryForInterface(l->target, &IID_SMP2P, (PINTERFACE)&l->p, sizeof(l->p), 1, NULL);
    l->have_p = NT_SUCCESS(st);
    for (i = 0; l->have_p && i < 2; i++) {
        r = l->p.open(&l->bit[i], HOST_ADSP, bits[i]);
        if (!r) r = l->p.write(l->bit[i], i ? 1u << 12 : 0); /* bit 12: awake */
        else l->bit[i] = NULL;
        if (r) say("smp2p \"%s\": %d", bits[i], r);
    }
    if (l->have_p) say("smp2p: our side is up"); else say("smp2p: no interface, %08X", st);
    l->reg.version = 1;
    l->reg.transport = "SMEM";
    l->reg.remote = "lpass";
    l->reg.on_link = on_link;
    l->ready = TRUE;
    r = l->g.link_register(&l->reg, c); /* tells the present state at once */
    if (r) { say("qcglink: link state %d", r); c->broken = TRUE; return FALSE; }
    l->linked = TRUE;
    shared_drain(c);
    return FALSE;
}

VOID shared_stop(dev_ctx_t* c)
{
    line_t* l = &c->ln;
    BOOLEAN clean = TRUE;
    ULONG i;
    if (!l->target) return;
    for (i = LINE_CHANS; i-- > 0;) if (!chan_close(c, &l->ch[i])) clean = FALSE;
    if (l->linked) (VOID)l->g.link_deregister(l->reg.handle); /* last: its news matters for closing */
    KeFlushQueuedDpcs(); /* a callback that is just ending */
    l->ready = FALSE;
    for (i = 0; i < 2; i++) if (l->bit[i]) (VOID)l->p.close(l->bit[i]);
    if (!clean) { /* qcglink may still call us: our code and memory have to stay until the restart */
        say("qcglink still holds a channel: this driver stays in memory");
        ObReferenceObject(WdfDriverWdmGetDriverObject(WdfGetDriver()));
        WdfObjectReference(c->dev);
    }
    if (l->have_p && l->p.head.InterfaceDereference) l->p.head.InterfaceDereference(l->p.head.Context);
    if (l->have_g && l->g.head.InterfaceDereference) l->g.head.InterfaceDereference(l->g.head.Context);
    WdfObjectDelete(l->target); /* closes it */
    l->target = NULL;
    l->linked = l->have_g = l->have_p = FALSE;
    if (l->lost) say("%u messages had no place", l->lost);
}
