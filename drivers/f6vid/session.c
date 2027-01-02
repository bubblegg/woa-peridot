/* f6vid: one stream of a program: its buffers, its commands and the unit's answers. */
#include "f6vid.h"

#define MOST_BUFFERS 256u
#define MOST_BYTES 0x40000000u   /* 1 GB for one stream */
#define MOST_SESSIONS 16u        /* the firmware's own limit */
#define MOST_MESSAGES 4096u

NTSTATUS session_init(session_t* s, WDFFILEOBJECT f)
{
    WDF_OBJECT_ATTRIBUTES a;
    s->file = f;
    InitializeListHead(&s->buffers);
    InitializeListHead(&s->messages);
    KeInitializeEvent(&s->opened, NotificationEvent, FALSE);
    KeInitializeEvent(&s->closed, NotificationEvent, FALSE);
    KeInitializeEvent(&s->stopped, SynchronizationEvent, FALSE);
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ParentObject = f;
    return WdfWaitLockCreate(&a, &s->busy);
}

static VOID events_locked(dev_t* d, session_t* s);

static BOOLEAN wait_event(PKEVENT e, ULONG ms)
{
    LARGE_INTEGER t;
    t.QuadPart = -10000LL * ms;
    return KeWaitForSingleObject(e, Executive, KernelMode, FALSE, &t) == STATUS_SUCCESS;
}

NTSTATUS session_open(dev_t* d, session_t* s, const vid_open_t* o)
{
    vid_item_t it;
    PLIST_ENTRY e;
    ULONG n = 0;
    NTSTATUS st;
    if (!o->codec || o->codec > 7 || o->speed >= SPEEDS) return STATUS_INVALID_PARAMETER;
    WdfWaitLockAcquire(s->busy, NULL);
    if (s->id || s->gone) { WdfWaitLockRelease(s->busy); return STATUS_INVALID_DEVICE_STATE; } /* gone: another thread closed the handle meanwhile, nobody would ever close this stream */
    st = core_use(d);
    if (!NT_SUCCESS(st)) { WdfWaitLockRelease(s->busy); return st; }
    WdfWaitLockAcquire(d->list, NULL);
    for (e = d->sessions.Flink; e != &d->sessions; e = e->Flink) ++n;
    if (n >= MOST_SESSIONS) st = STATUS_TOO_MANY_SESSIONS;
    else {
        if (++d->next_session < 0x100) d->next_session = 0x100;
        s->id = d->next_session;
        s->codec = o->codec;
        s->speed = o->speed;
        s->process = PsGetCurrentProcess();
        ObReferenceObject(s->process);
        InsertTailList(&d->sessions, &s->link);
    }
    WdfWaitLockRelease(d->list);
    if (!NT_SUCCESS(st)) { WdfWaitLockRelease(s->busy); core_release(d); return st; }
    RtlZeroMemory(&it, sizeof(it));
    it.type = CMD_OPEN;
    it.flags = HOST_RESPONSE_REQUIRED | HOST_INTR_REQUIRED;
    it.payload_info = PAYLOAD_U32;
    it.size = 4;
    st = core_send(d, 0, &it, &s->id);
    if (NT_SUCCESS(st) && !wait_event(&s->opened, 1000)) st = STATUS_IO_TIMEOUT;
    if (NT_SUCCESS(st) && (s->lost || !(s->open_flags & FW_SUCCESS))) st = STATUS_DEVICE_HARDWARE_ERROR;
    if (NT_SUCCESS(st)) s->open = TRUE;
    say("stream %X, codec %u: %08X", s->id, s->codec, st);
    WdfWaitLockRelease(s->busy);
    if (NT_SUCCESS(st)) core_set_speed(d);
    return st; /* after an error the handle can only be closed */
}

