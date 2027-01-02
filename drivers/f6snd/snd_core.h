/* f6snd: the parts without any hardware access, so that they can be tested on the PC as well (drivers\f6snd\test).
 * Messages to the audio processor (AudioReach over GPR, layouts as in Linux sound/soc/qcom/qdsp6), values of the speaker line as proven with
 * f6dev\aud_tone.ps1 and aud_48k.ps1, and the reading of Awinic's tuning file. */
#pragma once

#define MSG_WORDS 512u
#define PORT_APM 1u
#define PORT_PRM 2u
#define PORT_US 0x2001u
#define ID_GRAPH 0x6001u
#define ID_WR 0x6201u
#define ID_DEC 0x6202u
#define ID_MFC 0x6203u
#define ID_TDM 0x6204u
#define ID_LINE 0x6002u              /* the speaker line as a graph of its own: normal sound and ultrasound both end in it */
#define ID_MIX 0x6208u
#define ID_LANE 0x6209u
#define MIX_SOUND 2u                 /* inputs of the mixing point, as Android uses them: left and right, and the ultrasound */
#define MIX_ULTRA 4u
#define ID_REC 0x6011u               /* recording */
#define ID_MIC 0x6212u
#define ID_ENC 0x6213u
#define ID_RD 0x6214u
#define OP_GRAPH_OPEN 0x01001000u
#define OP_GRAPH_PREPARE 0x01001001u
#define OP_GRAPH_START 0x01001002u
#define OP_GRAPH_STOP 0x01001003u
#define OP_GRAPH_CLOSE 0x01001004u
#define OP_SET_CFG 0x01001006u
#define OP_MAP 0x0100100Cu
#define OP_UNMAP 0x0100100Du
#define OP_HW_REQUEST 0x0100100Fu
#define OP_HW_RELEASE 0x01001010u
#define OP_SPF_STATE 0x01001021u
#define OP_WRITE 0x0400100Au
#define RSP_BASIC 0x02001005u
#define RSP_MAP 0x02001001u
#define RSP_HW_REQUEST 0x02001002u
#define RSP_HW_RELEASE 0x02001003u
#define RSP_SPF_STATE 0x02001007u
#define RSP_WRITTEN 0x05001004u
#define OP_READ 0x0400100Bu
#define RSP_READ 0x05001005u
#define CLK_MIC_TX 0x30Cu            /* the clocks of the two microphone blocks inside the audio processor */
#define CLK_MIC_VA 0x307u
#define CLK_LINE 0x208u              /* quinary TDM bit clock, Android logs the same number (520) */

typedef struct { unsigned int n; unsigned int w[MSG_WORDS]; } words_t;

static __inline void put(words_t* m, unsigned int v) { if (m->n < MSG_WORDS) m->w[m->n] = v; m->n++; }

/* head of a message; command = with the 16 byte command header (parameters follow inside the message). msg_end fills in the lengths */
static __inline void msg_begin(words_t* m, unsigned int src, unsigned int dest, unsigned int op, int command)
{
    m->n = 0;
    put(m, 0x60); put(m, 2 | (3 << 8)); put(m, src); put(m, dest); put(m, 0); put(m, op);
    if (command) { put(m, 0); put(m, 0); put(m, 0); put(m, 0); }
}
static __inline int msg_end(words_t* m, unsigned int token, int command)
{
    if (m->n > MSG_WORDS) return 0;
    m->w[0] = 0x60 | ((m->n * 4) << 8);
    m->w[4] = token;
    if (command) m->w[9] = (m->n - 10) * 4;
    return 1;
}
/* one parameter: begin, words, end (fills up to 8 bytes, as Linux does) */
static __inline unsigned int par_begin(words_t* m, unsigned int module, unsigned int id)
{
    put(m, module); put(m, id); put(m, 0); put(m, 0);
    return m->n;
}
static __inline void par_end(words_t* m, unsigned int at)
{
    if ((m->n - at) & 1) put(m, 0);
    if (m->n <= MSG_WORDS) m->w[at - 2] = (m->n - at) * 4;
}
static __inline void par1(words_t* m, unsigned int module, unsigned int id, unsigned int v)
{
    unsigned int at = par_begin(m, module, id);
    put(m, v);
    par_end(m, at);
}

