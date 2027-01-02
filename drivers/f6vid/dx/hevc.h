// HEVC: as with H.264 the headers (VPS, SPS, PPS) are written anew. Windows does not hand over the lists of reference sets from the SPS that the slices point into,
// so every slice header is rewritten too: the reference pictures stand in it in full, taken from the picture's settings.
#pragma once
#include "bits.h"
#include <windows.h>
#include <dxva.h>
#include <map>

struct Hevc {
    Bytes sps; std::map<uint32_t, Bytes> pps;
    void reset() { sps.clear(); pps.clear(); }
    static uint32_t log2up(uint32_t v) { uint32_t l = 0; while ((1u << l) < v) l++; return l; }
    typedef DXVA_PicParams_HEVC P;

    static void level(BitWriter &w, const P &p) {
        const bool ten = p.bit_depth_luma_minus8 || p.bit_depth_chroma_minus8; const uint32_t c = 3 + p.log2_min_luma_coding_block_size_minus3; const uint64_t area = ((uint64_t)p.PicWidthInMinCbsY << c) * ((uint64_t)p.PicHeightInMinCbsY << c);
        w.u(2, 0); w.u1(0); w.u(5, ten ? 2 : 1); w.u(32, ten ? 0x20000000 : 0x60000000); w.u1(1); w.u1(0); w.u1(0); w.u1(1); w.u(32, 0); w.u(12, 0); w.u(8, area <= 8912896 ? 153 : 183);
    }
    static Bytes make_vps(const P &p) {
        BitWriter w; w.u(4, 0); w.u(2, 3); w.u(6, 0); w.u(3, 0); w.u1(1); w.u(16, 0xFFFF); level(w, p); w.u1(1); w.ue(p.sps_max_dec_pic_buffering_minus1); w.ue(p.sps_max_dec_pic_buffering_minus1); w.ue(0);
        w.u(6, 0); w.ue(0); w.u1(0); w.u1(0); w.stop(); return w.b;
    }
    static Bytes make_sps(const P &p) {
        const uint32_t c = 3 + p.log2_min_luma_coding_block_size_minus3; BitWriter w; w.u(4, 0); w.u(3, 0); w.u1(1); level(w, p); w.ue(0); w.ue(p.chroma_format_idc); w.ue((uint32_t)p.PicWidthInMinCbsY << c); w.ue((uint32_t)p.PicHeightInMinCbsY << c); w.u1(0);
        w.ue(p.bit_depth_luma_minus8); w.ue(p.bit_depth_chroma_minus8); w.ue(p.log2_max_pic_order_cnt_lsb_minus4); w.u1(1); w.ue(p.sps_max_dec_pic_buffering_minus1); w.ue(p.sps_max_dec_pic_buffering_minus1); w.ue(0);
        w.ue(p.log2_min_luma_coding_block_size_minus3); w.ue(p.log2_diff_max_min_luma_coding_block_size); w.ue(p.log2_min_transform_block_size_minus2); w.ue(p.log2_diff_max_min_transform_block_size); w.ue(p.max_transform_hierarchy_depth_inter); w.ue(p.max_transform_hierarchy_depth_intra);
        w.u1(p.scaling_list_enabled_flag); if (p.scaling_list_enabled_flag) w.u1(0); // the lists stand in the PPS
        w.u1(p.amp_enabled_flag); w.u1(p.sample_adaptive_offset_enabled_flag); w.u1(p.pcm_enabled_flag);
        if (p.pcm_enabled_flag) { w.u(4, p.pcm_sample_bit_depth_luma_minus1); w.u(4, p.pcm_sample_bit_depth_chroma_minus1); w.ue(p.log2_min_pcm_luma_coding_block_size_minus3); w.ue(p.log2_diff_max_min_pcm_luma_coding_block_size); w.u1(p.pcm_loop_filter_disabled_flag); }
        w.ue(0); w.u1(p.long_term_ref_pics_present_flag); if (p.long_term_ref_pics_present_flag) w.ue(0); w.u1(p.sps_temporal_mvp_enabled_flag); w.u1(p.strong_intra_smoothing_enabled_flag); w.u1(0); w.u1(0); w.stop(); return w.b;
    }
    static Bytes make_pps(const P &p, const DXVA_Qmatrix_HEVC *q, uint32_t id) {
        BitWriter w; w.ue(id); w.ue(0); w.u1(p.dependent_slice_segments_enabled_flag); w.u1(p.output_flag_present_flag); w.u(3, p.num_extra_slice_header_bits); w.u1(p.sign_data_hiding_enabled_flag); w.u1(p.cabac_init_present_flag);
        w.ue(p.num_ref_idx_l0_default_active_minus1); w.ue(p.num_ref_idx_l1_default_active_minus1); w.se(p.init_qp_minus26); w.u1(p.constrained_intra_pred_flag); w.u1(p.transform_skip_enabled_flag); w.u1(p.cu_qp_delta_enabled_flag); if (p.cu_qp_delta_enabled_flag) w.ue(p.diff_cu_qp_delta_depth);
        w.se(p.pps_cb_qp_offset); w.se(p.pps_cr_qp_offset); w.u1(p.pps_slice_chroma_qp_offsets_present_flag); w.u1(p.weighted_pred_flag); w.u1(p.weighted_bipred_flag); w.u1(p.transquant_bypass_enabled_flag); w.u1(p.tiles_enabled_flag); w.u1(p.entropy_coding_sync_enabled_flag);
        if (p.tiles_enabled_flag) {
            w.ue(p.num_tile_columns_minus1); w.ue(p.num_tile_rows_minus1); w.u1(p.uniform_spacing_flag);
            if (!p.uniform_spacing_flag) { for (int i = 0; i < p.num_tile_columns_minus1 && i < 19; i++) w.ue(p.column_width_minus1[i]); for (int i = 0; i < p.num_tile_rows_minus1 && i < 21; i++) w.ue(p.row_height_minus1[i]); } w.u1(p.loop_filter_across_tiles_enabled_flag);
        }
        w.u1(p.pps_loop_filter_across_slices_enabled_flag); w.u1(1); w.u1(p.deblocking_filter_override_enabled_flag); w.u1(p.pps_deblocking_filter_disabled_flag); if (!p.pps_deblocking_filter_disabled_flag) { w.se(p.pps_beta_offset_div2); w.se(p.pps_tc_offset_div2); }
        const bool lists = p.scaling_list_enabled_flag && q; w.u1(lists);
        if (lists) for (int s = 0; s < 4; s++) for (int m = 0; m < (s == 3 ? 2 : 6); m++) {
            const uint8_t *l = s == 0 ? q->ucScalingLists0[m] : s == 1 ? q->ucScalingLists1[m] : s == 2 ? q->ucScalingLists2[m] : q->ucScalingLists3[m]; int last = 8; w.u1(1);
            if (s > 1) { last = s == 2 ? q->ucScalingListDCCoefSizeID2[m] : q->ucScalingListDCCoefSizeID3[m]; w.se(last - 8); } for (int i = 0; i < (s ? 64 : 16); i++) { w.se((int8_t)(l[i] - last)); last = l[i]; }
        }
        w.u1(p.lists_modification_present_flag); w.ue(p.log2_parallel_merge_level_minus2); w.u1(p.slice_segment_header_extension_present_flag); w.u1(0); w.stop(); return w.b;
    }

