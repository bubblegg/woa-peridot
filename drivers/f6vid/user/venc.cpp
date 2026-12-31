// SPDX-License-Identifier: GPL-2.0-only
// Encoder on top of the f6vid driver. The order of commands follows Linux' iris driver (iris_venc.c, iris_ctrls.c, iris_hfi_gen2_command.c, (c) Qualcomm Innovation Center).
#include "venc.h"
#include "vid_size.h"
#include "vhfi.h"

// smallest level: blocks per second, blocks per picture, 1000 bits per second (H.264 table A-1 for baseline/main; HEVC tables A.8/A.9, main tier, luma samples)
struct Level { uint32_t n; uint64_t per_s, per_pic; uint32_t kbit; };
static const Level AVC[] = { { 0, 1485, 99, 64 }, { 2, 3000, 396, 192 }, { 3, 6000, 396, 384 }, { 4, 11880, 396, 768 }, { 5, 11880, 396, 2000 }, { 6, 19800, 792, 4000 }, { 7, 20250, 1620, 4000 }, { 8, 40500, 1620, 10000 },
    { 9, 108000, 3600, 14000 }, { 10, 216000, 5120, 20000 }, { 11, 245760, 8192, 20000 }, { 12, 245760, 8192, 50000 }, { 13, 522240, 8704, 50000 }, { 14, 589824, 22080, 135000 }, { 15, 983040, 36864, 240000 }, { 16, 2073600, 36864, 240000 }, { 17, 4177920, 139264, 240000 } };
static const Level HEVC[] = { { 0, 552960, 36864, 128 }, { 1, 3686400, 122880, 1500 }, { 2, 7372800, 245760, 3000 }, { 3, 16588800, 552960, 6000 }, { 4, 33177600, 983040, 10000 }, { 5, 66846720, 2228224, 12000 }, { 6, 133693440, 2228224, 20000 },
    { 7, 267386880, 8912896, 25000 }, { 8, 534773760, 8912896, 40000 }, { 9, 1069547520, 8912896, 60000 }, { 10, 1069547520, 35651584, 60000 }, { 11, 2139095040, 35651584, 120000 }, { 12, 4278190080, 35651584, 240000 } };
static uint32_t level_for(const VeSetup &s) {
    const bool a = s.codec == VE_AVC; const Level *l = a ? AVC : HEVC; const int n = a ? ARRAYSIZE(AVC) : ARRAYSIZE(HEVC);
    uint64_t pic = a ? (uint64_t)vsize::d(s.w, 16) * vsize::d(s.h, 16) : (uint64_t)vsize::al(s.w, 8) * vsize::al(s.h, 8), sec = (pic * s.fps_num + s.fps_den - 1) / s.fps_den, kbit = s.mode == VE_QP ? 0 : (max(s.bitrate, s.peak) + 999ull) / 1000; if (a && s.profile >= 4) kbit = kbit * 4 / 5;
    for (int i = 0; i < n; i++) if (sec <= l[i].per_s && pic <= l[i].per_pic && kbit <= l[i].kbit) return l[i].n;
    return l[n - 1].n;
}

uint32_t Venc::port_of(uint32_t type) const { return type == T_ARP ? PORT_NONE : type == T_RAW ? PORT_RAW : PORT_BITS; }

