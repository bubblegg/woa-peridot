/* f6sns - the parts without Windows calls: the sensor hub's messages (Qualcomm "sensor client", service 400) and the reports of the motion sensor.
 * Tested on the PC with test\test.c. */
#pragma once
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;

/* ------------------------------------------------ messages to the hub ------------------------------------------------ */
typedef struct { u64 lo, hi; } suid_t;
#define SUID_LOOKUP 0xABABABABABABABABULL
#define MSG_FIND 512u
#define MSG_RATE 513u
#define MSG_STOP 10u
#define EV_FOUND 768u
#define EV_DATA 1025u

static u16 rd16(const u8* p) { return (u16)(p[0] | p[1] << 8); }
static u32 rd32(const u8* p) { return rd16(p) | (u32)rd16(p + 2) << 16; }
static u64 rd64(const u8* p) { return rd32(p) | (u64)rd32(p + 4) << 32; }
static u32 put(u8* to, u64 v, u32 n) { u32 i; for (i = 0; i < n; i++) to[i] = (u8)(v >> (8 * i)); return n; }

/* one request. All lengths here stay below 128, so each takes one byte. 0 = does not fit */
static u32 msg_make(u8* b, u32 max, u16 tx, const suid_t* s, u32 id, const u8* pay, u32 pay_n)
{
    u32 n = 12, req = pay ? pay_n + 2 : 0, all = 20 + 5 + 6 + 2 + req, i;
    if (pay_n > 60 || max < n + all) return 0;
    b[0] = 0; put(b + 1, tx, 2); put(b + 3, 0x20, 2); put(b + 5, 5 + all, 2);           /* request 0x20 */
    b[7] = 1; put(b + 8, all + 2, 2); put(b + 10, all, 2);
    b[n++] = 0x0A; b[n++] = 18; b[n++] = 0x09; n += put(b + n, s->lo, 8); b[n++] = 0x11; n += put(b + n, s->hi, 8);
    b[n++] = 0x15; n += put(b + n, id, 4);
    b[n++] = 0x1A; b[n++] = 4; b[n++] = 0x08; b[n++] = 1; b[n++] = 0x10; b[n++] = 0;    /* asked by the main processor, deliver at once */
    b[n++] = 0x22; b[n++] = (u8)req;
    if (pay) { b[n++] = 0x12; b[n++] = (u8)pay_n; for (i = 0; i < pay_n; i++) b[n++] = pay[i]; }
    return n;
}
static u32 pay_find(u8* b, const char* name) { u32 n = 0; while (name[n] && n < 40) { b[2 + n] = (u8)name[n]; n++; } b[0] = 0x0A; b[1] = (u8)n; b[2 + n] = 0x10; b[3 + n] = 0; return n + 4; }
static u32 pay_rate(u8* b, u32 hz)
{
    u32 e = 0;                                                                           /* whole number -> 32 bit float */
    if (!hz || hz > 1000) hz = 30;
    while (hz >> (e + 1)) e++;
    b[0] = 0x0D;
    return 1 + put(b + 1, (u64)((127 + e) << 23 | (hz << (23 - e) & 0x7FFFFF)), 4);
}

/* protobuf: next field; 0 = end or damaged */
typedef struct { u32 no, kind, n; u64 v; const u8* p; } field_t;
static int pb_var(const u8** p, const u8* end, u64* v)
{
    u32 s;
    *v = 0;
    for (s = 0; s < 64 && *p < end; s += 7) { u8 x = *(*p)++; *v |= (u64)(x & 127) << s; if (x < 128) return 1; }
    return 0;
}
static int pb_next(const u8** p, const u8* end, field_t* f)
{
    u64 k;
    if (*p >= end || !pb_var(p, end, &k)) return 0;
    f->no = (u32)(k >> 3); f->kind = (u32)(k & 7); f->p = 0; f->n = 0; f->v = 0;
    if (f->kind == 0) return pb_var(p, end, &f->v);
    if (f->kind == 1) { if (end - *p < 8) return 0; f->v = rd64(*p); *p += 8; return 1; }
    if (f->kind == 5) { if (end - *p < 4) return 0; f->v = rd32(*p); *p += 4; return 1; }
    if (f->kind != 2 || !pb_var(p, end, &k) || k > (u64)(end - *p)) return 0;
    f->p = *p; f->n = (u32)k; *p += k;
    return 1;
}

/* 32 bit float * 1000, rounded; without floating point. Too large or no number: 0x7FFFFFFF */
#define NO_NUMBER 0x7FFFFFFF
static int milli(u32 f)
{
    int e = (int)(f >> 23 & 255) - 150;
    u64 m = (u64)(f & 0x7FFFFF | 0x800000) * 1000;
    if ((f >> 23 & 255) == 0) return 0;
    if (e > -4) return NO_NUMBER;                                                        /* above about 1000000 */
    m = e < -40 ? 0 : (m + (1ULL << (-e - 1))) >> -e;
    return f >> 31 ? -(int)m : (int)m;
}

