/* f6sns - the parts without Windows calls: the sensor hub's messages (Qualcomm "sensor client", service 400) and the reports of the sensors:
 * motion, gyroscope, magnetometer, orientation, light, proximity.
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
#define MSG_CHANGE 514u             /* deliver only when something changes, no speed */
#define MSG_STOP 10u
#define EV_FOUND 768u
#define EV_CAL 1022u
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

/* 32 bit float * mul (up to 1000000), rounded; without floating point. Too large or no number: 0x7FFFFFFF */
#define NO_NUMBER 0x7FFFFFFF
static int fixed(u32 f, u32 mul)
{
    int e = (int)(f >> 23 & 255) - 150;
    u64 m = (u64)(f & 0x7FFFFF | 0x800000) * mul;
    if ((f >> 23 & 255) == 0) return 0;
    if (e > -4) return NO_NUMBER;                                                        /* above about 1000000 */
    m = e < -50 ? 0 : (m + (1ULL << (-e - 1))) >> -e;
    if (m >= NO_NUMBER) return NO_NUMBER;
    return f >> 31 ? -(int)m : (int)m;
}
static int milli(u32 f) { return fixed(f, 1000); }

typedef struct {
    int found;                       /* an answer to MSG_FIND came: number of sensors */
    suid_t suid;                     /* the first of them */
    u32 samples;                     /* EV_DATA in this message */
    int v[3];                        /* the newest, thousandths of m/s2 */
    u32 unsure;                      /* values the hub itself calls not reliable: the first ones after each change of speed, up to 3 times too large */
    u32 refused;                     /* error number of the hub */
    suid_t from;                     /* who sent this message */
    u32 any, n, raw[4], mark;        /* like samples, but also the not reliable ones: how many numbers, the numbers (32 bit floats), the hub's mark (0 not reliable ... 3 good) */
    u32 cal, cal_mark, bias[3], mat[9], mat_n;   /* EV_CAL: offset, matrix (if mat_n is 9), mark */
} news_t;
static void take_event(const u8* p, u32 n, news_t* w)
{
    const u8* end = p + n;
    const u8* data = 0;
    u32 id = 0, len = 0, k = 0, i, mark = 3;
    u32 v[4] = { 0 };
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
        int m[3];
        while (pb_next(&p, end, &f)) if (f.no == 2 && f.kind == 0) mark = (u32)f.v; else if (f.no == 1) {
            if (f.kind == 5 && k < 4) v[k++] = (u32)f.v;
            if (f.kind == 2) for (i = 0; i + 4 <= f.n && k < 4; i += 4) v[k++] = rd32(f.p + i);
        }
        for (i = 0; i < 3; i++) m[i] = milli(v[i]);
        if (k >= 3) { w->any++; w->n = k; w->mark = mark; for (i = 0; i < 4; i++) w->raw[i] = v[i]; }
        if (!mark) w->unsure++;
        else if (k >= 3 && m[0] != NO_NUMBER && m[1] != NO_NUMBER && m[2] != NO_NUMBER) { w->samples++; for (i = 0; i < 3; i++) w->v[i] = m[i]; }
    }
    if (id == EV_CAL) {
        u32 b = 0, c = 0, bias[3] = { 0 }, mat[9] = { 0 };
        mark = 0;
        while (pb_next(&p, end, &f)) {
            if (f.no == 4 && f.kind == 0) mark = (u32)f.v;
            if (f.no == 1 && f.kind == 5 && b < 3) bias[b++] = (u32)f.v;
            if (f.no == 1 && f.kind == 2) for (i = 0; i + 4 <= f.n && b < 3; i += 4) bias[b++] = rd32(f.p + i);
            if (f.no == 3 && f.kind == 5 && c < 9) mat[c++] = (u32)f.v;
            if (f.no == 3 && f.kind == 2) for (i = 0; i + 4 <= f.n && c < 9; i += 4) mat[c++] = rd32(f.p + i);
        }
        if (b == 3) { w->cal++; w->cal_mark = mark; for (i = 0; i < 3; i++) w->bias[i] = bias[i]; for (i = 0; i < 9; i++) w->mat[i] = mat[i]; w->mat_n = c; }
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
            while (pb_next(&q, end, &f)) {
                if (f.no == 1 && f.kind == 2) { const u8* s = f.p; const u8* se = f.p + f.n; field_t g; while (pb_next(&s, se, &g)) { if (g.no == 1) w->from.lo = g.v; else if (g.no == 2) w->from.hi = g.v; } }
                if (f.no == 2 && f.kind == 2) take_event(f.p, f.n, w);
            }
        }
        p += len;
    }
}