    // the reference pictures of this picture, as distances
    struct Refs { struct E { int poc; bool used; }; std::vector<E> before, after, lt; uint32_t used = 0; };
    static bool refs(const P &p, Refs &r) {
        bool cur[15] = {}; auto mark = [&](const UCHAR *l) { for (int i = 0; i < 8; i++) if (l[i] < 15) { cur[l[i]] = true; r.used++; } }; mark(p.RefPicSetStCurrBefore); mark(p.RefPicSetStCurrAfter); mark(p.RefPicSetLtCurr);
        for (int i = 0; i < 8; i++) if (p.RefPicSetLtCurr[i] < 15) r.lt.push_back({ p.PicOrderCntValList[p.RefPicSetLtCurr[i]], true }); // these keep their order
        for (int i = 0; i < 15; i++) if (p.RefPicList[i].bPicEntry != 0xFF) { const int poc = p.PicOrderCntValList[i]; if (p.RefPicList[i].AssociatedFlag) { if (!cur[i]) r.lt.push_back({ poc, false }); } else if (poc < p.CurrPicOrderCntVal) r.before.push_back({ poc, cur[i] }); else if (poc > p.CurrPicOrderCntVal) r.after.push_back({ poc, cur[i] }); }
        auto sort = [](std::vector<Refs::E> &v, bool down) { for (size_t i = 1; i < v.size(); i++) for (size_t j = i; j && (down ? v[j].poc > v[j - 1].poc : v[j].poc < v[j - 1].poc); j--) std::swap(v[j], v[j - 1]); }; sort(r.before, true); sort(r.after, false); return r.before.size() + r.after.size() + r.lt.size() <= 16;
    }

