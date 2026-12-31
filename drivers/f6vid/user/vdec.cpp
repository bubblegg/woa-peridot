// SPDX-License-Identifier: GPL-2.0-only
// Decoder on top of the f6vid driver. The order of commands follows Linux' iris driver (iris_vdec.c, iris_common.c, iris_hfi_gen2_command.c, (c) Qualcomm Innovation Center).
#include "vdec.h"
#include "vid_size.h"
#include "vhfi.h"

static const uint32_t L_AVC[] = { X_RESOLUTION, X_CROP, X_DEPTH, X_CODED, X_COUNT, X_POC, X_PROFILE, X_LEVEL, X_COLOR };
static const uint32_t L_HEVC[] = { X_RESOLUTION, X_CROP, X_DEPTH, X_COUNT, X_PROFILE, X_LEVEL, X_TIER, X_COLOR };
static const uint32_t L_VP9[] = { X_RESOLUTION, X_CROP, X_DEPTH, X_COUNT, X_PROFILE, X_LEVEL };
static const uint32_t L_AV1[] = { X_RESOLUTION, X_CROP, X_DEPTH, X_COUNT, X_PROFILE, X_LEVEL, X_TIER, X_GRAIN, X_BLOCK, X_COLOR };
static const uint32_t *list_of(uint32_t c, uint32_t *n) {
    switch (c) { case VD_AVC: *n = ARRAYSIZE(L_AVC); return L_AVC; case VD_HEVC: *n = ARRAYSIZE(L_HEVC); return L_HEVC; case VD_VP9: *n = ARRAYSIZE(L_VP9); return L_VP9; }
    *n = ARRAYSIZE(L_AV1); return L_AV1;
}

// `typed`: with the kinds of number the first setting uses, without: those of the second port
void Vdec::settings(uint32_t port, bool typed, const Settings &s) {
    uint32_t n; const uint32_t *l = list_of(codec, &n);
    for (uint32_t i = 0; i < n; i++) switch (l[i]) {
    case X_RESOLUTION: prop(l[i], port, P_U32, s.resolution); break;
    case X_CROP: item(l[i], 0, port, P_PACKED64, s.crop, 8); break;
    case X_DEPTH: prop(l[i], port, P_U32, s.depth); break;
    case X_CODED: prop(l[i], port, P_U32, s.coded); break;
    case X_COUNT: prop(l[i], port, P_U32, s.count); break;
    case X_POC: prop(l[i], port, P_U32, s.poc); break;
    case X_COLOR: prop(l[i], port, typed ? P_PACKED32 : P_U32, s.color); break;
    case X_PROFILE: prop(l[i], port, typed ? P_ENUM : P_U32, s.profile); break;
    case X_LEVEL: prop(l[i], port, typed ? P_ENUM : P_U32, s.level); break;
    case X_TIER: prop(l[i], port, typed ? P_ENUM : P_U32, s.tier); break;
    case X_GRAIN: prop(l[i], port, typed ? P_ENUM : P_U32, s.grain); break;
    case X_BLOCK: prop(l[i], port, typed ? P_ENUM : P_U32, s.block); break;
    }
}
void Vdec::subscribe(uint32_t port, bool first) {
    uint32_t v[16], n; const uint32_t *l = list_of(codec, &n);
    if (first) { v[0] = 1; memcpy(v + 1, l, n * 4); item(CMD_SUBSCRIBE_MODE, ASK, port, P_ARRAY, v, (n + 1) * 4); if (port == PORT_RAW) settings(port, false, now); }
    n = 1; v[0] = 2; if (port == PORT_BITS) v[n++] = X_NO_OUTPUT; else { v[n++] = X_PICTURE; if (codec == VD_AVC) v[n++] = X_CABAC; }
    item(CMD_SUBSCRIBE_MODE, ASK, port, P_ARRAY, v, n * 4);
}