/* ------------------------------------------------ the sensors as Windows sees them (HID sensor page) ------------------------------------------------ */
#define REP_ID 1
#define STEP_MS_MIN 10u
#define LIST8(u) 0x0A, (u) & 255, (u) >> 8
#define SELECT(usage, last, bits) 0x0A, (usage) & 255, (usage) >> 8, 0x15, 1, 0x25, (last), 0x75, 8, 0x95, 1, 0xA1, 2
/* selectors count from 1, as Windows' sensor driver wants it */
#define HEAD(usage) 0x05, 0x20, INNER(usage)
#define INNER(usage) \
    0x09, (usage), 0xA1, 0x00, 0x85, REP_ID, 0x05, 0x20, \
    SELECT(0x0309, 3, 8), LIST8(0x0830), LIST8(0x0831), LIST8(0x0832), 0xB1, 0x00, 0xC0, \
    SELECT(0x0316, 6, 8), LIST8(0x0840), LIST8(0x0841), LIST8(0x0842), LIST8(0x0843), LIST8(0x0844), LIST8(0x0845), 0xB1, 0x00, 0xC0, \
    SELECT(0x0319, 6, 8), LIST8(0x0850), LIST8(0x0851), LIST8(0x0852), LIST8(0x0853), LIST8(0x0854), LIST8(0x0855), 0xB1, 0x00, 0xC0, \
    SELECT(0x0201, 7, 8), LIST8(0x0800), LIST8(0x0801), LIST8(0x0802), LIST8(0x0803), LIST8(0x0804), LIST8(0x0805), LIST8(0x0806), 0xB1, 0x00, 0xC0, \
    0x0A, 0x0E, 0x03, 0x15, 0, 0x27, 0xFF, 0xFF, 0xFF, 0x7F, 0x75, 32, 0x95, 1, 0x55, 0, 0xB1, 0x02, \
    0x0A, 0x04, 0x03, 0x15, 0, 0x27, 0xFF, 0xFF, 0xFF, 0x7F, 0x75, 32, 0x95, 1, 0x55, 0, 0xB1, 0x02
    /* above: what it is; built in / attached / external; which reports; power; state; time between reports, ms; the shortest possible */
/* smallest change, largest and smallest value of a data field; the exponents are 4 bits wide, 0x0D = 0.001 */
#define LIMITS(field, e_change, e_range) \
    0x0A, (field) & 255, 0x10 | (field) >> 8, 0x15, 0, 0x27, 0xFF, 0xFF, 0, 0, 0x75, 16, 0x95, 1, 0x55, (e_change), 0xB1, 0x02, \
    0x0A, (field) & 255, 0x20 | (field) >> 8, 0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 16, 0x95, 1, 0x55, (e_range), 0xB1, 0x02, \
    0x0A, (field) & 255, 0x30 | (field) >> 8, 0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 16, 0x95, 1, 0x55, (e_range), 0xB1, 0x02
#define STATE_EVENT \
    SELECT(0x0201, 7, 8), LIST8(0x0800), LIST8(0x0801), LIST8(0x0802), LIST8(0x0803), LIST8(0x0804), LIST8(0x0805), LIST8(0x0806), 0x81, 0x00, 0xC0, \
    SELECT(0x0202, 6, 8), LIST8(0x0810), LIST8(0x0811), LIST8(0x0812), LIST8(0x0813), LIST8(0x0814), LIST8(0x0815), 0x81, 0x00, 0xC0
#define ACCURACY SELECT(0x0488, 3, 8), LIST8(0x08E0), LIST8(0x08E1), LIST8(0x08E2), 0x81, 0x00, 0xC0
#define FIELD(u) 0x0A, (u) & 255, (u) >> 8, 0x81, 0x02
static const u8 g_desc[] = { HEAD(0x73), LIMITS(0x0452, 0x0D, 0x0D), STATE_EVENT,
    0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 16, 0x95, 1, 0x55, 0x0D, FIELD(0x0453), FIELD(0x0454), FIELD(0x0455), 0xC0 };                                  /* 0.001 g */
static const u8 g_desc_gyro[] = { HEAD(0x76), LIMITS(0x0456, 0x0D, 0), STATE_EVENT,
    0x17, 0x01, 0, 0, 0x80, 0x27, 0xFF, 0xFF, 0xFF, 0x7F, 0x75, 32, 0x95, 1, 0x55, 0x0D, FIELD(0x0457), FIELD(0x0458), FIELD(0x0459), 0xC0 };               /* 0.001 degrees per second */
