// Encoder on top of the f6vid driver: NV12 pictures in, H.264 or HEVC out (Annex B, start codes; every key picture carries its headers).
// One object = one stream; not thread-safe, the user holds a lock. No exceptions, no COM.
#pragma once
#include <deque>
#include "vstream.h"

enum { VE_AVC = 2, VE_HEVC = 4 };
enum { VE_VBR, VE_CBR, VE_QP }; // average rate, constant rate, constant quality
struct VeSetup {
    uint32_t codec, w, h, fps_num, fps_den;
    uint32_t mode, bitrate, peak;   // bits per second; peak only with VE_CBR, 0 = bitrate
    uint32_t qp;                    // VE_QP: 1..51
    uint32_t gop;                   // pictures from key to key, 0 = only the first one is a key picture
    uint32_t b;                     // B pictures between two others, 0..7
    bool cavlc;                     // H.264 without CABAC
    uint32_t profile;               // H.264: 1 constrained baseline, 2 main, 4 high; HEVC: 0 main
    int level;                      // -1 = smallest that fits; numbering of the unit (H.264: 9 = 3.1, 11 = 4 ...)
    uint32_t color;                 // as VdPicture::color, 0 = not told
    uint32_t speed;                 // 0 (533 MHz) ... 4 (240 MHz)
};
struct VePacket { const uint8_t *data; uint32_t size; uint64_t time; bool key, b; uint32_t id; };
struct VePicture { uint8_t *y, *uv; uint32_t pitch, id; };

class Venc : public VStream {
public:
    ~Venc() { close(); }
    VdStatus open(const VeSetup &s);
    VdStatus room(VePicture *p, DWORD ms);              // memory for the next picture; VD_FULL: fetch packets first
    VdStatus put(const VePicture &p, uint64_t time, bool key); // key: make this one a key picture
    void leave(const VePicture &p);                     // not used after all
    VdStatus end();                                     // the rest comes out, then VD_END
    VdStatus get(VePacket *p, DWORD ms);                // with `wake` set: VD_NONE after any news, there may be room again
    void give(const VePacket &p);
    bool rate(uint32_t bitrate);                        // while running
    bool quality(uint32_t qp);                          // VE_QP, while running: from the next picture on
    void close();
    uint32_t level() const { return lev; }
    uint32_t damaged = 0;

private:
    struct Ready { uint32_t id, size; uint64_t time; uint32_t kind; };
    VeSetup set = {};
    uint32_t pitch = 0, rows = 0, lev = 0;
    bool draining = false, last = false;
    std::deque<Ready> ready;
    bool packet(const vid_packet_t *k) override;
    uint32_t port_of(uint32_t type) const override;
};