// working memory for the parsing side
bool Vdec::inner(uint32_t w, uint32_t h, uint32_t count) {
    using namespace vsize;
    for (Buf &b : bufs) if (b.unit && !b.release && (b.type == T_BIN || b.type == T_LINE || b.type == T_COMV || b.type == T_NON_COMV || b.type == T_PARTIAL)) { to_unit(b, 0, 0, BUF_HOST_RELEASE); b.release = true; }
    if (!send()) return false;
    gen++;
    uint32_t bin, line, comv = 0, non = 0, part = 0;
    switch (codec) {
    case VD_AVC: bin = bin_h264(w, h); comv = comv_h264(w, h, count); non = non_comv_h264(h); line = line_h264(w, h); break;
    case VD_HEVC: bin = bin_h265(w, h); comv = comv_h265(w, h, count); non = non_comv_h265(w, h); line = line_h265(w, h); break;
    case VD_VP9: bin = bin_vp9(w, h); line = line_vp9(w, h); break;
    default: bin = bin_h265(w, h); comv = comv_av1(w, h, count); line = line_av1(w, h); part = partial_av1(w, h);
    }
    struct { uint32_t type, size; } l[] = { { T_BIN, bin }, { T_COMV, comv }, { T_NON_COMV, non }, { T_LINE, line }, { T_PARTIAL, part } };
    for (auto &e : l) if (e.size) { Buf *b = alloc(e.type, e.size, VID_NO_CPU); if (!b) return false; if (e.type == T_COMV) prop(X_COMV_COUNT, PORT_BITS, P_U32, count); to_unit(*b, 0, 0, 0); }
    return true;
}

VdStatus Vdec::open(uint32_t c, uint32_t w, uint32_t h, uint32_t speed, uint32_t more) {
    codec = c; extra = more; pace = speed;
    if (c != VD_AVC && c != VD_HEVC && c != VD_VP9 && c != VD_AV1) return fail("unknown kind of video");
    if (!start(c, speed)) return VD_ERROR;
    if (w < 96 || h < 96) { w = 320; h = 240; }
    const uint32_t a = c == VD_HEVC ? 32 : 16, W = vsize::al(w, a), H = vsize::al(h, a); static const uint32_t PROF[8] = { 0, 4, 0, 0, 0, 0, 0, 0 }, LEV[8] = { 0, 18, 0, 11, 0, 11, 0, 17 };
    now = {}; now.resolution = W << 16 | H; now.crop[1] = (W - w) << 16 | (H - h); now.depth = 8 << 16 | 8; now.coded = 1; now.count = c == VD_VP9 ? 9 : c == VD_AV1 ? 11 : 4; now.color = 5u << 26; now.profile = PROF[c]; now.level = LEV[c]; now.tier = c == VD_HEVC;
    next = now;
    prop(X_CODEC, PORT_NONE, P_ENUM, c); prop(X_DEFAULT_HEADER, PORT_BITS, P_U32, 0);
    settings(PORT_BITS, true, now);
    prop(X_HOST_MAX, PORT_BITS, P_U32, 64); prop(X_STAGE, PORT_NONE, P_U32, w * h < 1280 * 720 ? 1 : 2); prop(X_PIPE, PORT_NONE, P_U32, vsize::PIPES); prop(X_FROM_KEY, PORT_BITS, P_U32, 1); if (decode_order) prop(X_DECODE_ORDER, PORT_BITS, P_U32, 1);
    if (c == VD_AV1) { prop(X_DRAP, PORT_BITS, P_U32, 0); prop(X_LAYER, PORT_BITS, P_U32, 0); }
    uint32_t keep = c == VD_AVC ? vsize::persist_h264() : c == VD_HEVC ? vsize::persist_h265() : c == VD_VP9 ? vsize::persist_vp9() : vsize::persist_av1();
    Buf *b = alloc(T_PERSIST, keep, VID_NO_CPU); if (!b) return VD_ERROR; to_unit(*b, 0, 0, 0);
    if (!inner(W, H, now.count)) return VD_ERROR;
    for (int i = 0; i < 6; i++) if (!alloc(T_BITS, vsize::stream(w, h, c == VD_VP9), 0)) return VD_ERROR;
    subscribe(PORT_BITS, true); item(CMD_START, ASK, PORT_BITS, PAYLOAD_NONE, nullptr, 0); in_on = true;
    return send() && pump(0) >= 0 ? VD_OK : VD_ERROR;
}