VOID session_close(dev_t* d, session_t* s)
{
    LIST_ENTRY gone;
    PLIST_ENTRY e;
    WDFREQUEST r;
    vid_item_t it;
    ULONG n;
    if (!s->busy) return;
    WdfWaitLockAcquire(s->busy, NULL);
    WdfWaitLockAcquire(d->list, NULL);
    s->gone = TRUE; /* from here on no request starts to wait */
    WdfWaitLockRelease(d->list);
    while (NT_SUCCESS(WdfIoQueueRetrieveRequestByFileObject(d->waiting, s->file, &r))) WdfRequestComplete(r, STATUS_CANCELLED);
    if (!s->id) { WdfWaitLockRelease(s->busy); return; }
    WdfWaitLockAcquire(d->list, NULL);
    for (e = s->buffers.Flink; e != &s->buffers; e = e->Flink) mem_user_unmap(CONTAINING_RECORD(e, buf_t, link), s->process);
    WdfWaitLockRelease(d->list);
    for (n = 2; n && (!s->lost || s->overrun); --n) if (s->started & (1u << n)) { /* a program that ended in the middle: output, then input must stand still. A CLOSE on a working stream can hang the firmware */
        KeClearEvent(&s->stopped);
        RtlZeroMemory(&it, sizeof(it));
        it.type = CMD_STOP;
        it.flags = HOST_RESPONSE_REQUIRED | HOST_INTR_REQUIRED | HOST_NON_DISCARDABLE;
        it.port = n;
        if (!NT_SUCCESS(core_send(d, s->id, &it, NULL)) || !wait_event(&s->stopped, 2000)) core_broken(d, "a stream does not stop");
    }
    if (!s->lost || s->overrun) { /* also after an unanswered OPEN */
        RtlZeroMemory(&it, sizeof(it));
        it.type = CMD_CLOSE;
        it.flags = HOST_RESPONSE_REQUIRED | HOST_INTR_REQUIRED | HOST_NON_DISCARDABLE;
        if (!NT_SUCCESS(core_send(d, s->id, &it, NULL)) || !wait_event(&s->closed, 2000)) core_broken(d, "a stream does not close");
    }
    core_halt(d);
    InitializeListHead(&gone);
    WdfWaitLockAcquire(d->list, NULL);
    RemoveEntryList(&s->link);
    while (!IsListEmpty(&s->buffers)) { e = RemoveHeadList(&s->buffers); InsertTailList(&gone, e); }
    while (!IsListEmpty(&s->messages)) ExFreePoolWithTag(CONTAINING_RECORD(RemoveHeadList(&s->messages), msg_t, link), TAG);
    WdfWaitLockRelease(d->list);
    while (!IsListEmpty(&gone)) { buf_t* b = CONTAINING_RECORD(RemoveHeadList(&gone), buf_t, link); mem_free(d, b); ExFreePoolWithTag(b, TAG); }
    say("stream %X closed", s->id);
    ObDereferenceObject(s->process);
    s->id = 0;
    s->open = FALSE;
    s->lost = TRUE;
    WdfWaitLockRelease(s->busy);
    core_release(d);
    core_set_speed(d);
}

NTSTATUS session_alloc(dev_t* d, session_t* s, const vid_alloc_t* in, vid_buffer_t* out)
{
    buf_t* b;
    NTSTATUS st;
    if (in->flags & ~(VID_NO_CPU | VID_UNCACHED) || !in->size || in->size > MOST_BYTES) return STATUS_INVALID_PARAMETER;
    WdfWaitLockAcquire(s->busy, NULL);
    if (!s->open || s->lost) st = STATUS_INVALID_DEVICE_STATE;
    else if (PsGetCurrentProcess() != s->process) st = STATUS_ACCESS_DENIED;
    else if (s->bufs >= MOST_BUFFERS || in->size > MOST_BYTES - s->bytes) st = STATUS_QUOTA_EXCEEDED;
    else if ((b = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*b), TAG)) == NULL) st = STATUS_INSUFFICIENT_RESOURCES;
    else {
        st = mem_alloc(d, b, in->size, in->flags, !(in->flags & VID_NO_CPU));
        if (!NT_SUCCESS(st)) ExFreePoolWithTag(b, TAG);
        else {
            b->id = ++s->next_buf;
            ++s->bufs;
            s->bytes += b->size;
            out->id = b->id;
            out->size = b->size;
            out->address = (ULONG64)b->user;
            WdfWaitLockAcquire(d->list, NULL);
            InsertTailList(&s->buffers, &b->link);
            WdfWaitLockRelease(d->list);
        }
    }
    WdfWaitLockRelease(s->busy);
    return st;
}

static buf_t* find(session_t* s, ULONG64 id)
{
    PLIST_ENTRY e;
    for (e = s->buffers.Flink; e != &s->buffers; e = e->Flink) { buf_t* b = CONTAINING_RECORD(e, buf_t, link); if (b->id == id && !b->dead) return b; }
    return NULL;
}

/* buffers the program gave up and the unit returned */
static VOID bury(dev_t* d, session_t* s)
{
    for (;;) {
        PLIST_ENTRY e;
        buf_t* b = NULL;
        WdfWaitLockAcquire(d->list, NULL);
        for (e = s->buffers.Flink; e != &s->buffers; e = e->Flink) { buf_t* c = CONTAINING_RECORD(e, buf_t, link); if (c->dead && !c->busy) { b = c; RemoveEntryList(e); break; } }
        WdfWaitLockRelease(d->list);
        if (!b) return;
        --s->bufs;
        s->bytes -= b->size;
        mem_free(d, b);
        ExFreePoolWithTag(b, TAG);
    }
}