typedef struct {
    int found;                       /* an answer to MSG_FIND came: number of sensors */
    suid_t suid;                     /* the first of them */
    u32 samples;                     /* EV_DATA in this message */
    int v[3];                        /* the newest, thousandths of m/s2 */
    u32 unsure;                      /* values the hub itself calls not reliable: the first ones after each change of speed, up to 3 times too large */
    u32 refused;                     /* error number of the hub */
} news_t;
static void take_event(const u8* p, u32 n, news_t* w)
{
    const u8* end = p + n;
    const u8* data = 0;
    u32 id = 0, len = 0, k = 0, i, mark = 3;
    int v[3] = { 0 };
    field_t f;
    while (pb_next(&p, end, &f)) { if (f.no == 1) id = (u32)f.v; else if (f.no == 3 && f.kind == 2) { data = f.p; len = f.n; } }
    if (!data) return;
    p = data; end = data + len;
    if (id == EV_FOUND) {
        int c = 0;
        while (pb_next(&p, end, &f)) if (f.no == 2 && f.kind == 2) {
            const u8* q = f.p; const u8* qe = f.p + f.n; field_t g; suid_t s = { 0 };
            while (pb_next(&q, qe, &g)) { if (g.no == 1) s.lo = g.v; else if (g.no == 2) s.hi = g.v; }
            if (!c++) w->suid = s;
        }
        w->found = c;
    }
    if (id == EV_DATA) {
        while (pb_next(&p, end, &f)) if (f.no == 2 && f.kind == 0) mark = (u32)f.v; else if (f.no == 1) {
            if (f.kind == 5 && k < 3) v[k++] = milli((u32)f.v);
            if (f.kind == 2) for (i = 0; i + 4 <= f.n && k < 3; i += 4) v[k++] = milli(rd32(f.p + i));
        }
        if (!mark) w->unsure++;
        else if (k == 3 && v[0] != NO_NUMBER && v[1] != NO_NUMBER && v[2] != NO_NUMBER) { w->samples++; for (i = 0; i < 3; i++) w->v[i] = v[i]; }
    }
}
/* one message of the hub: what is new in it. found starts as -1 */
static void msg_read(const u8* a, u32 n, news_t* w)
{
    u32 p = 7, msg;
    if (n < 7) return;
    msg = rd16(a + 3);
    while (p + 3 <= n) {
        u32 t = a[p], len = rd16(a + p + 1);
        p += 3;
        if (len > n - p) return;
        if (a[0] == 2 && t == 2 && len >= 4 && rd16(a + p)) w->refused = rd16(a + p + 2);
        if (a[0] == 2 && t == 0x11 && len >= 4 && rd32(a + p)) w->refused = 0x10000 | rd16(a + p);
        if (a[0] == 4 && t == 2 && (msg == 0x21 || msg == 0x22) && len >= 4) {
            u32 skip = msg == 0x22 && rd16(a + p) != len - 2 ? 4 : 2;
            const u8* q = a + p + skip; const u8* end = a + p + len; field_t f;
            while (pb_next(&q, end, &f)) if (f.no == 2 && f.kind == 2) take_event(f.p, f.n, w);
        }
        p += len;
    }
}