bool Vdec::start_raw() {
    subscribe(PORT_RAW, !subscribed); subscribed = true; item(CMD_START, ASK, PORT_RAW, PAYLOAD_NONE, nullptr, 0); raw_on = true; stop_raw = false;
    for (Buf &b : bufs) if (b.type == T_DPB && b.gen == shape.id && !b.unit) to_unit(b, 0, 0, 0);
    for (Buf &b : bufs) if (b.type == T_RAW && b.gen == shape.id && !b.unit && !b.user) to_unit(b, 0, 0, 0);
    return send();
}

// The stream told its size (first time or anew): output side and working memory to match
bool Vdec::configure() {
    now = next; change = change_last = false; changes++;
    const uint32_t w = now.resolution >> 16, h = now.resolution & 0xFFFF, l = now.crop[0] >> 16, t = now.crop[0] & 0xFFFF, r = now.crop[1] >> 16, b = now.crop[1] & 0xFFFF; const bool ten = now.depth == (10u << 16 | 10);
    if (!ten && now.depth != (8u << 16 | 8)) return fail("kind of picture not supported: depth %X", now.depth), false;
    if (codec == VD_AVC && !(now.coded & 1)) return fail("interlaced video is not supported"), false;
    if (w < 16 || h < 16 || w > 8192 || h > 8192 || l + r >= w || t + b >= h || !now.count || now.count > 32) return fail("strange size %ux%u, %u pictures", w, h, now.count), false;
    for (Buf &x : bufs) if ((x.type == T_RAW || x.type == T_DPB) && !x.unit && !x.user) drop(x);
    for (size_t i = bufs.size(); i--;) if (!bufs[i].type) bufs.erase(bufs.begin() + i);
    const uint32_t stride = vsize::al(w, 128), rows = vsize::al(h, 32), split[2] = { stride << 16 | rows, stride << 16 | rows / 2 };
    prop(X_SPLIT, PORT_RAW, P_U32, 1); prop(X_FORMAT, PORT_RAW, P_ENUM, ten ? 3 : 1); item(X_STRIDE, 0, PORT_RAW, P_PACKED64, split, 8);
    if (!inner(w, h, now.count)) return false;
    prop(X_STAGE, PORT_NONE, P_U32, w * h < 1280 * 720 ? 1 : 2); prop(X_PIPE, PORT_NONE, P_U32, vsize::PIPES);
    uint32_t v = CMD_SETTINGS_CHANGE; item(CMD_RESUME, ASK, PORT_BITS, P_U32, &v, 4);
    const uint32_t outs = (codec == VD_VP9 || codec == VD_AV1 ? min(4u, now.count) : now.count) + extra, inside = codec == VD_AV1 ? 11 : now.count;
    for (uint32_t i = 0; i < inside; i++) if (!alloc(T_DPB, ten ? vsize::tiled10(stride, rows) : vsize::tiled8(stride, rows), VID_NO_CPU)) return false;
    for (uint32_t i = 0; i < outs; i++) if (!alloc(T_RAW, vsize::plain(w, h, ten), 0)) return false;
    most_outputs = outs; shape = {}; shape.pitch = stride * (ten ? 2 : 1); shape.width = w; shape.height = h; shape.left = l; shape.top = t; shape.show_w = w - l - r; shape.show_h = h - t - b; shape.ten = ten; shape.color = now.color; shape.id = gen;
    return start_raw();
}

