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

/* Windows' memory -> PCM -> converter to 96 kHz -> speaker line; two containers of Xiaomi's kind, 1 ms frames (performance mode 2) */
static __inline void msg_graph(words_t* m)
{
    static const unsigned int con[3][2] = { { ID_WR, ID_DEC }, { ID_DEC, ID_MFC }, { ID_MFC, ID_TDM } };
    unsigned int at, i;
    msg_begin(m, PORT_APM, PORT_APM, OP_GRAPH_OPEN, 1);
    at = par_begin(m, 1, 0x08001001);
    put(m, 1); put(m, ID_GRAPH); put(m, 3);
    put(m, 0x0800100E); put(m, 4); put(m, 2);
    put(m, 0x0800100F); put(m, 4); put(m, 2);
    put(m, 0x08001010); put(m, 4); put(m, 1);
    par_end(m, at);
    at = par_begin(m, 1, 0x08001000);
    put(m, 2);
    for (i = 0; i < 2; i++) {
        put(m, 0x6101 + i); put(m, 6);
        put(m, 0x08001174); put(m, 4); put(m, 1);
        put(m, 0x080010CB); put(m, 4); put(m, 0xFFFFFFFF);
        put(m, 0x08001011); put(m, 8); put(m, 1); put(m, 0x0B001001);
        put(m, 0x08001012); put(m, 4); put(m, i ? 4 : 1);
        put(m, 0x08001013); put(m, 4); put(m, 8192);
        put(m, 0x08001014); put(m, 4); put(m, 2);
    }
    par_end(m, at);
    at = par_begin(m, 1, 0x08001002);
    put(m, 2);
    put(m, ID_GRAPH); put(m, 0x6101); put(m, 2); put(m, 0x07001000); put(m, ID_WR); put(m, 0x07001005); put(m, ID_DEC);
    put(m, ID_GRAPH); put(m, 0x6102); put(m, 2); put(m, 0x07001015); put(m, ID_MFC); put(m, 0x0700100E); put(m, ID_TDM);
    par_end(m, at);
    at = par_begin(m, 1, 0x08001003);
    put(m, 4);
    for (i = 0; i < 4; i++) { put(m, ID_WR + i); put(m, 1); put(m, 0x08001015); put(m, 8); put(m, i != 0); put(m, i != 3); }
    par_end(m, at);
    at = par_begin(m, 1, 0x08001004);
    put(m, 3);
    for (i = 0; i < 3; i++) { put(m, con[i][0]); put(m, 1); put(m, con[i][1]); put(m, 2); }
    par_end(m, at);
}
/* the settings one after the other; returns 0 when there are no more */
#define SETTINGS 8u
static __inline int msg_setting(words_t* m, unsigned int which, unsigned int rate, unsigned int bits)
{
    unsigned int at;
    msg_begin(m, which == 7 ? PORT_US : PORT_APM, which == 7 ? ID_WR : PORT_APM, OP_SET_CFG, 1);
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
    case 2: /* line layout: VA, primary, clock from inside, data out, slots 0 and 1 of 4, 32 bit, one bit of delay */
        at = par_begin(m, ID_TDM, 0x0800101B);
        put(m, 3); put(m, 0); put(m, 0x10001); put(m, 3); put(m, 0x200004); put(m, 0); put(m, 1);
        par_end(m, at);
        return 1;
    case 3:
        at = par_begin(m, ID_TDM, 0x08001017);
        put(m, 96000); put(m, 32 | (2 << 16)); put(m, 1);
        par_end(m, at);
        return 1;
    case 4: par1(m, ID_TDM, 0x08001018, 1); return 1;
    case 5: par1(m, ID_TDM, 0x0800106A, 2); return 1;
    case 6: /* without this one the start is refused */
        at = par_begin(m, ID_TDM, 0x0800113C);
        put(m, 0); put(m, 0); put(m, 4); put(m, 0);
        par_end(m, at);
        return 1;
    case 7: /* what comes from Windows */
        at = par_begin(m, ID_WR, 0x0800100C);
        put(m, 1); put(m, 0x09001000); put(m, 20);
        put(m, rate); put(m, bits | (1 << 16)); put(m, bits | ((bits - 1) << 16)); put(m, 1 | (2 << 16)); put(m, 1 | (2 << 8));
        par_end(m, at);
        return 1;
    }
    return 0;
}
static __inline void msg_graph_op(words_t* m, unsigned int op)
{
    unsigned int at;
    msg_begin(m, PORT_APM, PORT_APM, op, 1);
    at = par_begin(m, 1, 0x08001005);
    put(m, 1); put(m, ID_GRAPH);
    par_end(m, at);
}
/* the audio processor's hardware: 1 = core, 2 = codec part. For the core Android asks this phone's firmware with another parameter, "do not
 * sleep" (audio_prm_dlkm.ko with qcom,sleep-api-supported in the device tree); after 0x08001032 with 1 was let go the processor hung */
static __inline void msg_hw(words_t* m, unsigned int op, unsigned int id)
{
    msg_begin(m, PORT_APM, PORT_PRM, op, 1);
    par1(m, 2, id == 1 ? 0x08001A6E : 0x08001032, id);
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

/* ---- amplifier AW88261 ---- */
#define TUNE_MAX 80u
typedef struct { unsigned int n; unsigned char reg[TUNE_MAX]; unsigned short val[TUNE_MAX]; } tune_t;

static __inline unsigned int rd16(const unsigned char* p) { return p[0] | (p[1] << 8); }
static __inline unsigned int rd32(const unsigned char* p) { return rd16(p) | (rd16(p + 2) << 16); }

/* the "Music" values of one amplifier out of Xiaomi's aw882xx_acf.bin (layout as in Linux sound/soc/codecs/aw88395/aw88395_lib.c) */
static __inline int tune_read(const unsigned char* f, unsigned int len, unsigned int amp, tune_t* t)
{
    unsigned int i, k, n;
    t->n = 0;
    if (len < 0x40) return 0;
    n = rd32(f + 0x38);
    if (n > 32 || 0x40 + 0x60 * n > len) return 0;
    for (i = 0; i < n; i++) {
        const unsigned char* e = f + 0x40 + 0x60 * i;
        unsigned int kind = rd32(e + 0x2C), size = rd32(e + 0x30), off = rd32(e + 0x34), sum = 0;
        if (rd16(e + 0x24) != amp || kind != 4 || e[0x3C] != 'M' || e[0x3D] != 'u' || e[0x3E] != 's' || e[0x3F] != 'i' || e[0x40] != 'c' || e[0x41]) continue;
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