    // one slice: header read, written anew, data appended as it is
    static const char *slice(Bytes &o, const uint8_t *d, size_t n, const P &p, const Refs &rf, uint32_t *pid) {
        const uint32_t type = d[0] >> 1 & 63; const bool irap = type >= 16 && type <= 23, idr = type == 19 || type == 20; BitReader r(d + 2, n - 2, true); BitWriter w;
        auto copy = [&](uint32_t k) { uint32_t v = r.u(k); w.u(k, v); return v; }; auto cue = [&]() { uint32_t v = r.ue(); w.ue(v); return v; }; auto cse = [&]() { int32_t v = r.se(); w.se(v); return v; };
        const bool first = copy(1); if (irap) copy(1); *pid = cue(); bool dependent = false; const uint32_t c = 3 + p.log2_min_luma_coding_block_size_minus3 + p.log2_diff_max_min_luma_coding_block_size, m = 3 + p.log2_min_luma_coding_block_size_minus3;
        const uint32_t W = (((uint32_t)p.PicWidthInMinCbsY << m) + (1u << c) - 1) >> c, H = (((uint32_t)p.PicHeightInMinCbsY << m) + (1u << c) - 1) >> c;
        if (!first) { if (p.dependent_slice_segments_enabled_flag) dependent = copy(1); copy(log2up(W * H)); }
        if (!dependent) {
            copy(p.num_extra_slice_header_bits); const uint32_t kind = cue(); if (kind > 2) return "slice kind"; if (p.output_flag_present_flag) { r.u1(); w.u1(1); } if (p.separate_colour_plane_flag) copy(2); bool mvp = false; uint32_t total = rf.used;
            if (!idr) {
                const uint32_t lb = p.log2_max_pic_order_cnt_lsb_minus4 + 4; copy(lb);
                if (!r.u1()) { // a set of its own
                    if (p.num_short_term_ref_pic_sets && r.u1()) { r.ue(); r.u1(); r.ue(); for (int j = 0; j <= p.ucNumDeltaPocsOfRefRpsIdx; j++) if (!r.u1()) r.u1(); }
                    else { uint32_t a = r.ue(), b = r.ue(); if (a + b > 16) return "reference set"; for (uint32_t i = 0; i < a + b; i++) { r.ue(); r.u1(); } }
                } else if (p.num_short_term_ref_pic_sets > 1) r.u(log2up(p.num_short_term_ref_pic_sets));
                w.u1(0); w.ue((uint32_t)rf.before.size()); w.ue((uint32_t)rf.after.size()); uint32_t last = p.CurrPicOrderCntVal; for (auto &e : rf.before) { w.ue(last - (uint32_t)e.poc - 1); w.u1(e.used); last = e.poc; } last = p.CurrPicOrderCntVal; for (auto &e : rf.after) { w.ue((uint32_t)e.poc - last - 1); w.u1(e.used); last = e.poc; }
                if (p.long_term_ref_pics_present_flag) {
                    uint32_t a = p.num_long_term_ref_pics_sps ? r.ue() : 0, b = r.ue(); if (a + b > 32) return "long references"; for (uint32_t i = 0; i < a + b; i++) { if (i < a) { if (p.num_long_term_ref_pics_sps > 1) r.u(log2up(p.num_long_term_ref_pics_sps)); } else { r.u(lb); r.u1(); } if (r.u1()) r.ue(); }
                    w.ue((uint32_t)rf.lt.size()); int sum = 0; const int M = 1 << lb;
                    for (auto &e : rf.lt) { w.u(lb, (uint32_t)e.poc & (M - 1)); w.u1(e.used); const int cyc = (int)(((int64_t)(p.CurrPicOrderCntVal & ~(M - 1)) - (e.poc & ~(M - 1))) / M); if (cyc >= sum) { w.u1(1); w.ue(cyc - sum); sum = cyc; } else w.u1(0); }
                }
                if (p.sps_temporal_mvp_enabled_flag) mvp = copy(1);
            }
            bool sl = false, sc = false; if (p.sample_adaptive_offset_enabled_flag) { sl = copy(1); if (p.chroma_format_idc && !p.separate_colour_plane_flag) sc = copy(1); }
            if (kind != 2) { // 0 = B, 1 = P
                const bool B = kind == 0; uint32_t l0 = p.num_ref_idx_l0_default_active_minus1 + 1, l1 = p.num_ref_idx_l1_default_active_minus1 + 1; if (copy(1)) { l0 = cue() + 1; if (B) l1 = cue() + 1; } if (l0 > 16 || l1 > 16) return "number of references";
                if (p.lists_modification_present_flag && total > 1) { const uint32_t b = log2up(total); if (copy(1)) for (uint32_t i = 0; i < l0; i++) copy(b); if (B && copy(1)) for (uint32_t i = 0; i < l1; i++) copy(b); }
                if (B) copy(1); if (p.cabac_init_present_flag) copy(1); if (mvp) { bool c0 = true; if (B) c0 = copy(1); if ((c0 && l0 > 1) || (!c0 && l1 > 1)) cue(); }
                if ((p.weighted_pred_flag && !B) || (p.weighted_bipred_flag && B)) {
                    const bool chroma = p.chroma_format_idc && !p.separate_colour_plane_flag; cue(); if (chroma) cse();
                    for (int k = 0; k < (B ? 2 : 1); k++) { const uint32_t l = k ? l1 : l0; uint32_t y = 0, u = 0; for (uint32_t i = 0; i < l; i++) y |= copy(1) << i; if (chroma) for (uint32_t i = 0; i < l; i++) u |= copy(1) << i; for (uint32_t i = 0; i < l; i++) { if (y >> i & 1) { cse(); cse(); } if (u >> i & 1) for (int j = 0; j < 4; j++) cse(); } }
                }
                cue();
            }
            cse(); if (p.pps_slice_chroma_qp_offsets_present_flag) { cse(); cse(); } bool off = p.pps_deblocking_filter_disabled_flag; if (p.deblocking_filter_override_enabled_flag && copy(1)) { off = copy(1); if (!off) { cse(); cse(); } }
            if (p.pps_loop_filter_across_slices_enabled_flag && (sl || sc || !off)) copy(1);
        }
        if (p.tiles_enabled_flag || p.entropy_coding_sync_enabled_flag) { const uint32_t k = cue(); if (k > 8192) return "entry points"; if (k) { const uint32_t b = cue() + 1; if (b > 32) return "entry points"; for (uint32_t i = 0; i < k; i++) copy(b); } }
        if (p.slice_segment_header_extension_present_flag) { const uint32_t k = cue(); if (k > 256) return "slice extension"; for (uint32_t i = 0; i < k; i++) copy(8); }
        if (r.over || !r.u1()) return "slice header not understood"; while (r.n & 7) if (r.u1()) return "slice header not understood"; w.stop(); nal(o, d, 2, w.b); o.insert(o.end(), r.p, d + n); return nullptr;
    }