/* Windows' driver takes 0xC2 (magnetometer) only inside a collection of sensors (0x01); as 0x83 (compass) it would be a type that today's programs no longer look for */
static const u8 g_desc_mag[] = { 0x05, 0x20, 0x09, 0x01, 0xA1, 0x01, INNER(0xC2), LIMITS(0x0484, 0, 0), STATE_EVENT,
    0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 16, 0x95, 1, 0x55, 0, FIELD(0x0485), FIELD(0x0486), FIELD(0x0487), ACCURACY, 0xC0, 0xC0 };                     /* milligauss */
static const u8 g_desc_rot[] = { HEAD(0x8A), LIMITS(0x0483, 0x0C, 0), STATE_EVENT,
    0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 16, 0x95, 4, 0x55, 0x0C, FIELD(0x0483), ACCURACY, 0xC0 };                                                      /* x y z w, 0.0001 */
/* light: 0.01 lux. Its smallest change is a part of the last value (0.01 %), its largest value counts in tens of lux */
static const u8 g_desc_light[] = { HEAD(0x41),
    0x0A, 0xD1, 0xE4, 0x15, 0, 0x27, 0xFF, 0xFF, 0, 0, 0x75, 16, 0x95, 1, 0x55, 0x0E, 0xB1, 0x02, 0x0A, 0xD1, 0x24, 0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 16, 0x95, 1, 0x55, 1, 0xB1, 0x02,
    0x0A, 0xD1, 0x34, 0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 16, 0x95, 1, 0x55, 1, 0xB1, 0x02, STATE_EVENT,
    0x15, 0, 0x27, 0xFF, 0xFF, 0xFF, 0x7F, 0x75, 32, 0x95, 1, 0x55, 0x0E, FIELD(0x04D1), 0xC0 };
/* proximity: is something there (04B1, Windows' "ProximityDetection"), and centimetres (04B2). 04B3, "out of range", is not used by Windows' sensor driver */
static const u8 g_desc_prox[] = { HEAD(0x12), LIMITS(0x04B2, 0x0E, 0x0E), STATE_EVENT,
    0x15, 0, 0x27, 0xFF, 0xFF, 0, 0, 0x75, 16, 0x95, 1, 0x55, 0x0E, FIELD(0x04B2), 0x15, 0, 0x25, 1, 0x75, 8, 0x95, 1, 0x55, 0, FIELD(0x04B1), 0xC0 };
#pragma pack(push, 1)
typedef struct { u8 id, connection, reporting, power, state; u32 step_ms, step_min; u16 change; short top, bottom; } feature_t;
typedef struct { u8 id, state, event; short x, y, z; } report_t;
typedef struct { u8 id, state, event; int x, y, z; } gyro_t;
typedef struct { u8 id, state, event; short x, y, z; u8 accuracy; } mag_t;
typedef struct { u8 id, state, event; short q[4]; u8 accuracy; } rot_t;
typedef struct { u8 id, state, event; u32 centilux; } light_t;
typedef struct { u8 id, state, event; u16 cm; u8 there; } prox_t;
typedef union { u8 b[16]; report_t acc; gyro_t gyro; mag_t mag; rot_t rot; light_t light; prox_t prox; } any_t;
#pragma pack(pop)
#define STATE_READY 2
#define STATE_NO_DATA 4
#define EVENT_DATA 4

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

/* ------------------------------------------------ the other sensors ------------------------------------------------ */
enum { K_ACC, K_GYRO, K_MAG, K_ROT, K_LIGHT, K_PROX, KINDS };
#define SOURCES 2u
#define PROX_FAR 5                    /* centimetres, the same two distances that Android gives to its programs: 0 and 5 */
typedef struct { const char* name; int change; } source_t;                                 /* change = 1: tells its offset, only when that changes */
typedef struct { const char* name; const u8* desc; u16 desc_n, size; feature_t first; u32 n; source_t src[SOURCES]; } kind_t;
/* the first source is the sensor itself. As in Android: gyroscope and magnetometer minus the offset that the hub works out while the phone is in use; the orientation is the hub's own "rotation
 * vector" (all three together). Windows makes its compass and inclinometer from the orientation */
