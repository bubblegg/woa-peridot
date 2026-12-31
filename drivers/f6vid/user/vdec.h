// Decoder on top of the f6vid driver: compressed pictures in, NV12 (8 bit) or P010 (10 bit) pictures out, in the order they are shown. Used by the test program and the Windows codec.
// One object = one stream; not thread-safe, the user holds a lock. No exceptions, no COM.
#pragma once
#include <deque>
#include "vstream.h"

enum { VD_AVC = 1, VD_HEVC = 3, VD_VP9 = 5, VD_AV1 = 7 };

struct VdPicture {
    const uint8_t *y, *uv;          // rows of `pitch` bytes; valid until give()
    uint32_t pitch, width, height;  // coded size
    uint32_t left, top, show_w, show_h;
    bool ten;                       // P010
    uint64_t time;                  // as handed in with put()
    uint32_t color;                 // as the unit reports it: matrix 0-7, transfer 8-15, primaries 16-23, 24 = these three are valid, 25 full range, 29 = range is valid
    bool damaged;
    uint32_t id;                    // for give()
};

class Vdec : public VStream {
public:
    ~Vdec() { close(); }
    VdStatus open(uint32_t codec, uint32_t w, uint32_t h, uint32_t speed, uint32_t extra); // extra: pictures the user keeps at the same time
    VdStatus put(const void *data, size_t size, uint64_t time, DWORD ms);
    VdStatus end();                 // no more data: the rest comes out, then VD_END
    VdStatus get(VdPicture *p, DWORD ms);
    void give(const VdPicture &p);
    VdStatus flush();               // jump: throws away everything inside; after end() also needed before going on. All pictures must be given back before
    void close();
    bool room();                    // is there a free buffer for put()?
    bool idle();                    // has the unit given back everything it got with put()?
    bool decode_order = false;      // set before open(): pictures come out as they were put in, not in the order they are shown
    uint32_t changes = 0, damaged = 0, hidden = 0, most_outputs = 0;

private:
    struct Settings { uint32_t resolution, crop[2], depth, coded, count, poc, color, profile, level, tier, grain, block; };
    struct Ready { uint32_t id; uint64_t time; bool damaged; };
    bool raw_on = false, in_on = false, change = false, change_last = false, draining = false, last = false, subscribed = false, stop_in = false, stop_raw = false, drained = false;
    uint32_t codec = 0, extra = 0, pace = 0, held = 0;
    Settings now = {}, next = {};
    std::deque<Ready> ready;
    VdPicture shape = {};

    void settings(uint32_t port, bool typed, const Settings &s);
    void subscribe(uint32_t port, bool first);
    bool inner(uint32_t w, uint32_t h, uint32_t count);
    bool start_raw();
    bool configure();
    bool resize();
    VdStatus anew();
    bool packet(const vid_packet_t *k) override;
    uint32_t port_of(uint32_t type) const override;
};