/* ------------------------------------------------ the sensor as Windows sees it (HID sensor page, 3D accelerometer) ------------------------------------------------ */
#define REP_ID 1
#define STEP_MS_MIN 10u
#define LIST8(u) 0x0A, (u) & 255, (u) >> 8
#define SELECT(usage, last, bits) 0x0A, (usage) & 255, (usage) >> 8, 0x15, 1, 0x25, (last), 0x75, 8, 0x95, 1, 0xA1, 2
/* selectors count from 1, as Windows' sensor driver wants it */
static const u8 g_desc[] = {
    0x05, 0x20, 0x09, 0x73, 0xA1, 0x00, 0x85, REP_ID, 0x05, 0x20,
    /* settings */
    SELECT(0x0309, 3, 8), LIST8(0x0830), LIST8(0x0831), LIST8(0x0832), 0xB1, 0x00, 0xC0,                                                                   /* built in / attached / external */
    SELECT(0x0316, 6, 8), LIST8(0x0840), LIST8(0x0841), LIST8(0x0842), LIST8(0x0843), LIST8(0x0844), LIST8(0x0845), 0xB1, 0x00, 0xC0,                       /* which reports */
    SELECT(0x0319, 6, 8), LIST8(0x0850), LIST8(0x0851), LIST8(0x0852), LIST8(0x0853), LIST8(0x0854), LIST8(0x0855), 0xB1, 0x00, 0xC0,                       /* power */
    SELECT(0x0201, 7, 8), LIST8(0x0800), LIST8(0x0801), LIST8(0x0802), LIST8(0x0803), LIST8(0x0804), LIST8(0x0805), LIST8(0x0806), 0xB1, 0x00, 0xC0,        /* state */
    0x0A, 0x0E, 0x03, 0x15, 0, 0x27, 0xFF, 0xFF, 0xFF, 0x7F, 0x75, 32, 0x95, 1, 0x55, 0, 0xB1, 0x02,                                                       /* time between reports, ms */
    0x0A, 0x04, 0x03, 0x15, 0, 0x27, 0xFF, 0xFF, 0xFF, 0x7F, 0x75, 32, 0x95, 1, 0x55, 0, 0xB1, 0x02,                                                       /* the shortest possible */
    0x0A, 0x52, 0x14, 0x15, 0, 0x27, 0xFF, 0xFF, 0, 0, 0x75, 16, 0x95, 1, 0x55, 0x0D, 0xB1, 0x02,                                                          /* smallest change, 0.001 g */
    0x0A, 0x52, 0x24, 0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 16, 0x95, 1, 0x55, 0x0D, 0xB1, 0x02,                                                       /* largest value */
    0x0A, 0x52, 0x34, 0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 16, 0x95, 1, 0x55, 0x0D, 0xB1, 0x02,                                                       /* smallest value */
    /* report */
    SELECT(0x0201, 7, 8), LIST8(0x0800), LIST8(0x0801), LIST8(0x0802), LIST8(0x0803), LIST8(0x0804), LIST8(0x0805), LIST8(0x0806), 0x81, 0x00, 0xC0,
    SELECT(0x0202, 6, 8), LIST8(0x0810), LIST8(0x0811), LIST8(0x0812), LIST8(0x0813), LIST8(0x0814), LIST8(0x0815), 0x81, 0x00, 0xC0,
    0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 16, 0x95, 1, 0x55, 0x0D,
    0x0A, 0x53, 0x04, 0x81, 0x02, 0x0A, 0x54, 0x04, 0x81, 0x02, 0x0A, 0x55, 0x04, 0x81, 0x02,
    0xC0
};
#pragma pack(push, 1)
typedef struct { u8 id, connection, reporting, power, state; u32 step_ms, step_min; u16 change; short top, bottom; } feature_t;
typedef struct { u8 id, state, event; short x, y, z; } report_t;
#pragma pack(pop)
#define STATE_READY 2
#define STATE_NO_DATA 4
#define EVENT_DATA 4
static const feature_t g_first = { REP_ID, 1, 1, 5, STATE_READY, 100, STEP_MS_MIN, 20, 16000, -16000 };

/* does Windows want values now? */
static int wanted(const feature_t* f) { return (f->reporting == 2 || f->reporting == 3 || f->reporting == 5 || f->reporting == 6) && f->power >= 1 && f->power <= 3; }
static u32 step_of(const feature_t* f) { return f->step_ms < STEP_MS_MIN ? (f->step_ms ? STEP_MS_MIN : 100) : f->step_ms > 1000 ? 1000 : f->step_ms; }
/* the speeds the hub really has; below 30 it delivers 30 */
static u32 rate_of(const feature_t* f) { u32 s = step_of(f); return s >= 33 ? 30 : s >= 16 ? 60 : 120; }
/* what Windows may change; the rest stays */
static void feature_set(feature_t* f, const feature_t* n)
{
    if (n->reporting >= 1 && n->reporting <= 6) f->reporting = n->reporting;
    if (n->power >= 1 && n->power <= 6) f->power = n->power;
    f->step_ms = n->step_ms; f->step_ms = step_of(f); f->change = n->change;
}
/* The hub counts as Android does: portrait, x right, y up, z out of the glass, thousandths of m/s2, lying on the table z = +9.81.
 * Windows has the same axes but the opposite sign: lying on the table z = -1 g. */
static short to_mg(int v)
{
    long long g = -(long long)v * 100000;
    g = (g + (g < 0 ? -490332 : 490332)) / 980665;
    return (short)(g > 32000 ? 32000 : g < -32000 ? -32000 : g);
}
static void report_fill(report_t* r, const int* v, u8 event)
{
    r->id = REP_ID; r->state = v ? STATE_READY : STATE_NO_DATA; r->event = event;
    r->x = v ? to_mg(v[0]) : 0; r->y = v ? to_mg(v[1]) : 0; r->z = v ? to_mg(v[2]) : 0;
}
static int far_enough(const report_t* a, const report_t* b, u32 change)
{
    int x = a->x - b->x, y = a->y - b->y, z = a->z - b->z, c = (int)change;
    return x >= c || -x >= c || y >= c || -y >= c || z >= c || -z >= c;
}