// Reading and writing of bit streams (H.264, HEVC, VP9 and AV1 headers)
#pragma once
#include <stdint.h>
#include <vector>
typedef std::vector<uint8_t> Bytes;

struct BitWriter {
    Bytes b; uint32_t n = 0; // n = bits written
    void u1(uint32_t v) { if (!(n & 7)) b.push_back(0); if (v & 1) b.back() |= 0x80 >> (n & 7); n++; }
    void u(uint32_t bits, uint32_t v) { while (bits--) u1(v >> bits); }
    void ue(uint32_t v) { uint64_t x = (uint64_t)v + 1; int l = 0; while (x >> (l + 1)) l++; u(l, 0); for (int i = l; i >= 0; i--) u1((uint32_t)(x >> i)); }
    void se(int32_t v) { ue(v > 0 ? 2 * (uint32_t)v - 1 : 2 * (uint32_t)-v); }
    void su(uint32_t bits, int32_t v) { u(bits, (uint32_t)v & ((1u << bits) - 1)); } // two's complement in `bits` bits
    void stop() { u1(1); while (n & 7) u1(0); }
    void align() { while (n & 7) u1(0); }
};
// a NAL unit with start code and the protection bytes, appended to o
inline void nal(Bytes &o, const uint8_t *head, size_t h, const Bytes &body) {
    static const uint8_t S[4] = { 0, 0, 0, 1 }; o.insert(o.end(), S, S + 4); o.insert(o.end(), head, head + h); int z = 0;
    for (uint8_t c : body) { if (z >= 2 && c <= 3) { o.push_back(3); z = 0; } o.push_back(c); z = c ? 0 : z + 1; }
}
// reads a NAL unit's bits (skips the protection bytes) or plain bits
struct BitReader {
    const uint8_t *p, *e; bool nal; uint32_t n = 0; int z = 0; bool over = false; const uint8_t *s;
    BitReader(const uint8_t *d, size_t l, bool is_nal) : p(d), e(d + l), nal(is_nal), s(d) {}
    uint32_t u1() { if (p >= e) { over = true; return 0; } uint32_t v = *p >> (7 - (n & 7)) & 1; if (!(++n & 7)) { z = *p ? 0 : z + 1; p++; if (nal && z >= 2 && p < e && *p == 3) { p++; z = 0; } } return v; }
    uint32_t u(uint32_t k) { uint32_t v = 0; while (k--) v = v << 1 | u1(); return v; }
    uint32_t ue() { int l = 0; while (!u1() && !over && l < 32) l++; return l ? (uint32_t)(((uint64_t)1 << l) - 1 + u(l)) : 0; }
    int32_t se() { uint32_t v = ue(); return v & 1 ? (int32_t)((v + 1) / 2) : -(int32_t)(v / 2); }
};