/* A graph out of small lists, each ending with a 0 in front. Container: number, place (1 = general, 4 = at the hardware), stack. Module: container, kind,
 * number, inputs, outputs. Link: from, output, to, input. Modules of one container stand together */
typedef struct { unsigned int id, mode, direction, scenario; } sub_t;
typedef struct { unsigned int id, place, stack; } cont_t;
typedef struct { unsigned int cont, kind, id, in, out; } mod_t;
typedef struct { unsigned int from, out, to, in; } link_t;
static __inline void msg_links(words_t* m, const link_t* k)
{
    unsigned int at = par_begin(m, 1, 0x08001004), i, n;
    for (n = 0; k[n].from; n++) ;
    put(m, n);
    for (i = 0; i < n; i++) { put(m, k[i].from); put(m, k[i].out); put(m, k[i].to); put(m, k[i].in); }
    par_end(m, at);
}
static __inline void msg_open(words_t* m, const sub_t* s, const cont_t* c, const mod_t* d, const link_t* k)
{
    unsigned int at, i, j, n;
    msg_begin(m, PORT_APM, PORT_APM, OP_GRAPH_OPEN, 1);
    at = par_begin(m, 1, 0x08001001);
    put(m, 1); put(m, s->id); put(m, 3);
    put(m, 0x0800100E); put(m, 4); put(m, s->mode);
    put(m, 0x0800100F); put(m, 4); put(m, s->direction);
    put(m, 0x08001010); put(m, 4); put(m, s->scenario);
    par_end(m, at);
    at = par_begin(m, 1, 0x08001000);
    for (n = 0; c[n].id; n++) ;
    put(m, n);
    for (i = 0; i < n; i++) {
        put(m, c[i].id); put(m, 6);
        put(m, 0x08001174); put(m, 4); put(m, 1);
        put(m, 0x080010CB); put(m, 4); put(m, 0xFFFFFFFF);
        put(m, 0x08001011); put(m, 8); put(m, 1); put(m, 0x0B001001);
        put(m, 0x08001012); put(m, 4); put(m, c[i].place);
        put(m, 0x08001013); put(m, 4); put(m, c[i].stack);
        put(m, 0x08001014); put(m, 4); put(m, 2);
    }
    par_end(m, at);
    at = par_begin(m, 1, 0x08001002);
    put(m, n);
    for (i = 0; d[i].cont; i = j) {
        for (j = i; d[j].cont == d[i].cont; j++) ;
        put(m, s->id); put(m, d[i].cont); put(m, j - i);
        for (n = i; n < j; n++) { put(m, d[n].kind); put(m, d[n].id); }
    }
    par_end(m, at);
    for (n = 0; d[n].cont; n++) ;
    at = par_begin(m, 1, 0x08001003);
    put(m, n);
    for (i = 0; i < n; i++) { put(m, d[i].id); put(m, 1); put(m, 0x08001015); put(m, 8); put(m, d[i].in); put(m, d[i].out); }
    par_end(m, at);
    msg_links(m, k);
}
/* the end of it all, as Xiaomi's: mixing point -> speaker line with three channels (left, right, ultrasound). Fast frames (mode 2) */
static __inline void msg_line(words_t* m)
{
    static const sub_t s = { ID_LINE, 2, 2, 0xFFFFFFFF };
    static const cont_t c[] = { { 0x6103, 4, 4096 }, { 0 } };
    static const mod_t d[] = { { 0x6103, 0x07001098, ID_MIX, 2, 1 }, { 0x6103, 0x0700101A, ID_LANE, 1, 1 }, { 0x6103, 0x0700100E, ID_TDM, 1, 0 }, { 0 } };
    static const link_t k[] = { { ID_MIX, 1, ID_LANE, 2 }, { ID_LANE, 1, ID_TDM, 2 }, { 0 } };
    msg_open(m, &s, c, d, k);
}
/* Windows' memory -> PCM -> converter to 96 kHz; two containers of Xiaomi's kind */
static __inline void msg_graph(words_t* m)
{
    static const sub_t s = { ID_GRAPH, 2, 2, 1 };
    static const cont_t c[] = { { 0x6101, 1, 8192 }, { 0x6102, 4, 8192 }, { 0 } };
    static const mod_t d[] = { { 0x6101, 0x07001000, ID_WR, 0, 1 }, { 0x6101, 0x07001005, ID_DEC, 1, 1 }, { 0x6102, 0x07001015, ID_MFC, 1, 1 }, { 0 } };
    static const link_t k[] = { { ID_WR, 1, ID_DEC, 2 }, { ID_DEC, 1, ID_MFC, 2 }, { 0 } };
    msg_open(m, &s, c, d, k);
}
/* microphones -> PCM -> our memory */
static __inline void msg_rec(words_t* m)
{
    static const sub_t s = { ID_REC, 1, 1, 1 };
    static const cont_t c[] = { { 0x6111, 1, 8192 }, { 0x6112, 4, 8192 }, { 0 } };
    static const mod_t d[] = { { 0x6112, 0x07001024, ID_MIC, 0, 1 }, { 0x6111, 0x07001004, ID_ENC, 1, 1 }, { 0x6111, 0x07001001, ID_RD, 1, 0 }, { 0 } };
    static const link_t k[] = { { ID_MIC, 1, ID_ENC, 2 }, { ID_ENC, 1, ID_RD, 2 }, { 0 } };
    msg_open(m, &s, c, d, k);
}
/* one link between two graphs that are both open */
static __inline void msg_join(words_t* m, unsigned int from, unsigned int out, unsigned int to, unsigned int in)
{
    link_t k[2];
    k[0].from = from; k[0].out = out; k[0].to = to; k[0].in = in; k[1].from = 0;
    msg_begin(m, PORT_APM, PORT_APM, OP_GRAPH_OPEN, 1);
    msg_links(m, k);
}
static __inline void msg_par(words_t* m, unsigned int module, unsigned int id, const unsigned int* v, unsigned int n)
{
    unsigned int at, i;
    msg_begin(m, PORT_APM, PORT_APM, OP_SET_CFG, 1);
    at = par_begin(m, module, id);
    for (i = 0; i < n; i++) put(m, v[i]);
    par_end(m, at);
}
/* the line's settings. The first two belong to the mixing point (Fluence_acdb_cal.acdb, label C0000040, three slots): which input goes to which channel */
#define LINE_SETTINGS 7u
static __inline int msg_line_setting(words_t* m, unsigned int which)
{
    static const unsigned int mix[] = { 3, 2, 0, 1, 0, 2, 1, 1, 1, 4, 0, 1, 2 }, out[] = { 1, 1, 0x1F0020, 3, 0x20001, 3 };
    static const unsigned int lay[] = { 3, 0, 0x10001, 7, 0x200004, 0, 1 };      /* VA, primary, clock from inside, data out, slots 0..2 of 4, 32 bit, one bit of delay */
    static const unsigned int fmt[] = { 96000, 32 | (3 << 16), 1 }, one[] = { 1 }, two[] = { 2 }, lane[] = { 0, 0, 4, 0 };   /* without the last one the start is refused */
    switch (which) {
    case 0: msg_par(m, ID_MIX, 0x080011BD, mix, 13); return 1;
    case 1: msg_par(m, ID_MIX, 0x080011BE, out, 6); return 1;
    case 2: msg_par(m, ID_TDM, 0x0800101B, lay, 7); return 1;
    case 3: msg_par(m, ID_TDM, 0x08001017, fmt, 3); return 1;
    case 4: msg_par(m, ID_TDM, 0x08001018, one, 1); return 1;
    case 5: msg_par(m, ID_TDM, 0x0800106A, two, 1); return 1;
    case 6: msg_par(m, ID_TDM, 0x0800113C, lane, 4); return 1;
    }
    return 0;
}
/* recording: both microphones, 48 kHz, 16 bit. Setting 3 is refused for two channels and not needed then */
#define REC_SETTINGS 7u
#define REC_MAY_FAIL 3u
static __inline int msg_rec_setting(words_t* m, unsigned int which)
{
    static const unsigned int line[] = { 1, 4, 12 }, fmt[] = { 48000, 16 | (2 << 16), 1 }, one[] = { 1 }, h[] = { 0x300001 }, nul[] = { 0, 0 };
    static const unsigned int pcm[] = { 1, 0x09001000, 20, 16 | (1 << 16), 16 | (15 << 16), 1 | (1 << 16), 2 << 16, 1 | (2 << 8) };
    switch (which) {
    case 0: msg_par(m, ID_MIC, 0x08001063, line, 3); return 1;
    case 1: msg_par(m, ID_MIC, 0x08001017, fmt, 3); return 1;
    case 2: msg_par(m, ID_MIC, 0x08001018, one, 1); return 1;
    case 3: msg_par(m, ID_MIC, 0x0800108A, h, 1); return 1;
    case 4: msg_par(m, ID_MIC, 0x08001176, nul, 1); return 1;
    case 5: msg_par(m, ID_ENC, 0x08001008, pcm, 8); return 1;
    case 6: msg_par(m, ID_RD, 0x08001007, nul, 2); return 1;
    }
    return 0;
}
static __inline void msg_read(words_t* m, unsigned long long at, unsigned int handle, unsigned int size)
{
    unsigned int i;
    msg_begin(m, PORT_US, ID_RD, OP_READ, 0);
    put(m, (unsigned int)at); put(m, (unsigned int)(at >> 32)); put(m, handle); put(m, size);
    for (i = 0; i < 4; i++) put(m, 0);
}
/* the settings one after the other; returns 0 when there are no more */
#define SETTINGS 3u
static __inline int msg_setting(words_t* m, unsigned int which, unsigned int rate, unsigned int bits)
{
    unsigned int at;
    msg_begin(m, which == 2 ? PORT_US : PORT_APM, which == 2 ? ID_WR : PORT_APM, OP_SET_CFG, 1);
    switch (which) {
    case 0: /* what the decoder gives on: one block per channel */
        at = par_begin(m, ID_DEC, 0x08001008);
        put(m, 1); put(m, 0x09001000); put(m, 20);
        put(m, bits | (1 << 16)); put(m, bits | ((bits - 1) << 16)); put(m, 1 | (3 << 16)); put(m, 2 << 16); put(m, 1 | (2 << 8));
        par_end(m, at);
        return 1;
    case 1: /* converter: 96 kHz, 32 bit, left and right */
        at = par_begin(m, ID_MFC, 0x08001024);
        put(m, 96000); put(m, 32 | (2 << 16)); put(m, 1 | (2 << 16));
        par_end(m, at);
        return 1;
    case 2: /* what comes from Windows */
        at = par_begin(m, ID_WR, 0x0800100C);
        put(m, 1); put(m, 0x09001000); put(m, 20);
        put(m, rate); put(m, bits | (1 << 16)); put(m, bits | ((bits - 1) << 16)); put(m, 1 | (2 << 16)); put(m, 1 | (2 << 8));
        par_end(m, at);
        return 1;
    }
    return 0;
}
static __inline void msg_graph_op(words_t* m, unsigned int graph, unsigned int op)
{
    unsigned int at;
    msg_begin(m, PORT_APM, PORT_APM, op, 1);
    at = par_begin(m, 1, 0x08001005);
    put(m, 1); put(m, graph);
    par_end(m, at);
}
/* the audio processor's hardware: 1 = core, 2 = codec part. For the core Android asks this phone's firmware with another parameter, "do not
 * sleep" (audio_prm_dlkm.ko with qcom,sleep-api-supported in the device tree); after 0x08001032 with 1 was let go the processor hung */
