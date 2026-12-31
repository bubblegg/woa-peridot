/* The part of f6rpc that needs no Windows: unpacking the audio processor's calls, laying out the answers, checking its file names. Tested on the PC (test\test.c). */
#pragma once
typedef unsigned char u8;
typedef unsigned int u32;
typedef unsigned long long u64;
#define CALL_BUFS 8u
typedef struct {
    u32 method, n_in, n_out;
    const u8* in[CALL_BUFS];
    u32 in_n[CALL_BUFS];
    u8* out[CALL_BUFS];
    u32 out_n[CALL_BUFS];
    u32 used;                     /* bytes of the answer */
} call_t;

static u32 get32(const u8* b) { return b[0] | (u32)b[1] << 8 | (u32)b[2] << 16 | (u32)b[3] << 24; }
static void put32(u8* b, u32 v) { b[0] = (u8)v; b[1] = (u8)(v >> 8); b[2] = (u8)(v >> 16); b[3] = (u8)(v >> 24); }
/* what the processor sent: per input its length, then (at the next multiple of 8) its bytes; after that the lengths of the outputs. The lengths follow
 * directly, at any address (seen on the phone). The answer has the same form */
static int call_read(call_t* c, u32 sc, const u8* b, u32 n, u8* reply, u32 room)
{
    u32 i, at = 0, to = 0;
    c->method = (sc >> 24) & 31; c->n_in = (sc >> 16) & 255; c->n_out = (sc >> 8) & 255; c->used = 0;
    if ((sc & 255) || c->n_in > CALL_BUFS || c->n_out > CALL_BUFS) return 0;
    for (i = 0; i < c->n_in; i++) {
        u32 k;
        if (at > n || n - at < 4) return 0;
        k = get32(b + at); at += 4;
        if (k) { at = (at + 7) & ~7u; if (at > n || n - at < k) return 0; }
        c->in[i] = b + at; c->in_n[i] = k; at += k;
    }
    for (i = 0; i < c->n_out; i++) {
        if (at > n || n - at < 4) return 0;
        c->out_n[i] = get32(b + at); at += 4;
    }
    for (i = 0; i < c->n_out; i++) {
        u32 k = c->out_n[i];
        if (to > room || room - to < 4) return 0;
        put32(reply + to, k); to += 4;
        if (k) { to = (to + 7) & ~7u; if (to > room || room - to < k) return 0; }
        c->out[i] = reply + to; to += k;
    }
    c->used = to;
    return 1;
}
static u32 arg(const call_t* c, u32 i) { return c->n_in && c->in_n[0] >= 4 * (i + 1) ? ((const u32*)c->in[0])[i] : 0; }
static void ret32(call_t* c, u32 i, u32 v) { if (c->n_out && c->out_n[0] >= 4 * (i + 1)) ((u32*)c->out[0])[i] = v; else if (c->n_out && !i && c->out_n[0]) c->out[0][0] = (u8)v; }
/* a text among the inputs: has to end inside its buffer */
static const char* text(const call_t* c, u32 i)
{
    u32 k;
    if (i >= c->n_in) return 0;
    for (k = 0; k < c->in_n[i]; k++) if (!c->in[i][k]) return (const char*)c->in[i];
    return 0;
}
static int starts(const char* s, const char* with) { while (*with) if (*s++ != *with++) return 0; return 1; }
/* Android's path -> the part below our folder, with back slashes. Nothing may lead out of the folder. 0 = refused, 1 = read only, 2 = may be written */
static int path_map(const char* a, wchar_t* w, u32 room)
{
    u32 n = 0;
    const char* s = a;
    if (*s != '/') return 0;
    while (*s) {
        if (*s == '/') {
            while (*s == '/') s++;
            if (!*s) break;
            if (s[0] == '.' && (!s[1] || s[1] == '/' || (s[1] == '.' && (!s[2] || s[2] == '/')))) return 0;
            if (n + 2 > room) return 0;
            w[n++] = L'\\';
        } else {
            if (*s < 0x20 || *s > 0x7E || *s == '\\' || *s == ':' || *s == '*' || *s == '?' || *s == '"' || *s == '<' || *s == '>' || *s == '|') return 0;
            if (n + 2 > room) return 0;
            w[n++] = (wchar_t)*s++;
        }
    }
    if (!n) return 0;
    w[n] = 0;
    return starts(a, "/mnt/vendor/persist/sensors/") ? 2 : 1;
}