uint32_t Vdec::port_of(uint32_t type) const { return type == T_PERSIST ? PORT_NONE : type == T_RAW || type == T_DPB ? PORT_RAW : PORT_BITS; }
bool Vdec::packet(const vid_packet_t *k) {
    const uint32_t *v = (const uint32_t *)(k + 1), n = (k->size - sizeof *k) / 4;
    log_answer(k);
    if (k->flags & FW_SESSION_ERROR || (k->type >> 24) == 4) return fail("the unit reports error %X (flags %X, port %u, data %X)", k->type, k->flags, k->port, n ? v[0] : 0), false;
    if (k->type == I_CORRUPT) { damaged++; return true; }
    if (k->type == I_LAST) { last = true; return true; }
    if (k->type == I_CHANGE_LAST) { change_last = true; return true; }
    if ((k->type >> 24) == 3) {
        if (k->flags & FW_INFORMATION || k->port != PORT_BITS || !n) return true;
        switch (k->type) {
        case X_RESOLUTION: next.resolution = v[0]; break;
        case X_CROP: if (n > 1) { next.crop[0] = v[0]; next.crop[1] = v[1]; } break;
        case X_DEPTH: next.depth = v[0]; break; case X_CODED: next.coded = v[0]; break; case X_COUNT: next.count = v[0]; break; case X_POC: next.poc = v[0]; break; case X_COLOR: next.color = v[0]; break;
        case X_PROFILE: next.profile = v[0]; break; case X_LEVEL: next.level = v[0]; break; case X_TIER: next.tier = v[0]; break; case X_GRAIN: next.grain = v[0]; break; case X_BLOCK: next.block = v[0]; break;
        }
        return true;
    }
    if (k->type == CMD_SETTINGS_CHANGE && k->port == PORT_BITS) change = true;
    if (k->type == CMD_DRAIN) drained = true;
    if (k->type == CMD_STOP) (k->port == PORT_BITS ? stop_in : stop_raw) = true;
    if (k->type == CMD_BUFFER && n * 4 >= sizeof(hfi_buffer_t)) {
        const hfi_buffer_t *h = (const hfi_buffer_t *)v; Buf *b = find((uint32_t)h->address);
        if (!b) return true;
        if (h->type != T_BITS) { if (h->flags & FW_LAST) last = true; if (h->flags & FW_CHANGE_LAST) change_last = true; }
        if (!(h->flags & BUF_FW_READONLY)) b->unit = false;
        if (b->release) { if (!b->unit) drop(*b); return true; }
        if (!b->unit && !b->user && (b->type == T_RAW || b->type == T_DPB) && b->gen != shape.id) { drop(*b); return true; } // of an old size
        if (b->type == T_RAW && h->data_size) { b->user = true; ready.push_back({ b->id, h->timestamp, false }); }
        else if (b->type == T_RAW && raw_on && !last && !change_last && !stop_raw && b->gen == shape.id) { hidden++; to_unit(*b, 0, 0, 0); return send(); } // came back empty: a picture that is not shown
    }
    return true;
}

bool Vdec::room() { for (Buf &b : bufs) if (b.type == T_BITS && !b.unit) return true; return false; }

bool Vdec::idle() { for (Buf &b : bufs) if (b.type == T_BITS && b.unit) return false; return true; }

VdStatus Vdec::put(const void *data, size_t size, uint64_t time, DWORD ms) {
    if (failed || dev == INVALID_HANDLE_VALUE) return VD_ERROR;
    ULONGLONG t = GetTickCount64() + ms;
    for (;;) {
        if (pump(0) < 0) return VD_ERROR;
        if (change && ready.empty() && !resize()) return VD_ERROR;
        for (Buf &b : bufs) if (b.type == T_BITS && !b.unit) {
            if (size > b.size) { // larger than expected
                uint32_t want = (uint32_t)vsize::pg((uint32_t)size + (uint32_t)size / 4); drop(b); Buf *n = alloc(T_BITS, want, 0); if (!n) return VD_ERROR;
                memcpy(n->p, data, size); to_unit(*n, (uint32_t)size, time, 0); return send() ? VD_OK : VD_ERROR;
            }
            memcpy(b.p, data, size); to_unit(b, (uint32_t)size, time, 0); return send() ? VD_OK : VD_ERROR;
        }
        ULONGLONG n = GetTickCount64(); if (!ready.empty() || n >= t) return VD_FULL;
        if (pump((DWORD)(t - n)) < 0) return VD_ERROR;
    }
}
VdStatus Vdec::end() {
    if (failed || dev == INVALID_HANDLE_VALUE) return VD_ERROR; if (draining) return VD_OK;
    draining = true; item(CMD_DRAIN, ASK | HOST_NON_DISCARDABLE, PORT_BITS, PAYLOAD_NONE, nullptr, 0); return send() ? VD_OK : VD_ERROR;
}