VdStatus Venc::open(const VeSetup &s) {
    using namespace vsize; set = s; const bool hevc = s.codec == VE_HEVC; const uint32_t w = s.w, h = s.h, block = hevc ? 32 : 16, refs = s.b ? 3 : 2; const bool two = s.mode != VE_CBR, fixed = s.mode == VE_QP;
    if (s.codec != VE_AVC && s.codec != VE_HEVC) return fail("unknown kind of video");
    if (w & 1 || h & 1 || w < 128 || h < 128 || w > 8192 || h > 8192 || (uint64_t)w * h > 8192ull * 4352 || !s.fps_num || !s.fps_den || s.b > 7) return fail("size or rate not supported: %ux%u, %u/%u", w, h, s.fps_num, s.fps_den);
    if (!start(s.codec, s.speed)) return VD_ERROR;
    pitch = al(w, 128); rows = al(h, 32); lev = s.level >= 0 ? s.level : level_for(s); const uint32_t color = s.color ? s.color : 5u << 26;
    prop(X_CODEC, PORT_NONE, P_ENUM, s.codec);
    // pictures
    uint32_t v[2] = { 0, 0 }; prop(X_FORMAT, PORT_RAW, P_ENUM, 1); prop(X_RAW_RESOLUTION, PORT_RAW, P_PACKED32, w << 16 | h); item(X_CROP, 0, PORT_RAW, P_PACKED64, v, 8);
    v[0] = pitch << 16 | rows; v[1] = pitch << 16 | rows / 2; item(X_STRIDE, 0, PORT_RAW, P_PACKED64, v, 8); prop(X_COLOR, PORT_RAW, P_PACKED32, color);
    // stream
    prop(X_RESOLUTION, PORT_BITS, P_PACKED32, al(w, block) << 16 | al(h, block)); v[0] = 0; v[1] = (al(w, block) - w) << 16 | (al(h, block) - h); item(X_CROP, 0, PORT_BITS, P_PACKED64, v, 8);
    prop(X_FRAME_RATE, PORT_BITS, P_Q16, (uint32_t)(((uint64_t)s.fps_num << 16) / s.fps_den));
    prop(X_PROFILE, PORT_BITS, P_ENUM, s.profile); prop(X_LEVEL, PORT_BITS, P_ENUM, lev); prop(X_STAGE, PORT_NONE, P_U32, two ? 2 : 1); prop(X_PIPE, PORT_NONE, P_U32, PIPES); prop(X_HEADER_MODE, PORT_BITS, P_ENUM, 4);
    if (!fixed) prop(X_BITRATE, PORT_RAW, P_U32, s.bitrate); if (s.mode == VE_CBR) prop(X_PEAK_BITRATE, PORT_RAW, P_U32, max(s.peak, s.bitrate));
    prop(X_RATE_CONTROL, PORT_BITS, P_ENUM, fixed ? 3 : s.mode == VE_CBR ? 1 : 0); prop(X_TIME_DELTA, PORT_BITS, P_U32, 0); { const uint32_t most = s.b ? 0xFFFFF : 0x7FFFFFFF; prop(X_GOP, PORT_RAW, P_U32, s.gop && s.gop - 1 < most ? s.gop - 1 : most); } // with B pictures the unit stops after two packets when told "never" (it seems to add to the number); a million pictures are nine hours
    if (!hevc) prop(X_CABAC, PORT_BITS, P_U32, !s.cavlc && s.profile > 1);
    if (fixed) prop(X_QP, PORT_RAW, P_PACKED32, 7u << 24 | s.qp << 16 | s.qp << 8 | s.qp);
    prop(X_HOST_MAX, PORT_RAW, P_U32, 64); prop(X_HOST_MAX, PORT_BITS, P_U32, 64); prop(X_B_FRAMES, PORT_BITS, P_U32, s.b);
    // working memory
    struct { uint32_t type, size; } l[] = { { T_ARP, ENC_ARP }, { T_BIN, enc_bin(w, h, two, block, fixed) }, { T_COMV, enc_comv(w, h, block, refs) }, { T_NON_COMV, enc_non_comv(w, h, block) }, { T_LINE, enc_line(w, h, block) } };
    for (auto &e : l) { Buf *b = alloc(e.type, e.size, VID_NO_CPU); if (!b) return VD_ERROR; if (e.type == T_COMV) prop(X_COMV_COUNT, PORT_BITS, P_U32, 4); to_unit(*b, 0, 0, 0); }
    for (uint32_t i = 0; i < refs; i++) { Buf *b = alloc(T_DPB, enc_ref(w, h), VID_NO_CPU); if (!b) return VD_ERROR; to_unit(*b, 0, 0, 0); }
    item(CMD_START, ASK, PORT_RAW, PAYLOAD_NONE, nullptr, 0);
    uint32_t want[2] = { 2, X_PICTURE }; item(CMD_SUBSCRIBE_MODE, ASK, PORT_BITS, P_ARRAY, want, 8); item(CMD_START, ASK, PORT_BITS, PAYLOAD_NONE, nullptr, 0);
    for (uint32_t i = 0; i < 5 + s.b; i++) if (!alloc(T_RAW, vsize::plain(w, h, false), 0)) return VD_ERROR;
    for (int i = 0; i < 6; i++) { Buf *b = alloc(T_BITS, enc_stream(w, h, fixed), 0); if (!b) return VD_ERROR; to_unit(*b, 0, 0, 0); }
    return send() && pump(0) >= 0 ? VD_OK : VD_ERROR;
}