static __inline void msg_hw(words_t* m, unsigned int op, unsigned int id)
{
    msg_begin(m, PORT_APM, PORT_PRM, op, 1);
    par1(m, 2, id == 1 ? 0x08001A6E : 0x08001032, id);
}
static __inline void msg_mic_clock(words_t* m, unsigned int id, int on)
{
    unsigned int at;
    msg_begin(m, PORT_APM, PORT_PRM, on ? OP_HW_REQUEST : OP_HW_RELEASE, 1);
    at = par_begin(m, 2, 0x0800102C);
    put(m, 1); put(m, id);
    if (on) { put(m, 19200000); put(m, 1); put(m, 0); }
    par_end(m, at);
}
static __inline void msg_clock(words_t* m, int on)
{
    unsigned int at;
    msg_begin(m, PORT_APM, PORT_PRM, on ? OP_HW_REQUEST : OP_HW_RELEASE, 1);
    at = par_begin(m, 2, 0x0800102C);
    put(m, 1); put(m, CLK_LINE);
    if (on) { put(m, 12288000); put(m, 4); put(m, 0); } /* 96000 x 4 slots x 32 bit; attribute 4 = qcom,tdm-clk-attribute */
    par_end(m, at);
}
static __inline void msg_map(words_t* m, unsigned long long at, unsigned int size)
{
    msg_begin(m, PORT_US, PORT_APM, OP_MAP, 0);
    put(m, 3 | (1 << 16)); put(m, 0); put(m, (unsigned int)at); put(m, (unsigned int)(at >> 32)); put(m, size);
}
static __inline void msg_write(words_t* m, unsigned long long at, unsigned int handle, unsigned int size)
{
    unsigned int i;
    msg_begin(m, PORT_US, ID_WR, OP_WRITE, 0);
    put(m, (unsigned int)at); put(m, (unsigned int)(at >> 32)); put(m, handle); put(m, size);
    for (i = 0; i < 7; i++) put(m, 0);
}
static __inline int is_ok(const unsigned int* a, unsigned int n) { return n >= 8 && a[5] == RSP_BASIC && a[7] == 0; }