static const kind_t g_kind[KINDS] = {
    { "motion",      g_desc,      sizeof(g_desc),      sizeof(report_t), { REP_ID, 1, 1, 5, STATE_READY, 100, STEP_MS_MIN, 20, 16000, -16000 }, 1, { { "accel", 0 } } },
    { "gyroscope",   g_desc_gyro, sizeof(g_desc_gyro), sizeof(gyro_t),   { REP_ID, 1, 1, 5, STATE_READY, 100, STEP_MS_MIN, 500, 2000, -2000 },  2, { { "gyro", 0 }, { "gyro_cal", 1 } } },
    { "magnetometer", g_desc_mag,  sizeof(g_desc_mag),  sizeof(mag_t),    { REP_ID, 1, 1, 5, STATE_READY, 100, STEP_MS_MIN, 10, 30000, -30000 }, 2, { { "mag", 0 }, { "mag_cal", 1 } } },
    { "orientation", g_desc_rot,  sizeof(g_desc_rot),  sizeof(rot_t),    { REP_ID, 1, 1, 5, STATE_READY, 100, STEP_MS_MIN, 50, 1, -1 },         1, { { "rotv", 0 } } },
    /* the hub sends its raw light values (visible, infrared) one after the other only while both of its light sensors are asked on the same connection. f6light.exe makes lux out of them */
    { "light",       g_desc_light, sizeof(g_desc_light), sizeof(light_t), { REP_ID, 1, 1, 5, STATE_READY, 250, 250, 500, 20000, 0 },             2, { { "ambient_light_raw", 1 }, { "ambient_light", 1 } } },
    /* not from the hub: the sound driver f6snd finds out with ultrasound whether something is close to the upper edge */
    { "proximity",   g_desc_prox, sizeof(g_desc_prox), sizeof(prox_t),   { REP_ID, 1, 1, 5, STATE_READY, 100, 100, 1, PROX_FAR, 0 },                0, { { "", 1 } } },
};
typedef struct { int bias[3], mat[9]; u32 has_mat, mark; } keep_t;                           /* bias: gyroscope 0.000001 rad/s, magnetometer 0.0001 uT; mat 0.000001 */