NTSTATUS session_free(dev_t* d, session_t* s, ULONG id)
{
    buf_t* b;
    WdfWaitLockAcquire(s->busy, NULL);
    WdfWaitLockAcquire(d->list, NULL);
    b = s->id ? find(s, id) : NULL;
    if (b) { b->dead = TRUE; mem_user_unmap(b, s->process); }
    WdfWaitLockRelease(d->list);
    if (b) bury(d, s);
    WdfWaitLockRelease(s->busy);
    return b ? STATUS_SUCCESS : STATUS_NOT_FOUND;
}

NTSTATUS session_send(dev_t* d, session_t* s, PUCHAR p, size_t n)
{
    NTSTATUS st = STATUS_SUCCESS;
    WdfWaitLockAcquire(s->busy, NULL);
    if (!s->open) st = STATUS_INVALID_DEVICE_STATE;
    bury(d, s);
    while (NT_SUCCESS(st) && n) {
        vid_item_t* it = (vid_item_t*)p;
        PVOID data = it + 1;
        buf_t* fresh = NULL;
        if (n < sizeof(*it) || !command_allowed(it) || n - sizeof(*it) < it->size) { st = STATUS_INVALID_PARAMETER; break; }
        if (it->type == CMD_BUFFER) {
            hfi_buffer_t c;
            buf_t* b;
            RtlCopyMemory(&c, data, sizeof(c));
            WdfWaitLockAcquire(d->list, NULL);
            b = find(s, c.address);
            if (b && buffer_fits(&c, b->size)) { if (!b->busy) fresh = b; b->busy = TRUE; } else b = NULL;
            WdfWaitLockRelease(d->list);
            if (!b) { st = STATUS_INVALID_PARAMETER; break; }
            c.address = b->dev;
            c.flags |= BUF_HOST_NON_SECURE;
            RtlCopyMemory(data, &c, sizeof(c)); /* the request's own copy */
        }
        st = s->lost ? STATUS_DEVICE_HARDWARE_ERROR : core_send(d, s->id, it, data);
        if (!NT_SUCCESS(st) && fresh) { WdfWaitLockAcquire(d->list, NULL); fresh->busy = FALSE; WdfWaitLockRelease(d->list); } /* never reached the unit */
        if (NT_SUCCESS(st) && it->type == CMD_START) s->started |= 1u << it->port;
        if (NT_SUCCESS(st) && it->type == CMD_STOP) s->started &= ~(1u << it->port);
        p += sizeof(*it) + it->size;
        n -= sizeof(*it) + it->size;
    }
    WdfWaitLockRelease(s->busy);
    return st;
}

VOID session_message(dev_t* d, const ULONG* msg, ULONG words)
{
    const hfi_header_t* h = (const hfi_header_t*)msg;
    session_t* s = NULL;
    PLIST_ENTRY e;
    msg_t* m = ExAllocatePool2(POOL_FLAG_NON_PAGED, FIELD_OFFSET(msg_t, data) + words * 4, TAG);
    vid_packet_t* k = NULL;
    ULONG n = 0;
    BOOLEAN keep = FALSE, bad = FALSE;
    if (!m) { core_broken(d, "no memory for a message"); return; }
    RtlCopyMemory(m->data, msg, words * 4);
    WdfWaitLockAcquire(d->list, NULL);
    for (e = d->sessions.Flink; e != &d->sessions; e = e->Flink) if (CONTAINING_RECORD(e, session_t, link)->id == h->session) { s = CONTAINING_RECORD(e, session_t, link); break; }
    while (s && (k = (vid_packet_t*)packet_next(m->data, words, k, &n)) != NULL) {
        if (k->flags & FW_SYSTEM_ERROR) bad = TRUE;
        if (k->type == CMD_OPEN) { s->open_flags = k->flags; KeSetEvent(&s->opened, 0, FALSE); }
        else if (k->type == CMD_CLOSE) { s->close_flags = k->flags; KeSetEvent(&s->closed, 0, FALSE); }
        else {
            keep = TRUE;
            if (k->type == CMD_STOP) KeSetEvent(&s->stopped, 0, FALSE);
            if (k->type == CMD_BUFFER && k->size >= sizeof(*k) + sizeof(hfi_buffer_t)) {
                hfi_buffer_t c;
                RtlCopyMemory(&c, k + 1, sizeof(c));
                for (e = s->buffers.Flink; e != &s->buffers; e = e->Flink) {
                    buf_t* b = CONTAINING_RECORD(e, buf_t, link);
                    if (b->dev != (ULONG)c.address) continue;
                    if (!(c.flags & BUF_FW_READONLY)) b->busy = FALSE;
                    c.address = b->id;
                    RtlCopyMemory(k + 1, &c, sizeof(c));
                    break;
                }
            }
        }
    }
    if (keep && s->events < MOST_MESSAGES) { m->bytes = min(h->size, words * 4); InsertTailList(&s->messages, &m->link); ++s->events; m = NULL; }
    else if (keep && !s->lost) { s->overrun = s->lost = TRUE; say("stream %X does not fetch its messages", s->id); }
    if (s && !bad) events_locked(d, s); /* not after letting go of the lock: the program may close the stream at once, and s is gone with it */
    WdfWaitLockRelease(d->list);
    if (m) ExFreePoolWithTag(m, TAG);
    if (bad) core_broken(d, "the firmware reports a failure of the whole unit with a stream");
}

