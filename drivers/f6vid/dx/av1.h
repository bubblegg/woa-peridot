// AV1: Windows hands over the settings and the tiles without any header; sequence header and picture header are written anew here (AV1 specification, chapters 5.5 and 5.9).
//  - Every picture is marked as shown, so the unit gives each one out at once. That changes nothing in decoding.
//  - Which of the eight picture stores a picture goes into is only known with the next picture. Our own stores are managed freely: a new picture goes into one that is no longer needed. If all eight are
//    needed, the picture is held back until the next one tells whether it stays (YouTube: nearly every picture). If somebody wants to see it earlier (`force`), it is decoded without storing and, should it stay,
//    handed in once more, now with a store.
#pragma once
#include "bits.h"
#include <windows.h>
#include <dxva.h>

struct Av1 {
    typedef DXVA_PicParams_AV1 P; enum { NONE = 0xFF, KEYF = 0, INTER = 1, INTRA = 2 };
    struct Known { uint8_t hint; int gm[7][6]; bool valid; }; Known known[256]; // by number of the picture memory
    uint8_t store[8]; Bytes seq; uint8_t late = NONE; P late_p; Bytes late_tiles; uint8_t late_ref[7]; Known late_prev; bool late_out = false; // late: held back, or (late_out) decoded but not stored
    void reset() { memset(store, NONE, sizeof store); seq.clear(); late = NONE; late_out = false; for (Known &k : known) k = {}; }
    Av1() { reset(); }

    static int log2of(int unit, int v) { int k = 0; while ((unit << k) < v) k++; return k; }
    static void ns(BitWriter &w, uint32_t n, uint32_t v) { int l = 0; for (uint32_t x = n; x; x >>= 1) l++; const uint32_t m = (1u << l) - n; if (v < m) w.u(l - 1, v); else { v += m; w.u(l - 1, v >> 1); w.u1(v); } }
    static void leb(Bytes &o, uint32_t v) { do { uint8_t c = v & 127; v >>= 7; o.push_back(v ? c | 128 : c); } while (v); }
    static void obu(Bytes &o, uint32_t type, const Bytes &b, const Bytes *tail = nullptr) { o.push_back((uint8_t)(type << 3 | 2)); leb(o, (uint32_t)(b.size() + (tail ? tail->size() : 0))); o.insert(o.end(), b.begin(), b.end()); if (tail) o.insert(o.end(), tail->begin(), tail->end()); }

    static Bytes make_seq(const P &p) {
        BitWriter w; const auto &c = p.coding; const uint32_t area = p.max_width * p.max_height, level = area <= 8912896 ? 13 : 16; w.u(3, p.seq_profile); w.u1(0); w.u1(0); w.u1(0); w.u1(0); w.u(5, 0); w.u(12, 0); w.u(5, level); w.u1(0);
        w.u(4, 15); w.u(4, 15); w.u(16, p.max_width - 1); w.u(16, p.max_height - 1); w.u1(0); w.u1(c.use_128x128_superblock); w.u1(c.filter_intra); w.u1(c.intra_edge_filter); w.u1(c.interintra_compound); w.u1(c.masked_compound); w.u1(1); w.u1(c.dual_filter);
        w.u1(p.order_hint_bits != 0); if (p.order_hint_bits) { w.u1(c.jnt_comp); w.u1(c.enable_ref_frame_mvs); } w.u1(1); w.u1(1); if (p.order_hint_bits) w.u(3, p.order_hint_bits - 1); w.u1(1); w.u1(c.cdef); w.u1(c.restoration);
        w.u1(p.bitdepth > 8); if (p.seq_profile != 1) w.u1(p.format.mono_chrome); w.u1(0); w.u1(0); if (!p.format.mono_chrome) { w.u(2, 0); w.u1(1); } w.u1(c.film_grain); w.stop(); return w.b;
    }

