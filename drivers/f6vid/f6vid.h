#pragma once
#define PO_FX_VERSION PO_FX_VERSION_V1
#include <ntifs.h>
#include <wdf.h>
#include <ntstrsafe.h>
#pragma warning(disable : 4057) /* ULONG and unsigned int are the same here */
#include "proto.h"

#define TAG 'dvLF'
#define SPEEDS 5u

typedef struct {
    LIST_ENTRY link;
    ULONG id, size, dev;
    PMDL mdl;
    PVOID user, map;
    BOOLEAN busy; /* handed to the unit and not returned */
    BOOLEAN dead; /* freed by the program, waits for the unit */
} buf_t;

typedef struct {
    LIST_ENTRY link;
    WDFFILEOBJECT file;
    PEPROCESS process;
    ULONG id, codec, speed, bufs, bytes, next_buf, events;
    BOOLEAN open, lost;
    BOOLEAN overrun;        /* lost only because the program does not fetch its messages: the unit still works on the stream */
    BOOLEAN gone;           /* the handle is closed: nothing may start any more */
    LIST_ENTRY buffers, messages;
    KEVENT opened, closed;
    WDFWAITLOCK busy;       /* one request of the program at a time */
    KEVENT stopped;
    ULONG started;          /* bit = port that was started and not stopped */
    ULONG open_flags, close_flags;
} session_t;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(session_t, get_session)

typedef struct { LIST_ENTRY link; ULONG bytes; ULONG data[1]; } msg_t;

typedef struct {
    WDFDEVICE dev;
    volatile UCHAR* reg;
    ULONG reg_size;
    WDFINTERRUPT irq;
    WDFQUEUE waiting;       /* VID_EVENT requests */
    WDFWAITLOCK core;       /* starting and stopping the unit, number of users */
    WDFWAITLOCK list;       /* sessions, their buffers and messages */
    WDFWAITLOCK tx;         /* command queue */
    KEVENT unpowered;       /* set while the component is in F1: switches and clocks are off */
    WDFWAITLOCK rx_one;     /* message queue and d->rx */
    WDFTIMER rest;
    LIST_ENTRY sessions;
    ULONG next_session, next_packet, users, starts, failures, speed, start_us;
    BOOLEAN powered;        /* registers may be touched; written with the interrupt's lock */
    BOOLEAN running, broken, sleeping, going_off, connected;
    WDFWAITLOCK link; /* guards connected */
    volatile LONG irq_bits;
    KEVENT init_done, version_done;
    ULONG init_flags;
    CHAR firmware[128];
    POHANDLE fx;
    WDFIOTARGET pep, pil, secure, imm;
    /* memory unit */
    UCHAR table[0x1A0];
    PVOID domain, attach[4];
    ULONG attached;
    BOOLEAN newer;
    BOOLEAN told_ends;      /* Windows tells us when programs end */
    buf_t queues;
    PUCHAR qmem;
    volatile LONG faults;
    ULONG64 fault[8];
    ULONG rx[PACKET_MAX / 4], cmd[PACKET_MAX / 4];
} dev_t;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(dev_t, get_dev)

VOID say(_In_z_ _Printf_format_string_ PCSTR fmt, ...);
NTSTATUS open_interface(dev_t* d, const GUID* g, PCWSTR part, WDFIOTARGET* t);

/* power.c */
NTSTATUS power_table_hand_in(dev_t* d);
NTSTATUS power_register(dev_t* d);
VOID power_unregister(dev_t* d);
VOID power_on(dev_t* d);
VOID power_off(dev_t* d);
VOID power_speed(dev_t* d, ULONG level);
VOID power_hw_control(dev_t* d, BOOLEAN on);

/* mem.c */
NTSTATUS mem_start(dev_t* d);
VOID mem_stop(dev_t* d);
NTSTATUS mem_connect(dev_t* d);
VOID mem_disconnect(dev_t* d);
NTSTATUS core_memory(dev_t* d);
NTSTATUS mem_alloc(dev_t* d, buf_t* b, ULONG size, ULONG flags, BOOLEAN user);
VOID mem_user_unmap(buf_t* b, PEPROCESS owner);
VOID mem_free(dev_t* d, buf_t* b);

/* core.c */
NTSTATUS core_use(dev_t* d);              /* one more user, starts the unit when needed */
VOID core_release(dev_t* d);
VOID core_halt(dev_t* d);
VOID core_rest(dev_t* d);                 /* stop when nobody uses it */
VOID core_sleep(dev_t* d);                /* Windows goes to sleep */
VOID core_broken(dev_t* d, PCSTR why);
NTSTATUS core_send(dev_t* d, ULONG session, const vid_item_t* it, const VOID* data);
VOID core_messages(dev_t* d);
VOID core_set_speed(dev_t* d);
EVT_WDF_INTERRUPT_ISR core_isr;
EVT_WDF_INTERRUPT_WORKITEM core_irq_work;

/* session.c */
NTSTATUS session_init(session_t* s, WDFFILEOBJECT f);
NTSTATUS session_open(dev_t* d, session_t* s, const vid_open_t* o);
VOID session_close(dev_t* d, session_t* s);
NTSTATUS session_alloc(dev_t* d, session_t* s, const vid_alloc_t* in, vid_buffer_t* out);
NTSTATUS session_free(dev_t* d, session_t* s, ULONG id);
NTSTATUS session_send(dev_t* d, session_t* s, PUCHAR p, size_t n);
VOID session_message(dev_t* d, const ULONG* msg, ULONG words);
VOID session_all_lost(dev_t* d);
NTSTATUS session_wait(dev_t* d, session_t* s, WDFREQUEST r); /* the request waits for messages; completed by somebody else unless this fails */
VOID session_process_end(dev_t* d, HANDLE pid); /* a program ends */