NTSTATUS session_wait(dev_t* d, session_t* s, WDFREQUEST r)
{
    NTSTATUS st;
    WdfWaitLockAcquire(d->list, NULL); /* once it waits, the request can end at any moment and the handle with it: closing needs this lock */
    st = !s->id || s->gone ? STATUS_INVALID_DEVICE_STATE : WdfRequestForwardToIoQueue(r, d->waiting);
    if (NT_SUCCESS(st)) events_locked(d, s);
    WdfWaitLockRelease(d->list);
    return st;
}

/* The program that owns the buffers ends while another one still holds the handle: afterwards its memory could not be reached any more */
VOID session_process_end(dev_t* d, HANDLE pid)
{
    PLIST_ENTRY e, f;
    WdfWaitLockAcquire(d->list, NULL);
    for (e = d->sessions.Flink; e != &d->sessions; e = e->Flink) {
        session_t* s = CONTAINING_RECORD(e, session_t, link);
        if (PsGetProcessId(s->process) != pid) continue;
        for (f = s->buffers.Flink; f != &s->buffers; f = f->Flink) mem_user_unmap(CONTAINING_RECORD(f, buf_t, link), s->process);
    }
    WdfWaitLockRelease(d->list);
}

/* hands messages to waiting requests; d->list is held */
static VOID events_locked(dev_t* d, session_t* s)
{
    for (;;) {
        WDFREQUEST r;
        PUCHAR out;
        size_t room, n = 0;
        NTSTATUS st;
        if (IsListEmpty(&s->messages) && !s->lost) break;
        if (!NT_SUCCESS(WdfIoQueueRetrieveRequestByFileObject(d->waiting, s->file, &r))) break;
        st = WdfRequestRetrieveOutputBuffer(r, sizeof(vid_packet_t), (PVOID*)&out, &room);
        if (NT_SUCCESS(st) && IsListEmpty(&s->messages)) st = STATUS_DEVICE_HARDWARE_ERROR; /* the unit failed or this stream did */
        while (NT_SUCCESS(st) && !IsListEmpty(&s->messages)) {
            msg_t* m = CONTAINING_RECORD(s->messages.Flink, msg_t, link);
            ULONG len = m->bytes - sizeof(hfi_header_t);
            if (len > room - n) { if (!n) st = STATUS_BUFFER_TOO_SMALL; break; }
            RtlCopyMemory(out + n, (PUCHAR)m->data + sizeof(hfi_header_t), len);
            n += len;
            RemoveEntryList(&m->link);
            --s->events;
            ExFreePoolWithTag(m, TAG);
        }
        WdfRequestCompleteWithInformation(r, st, n);
    }
}

VOID session_all_lost(dev_t* d)
{
    PLIST_ENTRY e;
    WdfWaitLockAcquire(d->list, NULL);
    for (e = d->sessions.Flink; e != &d->sessions; e = e->Flink) {
        session_t* s = CONTAINING_RECORD(e, session_t, link);
        WDFREQUEST r;
        s->lost = TRUE;
        s->overrun = FALSE; /* the unit stands still, there is nothing left to stop */
        KeSetEvent(&s->opened, 0, FALSE);
        KeSetEvent(&s->closed, 0, FALSE);
        KeSetEvent(&s->stopped, 0, FALSE);
        while (NT_SUCCESS(WdfIoQueueRetrieveRequestByFileObject(d->waiting, s->file, &r))) WdfRequestComplete(r, STATUS_DEVICE_HARDWARE_ERROR);
    }
    WdfWaitLockRelease(d->list);
}