/* ---- ultrasound: Xiaomi's graphs and settings in one file (tools\us_pack.py): 9 words, then records of kind, length, bytes ---- */
#define ULTRA_MAGIC 0x53553646u
#define ULTRA_HEAD 9u
enum { U_OPEN, U_SET, U_LOAD, U_UNLOAD };
#define OP_LOAD 0x0100101Eu          /* modules of our own: into and out of the audio processor's list; their parameters lie in the shared memory */
#define OP_UNLOAD 0x0100101Fu
#define OP_TELL 0x0100100Eu          /* "tell me": asked at the module itself */
#define MSG_EVENT 0x03001000u
#define EV_NEAR 0x08001358u          /* value 1 = near, 2 = far */
#define PAR_COMMAND 0x08001356u      /* commands to the listening module; 0xA3000000 the sound goes to the earpiece, 0xA3000001 to the loudspeaker */
/* is the whole file in order? Every record has to fit into one message */
static __inline int ultra_ok(const unsigned int* f, unsigned int words)
{
    unsigned int i, at = ULTRA_HEAD;
    if (words < ULTRA_HEAD || f[0] != ULTRA_MAGIC || f[1] != 1 || f[8] < 3 || f[8] > 64) return 0;
    for (i = 0; i < f[8]; i++) {
        if (at + 2 > words || f[at] > U_UNLOAD || !f[at + 1] || f[at + 1] % 4 || f[at + 1] / 4 > MSG_WORDS - 10 || f[at + 1] / 4 > words - at - 2) return 0;
        at += 2 + f[at + 1] / 4;
    }
    return at == words;
}
static __inline void msg_raw(words_t* m, unsigned int op, const unsigned int* v, unsigned int words)
{
    unsigned int i;
    msg_begin(m, PORT_APM, PORT_APM, op, 1);
    for (i = 0; i < words; i++) put(m, v[i]);
}
static __inline void msg_list(words_t* m, unsigned int op, unsigned long long at, unsigned int handle, unsigned int size)
{
    msg_begin(m, 0x2005, 3, op, 0);
    put(m, (unsigned int)at); put(m, (unsigned int)(at >> 32)); put(m, handle); put(m, size);
}
static __inline void msg_tell(words_t* m, unsigned int module, unsigned int what)
{
    msg_begin(m, PORT_US, module, OP_TELL, 1);
    put(m, module); put(m, what); put(m, 1); put(m, 0); put(m, 0); put(m, 0);
}