    const char *picture(Bytes &o, const Bytes &pic, const Bytes &mat, const Bytes &sl, size_t step, const Bytes &bits, bool *key) {
        if (pic.size() < sizeof(P)) return "no settings"; P p; memcpy(&p, pic.data(), sizeof p); const DXVA_Qmatrix_HEVC *q = mat.size() >= sizeof *q ? (const DXVA_Qmatrix_HEVC *)mat.data() : nullptr; if (p.chroma_format_idc != 1) return "colour format";
        // sizes outside the standard (7.4.3.2: blocks of 8 to 64) would make shifts too wide, and log2up would never come to an end
        if (!p.PicWidthInMinCbsY || !p.PicHeightInMinCbsY || p.log2_min_luma_coding_block_size_minus3 > 3 || p.log2_diff_max_min_luma_coding_block_size > 3 - p.log2_min_luma_coding_block_size_minus3
            || ((uint32_t)p.PicWidthInMinCbsY << (3 + p.log2_min_luma_coding_block_size_minus3)) > 16384 || ((uint32_t)p.PicHeightInMinCbsY << (3 + p.log2_min_luma_coding_block_size_minus3)) > 16384) return "strange size";
        *key = false; Refs rf; if (!refs(p, rf)) return "too many references"; Bytes s; std::map<uint32_t, bool> seen;
        for (size_t i = 0; i + step <= sl.size(); i += step) {
            DXVA_Slice_HEVC_Short h; memcpy(&h, sl.data() + i, sizeof h); if (h.BSNALunitDataLocation >= bits.size() || h.SliceBytesInBuffer > bits.size() - h.BSNALunitDataLocation) return "slice outside the data"; if (h.wBadSliceChopping) return "slice in pieces";
            const uint8_t *d = bits.data() + h.BSNALunitDataLocation; size_t n = h.SliceBytesInBuffer, k = 0; while (k + 3 < n && !(d[k] == 0 && d[k + 1] == 0 && d[k + 2] == 1)) k++; if (k + 6 > n) return "slice without start"; k += 3;
            const uint32_t type = d[k] >> 1 & 63; if (type >= 16 && type <= 21) *key = true; uint32_t id = 0; if (const char *e = slice(s, d + k, n - k, p, rf, &id)) return e; if (id > 63) return "damaged slice"; seen[id] = true;
        }
        if (s.empty()) return "no slices";
        static const uint8_t HV[2] = { 0x40, 1 }, HS[2] = { 0x42, 1 }, HP[2] = { 0x44, 1 }; Bytes w = make_sps(p); if (*key || w != sps) { pps.clear(); sps = w; nal(o, HV, 2, make_vps(p)); nal(o, HS, 2, w); }
        for (auto &e : seen) { Bytes y = make_pps(p, q, e.first); Bytes &old = pps[e.first]; if (y != old) { old = y; nal(o, HP, 2, y); } }
        o.insert(o.end(), s.begin(), s.end()); return nullptr;
    }
};