static u32 rate_for(u32 kind, const feature_t* f) { u32 s = step_of(f); return kind == K_MAG ? (s >= 50 ? 20 : s >= 20 ? 50 : 100) : rate_of(f); }
static short to_short(long long v) { return (short)(v > 32767 ? 32767 : v < -32767 ? -32767 : v); }
static long long div_near(long long a, long long b) { return (a + (a < 0 ? -b / 2 : b / 2)) / b; }
/* the hub's rotation x y z w (phone -> east, north, up), 0.0001. 0 = damaged */
static int quat(const news_t* w, int* q)
{
    long long s = 0;
    u32 i;
    if (w->n < 4) return 0;
    for (i = 0; i < 4; i++) { q[i] = fixed(w->raw[i], 10000); if (q[i] > 10100 || q[i] < -10100) return 0; s += (long long)q[i] * q[i]; }
    return s > 98000000 && s < 102000000;
}
static u8 accuracy_of(u32 mark) { return (u8)(mark >= 3 ? 3 : mark == 2 ? 2 : 1); }
static void empty_report(u32 kind, any_t* r)
{
    u32 i;
    for (i = 0; i < sizeof(*r); i++) r->b[i] = 0;
    r->b[0] = REP_ID; r->b[1] = STATE_NO_DATA; r->b[2] = 1;
    if (kind == K_MAG) r->mag.accuracy = 1;
    if (kind == K_ROT) { r->rot.accuracy = 1; r->rot.q[3] = 10000; }
}
/* takes in what source src said. 1 = r is a new report */
static int sense(u32 kind, u32 src, const news_t* w, keep_t* k, any_t* r)
{
    int q[4], v[3];
    u32 i, j;
    if (kind == K_LIGHT || kind == K_PROX) return 0;                                                            /* light_take() */
    if (g_kind[kind].src[src].change) {
        u32 unit = kind == K_GYRO ? 1000000u : 10000u;
        if (!w->cal) return 0;
        for (i = 0; i < 3; i++) if ((v[i] = fixed(w->bias[i], unit)) == NO_NUMBER) return 0;
        for (i = 0; i < 3; i++) k->bias[i] = v[i];
        k->has_mat = w->mat_n == 9; k->mark = w->cal_mark;
        for (i = 0; i < 9; i++) if ((k->mat[i] = fixed(w->mat[i], 1000000)) == NO_NUMBER) k->has_mat = 0;
        return 0;
    }
    if (kind == K_ACC) { if (!w->samples) return 0; empty_report(kind, r); report_fill(&r->acc, w->v, EVENT_DATA); return 1; }
    if (!w->any) return 0;
    empty_report(kind, r); r->b[1] = STATE_READY; r->b[2] = EVENT_DATA;
    if (kind == K_ROT) {
        if (!quat(w, q)) return 0;
        for (i = 0; i < 4; i++) r->rot.q[i] = (short)q[i];
        r->rot.accuracy = accuracy_of(w->mark);
        return 1;
    }
    for (i = 0; i < 3; i++) if ((v[i] = fixed(w->raw[i], kind == K_GYRO ? 1000000u : 10000u)) == NO_NUMBER) return 0;
    for (i = 0; i < 3; i++) v[i] -= k->bias[i];
    if (kind == K_GYRO) {
        if (!w->mark) return 0;                                                             /* the first ones after each change of speed */
        r->gyro.x = (int)div_near(v[0] * 5729578LL, 100000000); r->gyro.y = (int)div_near(v[1] * 5729578LL, 100000000); r->gyro.z = (int)div_near(v[2] * 5729578LL, 100000000);
        return 1;
    }
    if (k->has_mat) {
        long long m[3] = { 0 };
        for (i = 0; i < 3; i++) for (j = 0; j < 3; j++) m[i] += (long long)k->mat[3 * i + j] * v[j];
        for (i = 0; i < 3; i++) v[i] = (int)div_near(m[i], 1000000);
    }
    r->mag.x = to_short(div_near(v[0], 1000)); r->mag.y = to_short(div_near(v[1], 1000)); r->mag.z = to_short(div_near(v[2], 1000));       /* 1 uT = 10 milligauss */
    r->mag.accuracy = accuracy_of(k->mark);
    return 1;
}
/* 32 bit float without floating point, as a whole number of at least 0. Moved: is a more than 1/32 away from b? */
static u32 whole(u32 f) { int v = f >> 31 ? 0 : fixed(f, 1); return v == NO_NUMBER ? 0x7FFFFFF : (u32)v; }
static int light_moved(u32 a, u32 b) { u32 x = whole(a), y = whole(b), d = x > y ? x - y : y - x; return d > 20 + (y >> 5); }
/* the raw light in this message. 0 = none: the very first one is -1 */
static int light_take(u32 src, const news_t* w, u32* v)
{
    if (src != 0 || !w->any || w->raw[0] >> 31 || w->raw[1] >> 31) return 0;
    v[0] = w->raw[0]; v[1] = w->raw[1];
    return 1;
}
static void light_report(any_t* r, u32 centilux) { empty_report(K_LIGHT, r); r->light.state = STATE_READY; r->light.event = EVENT_DATA; r->light.centilux = centilux > 20000000u ? 20000000u : centilux; }
/* 1 = near, 2 = far, anything else: not known */
static void prox_report(any_t* r, u32 v)
{
    empty_report(K_PROX, r);
    r->prox.cm = (u16)(v == 1 ? 0 : PROX_FAR); r->prox.there = v == 1;
    if (v == 1 || v == 2) { r->prox.state = STATE_READY; r->prox.event = EVENT_DATA; }
}
static int apart(long long a, long long b, u32 change) { return a - b >= (long long)change || b - a >= (long long)change; }
/* is a far enough from the last report b for what Windows wants? */
static int news_enough(u32 kind, const any_t* a, const any_t* b, u32 change)
{
    u32 i;
    if (a->b[1] != b->b[1]) return 1;
    if (kind == K_LIGHT) { u32 x = a->light.centilux, y = b->light.centilux; return (u64)(x > y ? x - y : y - x) * 10000 >= (u64)y * change && x != y; }
    if (kind == K_PROX) return a->prox.cm != b->prox.cm;
    if (kind == K_ACC) return far_enough(&a->acc, &b->acc, change);
    if (kind == K_GYRO) return apart(a->gyro.x, b->gyro.x, change) || apart(a->gyro.y, b->gyro.y, change) || apart(a->gyro.z, b->gyro.z, change);
    if (kind == K_ROT) { for (i = 0; i < 4; i++) if (apart(a->rot.q[i], b->rot.q[i], change)) return 1; return a->rot.accuracy != b->rot.accuracy; }
    return a->mag.accuracy != b->mag.accuracy || apart(a->mag.x, b->mag.x, change) || apart(a->mag.y, b->mag.y, change) || apart(a->mag.z, b->mag.z, change);
}
