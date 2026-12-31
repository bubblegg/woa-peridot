// One stream of the f6vid driver: device handle, commands, buffers, answers. Base of the decoder (vdec) and the encoder (venc).
#pragma once
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "../f6vid_api.h"

enum VdStatus { VD_OK, VD_NONE, VD_FULL, VD_END, VD_ERROR }; // NONE: nothing within the time. FULL: fetch results first. END: everything after end() was handed out

class VStream {
public:
    static bool present();          // is there a video unit?
    virtual ~VStream() { shut(); }
    FILE *trace = nullptr;          // every command and answer
    HANDLE wake = nullptr;          // of the user: ends waiting for the unit early
    char why[160] = "";             // reason of the last error
protected:
    struct Buf { uint32_t type, id, size, gen; uint8_t *p; bool unit, user, release; };
    HANDLE dev = INVALID_HANDLE_VALUE;
    OVERLAPPED wait = {}, call = {};
    bool waiting = false, failed = false;
    uint32_t gen = 0;
    std::vector<uint32_t> answer, batch;
    std::vector<Buf> bufs;

    bool start(uint32_t codec, uint32_t speed);
    void shut();
    VdStatus fail(const char *f, ...);
    bool io(DWORD code, const void *in, DWORD n, void *out, DWORD m, DWORD *got = nullptr);
    void item(uint32_t type, uint32_t flags, uint32_t port, uint32_t info, const void *data, uint32_t bytes);
    void prop(uint32_t type, uint32_t port, uint32_t info, uint32_t v) { item(type, 0, port, info, &v, 4); }
    bool send();
    Buf *alloc(uint32_t type, uint32_t size, uint32_t flags);
    void drop(Buf &b);
    Buf *find(uint32_t id);
    void to_unit(Buf &b, uint32_t used, uint64_t time, uint32_t flags);
    int pump(DWORD ms); // 1 = something came, 0 = nothing, -1 = error
    bool until(const bool &flag, DWORD ms, const char *what);
    void log_answer(const vid_packet_t *k);
    virtual bool packet(const vid_packet_t *k) = 0;
    virtual uint32_t port_of(uint32_t type) const = 0;
};