    // numbers of the global motion: the reverse of decode_signed_subexp_with_ref
    static void subexp(BitWriter &w, uint32_t n, uint32_t v) { for (uint32_t i = 0, mk = 0;; i++) { const uint32_t b = i ? 3 + i - 1 : 3, a = 1u << b; if (n <= mk + 3 * a) { ns(w, n - mk, v - mk); return; } const bool more = v >= mk + a; w.u1(more); if (!more) { w.u(b, v - mk); return; } mk += a; } }
    static uint32_t recenter(uint32_t r, uint32_t v) { return v > 2 * r ? v : v >= r ? (v - r) * 2 : (r - v) * 2 - 1; }
    static void global(BitWriter &w, int type, int idx, int v, int prev, bool hp) {
        int bits = 12, prec = 15; if (idx < 2) { if (type == 1) { bits = 9 - !hp; prec = 3 - !hp; } else prec = 6; }
        const int diff = 16 - prec, sub = idx % 3 == 2 ? 1 << prec : 0, mx = 1 << bits, low = -mx; const int r = (prev >> diff) - sub, x = (v >> diff) - sub; const uint32_t n = 2 * mx + 1, R = r - low, X = x - low;
        subexp(w, n, R * 2 <= n ? recenter(R, X) : recenter(n - 1 - R, n - 1 - X));
    }
    static int dist(const P &p, int a, int b) { if (!p.order_hint_bits) return 0; int d = a - b; const int m = 1 << (p.order_hint_bits - 1); return (d & (m - 1)) - (d & m); }