/* ---- amplifier AW88261 ---- */
#define TUNE_MAX 80u
typedef struct { unsigned int n; unsigned char reg[TUNE_MAX]; unsigned short val[TUNE_MAX]; } tune_t;

static __inline unsigned int rd16(const unsigned char* p) { return p[0] | (p[1] << 8); }
static __inline unsigned int rd32(const unsigned char* p) { return rd16(p) | (rd16(p + 2) << 16); }

/* the values of one amplifier ("Music": loudspeaker, "Receiver": upper speaker as an earpiece) out of Xiaomi's aw882xx_acf.bin (layout as in Linux sound/soc/codecs/aw88395/aw88395_lib.c) */
static __inline int tune_read(const unsigned char* f, unsigned int len, unsigned int amp, const char* name, tune_t* t)
{
    unsigned int i, k, n;
    t->n = 0;
    if (len < 0x40) return 0;
    n = rd32(f + 0x38);
    if (n > 32 || 0x40 + 0x60 * n > len) return 0;
    for (i = 0; i < n; i++) {
        const unsigned char* e = f + 0x40 + 0x60 * i;
        unsigned int kind = rd32(e + 0x2C), size = rd32(e + 0x30), off = rd32(e + 0x34), sum = 0;
        if (rd16(e + 0x24) != amp || kind != 4) continue;
        for (k = 0; name[k] && e[0x3C + k] == (unsigned char)name[k]; k++) ;
        if (name[k] || e[0x3C + k]) continue;
        if (size < 64 || size > len || off > len - size || (size - 60) % 4 || (size - 60) / 4 > TUNE_MAX) return 0;
        for (k = 4; k < size; k++) sum += f[off + k];
        if (sum != rd32(f + off)) return 0;
        for (k = 60; k < size; k += 4) { t->reg[t->n] = (unsigned char)rd16(f + off + k); t->val[t->n++] = (unsigned short)rd16(f + off + k + 2); }
        return 1;
    }
    return 0;
}
/* volume register: 6 dB per 64 steps, below that 1/8 dB */
#define VOL_SILENT 720u              /* 90 dB in steps of 1/8 dB: as good as nothing */
static __inline unsigned int vol_eighths(unsigned int reg) { return ((reg & 0x3FF) >> 6) * 48 + (reg & 63); }
static __inline unsigned int vol_reg(unsigned int reg, unsigned int eighths)
{
    if (eighths > VOL_SILENT) eighths = VOL_SILENT;
    return (reg & 0xFC00) | ((eighths / 48) << 6) | (eighths % 48);
}
static __inline unsigned int tune_down(unsigned int reg, unsigned int db) { return vol_reg(reg, vol_eighths(reg) + 8 * db); }
/* Windows' value (1/65536 dB, 0 = full, negative) into steps of 1/8 dB below full */
static __inline unsigned int vol_from_windows(int v) { return v >= 0 ? 0 : (unsigned int)((-(long long)v + 4096) / 8192); }
/* one step of at most 1.5 dB from now to want, so that changes make no click */
static __inline unsigned int vol_step(unsigned int now, unsigned int want) { return now < want ? (want - now > 12 ? now + 12 : want) : (now - want > 12 ? now - 12 : want); }
/* the amplifier's battery voltage in mV, and Xiaomi's table (aw882xx_acf.bin, kind 10): up to 3600 the lower current limit, from 3700 the normal one, between them no change */
static __inline unsigned int batt_mv(unsigned int reg) { return (reg & 0x3FF) * 6025 / 1023; }
static __inline int batt_low(int now, unsigned int mv) { return mv <= 3600 ? 1 : mv >= 3700 ? 0 : now; }
static __inline int s10(unsigned int v) { v &= 0x3FF; return v & 0x200 ? (int)v - 0x400 : (int)v; }
static __inline unsigned int tune_cal(unsigned int h4, unsigned int l4, unsigned int h3, unsigned int l3)
{
    int v = 1000 + s10(h3 & l3);
    return v ? (unsigned int)(8192 * (1000 + s10(h4 & l4)) / v) & 0xFFFF : 0x2000;
}

/* ---- where the sound is: blocks that came back, and the time since the last one ---- */
static __inline unsigned long long where(unsigned long long back, unsigned long long sent, unsigned int block, unsigned long long since_100ns, unsigned int bytes_per_s)
{
    unsigned long long in;
    if (back >= sent) return back * block;
    in = since_100ns > 100000000ULL ? block : since_100ns * bytes_per_s / 10000000ULL;
    in &= ~7ULL;
    if (in > block - 8) in = block - 8;
    return back * block + in;
}