// A new size becomes valid when all pictures of the old one were handed out; nothing happens before
bool Vdec::resize() {
    if (raw_on) {
        if (!change_last) return true;
        // from here on nothing goes back to the output
        raw_on = stop_raw = false; item(CMD_STOP, ASK | HOST_NON_DISCARDABLE, PORT_RAW, PAYLOAD_NONE, nullptr, 0); if (!send() || !until(stop_raw, 2000, "stopping the output")) return false;
        if (!ready.empty()) return true;
    }
    return configure();
}

VdStatus Vdec::get(VdPicture *p, DWORD ms) {
    ULONGLONG t = GetTickCount64() + ms; *p = {};
    for (;;) {
        if (failed || dev == INVALID_HANDLE_VALUE) return VD_ERROR;
        if (!ready.empty()) {
            Ready r = ready.front(); ready.pop_front();
            for (Buf &b : bufs) if (b.type == T_RAW && b.id == r.id) { *p = shape; p->y = b.p; p->uv = b.p + (size_t)shape.pitch * vsize::al(shape.height, 32); p->time = r.time; p->damaged = r.damaged; p->id = r.id; held++; return VD_OK; }
            continue;
        }
        if (change && !resize()) return VD_ERROR;
        if (draining && last && !change) return VD_END;
        ULONGLONG n = GetTickCount64(); int k = pump(n < t ? (DWORD)(t - n) : 0); if (k < 0) return VD_ERROR; if (!k && GetTickCount64() >= t) return VD_NONE;
    }
}
void Vdec::give(const VdPicture &p) {
    for (Buf &b : bufs) if (b.type == T_RAW && b.id == p.id && b.user) {
        b.user = false; held--; if (b.unit) return;
        if (b.gen != shape.id) { drop(b); return; }
        if (raw_on && !stop_raw && !last && !change_last && !failed) { to_unit(b, 0, 0, 0); send(); }
        return;
    }
}

VdStatus Vdec::anew() { const uint32_t c = codec, w = next.resolution >> 16, h = next.resolution & 0xFFFF, s = pace, m = extra; close(); return open(c, w, h, s, m); }
VdStatus Vdec::flush() {
    if (failed || dev == INVALID_HANDLE_VALUE) return VD_ERROR;
    if (draining || change) { // told to end, or in the middle of a new size: the unit does not leave these states with STOP and START, a fresh stream does (about 15 ms)
        return anew();
    }
    const bool had = raw_on; if (raw_on) { raw_on = stop_raw = false; item(CMD_STOP, ASK | HOST_NON_DISCARDABLE, PORT_RAW, PAYLOAD_NONE, nullptr, 0); if (!send() || !until(stop_raw, 2000, "stopping the output")) return VD_ERROR; }
    stop_in = false; item(CMD_STOP, ASK | HOST_NON_DISCARDABLE, PORT_BITS, PAYLOAD_NONE, nullptr, 0); if (!send() || !until(stop_in, 2000, "stopping the input")) return VD_ERROR;
    if (change) return anew(); // reported while stopping
    for (const Ready &r : ready) for (Buf &b : bufs) if (b.type == T_RAW && b.id == r.id) b.user = false; ready.clear();
    draining = last = drained = change_last = false;
    for (Buf &b : bufs) if (b.unit && b.type == T_BITS) return fail("the unit keeps data after a stop"), VD_ERROR;
    for (Buf &b : bufs) if (!b.unit && (b.type == T_PERSIST || b.type == T_BIN || b.type == T_LINE || b.type == T_COMV || b.type == T_NON_COMV || b.type == T_PARTIAL)) { // the stop gave these back
        if (b.type == T_COMV) prop(X_COMV_COUNT, PORT_BITS, P_U32, now.count); to_unit(b, 0, 0, 0); }
    subscribe(PORT_BITS, false); item(CMD_START, ASK, PORT_BITS, PAYLOAD_NONE, nullptr, 0); if (!send()) return VD_ERROR;
    return !had || start_raw() ? VD_OK : VD_ERROR;
}
void Vdec::close() {
    shut(); ready.clear();
    raw_on = in_on = change = change_last = draining = last = subscribed = stop_in = stop_raw = drained = false; held = 0; shape = {};
}