    static const char *make_frame(BitWriter &w, const P &p, uint8_t refresh, const uint8_t *ref, const Known *refs, const Known &prev) {
        const auto &c = p.coding; const bool hidden_key = p.format.frame_type == KEYF && refresh != 0xFF; const int type = hidden_key ? INTRA : p.format.frame_type == 3 ? INTER : p.format.frame_type; const bool intra = type == KEYF || type == INTRA, mono = p.format.mono_chrome;
        w.u1(0); w.u(2, type); w.u1(1); if (type != KEYF) w.u1(0); w.u1(c.disable_cdf_update); w.u1(c.screen_content_tools); if (c.screen_content_tools) w.u1(c.integer_mv); const bool whole = c.screen_content_tools && c.integer_mv, sized = p.width != p.max_width || p.height != p.max_height;
        w.u1(sized); w.u(p.order_hint_bits, p.order_hint); if (!intra) w.u(3, p.primary_ref_frame > 7 ? 7 : p.primary_ref_frame); if (type != KEYF) w.u(8, refresh);
        const uint32_t FW = c.superres && p.superres_denom > 8 ? (p.width * 8 + p.superres_denom / 2) / p.superres_denom : p.width;
        auto size = [&]() { if (sized) { w.u(16, p.width - 1); w.u(16, p.height - 1); } w.u1(c.superres); if (c.superres) w.u(3, p.superres_denom - 9); w.u1(0); };
        if (intra) { size(); if (c.screen_content_tools && FW == p.width) w.u1(c.intrabc); }
        else {
            if (p.order_hint_bits) w.u1(0); for (int i = 0; i < 7; i++) w.u(3, ref[i]); if (sized) for (int i = 0; i < 7; i++) w.u1(0); size();
            if (!whole) w.u1(c.high_precision_mv); w.u1(p.interp_filter == 4); if (p.interp_filter != 4) w.u(2, p.interp_filter); w.u1(c.switchable_motion_mode); if (p.order_hint_bits && c.enable_ref_frame_mvs) w.u1(c.use_ref_frame_mvs);
        }
        const bool ibc = intra && c.screen_content_tools && FW == p.width && c.intrabc; if (!c.disable_cdf_update) w.u1(c.disable_frame_end_update_cdf);
        { // tiles
            const int sh = c.use_128x128_superblock ? 5 : 4, lg = sh + 2, mc = 2 * ((FW + 7) >> 3), mr = 2 * ((p.height + 7) >> 3), sc = (mc + (1 << sh) - 1) >> sh, sr = (mr + (1 << sh) - 1) >> sh, maxw = 4096 >> lg; int area = 4096 * 2304 >> (2 * lg);
            const int C = p.tiles.cols, R = p.tiles.rows; if (C < 1 || R < 1 || C > 64 || R > 64) return "number of tiles"; const int minc = log2of(maxw, sc), maxc = log2of(1, min(sc, 64)), maxr = log2of(1, min(sr, 64)), mint = max(minc, log2of(area, sr * sc));
            auto even = [](const USHORT *l, int n, int all, int k) { const int t = (all + (1 << k) - 1) >> k; int s = 0; for (int i = 0; i < n; i++) { if (l[i] != min(t, all - s)) return false; s += l[i]; } return s == all; };
            int kc = -1, kr = -1; for (int k = minc; k <= maxc && kc < 0; k++) if (even(p.tiles.widths, C, sc, k)) kc = k; const int cl = log2of(1, C), minr = max(mint - cl, 0); for (int k = minr; k <= maxr && kr < 0; k++) if (even(p.tiles.heights, R, sr, k)) kr = k;
            if (kc >= 0 && kr >= 0) { w.u1(1); for (int k = minc; k < kc; k++) w.u1(1); if (kc < maxc) w.u1(0); for (int k = minr; k < kr; k++) w.u1(1); if (kr < maxr) w.u1(0); }
            else {
                w.u1(0); int s = 0, wide = 1; for (int i = 0; i < C; i++) { const int m = min(sc - s, maxw), t = p.tiles.widths[i]; if (t < 1 || t > m) return "tile width"; ns(w, m, t - 1); s += t; wide = max(wide, t); } if (s != sc) return "tile widths";
                area = mint > 0 ? (sr * sc) >> (mint + 1) : sr * sc; const int maxh = max(area / wide, 1); s = 0; for (int i = 0; i < R; i++) { const int m = min(sr - s, maxh), t = p.tiles.heights[i]; if (t < 1 || t > m) return "tile height"; ns(w, m, t - 1); s += t; } if (s != sr) return "tile heights";
            }
            const int rl = log2of(1, R); if (cl || rl) { w.u(cl + rl, p.tiles.context_update_id); w.u(2, 3); }
        }
        const auto &q = p.quantization; auto dq = [&](int v) { w.u1(v != 0); if (v) w.su(7, v); }; const bool nou = mono; w.u(8, q.base_qindex); dq(q.y_dc_delta_q);
        if (!nou) { const bool d = q.u_dc_delta_q != q.v_dc_delta_q || q.u_ac_delta_q != q.v_ac_delta_q; w.u1(d); dq(q.u_dc_delta_q); dq(q.u_ac_delta_q); if (d) { dq(q.v_dc_delta_q); dq(q.v_ac_delta_q); } }
        const bool qm = q.qm_y < 16; w.u1(qm); if (qm) { w.u(4, q.qm_y); w.u(4, q.qm_u); if (!mono) w.u(4, q.qm_v); }
        const auto &s = p.segmentation; const bool alone = intra || p.primary_ref_frame > 6; w.u1(s.enabled);
        if (s.enabled) {
            bool data = true; if (!alone) { w.u1(s.update_map); if (s.update_map) w.u1(s.temporal_update); w.u1(1); } // the values are always written out
            static const int B[8] = { 8, 6, 6, 6, 6, 3, 0, 0 }; if (data) for (int i = 0; i < 8; i++) for (int j = 0; j < 8; j++) { const bool on = s.feature_mask[i].mask >> j & 1; w.u1(on); if (on && B[j]) { if (j < 5) w.su(B[j] + 1, s.feature_data[i][j]); else w.u(B[j], s.feature_data[i][j]); } }
        }
        if (q.base_qindex) { w.u1(q.delta_q_present); if (q.delta_q_present) w.u(2, q.delta_q_res); } const auto &l = p.loop_filter;
        if (q.base_qindex && q.delta_q_present && !ibc) { w.u1(l.delta_lf_present); if (l.delta_lf_present) { w.u(2, l.delta_lf_res); w.u1(l.delta_lf_multi); } }
        bool lossless = !q.y_dc_delta_q && !q.u_dc_delta_q && !q.v_dc_delta_q && !q.u_ac_delta_q && !q.v_ac_delta_q; if (lossless) for (int i = 0; i < 8; i++) { int x = q.base_qindex; if (s.enabled && s.feature_mask[i].alt_q) x = max(0, min(255, x + s.feature_data[i][0])); if (x) lossless = false; }
        if (!lossless && !ibc) {
            w.u(6, l.filter_level[0]); w.u(6, l.filter_level[1]); if (!mono && (l.filter_level[0] || l.filter_level[1])) { w.u(6, l.filter_level_u); w.u(6, l.filter_level_v); } w.u(3, l.sharpness_level); w.u1(l.mode_ref_delta_enabled);
            if (l.mode_ref_delta_enabled) { w.u1(1); for (int i = 0; i < 8; i++) { w.u1(1); w.su(7, l.ref_deltas[i]); } for (int i = 0; i < 2; i++) { w.u1(1); w.su(7, l.mode_deltas[i]); } }
            if (c.cdef) { w.u(2, p.cdef.damping); w.u(2, p.cdef.bits); for (int i = 0; i < 1 << p.cdef.bits; i++) { w.u(4, p.cdef.y_strengths[i].primary); w.u(2, p.cdef.y_strengths[i].secondary); if (!mono) { w.u(4, p.cdef.uv_strengths[i].primary); w.u(2, p.cdef.uv_strengths[i].secondary); } } }
        }
        if (!(lossless && FW == p.width) && !ibc && c.restoration) {
            static const uint8_t T[4] = { 0, 2, 3, 1 }; bool any = false, col = false; for (int i = 0; i < (mono ? 1 : 3); i++) { const int t = l.frame_restoration_type[i] & 3; w.u(2, T[t]); if (t) { any = true; if (i) col = true; } }
            if (any) { const int k = l.log2_restoration_unit_size[0] - 6; if (k < 0 || k > 2) return "restoration unit"; if (c.use_128x128_superblock) w.u1(k == 2); else { w.u1(k > 0); if (k) w.u1(k == 2); } if (col) w.u1(l.log2_restoration_unit_size[1] < l.log2_restoration_unit_size[0]); }
        }
        if (!lossless) w.u1(c.tx_mode == 2); if (!intra) w.u1(c.reference_mode);
        if (!intra && c.reference_mode && p.order_hint_bits) { // is "skip mode" possible at all? only then its flag is there
            int f = -1, b = -1, fh = 0, bh = 0; for (int i = 0; i < 7; i++) { const int h = refs[i].hint, d = dist(p, h, p.order_hint); if (d < 0) { if (f < 0 || dist(p, h, fh) > 0) { f = i; fh = h; } } else if (d > 0 && (b < 0 || dist(p, h, bh) < 0)) { b = i; bh = h; } }
            bool ok = f >= 0 && b >= 0; if (f >= 0 && b < 0) { int f2 = -1, h2 = 0; for (int i = 0; i < 7; i++) { const int h = refs[i].hint; if (dist(p, h, fh) < 0 && (f2 < 0 || dist(p, h, h2) > 0)) { f2 = i; h2 = h; } } ok = f2 >= 0; } if (ok) w.u1(c.skip_mode);
        }
        if (!intra) w.u1(c.warped_motion); w.u1(c.reduced_tx_set);
        if (!intra) for (int i = 0; i < 7; i++) {
            const auto &g = p.frame_refs[i]; const int t = g.wmtype; w.u1(t != 0); if (!t) continue; w.u1(t == 2); if (t != 2) w.u1(t == 1); const int *o = prev.gm[i]; const bool hp = !whole && c.high_precision_mv;
            if (t >= 2) { global(w, t, 2, g.wmmat[2], o[2], hp); global(w, t, 3, g.wmmat[3], o[3], hp); if (t == 3) { global(w, t, 4, g.wmmat[4], o[4], hp); global(w, t, 5, g.wmmat[5], o[5], hp); } } global(w, t, 0, g.wmmat[0], o[0], hp); global(w, t, 1, g.wmmat[1], o[1], hp);
        }
        if (c.film_grain) {
            const auto &g = p.film_grain; w.u1(g.apply_grain);
            if (g.apply_grain) {
                w.u(16, g.grain_seed); if (type == INTER) w.u1(1); const int ny = min((int)g.num_y_points, 14), nb = min((int)g.num_cb_points, 10), nr = min((int)g.num_cr_points, 10); w.u(4, ny); for (int i = 0; i < ny; i++) { w.u(8, g.scaling_points_y[i][0]); w.u(8, g.scaling_points_y[i][1]); }
                if (!mono) w.u1(g.chroma_scaling_from_luma); const bool fl = !mono && g.chroma_scaling_from_luma, none = mono || fl || !ny;
                if (!none) { w.u(4, nb); for (int i = 0; i < nb; i++) { w.u(8, g.scaling_points_cb[i][0]); w.u(8, g.scaling_points_cb[i][1]); } w.u(4, nr); for (int i = 0; i < nr; i++) { w.u(8, g.scaling_points_cr[i][0]); w.u(8, g.scaling_points_cr[i][1]); } }
                w.u(2, g.scaling_shift_minus8); w.u(2, g.ar_coeff_lag); const int L = 2 * g.ar_coeff_lag * (g.ar_coeff_lag + 1), H = L + (ny ? 1 : 0); if (ny) for (int i = 0; i < L; i++) w.u(8, g.ar_coeffs_y[i]); if (fl || (!none && nb)) for (int i = 0; i < H; i++) w.u(8, g.ar_coeffs_cb[i]); if (fl || (!none && nr)) for (int i = 0; i < H; i++) w.u(8, g.ar_coeffs_cr[i]);
                w.u(2, g.ar_coeff_shift_minus6); w.u(2, g.grain_scale_shift); if (!none && nb) { w.u(8, g.cb_mult); w.u(8, g.cb_luma_mult); w.u(9, g.cb_offset); } if (!none && nr) { w.u(8, g.cr_mult); w.u(8, g.cr_luma_mult); w.u(9, g.cr_offset); } w.u1(g.overlap_flag); w.u1(g.clip_to_restricted_range);
            }
        }
        w.align(); return nullptr;
    }
    static const char *packet(Bytes &o, const P &p, uint8_t refresh, const uint8_t *ref, const Known *refs, const Known &prev, const Bytes &tiles, const Bytes *sq) {
        BitWriter w; if (const char *e = make_frame(w, p, refresh, ref, refs, prev)) return e; o.push_back(0x12); o.push_back(0); if (sq) obu(o, 1, *sq); obu(o, 6, w.b, &tiles); return nullptr;
    }
    static Known plain() { Known k = {}; for (auto &g : k.gm) g[2] = g[5] = 1 << 16; k.valid = true; return k; }