bool Venc::packet(const vid_packet_t *k) {
    const uint32_t *v = (const uint32_t *)(k + 1), n = (k->size - sizeof *k) / 4; log_answer(k);
    if (k->flags & FW_SESSION_ERROR || (k->type >> 24) == 4) return fail("the unit reports error %X (flags %X, port %u, data %X)", k->type, k->flags, k->port, n ? v[0] : 0), false;
    if (k->type == I_CORRUPT || k->type == I_OVERFLOW) { damaged++; return true; }
    if (k->type == I_LAST) { last = true; return true; }
    if (k->type == X_PICTURE && k->port == PORT_BITS && n && !ready.empty() && !ready.back().kind) { ready.back().kind = v[0]; return true; } // follows its buffer in the same message
    if (k->type == CMD_BUFFER && n * 4 >= sizeof(hfi_buffer_t)) {
        const hfi_buffer_t *h = (const hfi_buffer_t *)v; Buf *b = find((uint32_t)h->address); if (!b) return true;
        if (!(h->flags & BUF_FW_READONLY)) b->unit = false;
        if (b->type == T_BITS) {
            if (h->flags & FW_LAST) last = true;
            if (h->data_size && h->data_size <= b->size) { b->user = true; ready.push_back({ b->id, h->data_size, h->timestamp, 0 }); }
            else if (!last && !draining) { to_unit(*b, 0, 0, 0); return send(); }
        }
    }
    return true;
}
VdStatus Venc::room(VePicture *p, DWORD ms) {
    ULONGLONG t = GetTickCount64() + ms;
    for (;;) {
        if (failed || dev == INVALID_HANDLE_VALUE || pump(0) < 0) return VD_ERROR;
        for (Buf &b : bufs) if (b.type == T_RAW && !b.unit && !b.user) { b.user = true; *p = { b.p, b.p + (size_t)pitch * rows, pitch, b.id }; return VD_OK; }
        ULONGLONG n = GetTickCount64(); if (!ready.empty() || n >= t) return VD_FULL; if (pump((DWORD)(t - n)) < 0) return VD_ERROR;
    }
}
void Venc::leave(const VePicture &p) { Buf *b = find(p.id); if (b) b->user = false; }
VdStatus Venc::put(const VePicture &p, uint64_t time, bool key) {
    Buf *b = find(p.id); if (failed || !b || draining) return VD_ERROR;
    b->user = false; if (key) prop(X_SYNC, PORT_RAW, P_ENUM, 2); to_unit(*b, pitch * rows * 3 / 2, time, 0); return send() ? VD_OK : VD_ERROR;
}
VdStatus Venc::end() {
    if (failed || dev == INVALID_HANDLE_VALUE) return VD_ERROR; if (draining) return VD_OK;
    draining = true; item(CMD_DRAIN, ASK | HOST_NON_DISCARDABLE, PORT_RAW, PAYLOAD_NONE, nullptr, 0); return send() ? VD_OK : VD_ERROR;
}
VdStatus Venc::get(VePacket *p, DWORD ms) {
    ULONGLONG t = GetTickCount64() + ms; *p = {};
    for (;;) {
        if (failed || dev == INVALID_HANDLE_VALUE) return VD_ERROR;
        if (!ready.empty()) { Ready r = ready.front(); ready.pop_front(); Buf *b = find(r.id); *p = { b->p, r.size, r.time, (r.kind & 0x39) != 0, (r.kind & 4) != 0, r.id }; return VD_OK; }
        if (draining && last) return VD_END;
        ULONGLONG n = GetTickCount64(); int k = pump(n < t ? (DWORD)(t - n) : 0); if (k < 0) return VD_ERROR; if (wake ? ready.empty() && !(draining && last) : !k && GetTickCount64() >= t) return VD_NONE;
    }
}
void Venc::give(const VePacket &p) { Buf *b = find(p.id); if (!b || !b->user) return; b->user = false; if (!b->unit && !last && !failed) { to_unit(*b, 0, 0, 0); send(); } }
bool Venc::rate(uint32_t bitrate) { if (failed) return false; set.bitrate = bitrate; prop(X_BITRATE, PORT_RAW, P_U32, bitrate); if (set.mode == VE_CBR) prop(X_PEAK_BITRATE, PORT_RAW, P_U32, max(set.peak, bitrate)); return send(); }
bool Venc::quality(uint32_t qp) { if (failed) return false; if (set.mode != VE_QP || qp == set.qp) return true; set.qp = qp; prop(X_QP, PORT_RAW, P_PACKED32, 7u << 24 | qp << 16 | qp << 8 | qp); return send(); }
void Venc::close() { shut(); ready.clear(); draining = last = false; }
