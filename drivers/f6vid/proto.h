/* The message queues between processor and video unit and the check of what programs send. No Windows calls: also compiled by the PC test. */
#pragma once
#include "f6vid_api.h"

#define QUEUES 3u
#define Q_COMMAND 0u
#define Q_MESSAGE 1u
#define Q_DEBUG 2u
#define Q_WORDS (1024u * 256u)     /* 1 MB each, as Android */
#define PACKET_MAX 4096u
#define SFR_BYTES 4096u            /* the firmware writes the reason of a failure there */

typedef struct { volatile unsigned int status, start; unsigned short type, header_type; volatile unsigned int words, packet_size, dropped, rx_wm, tx_wm, rx_req, tx_req, rx_irq, tx_irq, read, write; } qhdr_t;
typedef struct { unsigned int version, size, first, header_size, count, active; unsigned long long owner; char name[256]; qhdr_t q[QUEUES]; } qtable_t;

#define Q_REGION_BYTES (((unsigned int)sizeof(qtable_t) + QUEUES * Q_WORDS * 4u + 4095u) & ~4095u)
#define REGION_BYTES 0x400000u     /* the unit wants whole megabytes */

static void queues_setup(unsigned char* base, unsigned int dev)
{
    static const char name[] = "f6vid";
    qtable_t* t = (qtable_t*)base;
    unsigned int i;
    for (i = 0; i < Q_REGION_BYTES + SFR_BYTES; i += 4) *(volatile unsigned int*)(base + i) = 0;
    t->size = sizeof(*t);
    t->first = sizeof(*t) - QUEUES * sizeof(qhdr_t);
    t->header_size = sizeof(qhdr_t);
    t->count = t->active = QUEUES;
    for (i = 0; i < sizeof(name); ++i) t->name[i] = name[i];
    for (i = 0; i < QUEUES; ++i) {
        qhdr_t* q = &t->q[i];
        q->status = 1;
        q->start = dev + (unsigned int)sizeof(*t) + i * Q_WORDS * 4u;
        q->type = (unsigned short)i;
        q->header_type = 0x0101;
        q->words = Q_WORDS;
        q->rx_wm = q->tx_wm = 1;
        q->rx_req = i != Q_DEBUG; /* no interrupt for debug texts */
    }
    *(volatile unsigned int*)(base + Q_REGION_BYTES) = SFR_BYTES;
}

static volatile unsigned int* queue_data(unsigned char* base, unsigned int which) { return (volatile unsigned int*)(base + sizeof(qtable_t)) + which * Q_WORDS; }

/* 0 = no room. barrier() puts all writes before it in front of the ones behind it */
static int queue_put(unsigned char* base, unsigned int which, const unsigned int* p, unsigned int words, void (*barrier)(void))
{
    qhdr_t* q = &((qtable_t*)base)->q[which];
    volatile unsigned int* d = queue_data(base, which);
    unsigned int r = q->read, w = q->write, i;
    if (r >= Q_WORDS || w >= Q_WORDS || !words) return 0;
    if (words >= (w < r ? r - w : Q_WORDS - (w - r))) return 0; /* never quite full: full and empty would look the same */
    q->tx_req = 0;
    for (i = 0; i < words; ++i) { d[w] = p[i]; if (++w == Q_WORDS) w = 0; }
    barrier();
    q->write = w;
    barrier();
    return 1;
}

/* words of the packet, 0 = empty, -1 = damaged (queue emptied) */
static int queue_get(unsigned char* base, unsigned int which, unsigned int* p, unsigned int room, void (*barrier)(void))
{
    qhdr_t* q = &((qtable_t*)base)->q[which];
    volatile unsigned int* d = queue_data(base, which);
    unsigned int r = q->read, w = q->write, n, i;
    if (r >= Q_WORDS || w >= Q_WORDS) { q->read = w < Q_WORDS ? w : 0; return -1; }
    if (r == w) { q->rx_req = which == Q_MESSAGE; barrier(); return q->write == w ? 0 : queue_get(base, which, p, room, barrier); }
    barrier();
    n = d[r] / 4u;
    if (!n || (d[r] & 3u) || n > room || n > (w > r ? w - r : Q_WORDS - (r - w))) { q->read = w; barrier(); return -1; }
    for (i = 0; i < n; ++i) { p[i] = d[r]; if (++r == Q_WORDS) r = 0; }
    q->rx_req = which == Q_MESSAGE;
    barrier();
    q->read = r;
    barrier();
    return (int)n;
}

/* One command = header, one packet, its data. Returns whole length in bytes, 0 = does not fit */
static unsigned int packet_build(unsigned int* out, unsigned int room, unsigned int session, unsigned int number, const vid_item_t* it, const void* data)
{
    hfi_header_t* h = (hfi_header_t*)out;
    vid_packet_t* k = (vid_packet_t*)(h + 1);
    unsigned int n = sizeof(*h) + sizeof(*k) + it->size, i;
    if (it->size > room || n > room || (it->size & 3u)) return 0;
    for (i = 0; i < (sizeof(*h) + sizeof(*k)) / 4u; ++i) out[i] = 0;
    h->size = n; h->session = session; h->id = number; h->packets = 1;
    k->size = sizeof(*k) + it->size; k->type = it->type; k->flags = it->flags; k->payload_info = it->payload_info; k->port = it->port; k->id = number;
    for (i = 0; i < it->size / 4u; ++i) ((unsigned int*)(k + 1))[i] = ((const unsigned int*)data)[i];
    return n;
}

static int command_allowed(const vid_item_t* it)
{
    if (it->flags & ~15u || it->port > 2u || it->payload_info > 0x10u || it->size > PACKET_MAX - 64u || (it->size & 3u)) return 0;
    switch (it->type) {
    case CMD_START: case CMD_STOP: case CMD_DRAIN: case CMD_RESUME: case CMD_SUBSCRIBE_MODE: case CMD_PAUSE: return 1;
    case CMD_BUFFER: return it->size == sizeof(hfi_buffer_t);
    default: return it->type >= PROP_CODEC && it->type <= PROP_LAST && it->type != PROP_SECURE; /* below: settings of the whole unit */
    }
}

/* does the used part lie inside the buffer? */
static int buffer_fits(const hfi_buffer_t* b, unsigned int size)
{
    return b->offset <= size && b->size <= size - b->offset && b->data_offset <= b->size && b->data_size <= b->size - b->data_offset;
}

/* next packet inside a message from the unit, NULL = end or damaged */
static const vid_packet_t* packet_next(const unsigned int* msg, unsigned int words, const vid_packet_t* last, unsigned int* index)
{
    const hfi_header_t* h = (const hfi_header_t*)msg;
    unsigned int at, bytes = words * 4u;
    const vid_packet_t* k;
    if (bytes < sizeof(*h) || h->size > bytes || h->size < sizeof(*h) || *index >= h->packets) return 0;
    at = last ? (unsigned int)((const unsigned char*)last - (const unsigned char*)msg) + last->size : (unsigned int)sizeof(*h);
    if (at > h->size || h->size - at < sizeof(*k)) return 0;
    k = (const vid_packet_t*)((const unsigned char*)msg + at);
    if (k->size < sizeof(*k) || (k->size & 3u) || k->size > h->size - at) return 0;
    ++*index;
    return k;
}