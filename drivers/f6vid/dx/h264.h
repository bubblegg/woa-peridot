// H.264: Windows hands over the picture's settings and the slices; the video unit wants the whole stream, so the two headers (SPS, PPS) are written anew from the settings
#pragma once
#include "bits.h"
#include <windows.h>
#include <dxva.h>
#include <map>

struct Avc {
    Bytes sps; std::map<uint32_t, Bytes> pps;
    void reset() { sps.clear(); pps.clear(); }

    static void list(BitWriter &w, const uint8_t *l, int n) { w.u1(1); int last = 8; for (int i = 0; i < n; i++) { w.se((int8_t)(l[i] - last)); last = l[i]; } }
    static Bytes make_sps(const DXVA_PicParams_H264 &p) {
        BitWriter w; w.u(8, 100); w.u(8, 0); w.u(8, 52); w.ue(0); w.ue(p.chroma_format_idc); w.ue(p.bit_depth_luma_minus8); w.ue(p.bit_depth_chroma_minus8); w.u1(0); w.u1(0);
        w.ue(p.log2_max_frame_num_minus4); w.ue(p.pic_order_cnt_type);
        if (p.pic_order_cnt_type == 0) w.ue(p.log2_max_pic_order_cnt_lsb_minus4); else if (p.pic_order_cnt_type == 1) { w.u1(p.delta_pic_order_always_zero_flag); w.se(0); w.se(0); w.ue(0); }
        w.ue(p.num_ref_frames); w.u1(1); w.ue(p.wFrameWidthInMbsMinus1); w.ue((p.wFrameHeightInMbsMinus1 + 1) / (p.frame_mbs_only_flag ? 1 : 2) - 1); w.u1(p.frame_mbs_only_flag); if (!p.frame_mbs_only_flag) w.u1(p.MbaffFrameFlag);
        w.u1(p.direct_8x8_inference_flag); w.u1(0);
        w.u1(1); for (int i = 0; i < 8; i++) w.u1(0); // VUI: only the size of the picture memory
        w.u1(1); w.u1(1); w.ue(0); w.ue(0); w.ue(16); w.ue(16); const uint32_t d = p.num_ref_frames ? p.num_ref_frames : 1; w.ue(0); w.ue(d); w.stop(); return w.b;
    }
    static Bytes make_pps(const DXVA_PicParams_H264 &p, const DXVA_Qmatrix_H264 *q, uint32_t id) {
        BitWriter w; w.ue(id); w.ue(0); w.u1(p.entropy_coding_mode_flag); w.u1(p.pic_order_present_flag); w.ue(0); w.ue(p.num_ref_idx_l0_active_minus1); w.ue(p.num_ref_idx_l1_active_minus1);
        w.u1(p.weighted_pred_flag); w.u(2, p.weighted_bipred_idc); w.se(p.pic_init_qp_minus26); w.se(p.pic_init_qs_minus26); w.se(p.chroma_qp_index_offset); w.u1(p.deblocking_filter_control_present_flag); w.u1(p.constrained_intra_pred_flag); w.u1(p.redundant_pic_cnt_present_flag);
        w.u1(p.transform_8x8_mode_flag); bool flat = true; if (q) for (size_t i = 0; i < sizeof *q; i++) if (((const uint8_t *)q)[i] != 16) flat = false;
        w.u1(!flat); if (!flat) { for (auto &l : q->bScalingLists4x4) list(w, l, 16); if (p.transform_8x8_mode_flag) for (auto &l : q->bScalingLists8x8) list(w, l, 64); }
        w.se(p.second_chroma_qp_index_offset); w.stop(); return w.b;
    }
    // o = what the video unit gets for this picture. Slices as in the short form (the long form starts the same way, `step` = size of one entry)
    const char *picture(Bytes &o, const Bytes &pic, const Bytes &mat, const Bytes &sl, size_t step, const Bytes &bits, bool *key) {
        if (pic.size() < offsetof(DXVA_PicParams_H264, SliceGroupMap) || !step) return "no settings"; DXVA_PicParams_H264 p = {}; memcpy(&p, pic.data(), min(pic.size(), sizeof p));
        if (p.field_pic_flag) return "interlaced"; if (p.num_slice_groups_minus1) return "slice groups"; const DXVA_Qmatrix_H264 *q = mat.size() >= sizeof *q ? (const DXVA_Qmatrix_H264 *)mat.data() : nullptr;
        *key = false; Bytes s; std::map<uint32_t, bool> seen;
        for (size_t i = 0; i + step <= sl.size(); i += step) {
            DXVA_Slice_H264_Short h; memcpy(&h, sl.data() + i, sizeof h); if (h.BSNALunitDataLocation >= bits.size() || h.SliceBytesInBuffer > bits.size() - h.BSNALunitDataLocation) return "slice outside the data"; if (h.wBadSliceChopping) return "slice in pieces";
            const uint8_t *d = bits.data() + h.BSNALunitDataLocation; size_t n = h.SliceBytesInBuffer, k = 0; while (k + 3 < n && !(d[k] == 0 && d[k + 1] == 0 && d[k + 2] == 1)) k++; if (k + 5 > n) return "slice without start"; k += 3;
            if ((d[k] & 31) == 5) *key = true; BitReader r(d + k + 1, n - k - 1, true); r.ue(); r.ue(); const uint32_t id = r.ue(); if (r.over || id > 255) return "damaged slice"; seen[id] = true;
            static const uint8_t S[4] = { 0, 0, 0, 1 }; s.insert(s.end(), S, S + 4); s.insert(s.end(), d + k, d + n);
        }
        if (s.empty()) return "no slices";
        static const uint8_t H7 = 0x67, H8 = 0x68; Bytes w = make_sps(p); if (*key || w != sps) { pps.clear(); sps = w; nal(o, &H7, 1, w); }
        for (auto &e : seen) { Bytes y = make_pps(p, q, e.first); Bytes &old = pps[e.first]; if (y != old) { old = y; nal(o, &H8, 1, y); } }
        o.insert(o.end(), s.begin(), s.end()); return nullptr;
    }
};