    // the picture held back is wanted now
    const char *force(Bytes &o) { o.clear(); if (late == NONE || late_out) return "nothing held back"; late_out = true; return late_packet(o, 0); }
    const char *late_packet(Bytes &o, uint8_t refresh) { Known r[7]; for (int i = 0; i < 7; i++) if (late_ref[i] != NONE) r[i] = late_known[i]; else r[i] = {}; return packet(o, late_p, refresh, late_ref, r, late_prev, late_tiles, nullptr); }

    // before = the picture before, if it has to go in first (*again: it came out already, only its store is missing). o = this picture; empty with *held: it waits for the next one
    const char *picture(Bytes &before, bool *again, Bytes &o, bool *held, const Bytes &pic, const Bytes &sl, size_t step, const Bytes &bits, bool *key) {
        if (pic.size() < sizeof(P)) return "no settings"; P p; memcpy(&p, pic.data(), sizeof p); before.clear(); o.clear(); *again = *held = false; if (!p.width || !p.height || !p.max_width || !p.max_height || p.width > p.max_width || p.height > p.max_height || p.max_width > 16384 || p.max_height > 16384 || p.order_hint_bits > 8) return "strange size";
        const uint8_t cur = p.CurrPicTextureIndex; const bool full = p.format.frame_type == KEYF && p.format.show_frame, intra = p.format.frame_type == KEYF || p.format.frame_type == INTRA; *key = full;
        // the tiles, in their order, each but the last with its length in front
        const int C = p.tiles.cols, n = C * p.tiles.rows; if (n < 1 || n > 4096) return "number of tiles"; std::vector<DXVA_Tile_AV1> t(n); std::vector<bool> got(n);
        for (size_t i = 0; i + step <= sl.size(); i += step) { DXVA_Tile_AV1 x; memcpy(&x, sl.data() + i, sizeof x); const int k = x.row * C + x.column; if (x.column >= C || k >= n || x.DataOffset > bits.size() || x.DataSize > bits.size() - x.DataOffset || !x.DataSize) return "tile outside the data"; t[k] = x; got[k] = true; }
        Bytes tiles; if (n > 1) tiles.push_back(0); for (int k = 0; k < n; k++) { if (!got[k]) return "tile missing"; if (k < n - 1) { const uint32_t v = t[k].DataSize - 1; for (int b = 0; b < 4; b++) tiles.push_back((uint8_t)(v >> 8 * b)); } tiles.insert(tiles.end(), bits.begin() + t[k].DataOffset, bits.begin() + t[k].DataOffset + t[k].DataSize); }

        auto needed = [&](uint8_t x) { if (x == NONE) return false; for (uint8_t m : p.RefFrameMapTextureIndex) if (m == x) return true; return false; };
        auto free_store = [&]() { for (int i = 0; i < 8; i++) if (!needed(store[i])) return i; for (int i = 0; i < 8; i++) for (int j = 0; j < i; j++) if (store[i] == store[j]) return i; return -1; };
        if (late != NONE) {
            const uint8_t was = late; const bool keep = !full && needed(was), out = late_out; int f = -1; if (keep && (f = free_store()) < 0) return "no store left"; late = NONE; late_out = false;
            if (keep || !out) { if (const char *e = late_packet(before, keep ? (uint8_t)(1 << f) : 0)) { before.clear(); return e; } if (keep) store[f] = was; *again = out; }
        }
        uint8_t ref[7]; Known refs[7]; memset(ref, 0, sizeof ref); for (Known &k : refs) k = {};
        if (!intra) for (int i = 0; i < 7; i++) { const uint8_t slot = p.frame_refs[i].Index, x = slot < 8 ? p.RefFrameMapTextureIndex[slot] : NONE; int f = -1; for (int j = 0; j < 8; j++) if (x != NONE && store[j] == x) { f = j; break; } if (f < 0) return "reference missing"; ref[i] = (uint8_t)f; refs[i] = known[x]; }
        const Known prev = !intra && p.primary_ref_frame < 7 ? refs[p.primary_ref_frame] : plain(); Bytes w = make_seq(p); const bool fresh = full || w != seq; if (!full && w != seq) return "new sequence without a key picture"; seq = w;
        Known &k = known[cur]; k = plain(); k.hint = p.order_hint; if (!intra) for (int i = 0; i < 7; i++) if (p.frame_refs[i].wmtype) for (int j = 0; j < 6; j++) k.gm[i][j] = p.frame_refs[i].wmmat[j];
        for (uint8_t &x : store) if (x == cur) x = NONE; uint8_t refresh = 0;
        if (full) { refresh = 0xFF; memset(store, cur, sizeof store); } else { const int f = free_store(); if (f >= 0) { refresh = (uint8_t)(1 << f); store[f] = cur; } else { late = cur; late_p = p; late_tiles = tiles; memcpy(late_ref, ref, sizeof ref); memcpy(late_known, refs, sizeof refs); late_prev = prev; late_out = false; *held = true; return nullptr; } }
        return packet(o, p, refresh, ref, refs, prev, tiles, fresh ? &seq : nullptr);
    }
    Known late_known[7];
};
