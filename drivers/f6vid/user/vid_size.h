// SPDX-License-Identifier: GPL-2.0-only
// Sizes of the working memory the video unit's firmware wants for decoding. The formulas are those of Linux' iris driver (iris_vpu_buffer.c/.h, Copyright (c) 2022-2024
// Qualcomm Innovation Center), written shorter; every function was compared with the original over many picture sizes.
#pragma once
#include <stdint.h>
namespace vsize {
typedef uint32_t u;
static inline u al(u v, u a) { return (v + a - 1) / a * a; }
static inline u d(u v, u n) { return (v + n - 1) / n; }
static inline u hi(u a, u b) { return a > b ? a : b; }
static inline u lo(u a, u b) { return a < b ? a : b; }
static inline u K(u v) { return al(v, 256); }                 // everything lies on 256 bytes
static const u PIPES = 2;                                     // this chip's unit (firmware "IRIS3_2P")
static const u HIST = 4096, PICS = 32, THRESHOLD = 1280 * 736;

static inline u yuv(u w, u h) { u n = al(w, 16) * al(h, 16); return (n <= THRESHOLD ? THRESHOLD * 3 : n * 3) >> 1; }
static inline u share(u v) { return K(v / PIPES) * PIPES; }
static inline u bin_h264(u w, u h) { u y = yuv(w, h); return share(y) + share(y * 3); }
static inline u bin_h265(u w, u h) { return 2 * share(yuv(w, h) * 2); }
static inline u bin_vp9(u w, u h) { u y = hi(al(w, 16) * al(h, 16) * 3 / 2, THRESHOLD * 3 >> 1); return (K(y / 2 * 2 / PIPES) + K(y * 3 / 2 * 2 / PIPES)) * PIPES; }

static inline u comv_h264(u w, u h, u n) {
    u mw = d(w, 16), mh = d(h, 16), rows = (mh + 1) >> 1;
    u zero = al(al(al(mw << 2, 16) * rows, 64) << 1, 512), col = al(al(al(mw << 7, 16) * rows, 64) << 1, 512);
    return (col + zero + 512) * n + 512;
}
static inline u comv_h265(u w, u h, u n) { return al(d(w, 16) * d(h, 16) << 8, 512) * n + 512; }
static inline u comv_av1(u w, u h, u n) { return 2 * K(hi(d(w, 64) * d(h, 64) * 512, d(w, 128) * d(h, 128) * 2816)) * n; }

static inline u persist_h264() { return K(512 * 288 + 3328 * 66 + PICS * 4096); }
static inline u persist_h265() { return K(1024 * 100 + 48 * 3072 + (128 * 32 + 1) * 4 + PICS * 4096); }
static inline u persist_vp9() { return K(36 * 3840) + K(((8192 + 63) >> 6) * ((4320 + 63) >> 6) * 8 * 8 * 2 * 8) + K(34) + K(3 * 128) + K(32 * 512) + K(32 * 6144) + HIST; }
static inline u persist_av1() { return K(768 * 2 + 512 + 16 * (65536 + 3328) + 16 * (1280 + 2 * 22784) + HIST + 512 * 16); }

static inline u non_comv_h264(u h) { u s = lo(d(al(h, 32), 16) * 48, 1800); return K(s * 128) + K(lo(s * 512, 1u << 20)) + K(PICS * 2048); }
static inline u non_comv_h265(u w, u h) {
    u blocks = al(w, 64) / 16 * (al(h, 64) / 16), s = lo(K(blocks * PICS), 3601);
    return K(K(2 * s * 64) + K(lo(2 * al(s, 4) * 256, 1u << 20)) + K(PICS * 20 * 22 * 4) + K(4 * blocks) + K(PICS * 2048) + HIST);
}

static inline u scaler_line(u w, u h) { u top = hi(K(al(w, 32) / 32 * 256) + 31 * 256, 32 * al(h, 8)), left = al(al(h, 8) / 2 * 64, 32); return 2 * top + 2 * left; }
static inline u qp(u w, u h) { return d(w, 64) * d(h, 64) * 128; }
static inline u line_h264(u w, u h) {
    u mw = d(w, 16), mh = d(h, 16);
    u s = K(640 * al(w, 16) * 3) + K(64 * mw) + K(64 * mh) * PIPES + K(16 * mw) + K(16 * mh) * PIPES + K(384 * mw) + K(mw << 7) + K(al(h, 16) * 32) * 2 + K(qp(w, h));
    return K(s + scaler_line(w, h));
}
static inline u line_h265(u w, u h) {
    u s = K(640 * (al(w, 64) + 8) * 2) + K(64 * (al(w, 64) / 16)) + K(64 * (al(h, 64) / 16)) * PIPES + K((h + 63) / 8 * 16) * PIPES + K(64 / 8 * 16 * ((w + 15) >> 4)) + K(384 * d(w, 16))
        + K(d(w, 64) * 128) + K(d(h, 64) * 128) * PIPES + K(al(h, 16) * 32) * 4 + K(qp(w, h));
    return K(s + scaler_line(w, h));
}
static inline u line_vp9(u w, u h) {
    u w64 = al(al(w, 8), 64), left_f = hi(d(h, 16) * 64, hi(d(h, 32) * 64, d(h, 64) * 64)), left_s = hi(d(h, 16) * 16, hi(d(h, 32) * 16, d(h, 64) * 16));
    u s = K(left_f) * PIPES + K(left_s) * PIPES + K((w64 >> 6) * 512 + 256) + K((al(w, 64) + 8) * 20) + 2 * K(al(al(h, 8) / 2 * 64, 32)) + K(d(w, 16) * 64) + K((w64 >> 6) * 176) + K((w64 + 8) * 20) + K(qp(w, h));
    return s + scaler_line(w, h) + 4096;
}
static inline u line_av1(u w, u h) {
    u W = al(w, 128), H = al(h, 128), n = H / 64;
    u left = 32 * (H + n * 16) + 16 * (H / 2 + n * 8) * 2 + 24 * (H + n * 16) + 24 * (H / 2 + n * 12) * 2 + 24 * (H + n * 16) + 16 * (H + n * 16) + 16 * (H / 2 + n * 12) * 2;
    u s = K(W * 20 + W / 2 * 12 * 2) + K(10 * d(w, 64) * 128 / 8) + K(left) * PIPES + K(16 * (H / 16 + n) + 48 * n) * PIPES + K(hi(d(h, 16), hi(d(h, 32), d(h, 64))) * 16) * PIPES + K(d(w, 8) * 16)
        + K(hi(d(w, 16) * 96, hi(d(w, 32) * 192, d(w, 64) * 384))) + K(hi(d(w, 64) * 1280, d(w, 128) * 2304)) + K(al(h, 8) / 2 * 64) * 2 + K(qp(w, h));
    u wr = hi(d(al(w, 128), 32) + 63, d(al(w, 256), 48) + 63) * 256;
    return K((K(s + wr) + scaler_line(w, h)) * 2);
}

static inline u pg(u v) { return al(v, 4096); }
// the unit's own compressed picture format, 8 bit and 10 bit
static inline u tiled8(u w, u h) { u s = al(w, 128); return pg(s * al(h, 32)) + pg(s * al((h + 1) >> 1, 32)) + pg(al(d(w, 32), 64) * al(d(h, 8), 16)) + pg(al(d((w + 1) >> 1, 16), 64) * al(d((h + 1) >> 1, 8), 16)); }
// 192 is no power of two, but the original rounds up to it with a bit mask (mostly more than needed) and elsewhere to 128 first: the largest of all counts
static inline u tiled10(u w, u h) { u s = hi(al(al(w, 192) * 4 / 3, 256), hi(al(((w + 191) & ~191u) * 4 / 3, 256), al(al(w, 128) * 4 / 3, 256))); return pg(s * al(h, 16)) + pg(s * al((h + 1) >> 1, 16)) + pg(al(d(w, 48), 64) * al(d(h, 4), 16)) + pg(al(d((w + 1) >> 1, 24), 64) * al(d((h + 1) >> 1, 4), 16)); }
static inline u partial_av1(u w, u h) { return K(hi(tiled8(w, h), tiled10(w, h))); }
// plain picture: NV12, with ten bits P010
static inline u plain(u w, u h, bool ten) { u s = al(w, 128) * (ten ? 2 : 1), r = al(h, 32); return pg(s * r + s * (r / 2)); }
static inline u stream(u w, u h, bool vp9) { bool big = al(w, 16) * al(h, 16) > 4096 * 2304; return pg((big ? 138240u : 36864u) * 256 * 3 / 2 / (big ? 4 : vp9 ? 1 : 2)); }

// ---- encoding. `block`: 16 for H.264, 32 for HEVC. `refs`: pictures kept inside including the one being written: 2, with B pictures 3 (Qualcomm's driver; Linux counts one less)
static const u RC_PICS = 6;
static inline u enc_bits(u w, u h, bool fixed) { u n = (al(w, 32) / 16) * (al(h, 32) / 16), f = w * h * 3; f = n < 3680 ? f * 2 : n <= 36864 ? f / 4 : f / 8; if (fixed) f *= 2; return al(f * 5 / 4, 4096); }
static inline u enc_bin(u w, u h, bool two, u block, bool fixed) { u b = two ? K(enc_bits(w, h, fixed) * 17 / 10) : K(al(w, block) * al(h, block) * 3); return K(64 * ((w + 32) * (h + 32) >> 10) + 384 + b) * PIPES * (two ? 3 : 1) + 512; }
static inline u enc_comv(u w, u h, u block, u refs) { u n = d(w, block) * d(h, block); return K(block == 32 ? 16 * (4 * n + 32) : 48 * (n + 32)) * refs + K((d(w, 16) + 7) / 8 * 32 * d(h, 16)) * RC_PICS; }
static inline u enc_non_comv(u w, u h, u block) {
    u x = d(w, block), y = d(h, block), n = x * y, rc = al(K((256 + 16 * (14 + (y + 7) / 8)) * 11) * PIPES, 512) * RC_PICS;
    return K(256 + 16 * n) + 20480 + 6144 + rc + K(256 + 4 * n) + K(256 + n / 8) + 98304 + 2816 + 2 * K(16 * ((y * (x + 8) + 7) / 8)) + K(al(2 * n, 8) * 3) + (block == 32 ? 256 : 0);
}
static inline u enc_line(u w, u h, u block) {
    w = al(w, block); h = al(h, block); const u big = 256 << (PIPES - 1), m = hi(w, h);
    u left = block == 32 ? (h + 32) / 32 * 64 : (h + 15) / 16 * 80; left = al(left + 512, 512) * PIPES;
    u scaler = ((((8192 + 3) / 4 * 32) + 64) + ((m * 2 + 3) / 4 * 32 + 64)) * 2 * PIPES + (((m * 2 + 3) / 4 * 16 + 256) + ((m + 3) / 4 * 16 + 256)) * 2 + (w + 1) * 8 + h * 8 * PIPES;
    return 2 * K(w) + K(8 * w + 1024) + 2 * K((8 * w + 1024) / 2) + K(left) + al(2 * h + 256, big) + (block == 32 ? K(64 * (w / 32)) : K(256 + 16 * (w / 16)))
         + K(256 + 64 * (h / 64)) * PIPES + K(256 + 64 * (h / 32)) * PIPES + K(2 * w) + al(256 + 64 * (h / 16), big) * PIPES + K(256 + 16 * (w / 16)) + K(16 * (w / 32)) + K(scaler);
}
static inline u enc_ref(u w, u h) { return (al(h, 32) + al(h / 2, 32)) * al(w, 128) + 2 * al(al(d(w, 32), 64) * al(d(h, 8), 16), 4096); } // one reference picture; the phone's firmware wants `refs` buffers (Qualcomm's driver), Linux' newer one a single large one
static inline u enc_stream(u w, u h, bool fixed) { u a = al(w, 32) * al(h, 32), n = a * 3, y = n / 2; n = a > 4096 * 2176 ? n / 8 : a > 1280 * 720 ? n / 4 : n; if (fixed && n < y) n *= 2; return al(n, 4096); }
static const u ENC_ARP = 204800;
}