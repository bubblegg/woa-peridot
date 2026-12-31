// VP9: Windows hands over the whole coded picture. Pictures that are only decoded now and shown later must be in the program's memory all the same,
// but the video unit only gives out shown ones: a one-byte packet "show picture n" behind them gets them out.
#pragma once
#include "bits.h"
#include <windows.h>
#include <dxva.h>

struct Vp9 {
    void reset() {}
    // o = the picture, more = the packet that makes the unit give it out (empty: it comes by itself)
    const char *picture(Bytes &o, Bytes &more, const Bytes &sl, size_t step, const Bytes &bits, bool *key) {
        if (sl.size() < step) return "no data"; DXVA_Slice_VPx_Short h; memcpy(&h, sl.data(), sizeof h); if (h.BSNALunitDataLocation >= bits.size() || h.SliceBytesInBuffer > bits.size() - h.BSNALunitDataLocation || !h.SliceBytesInBuffer) return "picture outside the data";
        const uint8_t *d = bits.data() + h.BSNALunitDataLocation; o.assign(d, d + h.SliceBytesInBuffer); more.clear(); *key = false;
        BitReader r(d, h.SliceBytesInBuffer, false); if (r.u(2) != 2) return "no VP9 picture"; uint32_t profile = r.u1(); profile |= r.u1() << 1; if (profile == 3) r.u1(); if (r.u1()) return nullptr;
        *key = !r.u1(); const bool shown = r.u1(), robust = r.u1(); if (shown) return nullptr; uint32_t slots;
        if (*key) slots = 0xFF;
        else { const bool intra = r.u1(); if (!robust) r.u(2); if (intra) { r.u(24); if (profile) { if (profile >= 2) r.u1(); if (r.u(3) != 7) { r.u1(); if (profile & 1) r.u(3); } else if (profile & 1) r.u1(); } } slots = r.u(8); }
        if (r.over) return "damaged picture"; if (!slots) return "picture nobody sees"; uint32_t n = 0; while (!(slots >> n & 1)) n++;
        BitWriter w; w.u(2, 2); w.u1(profile); w.u1(profile >> 1); if (profile == 3) w.u1(0); w.u1(1); w.u(3, n); w.align(); more = w.b; return nullptr;
    }
};
