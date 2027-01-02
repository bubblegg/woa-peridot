// SPDX-License-Identifier: GPL-2.0-only
// Encoders for Windows' media programs (Media Foundation): H.264 and HEVC with the phone's video unit through our library (user\venc). One DLL, two classes, registered by f6vid.inf.
// Asynchronous hardware transform: the program is asked for pictures by events and gets packets by events; the work is done by one thread per encoder, only this thread touches the unit.
// Pictures: NV12, as Direct3D 11 textures or in ordinary memory. Packets: Annex B, in decoding order, with decoding time stamps; every key picture carries its headers.
#define INITGUID
#include <windows.h>
#include <initguid.h>
#include <d3d11_4.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
#include <codecapi.h>
#include <strmif.h>
#include <atomic>
#include <map>
#include <mutex>
#include <new>
#include <thread>
#include "../user/venc.h"
#include "f6enc.h"

static std::atomic<long> objects;
// log, only when the registry names a folder (HKLM\SOFTWARE\f6vid, Log), as in the layer in front of the Direct3D driver
static FILE *Log; static SRWLOCK LogLock = SRWLOCK_INIT;
static void log_on() { WCHAR d[MAX_PATH], f[MAX_PATH + 40]; DWORD n = sizeof d; if (Log || RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\f6vid", L"Log", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, d, &n)) return; swprintf(f, ARRAYSIZE(f), L"%s\\enc_%lu.txt", d, GetCurrentProcessId()); Log = _wfopen(f, L"a"); if (Log) { GetModuleFileNameW(nullptr, d, MAX_PATH); fprintf(Log, "%ls\n", d); } }
static void say(const char *f, ...) { if (!Log) return; AcquireSRWLockExclusive(&LogLock); fprintf(Log, "%6lu %5lu ", GetTickCount() % 1000000, GetCurrentThreadId()); va_list a; va_start(a, f); vfprintf(Log, f, a); va_end(a); fputc('\n', Log); fflush(Log); ReleaseSRWLockExclusive(&LogLock); }
static void say_type(const char *w, IMFMediaType *t) {
    if (!Log) return; UINT32 n = 0; if (!t) { say("%s: none", w); return; } t->GetCount(&n); say("%s: %u items", w, n);
    for (UINT32 i = 0; i < n; i++) { GUID k; PROPVARIANT v; PropVariantInit(&v); if (FAILED(t->GetItemByIndex(i, &k, &v))) continue; if (v.vt == VT_UI4) say("   %08lX = %lu", k.Data1, v.ulVal); else if (v.vt == VT_UI8) say("   %08lX = %lu %lu", k.Data1, (ULONG)(v.uhVal.QuadPart >> 32), (ULONG)v.uhVal.QuadPart); else if (v.vt == VT_CLSID) say("   %08lX = {%08lX}", k.Data1, v.puuid->Data1); else say("   %08lX kind %u", k.Data1, v.vt); PropVariantClear(&v); }
}
template <class T> struct P { // owning pointer
    T *p = nullptr; P() {} P(T *x) : p(x) { if (p) p->AddRef(); } P(const P &o) : P(o.p) {} P(P &&o) noexcept : p(o.p) { o.p = nullptr; } ~P() { if (p) p->Release(); }
    P &operator=(P o) { std::swap(p, o.p); return *this; } T *operator->() const { return p; } operator T *() const { return p; } T **out() { if (p) { p->Release(); p = nullptr; } return &p; }
};
static uint32_t u32(IMFAttributes *a, const GUID &k, uint32_t other) { UINT32 v; return a && SUCCEEDED(a->GetUINT32(k, &v)) ? v : other; }
static HRESULT copy_type(IMFMediaType *from, IMFMediaType **to) { P<IMFMediaType> t; HRESULT h = MFCreateMediaType(t.out()); if (SUCCEEDED(h)) h = from->CopyAllItems(t); if (SUCCEEDED(h)) { *to = t; t.p = nullptr; } return h; }

// colour as the unit packs it: matrix 0-7, transfer 8-15, primaries 16-23 (numbers of H.273), 24 = these are valid, 25 full range, 26-28 kind of video, 29 = range is valid
static uint32_t color_of(IMFMediaType *a, IMFMediaType *b) {
    auto get = [&](const GUID &k) { uint32_t v = u32(a, k, 0); return v ? v : u32(b, k, 0); };
    uint32_t p = get(MF_MT_VIDEO_PRIMARIES), t = get(MF_MT_TRANSFER_FUNCTION), m = get(MF_MT_YUV_MATRIX), r = get(MF_MT_VIDEO_NOMINAL_RANGE), c = 5u << 26;
    p = p == MFVideoPrimaries_BT709 ? 1 : p == MFVideoPrimaries_BT470_2_SysM ? 4 : p == MFVideoPrimaries_BT470_2_SysBG ? 5 : p == MFVideoPrimaries_SMPTE170M ? 6 : p == MFVideoPrimaries_SMPTE240M ? 7 : p == MFVideoPrimaries_BT2020 ? 9 : 2;
    t = t == MFVideoTransFunc_709 ? 1 : t == MFVideoTransFunc_22 ? 4 : t == MFVideoTransFunc_28 ? 5 : t == MFVideoTransFunc_240M ? 7 : t == MFVideoTransFunc_10 ? 8 : t == MFVideoTransFunc_sRGB ? 13 : t == MFVideoTransFunc_2020 || t == MFVideoTransFunc_2020_const ? 14 : t == MFVideoTransFunc_2084 ? 16 : t == MFVideoTransFunc_HLG ? 18 : 2;
    m = m == MFVideoTransferMatrix_BT709 ? 1 : m == MFVideoTransferMatrix_BT601 ? 6 : m == MFVideoTransferMatrix_SMPTE240M ? 7 : m == MFVideoTransferMatrix_BT2020_10 ? 9 : m == MFVideoTransferMatrix_BT2020_12 ? 10 : 2;
    if (p != 2 || t != 2 || m != 2) c |= m | t << 8 | p << 16 | 1u << 24;
    if (r == MFNominalRange_0_255) c |= 1u << 25 | 1u << 29; else if (r == MFNominalRange_16_235) c |= 1u << 29;
    return c;
}

struct Settings { // everything a program can choose, as numbers of ICodecAPI
    uint32_t mode = eAVEncCommonRateControlMode_UnconstrainedVBR, mean = 0, peak = 0, buffer = 0, quality = 70, speed = 33, gop = 0, b = 0, qp = 24, refs = 2, scene = 0; bool cabac = true, latency = false, mode_set = false, real_time = false;
};

class Encoder final : public IMFTransform, public IMFMediaEventGenerator, public IMFShutdown, public ICodecAPI {
    struct In { P<IMFSample> s; P<ID3D11Texture2D> staging; LONGLONG time, duration; P<IMFAttributes> more; bool key; uint32_t qp; };
    struct Info { LONGLONG time, duration; P<IMFAttributes> more; };
    std::atomic<long> refs{ 1 };
    const bool hevc;
    std::mutex ending;                  // only one may wait for the worker's end
    std::mutex m;                       // all below, up to "only the worker"
    P<IMFMediaEventQueue> queue; P<IMFAttributes> attributes, in_attr, out_attr; P<IMFMediaType> out_type, in_type;
    Settings set;
    std::deque<In> in; std::deque<P<IMFSample>> out; std::vector<P<ID3D11Texture2D>> free_staging; P<ID3D11Device> staging_dev;
    uint32_t w = 0, h = 0, fps_n = 30, fps_d = 1, wants = 0, epoch = 0;
    size_t inside = 0;                  // pictures the worker and the unit have
    bool started = false, draining = false, shut = false, renew = false, broken = false, key_next = false, break_next = false; uint32_t rate_next = 0, qp_next = 0;
    HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr); std::thread worker;
    // only the worker
    Venc enc; bool open = false, ended = false; uint32_t my_epoch = 0, my_b = 0, my_w = 0, my_h = 0; LONG my_stride = 0; uint64_t last_time = 0; LONGLONG base = 0; std::map<uint64_t, Info> infos; bool header = false;

    HRESULT locked() { return u32(attributes, MF_TRANSFORM_ASYNC_UNLOCK, 0) ? S_OK : MF_E_TRANSFORM_ASYNC_LOCKED; }
    void event(MediaEventType t, HRESULT st = S_OK) { P<IMFMediaEvent> e; if (SUCCEEDED(MFCreateMediaEvent(t, GUID{}, st, nullptr, e.out()))) { if (t == METransformNeedInput) e->SetUINT32(MF_EVENT_MFT_INPUT_STREAM_ID, 0); queue->QueueEvent(e); } }
    uint32_t depth() const { return 3 + set.b; }
    void ask() { while (started && !draining && !broken && wants + in.size() < depth() && out.size() < 32) { wants++; event(METransformNeedInput); } }
    void fail(HRESULT hr) { if (!broken) { say("stopped: %08lX %s", hr, enc.why); broken = true; in.clear(); event(MEError, hr); } }

    // ---- worker ----
    VeSetup setup() {
        VeSetup s = {}; s.codec = hevc ? VE_HEVC : VE_AVC; s.w = w; s.h = h; s.fps_num = fps_n; s.fps_den = fps_d; s.level = -1;
        const uint32_t p = u32(out_type, MF_MT_MPEG2_PROFILE, hevc ? eAVEncH265VProfile_Main_420_8 : eAVEncH264VProfile_High);
        s.profile = hevc ? 0 : p == eAVEncH264VProfile_Base || p == eAVEncH264VProfile_ConstrainedBase ? 1 : p == eAVEncH264VProfile_Main ? 2 : 4;
        s.bitrate = set.mean ? set.mean : (uint32_t)min((uint64_t)w * h * fps_n / fps_d / 10, 100000000ull); if (s.bitrate < 32000) s.bitrate = 32000;
        // the unit looks ahead with an average rate, that costs time: for live pictures the constant rate, which gives each picture back at once
        s.mode = set.mode == eAVEncCommonRateControlMode_Quality ? VE_QP : set.mode == eAVEncCommonRateControlMode_CBR || set.mode == eAVEncCommonRateControlMode_LowDelayVBR || set.latency ? VE_CBR : VE_VBR;
        if (s.mode == VE_CBR && set.mode != eAVEncCommonRateControlMode_CBR && set.peak > s.bitrate) s.peak = set.peak;
        s.qp = set.qp; s.gop = set.gop; s.b = set.latency || s.profile == 1 || p == eAVEncH264VProfile_ConstrainedHigh && !hevc ? 0 : set.b; s.cavlc = !set.cabac; s.color = color_of(out_type, in_type); return s;
    }
    static void rows(uint8_t *to, uint32_t tp, const uint8_t *from, LONG fp, uint32_t n, uint32_t count) { for (; count; count--, to += tp, from += fp) memcpy(to, from, n); }
    // with the size the unit was opened with: the program may choose another one in the meantime
    HRESULT fill(const VePicture &p, const In &x) {
        const uint32_t w = my_w, h = my_h;
        if (x.staging) {
            P<ID3D11Device> d; x.staging->GetDevice(d.out()); P<ID3D11DeviceContext> c; d->GetImmediateContext(c.out()); D3D11_MAPPED_SUBRESOURCE r; HRESULT hr = c->Map(x.staging, 0, D3D11_MAP_READ, 0, &r); if (FAILED(hr)) return hr;
            D3D11_TEXTURE2D_DESC t; x.staging->GetDesc(&t); rows(p.y, p.pitch, (uint8_t *)r.pData, r.RowPitch, w, h); rows(p.uv, p.pitch, (uint8_t *)r.pData + (size_t)r.RowPitch * t.Height, r.RowPitch, w, h / 2); c->Unmap(x.staging, 0); return S_OK;
        }
        P<IMFMediaBuffer> b; HRESULT hr = x.s->ConvertToContiguousBuffer(b.out()); if (FAILED(hr)) return hr; P<IMF2DBuffer2> two; BYTE *q, *start; LONG pitch; DWORD len;
        if (SUCCEEDED(b->QueryInterface(IID_PPV_ARGS(two.out()))) && SUCCEEDED(two->Lock2DSize(MF2DBuffer_LockFlags_Read, &q, &pitch, &start, &len))) {
            const uint32_t all = pitch > 0 ? len / pitch * 2 / 3 : 0; if (all < h || pitch < (LONG)w) hr = E_INVALIDARG; else { rows(p.y, p.pitch, q, pitch, w, h); rows(p.uv, p.pitch, q + (size_t)pitch * all, pitch, w, h / 2); } two->Unlock2D(); return hr;
        }
        const LONG st = my_stride; if (FAILED(hr = b->Lock(&q, nullptr, &len))) return hr;
        if (st < (LONG)w || len < (uint64_t)st * h * 3 / 2) hr = MF_E_BUFFERTOOSMALL; else { rows(p.y, p.pitch, q, st, w, h); rows(p.uv, p.pitch, q + (size_t)st * h, st, w, h / 2); } b->Unlock(); return hr;
    }
    // parameter sets at the start of the first key picture, for the files' header (MP4)
    void headers(const uint8_t *d, uint32_t n) {
        std::vector<uint8_t> v; uint32_t i = 0; auto code = [&](uint32_t k) { return k + 3 < n && !d[k] && !d[k + 1] && (d[k + 2] == 1 || !d[k + 2] && d[k + 3] == 1); };
        while (code(i)) {
            const uint32_t s = i + (d[i + 2] == 1 ? 3 : 4); if (s >= n) break; const uint32_t t = hevc ? d[s] >> 1 & 63 : d[s] & 31; uint32_t e = s; const bool set_ = hevc ? t >= 32 && t <= 34 : t == 7 || t == 8, slice = hevc ? t < 32 : t >= 1 && t <= 5; if (slice) break;
            while (e < n && !code(e)) e++; if (e >= n) e = n; if (set_) { static const uint8_t Z[4] = { 0, 0, 0, 1 }; v.insert(v.end(), Z, Z + 4); v.insert(v.end(), d + s, d + e); } i = e;
        }
        std::lock_guard<std::mutex> l(m); if (v.empty() || !out_type) return; P<IMFMediaType> t; if (SUCCEEDED(copy_type(out_type, t.out())) && SUCCEEDED(t->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, v.data(), (UINT32)v.size()))) out_type = t; header = true;
    }
    HRESULT packet(const VePacket &p) {
        auto i = infos.find(p.time); if (i == infos.end()) return S_OK; Info f = i->second; infos.erase(i); if (!header && p.key) headers(p.data, p.size);
        P<IMFMediaBuffer> b; P<IMFSample> s; BYTE *q; HRESULT hr = MFCreateMemoryBuffer(p.size, b.out()); if (FAILED(hr) || FAILED(hr = b->Lock(&q, nullptr, nullptr))) return hr; memcpy(q, p.data, p.size); b->Unlock(); b->SetCurrentLength(p.size);
        if (FAILED(hr = MFCreateSample(s.out()))) return hr; if (f.more) f.more->CopyAllItems(s); s->AddBuffer(b); s->SetSampleTime(f.time); s->SetSampleDuration(f.duration);
        // decoding time: the time of the picture handed in one earlier when B pictures change the order
        if (my_b) { LONGLONG t = f.time; if (!order.empty()) { t = order.front(); order.pop_front(); } s->SetUINT64(MFSampleExtension_DecodeTimestamp, (UINT64)min(t, f.time)); }
        else s->SetUINT64(MFSampleExtension_DecodeTimestamp, (UINT64)f.time);
        s->SetUINT32(MFSampleExtension_CleanPoint, p.key); s->SetUINT32(MFSampleExtension_VideoEncodePictureType, p.key ? eAVEncH264PictureType_IDR : p.b ? eAVEncH264PictureType_B : eAVEncH264PictureType_P);
        std::lock_guard<std::mutex> l(m); if (epoch != my_epoch) return S_OK; inside = infos.size(); if (broken) return S_OK; if (break_next) { s->SetUINT32(MFSampleExtension_Discontinuity, TRUE); break_next = false; }
        out.push_back(s); event(METransformHaveOutput); return S_OK;
    }
    std::deque<LONGLONG> order; // decoding times still to give out
    void close() { enc.close(); open = ended = header = false; infos.clear(); order.clear(); last_time = 0; }
    void run() {
        enc.wake = wake; SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL); const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        for (;;) {
            In x; bool have = false, end = false, more = false, full = false; VeSetup s = {}; uint32_t rate = 0, qp = 0; HRESULT hr = S_OK;
            {
                std::unique_lock<std::mutex> l(m); if (shut) break;
                if (epoch != my_epoch || renew) { my_epoch = epoch; renew = false; inside = 0; l.unlock(); close(); continue; }
                if (broken) { l.unlock(); close(); WaitForSingleObject(wake, INFINITE); continue; }
                if (!in.empty() && !open) { s = setup(); my_w = w; my_h = h; my_stride = (LONG)u32(in_type, MF_MT_DEFAULT_STRIDE, w); rate_next = qp_next = 0; } else { rate = rate_next; qp = qp_next; rate_next = qp_next = 0; }
                have = !in.empty(); end = draining && in.empty();
            }
            if (have && !open) { const VdStatus z = enc.open(s); say("encoder %ux%u %u/%u profile %u mode %u rate %u gop %u b %u: %d %s", s.w, s.h, s.fps_num, s.fps_den, s.profile, s.mode, s.bitrate, s.gop, s.b, z, enc.why); if (z != VD_OK) hr = MF_E_HW_MFT_FAILED_START_STREAMING; else { open = true; my_b = s.b; } }
            if (SUCCEEDED(hr) && open) { if (rate) enc.rate(rate); if (qp) enc.quality(qp); }
            if (SUCCEEDED(hr) && have) {
                VePicture p; VdStatus r = enc.room(&p, 0); if (r == VD_ERROR) hr = MF_E_HW_MFT_FAILED_START_STREAMING; full = r != VD_OK;
                if (r == VD_OK) {
                    bool key; { std::lock_guard<std::mutex> l(m); if (epoch != my_epoch || renew || in.empty()) { enc.leave(p); continue; } x = std::move(in.front()); in.pop_front(); inside = infos.size() + 1; key = x.key; ask(); }
                    hr = fill(p, x);
                    if (FAILED(hr)) enc.leave(p); else {
                        if (infos.empty() && !last_time) { base = x.time; if (my_b) order.push_back(x.time - x.duration); }
                        uint64_t t = x.time > base ? (uint64_t)(x.time - base) : 0; if (last_time && t < last_time) t = last_time; last_time = t + 1; infos[t] = { x.time, x.duration, x.more }; if (my_b) order.push_back(x.time);
                        if (x.qp) enc.quality(x.qp); if (enc.put(p, t, key) != VD_OK) hr = MF_E_HW_MFT_FAILED_START_STREAMING;
                    }
                    std::lock_guard<std::mutex> l(m); if (epoch == my_epoch) inside = infos.size(); more = !in.empty(); if (x.staging && epoch == my_epoch && !renew && free_staging.size() < 8) { P<ID3D11Device> d; x.staging->GetDevice(d.out()); if (d == staging_dev) free_staging.push_back(x.staging); }
                }
            }
            if (SUCCEEDED(hr) && end && open && !ended) { ended = true; if (enc.end() != VD_OK) hr = MF_E_HW_MFT_FAILED_START_STREAMING; }
            if (SUCCEEDED(hr) && end && !open) { std::lock_guard<std::mutex> l(m); if (draining && in.empty()) { draining = started = false; break_next = true; event(METransformDrainComplete); } continue; }
            if (SUCCEEDED(hr) && open && (!infos.empty() || ended || full)) {
                VePacket p; VdStatus r = enc.get(&p, more ? 0 : 2000);
                if (r == VD_OK) { hr = packet(p); enc.give(p); }
                else if (r == VD_END) { close(); std::lock_guard<std::mutex> l(m); inside = 0; if (epoch == my_epoch && draining) { draining = started = false; break_next = true; event(METransformDrainComplete); } }
                else if (r == VD_ERROR) hr = MF_E_HW_MFT_FAILED_START_STREAMING;
            } else if (SUCCEEDED(hr) && !more) WaitForSingleObject(wake, INFINITE);
            if (FAILED(hr)) { close(); std::lock_guard<std::mutex> l(m); if (epoch == my_epoch) { inside = 0; fail(hr); } }
        }
        close(); if (com) CoUninitialize();
    }

    // ---- types ----
    HRESULT check_out(IMFMediaType *t, uint32_t *W, uint32_t *H, uint32_t *n, uint32_t *d) {
        GUID g; if (FAILED(t->GetGUID(MF_MT_MAJOR_TYPE, &g)) || g != MFMediaType_Video || FAILED(t->GetGUID(MF_MT_SUBTYPE, &g)) || g != (hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264)) return MF_E_INVALIDMEDIATYPE;
        if (FAILED(MFGetAttributeSize(t, MF_MT_FRAME_SIZE, W, H)) || *W & 1 || *H & 1 || *W < 128 || *H < 128 || *W > 8192 || *H > 8192 || (uint64_t)*W * *H > 8192ull * 4352) return MF_E_INVALIDMEDIATYPE;
        if (FAILED(MFGetAttributeRatio(t, MF_MT_FRAME_RATE, n, d)) || !*n || !*d) { *n = 30; *d = 1; } if (*n / *d > 960) return MF_E_INVALIDMEDIATYPE;
        const uint32_t i = u32(t, MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive), p = u32(t, MF_MT_MPEG2_PROFILE, 0); if (i > MFVideoInterlace_Progressive && i < MFVideoInterlace_MixedInterlaceOrProgressive) return MF_E_INVALIDMEDIATYPE;
        if (hevc ? p && p != eAVEncH265VProfile_Main_420_8 : p && p != eAVEncH264VProfile_Base && p != eAVEncH264VProfile_ConstrainedBase && p != eAVEncH264VProfile_Main && p != eAVEncH264VProfile_High && p != eAVEncH264VProfile_ConstrainedHigh) return MF_E_INVALIDMEDIATYPE;
        return S_OK;
    }
    bool busy() const { return !in.empty() || inside || draining; }

public:
    explicit Encoder(bool x) : hevc(x) { objects++; }
    ~Encoder() { stop(); if (wake) CloseHandle(wake); objects--; }
    HRESULT begin() {
        HRESULT hr; if (!wake) return E_OUTOFMEMORY; if (FAILED(hr = MFCreateEventQueue(queue.out())) || FAILED(hr = MFCreateAttributes(attributes.out(), 8)) || FAILED(hr = MFCreateAttributes(in_attr.out(), 1)) || FAILED(hr = MFCreateAttributes(out_attr.out(), 1))) return hr;
        attributes->SetUINT32(MF_TRANSFORM_ASYNC, TRUE); attributes->SetUINT32(MFT_SUPPORT_DYNAMIC_FORMAT_CHANGE, TRUE); attributes->SetUINT32(MF_SA_D3D11_AWARE, TRUE); attributes->SetUINT32(MF_VIDEO_MAX_MB_PER_SEC, 2900000); /* measured: 4K 90 pictures a second */ attributes->SetString(MFT_ENUM_HARDWARE_URL_Attribute, hevc ? F6ENC_URL_HEVC : F6ENC_URL_H264); attributes->SetString(MFT_ENUM_HARDWARE_VENDOR_ID_Attribute, F6ENC_VENDOR);
        attributes->SetString(MFT_FRIENDLY_NAME_Attribute, hevc ? F6ENC_NAME_HEVC : F6ENC_NAME_H264); try { worker = std::thread([this] { run(); }); } catch (...) { return E_OUTOFMEMORY; } return S_OK;
    }
    void stop() { { std::lock_guard<std::mutex> l(m); if (!shut) { shut = true; if (queue) queue->Shutdown(); } in.clear(); out.clear(); } SetEvent(wake); std::lock_guard<std::mutex> e(ending); if (worker.joinable()) worker.join(); }

    STDMETHODIMP QueryInterface(REFIID i, void **o) override {
        if (!o) return E_POINTER; *o = i == __uuidof(IUnknown) || i == __uuidof(IMFTransform) ? (void *)(IMFTransform *)this : i == __uuidof(IMFMediaEventGenerator) ? (void *)(IMFMediaEventGenerator *)this : i == __uuidof(IMFShutdown) ? (void *)(IMFShutdown *)this : i == __uuidof(ICodecAPI) ? (void *)(ICodecAPI *)this : nullptr;
        if (!*o) { say("interface %08lX: no", i.Data1); return E_NOINTERFACE; } AddRef(); return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
    STDMETHODIMP_(ULONG) Release() override { long r = --refs; if (!r) delete this; return r; }

    // ---- IMFTransform ----
    STDMETHODIMP GetStreamLimits(DWORD *a, DWORD *b, DWORD *c, DWORD *d) override { if (!a || !b || !c || !d) return E_POINTER; *a = *b = *c = *d = 1; return S_OK; }
    STDMETHODIMP GetStreamCount(DWORD *a, DWORD *b) override { if (!a || !b) return E_POINTER; *a = *b = 1; return S_OK; }
    STDMETHODIMP GetStreamIDs(DWORD, DWORD *, DWORD, DWORD *) override { return E_NOTIMPL; }
    STDMETHODIMP GetInputStreamInfo(DWORD i, MFT_INPUT_STREAM_INFO *o) override { if (!o) return E_POINTER; if (i) return MF_E_INVALIDSTREAMNUMBER; std::lock_guard<std::mutex> l(m); *o = {}; o->dwFlags = MFT_INPUT_STREAM_WHOLE_SAMPLES | MFT_INPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER; o->cbSize = w * h * 3 / 2; return S_OK; }
    STDMETHODIMP GetOutputStreamInfo(DWORD i, MFT_OUTPUT_STREAM_INFO *o) override { if (!o) return E_POINTER; if (i) return MF_E_INVALIDSTREAMNUMBER; std::lock_guard<std::mutex> l(m); *o = {}; o->dwFlags = MFT_OUTPUT_STREAM_WHOLE_SAMPLES | MFT_OUTPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER | MFT_OUTPUT_STREAM_PROVIDES_SAMPLES; o->cbSize = w * h * 3 / 2; return S_OK; }
    STDMETHODIMP GetAttributes(IMFAttributes **o) override { if (!o) return E_POINTER; *o = attributes; attributes->AddRef(); return S_OK; }
    STDMETHODIMP GetInputStreamAttributes(DWORD i, IMFAttributes **o) override { if (!o) return E_POINTER; if (i) return MF_E_INVALIDSTREAMNUMBER; *o = in_attr; in_attr->AddRef(); return S_OK; }
    STDMETHODIMP GetOutputStreamAttributes(DWORD i, IMFAttributes **o) override { if (!o) return E_POINTER; if (i) return MF_E_INVALIDSTREAMNUMBER; *o = out_attr; out_attr->AddRef(); return S_OK; }
    STDMETHODIMP DeleteInputStream(DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP AddInputStreams(DWORD, DWORD *) override { return E_NOTIMPL; }
    STDMETHODIMP GetInputAvailableType(DWORD i, DWORD n, IMFMediaType **o) override { HRESULT z = GetInputAvailableType_(i, n, o); say("GetInputAvailableType %lu: %08lX", n, z); return z; }
    HRESULT GetInputAvailableType_(DWORD i, DWORD n, IMFMediaType **o) {
        if (!o) return E_POINTER; *o = nullptr; if (i) return MF_E_INVALIDSTREAMNUMBER; std::lock_guard<std::mutex> l(m); if (n) return MF_E_NO_MORE_TYPES; P<IMFMediaType> t; HRESULT hr = MFCreateMediaType(t.out()); if (FAILED(hr)) return hr;
        t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12); t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive); t->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
        if (out_type) { MFSetAttributeSize(t, MF_MT_FRAME_SIZE, w, h); MFSetAttributeRatio(t, MF_MT_FRAME_RATE, fps_n, fps_d); t->SetUINT32(MF_MT_DEFAULT_STRIDE, w); t->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE); t->SetUINT32(MF_MT_SAMPLE_SIZE, w * h * 3 / 2); UINT32 a, b; if (SUCCEEDED(MFGetAttributeRatio(out_type, MF_MT_PIXEL_ASPECT_RATIO, &a, &b))) MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, a, b); }
        *o = t; t.p = nullptr; return S_OK;
    }
    STDMETHODIMP GetOutputAvailableType(DWORD i, DWORD n, IMFMediaType **o) override { HRESULT z = GetOutputAvailableType_(i, n, o); say("GetOutputAvailableType %lu: %08lX", n, z); return z; }
    HRESULT GetOutputAvailableType_(DWORD i, DWORD n, IMFMediaType **o) {
        if (!o) return E_POINTER; *o = nullptr; if (i) return MF_E_INVALIDSTREAMNUMBER; static const uint32_t A[] = { eAVEncH264VProfile_High, eAVEncH264VProfile_Main, eAVEncH264VProfile_ConstrainedBase }; if (n >= (hevc ? 1u : 3u)) return MF_E_NO_MORE_TYPES;
        std::lock_guard<std::mutex> l(m); P<IMFMediaType> t; HRESULT hr = MFCreateMediaType(t.out()); if (FAILED(hr)) return hr; t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); t->SetGUID(MF_MT_SUBTYPE, hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264);
        t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive); t->SetUINT32(MF_MT_MPEG2_PROFILE, hevc ? eAVEncH265VProfile_Main_420_8 : A[n]); if (out_type) { MFSetAttributeSize(t, MF_MT_FRAME_SIZE, w, h); MFSetAttributeRatio(t, MF_MT_FRAME_RATE, fps_n, fps_d); }
        *o = t; t.p = nullptr; return S_OK;
    }
    STDMETHODIMP SetOutputType(DWORD i, IMFMediaType *t, DWORD f) override { say_type("output", t); HRESULT z = SetOutputType_(i, t, f); say("SetOutputType flags %lu: %08lX", f, z); return z; }
    HRESULT SetOutputType_(DWORD i, IMFMediaType *t, DWORD f) {
        if (i) return MF_E_INVALIDSTREAMNUMBER; if (f & ~MFT_SET_TYPE_TEST_ONLY) return E_INVALIDARG; uint32_t W = 0, H = 0, n = 0, d = 0; HRESULT hr; if (t && FAILED(hr = check_out(t, &W, &H, &n, &d))) return hr; if (f) return S_OK;
        std::lock_guard<std::mutex> l(m); if (shut) return MF_E_SHUTDOWN; if (!t) { if (busy()) return MF_E_TRANSFORM_CANNOT_CHANGE_MEDIATYPE_WHILE_PROCESSING; out_type = P<IMFMediaType>(); in_type = P<IMFMediaType>(); renew = true; SetEvent(wake); return S_OK; }
        const uint32_t rate = u32(t, MF_MT_AVG_BITRATE, 0), was = u32(out_type, MF_MT_MPEG2_PROFILE, 0); const bool only_rate = out_type && W == w && H == h && n == fps_n && d == fps_d && was == u32(t, MF_MT_MPEG2_PROFILE, 0);
        if (!only_rate && busy()) return MF_E_TRANSFORM_CANNOT_CHANGE_MEDIATYPE_WHILE_PROCESSING;
        P<IMFMediaType> c; if (FAILED(hr = copy_type(t, c.out()))) return hr; if (only_rate) { UINT8 *b; UINT32 k; if (SUCCEEDED(out_type->GetAllocatedBlob(MF_MT_MPEG_SEQUENCE_HEADER, &b, &k))) { c->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, b, k); CoTaskMemFree(b); } }
        if (in_type && (W != w || H != h)) in_type = P<IMFMediaType>(); out_type = c; w = W; h = H; fps_n = n; fps_d = d; if (rate) { set.mean = rate; rate_next = rate; } uint32_t g = u32(t, MF_MT_MAX_KEYFRAME_SPACING, 0); if (g) set.gop = g; if (!only_rate) { renew = true; free_staging.clear(); } SetEvent(wake); return S_OK;
    }
    STDMETHODIMP SetInputType(DWORD i, IMFMediaType *t, DWORD f) override { say_type("input", t); HRESULT z = SetInputType_(i, t, f); say("SetInputType flags %lu: %08lX", f, z); return z; }
    HRESULT SetInputType_(DWORD i, IMFMediaType *t, DWORD f) {
        if (i) return MF_E_INVALIDSTREAMNUMBER; if (f & ~MFT_SET_TYPE_TEST_ONLY) return E_INVALIDARG; std::lock_guard<std::mutex> l(m); if (shut) return MF_E_SHUTDOWN; if (!t) { if (busy()) return MF_E_TRANSFORM_CANNOT_CHANGE_MEDIATYPE_WHILE_PROCESSING; if (!f) in_type = P<IMFMediaType>(); return S_OK; }
        if (!out_type) return MF_E_TRANSFORM_TYPE_NOT_SET; GUID g; UINT32 W, H; if (FAILED(t->GetGUID(MF_MT_MAJOR_TYPE, &g)) || g != MFMediaType_Video || FAILED(t->GetGUID(MF_MT_SUBTYPE, &g)) || g != MFVideoFormat_NV12 || FAILED(MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &W, &H)) || W != w || H != h) return MF_E_INVALIDMEDIATYPE;
        if (f) return S_OK; if (busy()) return MF_E_TRANSFORM_CANNOT_CHANGE_MEDIATYPE_WHILE_PROCESSING; P<IMFMediaType> c; HRESULT hr = copy_type(t, c.out()); if (FAILED(hr)) return hr; in_type = c; renew = true; SetEvent(wake); return S_OK;
    }
    STDMETHODIMP GetInputCurrentType(DWORD i, IMFMediaType **o) override { if (!o) return E_POINTER; if (i) return MF_E_INVALIDSTREAMNUMBER; std::lock_guard<std::mutex> l(m); return in_type ? copy_type(in_type, o) : MF_E_TRANSFORM_TYPE_NOT_SET; }
    STDMETHODIMP GetOutputCurrentType(DWORD i, IMFMediaType **o) override { if (!o) return E_POINTER; if (i) return MF_E_INVALIDSTREAMNUMBER; std::lock_guard<std::mutex> l(m); return out_type ? copy_type(out_type, o) : MF_E_TRANSFORM_TYPE_NOT_SET; }
    STDMETHODIMP GetInputStatus(DWORD i, DWORD *f) override { if (!f) return E_POINTER; if (i) return MF_E_INVALIDSTREAMNUMBER; std::lock_guard<std::mutex> l(m); *f = wants ? MFT_INPUT_STATUS_ACCEPT_DATA : 0; return S_OK; }
    STDMETHODIMP GetOutputStatus(DWORD *f) override { if (!f) return E_POINTER; std::lock_guard<std::mutex> l(m); *f = out.empty() ? 0 : MFT_OUTPUT_STATUS_SAMPLE_READY; return S_OK; }
    STDMETHODIMP SetOutputBounds(LONGLONG, LONGLONG) override { return E_NOTIMPL; }
    STDMETHODIMP ProcessEvent(DWORD, IMFMediaEvent *) override { return E_NOTIMPL; }
    STDMETHODIMP ProcessMessage(MFT_MESSAGE_TYPE t, ULONG_PTR v) override { HRESULT z = ProcessMessage_(t, v); say("ProcessMessage %08X: %08lX", (unsigned)t, z); return z; }
    HRESULT ProcessMessage_(MFT_MESSAGE_TYPE t, ULONG_PTR v) {
        HRESULT hr; if (t == MFT_MESSAGE_SET_D3D_MANAGER) { P<IMFDXGIDeviceManager> g; if (v && FAILED(hr = ((IUnknown *)v)->QueryInterface(IID_PPV_ARGS(g.out())))) return hr; std::lock_guard<std::mutex> l(m); if (!v) { free_staging.clear(); staging_dev = P<ID3D11Device>(); } return S_OK; } // the pictures bring their own device along
        if (FAILED(hr = locked())) return hr; std::lock_guard<std::mutex> l(m); if (shut) return MF_E_SHUTDOWN;
        switch (t) {
        case MFT_MESSAGE_NOTIFY_START_OF_STREAM: if (!out_type || !in_type) return MF_E_TRANSFORM_TYPE_NOT_SET; if (!started) { started = true; wants = 0; } ask(); break;
        case MFT_MESSAGE_NOTIFY_END_OF_STREAM: wants = 0; started = false; break;
        case MFT_MESSAGE_COMMAND_DRAIN: wants = 0; draining = true; break;
        case MFT_MESSAGE_COMMAND_FLUSH: case MFT_MESSAGE_NOTIFY_END_STREAMING: in.clear(); out.clear(); wants = 0; started = draining = false; epoch++; inside = 0; break_next = false; if (t == MFT_MESSAGE_COMMAND_FLUSH) broken = false; break;
        case MFT_MESSAGE_COMMAND_MARKER: return E_NOTIMPL;
        default: return S_OK;
        }
        SetEvent(wake); return S_OK;
    }
    STDMETHODIMP ProcessInput(DWORD i, IMFSample *s, DWORD f) override {
        HRESULT hr; if (FAILED(hr = locked())) return hr; if (!s) return E_POINTER; if (i) return MF_E_INVALIDSTREAMNUMBER; if (f) return E_INVALIDARG; std::lock_guard<std::mutex> l(m); if (shut) return MF_E_SHUTDOWN; if (broken) return MF_E_HW_MFT_FAILED_START_STREAMING; if (!in_type || !out_type) return MF_E_TRANSFORM_TYPE_NOT_SET; if (!started || draining || !wants) return MF_E_NOTACCEPTING;
        In x; x.time = 0; if (FAILED(s->GetSampleTime(&x.time))) return MF_E_NO_SAMPLE_TIMESTAMP; if (FAILED(s->GetSampleDuration(&x.duration)) || x.duration <= 0) x.duration = 10000000ll * fps_d / fps_n; x.key = u32(s, MFSampleExtension_VideoEncodePictureType, ~0u) == eAVEncH264PictureType_IDR || key_next; UINT64 q = 0; s->GetUINT64(MFSampleExtension_VideoEncodeQP, &q); x.qp = set.mode == eAVEncCommonRateControlMode_Quality && (q & 0xFFFF) && (q & 0xFFFF) <= 51 ? (uint32_t)(q & 0xFFFF) : 0;
        UINT32 n = 0; s->GetCount(&n); if (n) { MFCreateAttributes(x.more.out(), n); if (x.more) s->CopyAllItems(x.more); }
        DWORD count = 0; s->GetBufferCount(&count); P<IMFMediaBuffer> b; P<IMFDXGIBuffer> g; if (!count) return E_INVALIDARG;
        if (count == 1 && SUCCEEDED(s->GetBufferByIndex(0, b.out())) && SUCCEEDED(b->QueryInterface(IID_PPV_ARGS(g.out())))) {
            // copied by the graphics chip at once, so the program gets its texture back early; the worker reads the copy
            P<ID3D11Texture2D> t; UINT sub = 0; if (FAILED(hr = g->GetResource(IID_PPV_ARGS(t.out())))) return hr; g->GetSubresourceIndex(&sub); D3D11_TEXTURE2D_DESC d; t->GetDesc(&d); if (d.Format != DXGI_FORMAT_NV12 || d.Width < w || d.Height < h) return MF_E_INVALIDMEDIATYPE;
            P<ID3D11Device> dev; t->GetDevice(dev.out()); if (dev != staging_dev) { free_staging.clear(); staging_dev = dev; P<ID3D11Multithread> mt; P<ID3D11DeviceContext> c; dev->GetImmediateContext(c.out()); if (SUCCEEDED(c->QueryInterface(IID_PPV_ARGS(mt.out())))) mt->SetMultithreadProtected(TRUE); }
            if (!free_staging.empty()) { x.staging = free_staging.back(); free_staging.pop_back(); } else { D3D11_TEXTURE2D_DESC e = {}; e.Width = w; e.Height = h; e.MipLevels = e.ArraySize = 1; e.Format = DXGI_FORMAT_NV12; e.SampleDesc.Count = 1; e.Usage = D3D11_USAGE_STAGING; e.CPUAccessFlags = D3D11_CPU_ACCESS_READ; if (FAILED(hr = dev->CreateTexture2D(&e, nullptr, x.staging.out()))) return hr; }
            P<ID3D11DeviceContext> c; dev->GetImmediateContext(c.out()); D3D11_BOX box = { 0, 0, 0, w, h, 1 }; c->CopySubresourceRegion(x.staging, 0, 0, 0, 0, t, sub, &box); c->Flush();
        } else x.s = s;
        key_next = false; wants--; try { in.push_back(std::move(x)); } catch (...) { return E_OUTOFMEMORY; } SetEvent(wake); return S_OK;
    }
    STDMETHODIMP ProcessOutput(DWORD, DWORD n, MFT_OUTPUT_DATA_BUFFER *o, DWORD *st) override {
        HRESULT hr; if (FAILED(hr = locked())) return hr; if (!o || !st) return E_POINTER; if (n != 1) return E_INVALIDARG; std::lock_guard<std::mutex> l(m); if (shut) return MF_E_SHUTDOWN; if (out.empty()) return E_UNEXPECTED;
        *st = 0; o->dwStatus = 0; o->pEvents = nullptr; o->pSample = out.front(); o->pSample->AddRef(); out.pop_front(); ask(); return S_OK;
    }

    // ---- events and end ----
    STDMETHODIMP GetEvent(DWORD f, IMFMediaEvent **e) override { return queue->GetEvent(f, e); } // waits without our lock
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback *c, IUnknown *s) override { return queue->BeginGetEvent(c, s); }
    STDMETHODIMP EndGetEvent(IMFAsyncResult *r, IMFMediaEvent **e) override { return queue->EndGetEvent(r, e); }
    STDMETHODIMP QueueEvent(MediaEventType t, REFGUID g, HRESULT s, const PROPVARIANT *v) override { return queue->QueueEventParamVar(t, g, s, v); }
    STDMETHODIMP Shutdown() override { stop(); return S_OK; }
    STDMETHODIMP GetShutdownStatus(MFSHUTDOWN_STATUS *s) override { if (!s) return E_POINTER; std::lock_guard<std::mutex> l(m); if (!shut) return MF_E_INVALIDREQUEST; *s = MFSHUTDOWN_COMPLETED; return S_OK; }

    // ---- ICodecAPI ----
    enum { NUMBER, SWITCH, LONG64 };
    struct Entry { const GUID *k; int kind; uint32_t lo, hi, def; bool live; }; // live = may be changed while running
    static const Entry *entry(const GUID *k) {
        static const Entry E[] = {
            { &CODECAPI_AVEncCommonRateControlMode, NUMBER, 0, eAVEncCommonRateControlMode_LowDelayVBR, eAVEncCommonRateControlMode_UnconstrainedVBR, false }, { &CODECAPI_AVEncCommonMeanBitRate, NUMBER, 32000, 240000000, 0, true }, { &CODECAPI_AVEncCommonMaxBitRate, NUMBER, 32000, 240000000, 0, true },
            { &CODECAPI_AVEncCommonBufferSize, NUMBER, 1, 0xFFFFFFFF, 0, false }, { &CODECAPI_AVEncCommonQuality, NUMBER, 0, 100, 70, true }, { &CODECAPI_AVEncCommonQualityVsSpeed, NUMBER, 0, 100, 33, false }, { &CODECAPI_AVEncMPVGOPSize, NUMBER, 0, 0xFFFFFFFF, 0, false }, { &CODECAPI_AVEncMPVDefaultBPictureCount, NUMBER, 0, 3, 0, false },
            { &CODECAPI_AVEncVideoEncodeQP, LONG64, 1, 51, 24, true }, { &CODECAPI_AVEncVideoForceKeyFrame, NUMBER, 0, 1, 0, true }, { &CODECAPI_AVEncVideoMaxNumRefFrame, NUMBER, 1, 2, 2, false }, { &CODECAPI_AVEncH264CABACEnable, SWITCH, 0, 1, 1, false }, { &CODECAPI_AVLowLatencyMode, SWITCH, 0, 1, 0, false }, { &CODECAPI_AVEncCommonRealTime, SWITCH, 0, 1, 0, false },
            { &CODECAPI_AVScenarioInfo, NUMBER, 0, eAVScenarioInfo_DisplayRemotingWithFeatureMap, 0, true } }; // what the pictures are for: browsers insist on being able to tell; the unit has no use for it
        for (auto &e : E) if (k && *k == *e.k) return &e; return nullptr;
    }
    const Entry *mine(const GUID *k) const { const Entry *e = entry(k); return e && !(hevc && e->k == &CODECAPI_AVEncH264CABACEnable) ? e : nullptr; }
    static void give(const Entry *e, uint32_t v, VARIANT *o) { *o = VARIANT{}; if (e->kind == SWITCH) { o->vt = VT_BOOL; o->boolVal = v ? VARIANT_TRUE : VARIANT_FALSE; } else if (e->kind == LONG64) { o->vt = VT_UI8; o->ullVal = v; } else { o->vt = VT_UI4; o->ulVal = v; } }
    STDMETHODIMP IsSupported(const GUID *k) override { HRESULT z = IsSupported_(k); say("IsSupported %08lX: %08lX", k ? k->Data1 : 0, z); return z; }
    HRESULT IsSupported_(const GUID *k) { return mine(k) ? S_OK : E_NOTIMPL; }
    STDMETHODIMP IsModifiable(const GUID *k) override { const Entry *e = mine(k); if (!e) return E_NOTIMPL; std::lock_guard<std::mutex> l(m); return e->live || !busy() ? S_OK : S_FALSE; }
    STDMETHODIMP GetParameterRange(const GUID *k, VARIANT *a, VARIANT *b, VARIANT *c) override { const Entry *e = mine(k); if (!e) return E_NOTIMPL; if (!a || !b || !c) return E_POINTER; if (e->kind == SWITCH) return E_NOTIMPL; give(e, e->lo, a); give(e, e->hi, b); give(e, 1, c); return S_OK; }
    STDMETHODIMP GetParameterValues(const GUID *k, VARIANT **o, ULONG *n) override {
        if (!o || !n) return E_POINTER; *o = nullptr; *n = 0; const Entry *e = mine(k); if (!e) return E_NOTIMPL; static const uint32_t M[] = { eAVEncCommonRateControlMode_CBR, eAVEncCommonRateControlMode_PeakConstrainedVBR, eAVEncCommonRateControlMode_UnconstrainedVBR, eAVEncCommonRateControlMode_Quality, eAVEncCommonRateControlMode_LowDelayVBR }, B[] = { 0, 1 };
        const bool mo = e->k == &CODECAPI_AVEncCommonRateControlMode; if (!mo && e->kind != SWITCH) return E_NOTIMPL; const uint32_t *v = mo ? M : B, c = mo ? 5 : 2; if (!(*o = (VARIANT *)CoTaskMemAlloc(c * sizeof(VARIANT)))) return E_OUTOFMEMORY; for (uint32_t i = 0; i < c; i++) give(e, v[i], *o + i); *n = c; return S_OK;
    }
    STDMETHODIMP GetDefaultValue(const GUID *k, VARIANT *o) override { const Entry *e = mine(k); if (!e) return E_NOTIMPL; if (!o) return E_POINTER; give(e, e->def, o); return S_OK; }
    STDMETHODIMP GetValue(const GUID *k, VARIANT *o) override { HRESULT z = GetValue_(k, o); say("GetValue %08lX: %08lX", k ? k->Data1 : 0, z); return z; }
    HRESULT GetValue_(const GUID *k, VARIANT *o) {
        const Entry *e = mine(k); if (!e) return E_NOTIMPL; if (!o) return E_POINTER; std::lock_guard<std::mutex> l(m); const GUID *g = e->k; uint32_t v = g == &CODECAPI_AVEncCommonRateControlMode ? set.mode : g == &CODECAPI_AVEncCommonMeanBitRate ? set.mean : g == &CODECAPI_AVEncCommonMaxBitRate ? set.peak : g == &CODECAPI_AVEncCommonBufferSize ? set.buffer :
            g == &CODECAPI_AVEncCommonQuality ? set.quality : g == &CODECAPI_AVEncCommonQualityVsSpeed ? set.speed : g == &CODECAPI_AVEncMPVGOPSize ? set.gop : g == &CODECAPI_AVEncMPVDefaultBPictureCount ? set.b : g == &CODECAPI_AVEncVideoEncodeQP ? set.qp : g == &CODECAPI_AVEncVideoForceKeyFrame ? key_next : g == &CODECAPI_AVEncVideoMaxNumRefFrame ? set.refs : g == &CODECAPI_AVEncH264CABACEnable ? set.cabac : g == &CODECAPI_AVLowLatencyMode ? set.latency : g == &CODECAPI_AVScenarioInfo ? set.scene : set.real_time;
        give(e, v, o); return S_OK;
    }
    STDMETHODIMP SetValue(const GUID *k, VARIANT *x) override { HRESULT z = SetValue_(k, x); say("SetValue %08lX kind %u value %lu: %08lX", k ? k->Data1 : 0, x ? x->vt : 0, x ? x->ulVal : 0, z); return z; }
    HRESULT SetValue_(const GUID *k, VARIANT *x) {
        const Entry *e = mine(k); if (!e) return E_NOTIMPL; if (!x) return E_POINTER; uint32_t v; switch (x->vt) { case VT_UI4: v = x->ulVal; break; case VT_I4: v = x->lVal; break; case VT_BOOL: v = x->boolVal != VARIANT_FALSE; break; case VT_UI8: case VT_I8: v = (uint32_t)(x->ullVal & 0xFFFF); break; default: return E_INVALIDARG; }
        const GUID *g = e->k; if (e->kind == SWITCH) v = !!v; const bool rate = g == &CODECAPI_AVEncCommonMeanBitRate || g == &CODECAPI_AVEncCommonMaxBitRate; if (rate) v = min(max(v, e->lo), e->hi); if (v < e->lo || v > e->hi) return E_INVALIDARG;
        std::lock_guard<std::mutex> l(m); if (!e->live && busy()) return MF_E_TRANSFORM_CANNOT_CHANGE_MEDIATYPE_WHILE_PROCESSING;
        if (g == &CODECAPI_AVEncCommonRateControlMode) set.mode = v; else if (g == &CODECAPI_AVEncCommonMeanBitRate) { set.mean = rate_next = v; if (out_type) out_type->SetUINT32(MF_MT_AVG_BITRATE, v); } else if (g == &CODECAPI_AVEncCommonMaxBitRate) set.peak = v; else if (g == &CODECAPI_AVEncCommonBufferSize) set.buffer = v;
        else if (g == &CODECAPI_AVEncCommonQuality) { set.quality = v; set.qp = qp_next = max(1u, 51 - v * 27 / 70); } else if (g == &CODECAPI_AVEncCommonQualityVsSpeed) set.speed = v; else if (g == &CODECAPI_AVEncMPVGOPSize) set.gop = v == 0xFFFFFFFF ? 0 : v; else if (g == &CODECAPI_AVEncMPVDefaultBPictureCount) set.b = v; else if (g == &CODECAPI_AVEncVideoEncodeQP) set.qp = qp_next = v;
        else if (g == &CODECAPI_AVEncVideoForceKeyFrame) key_next = v; else if (g == &CODECAPI_AVEncVideoMaxNumRefFrame) set.refs = v; else if (g == &CODECAPI_AVEncH264CABACEnable) set.cabac = v; else if (g == &CODECAPI_AVLowLatencyMode) set.latency = v; else if (g == &CODECAPI_AVScenarioInfo) set.scene = v; else set.real_time = v;
        if (!e->live) renew = true; SetEvent(wake); return S_OK;
    }
    STDMETHODIMP RegisterForEvent(const GUID *, LONG_PTR) override { return E_NOTIMPL; }
    STDMETHODIMP UnregisterForEvent(const GUID *) override { return E_NOTIMPL; }
    STDMETHODIMP SetAllDefaults() override { std::lock_guard<std::mutex> l(m); if (busy()) return MF_E_TRANSFORM_CANNOT_CHANGE_MEDIATYPE_WHILE_PROCESSING; uint32_t r = u32(out_type, MF_MT_AVG_BITRATE, 0); set = Settings(); set.mean = r; renew = true; SetEvent(wake); return S_OK; }
    STDMETHODIMP SetValueWithNotify(const GUID *k, VARIANT *v, GUID **g, ULONG *n) override { if (g) *g = nullptr; if (n) *n = 0; return SetValue(k, v); }
    STDMETHODIMP SetAllDefaultsWithNotify(GUID **g, ULONG *n) override { if (g) *g = nullptr; if (n) *n = 0; return SetAllDefaults(); }
    STDMETHODIMP GetAllSettings(IStream *) override { return E_NOTIMPL; }
    STDMETHODIMP SetAllSettings(IStream *) override { return E_NOTIMPL; }
    STDMETHODIMP SetAllSettingsWithNotify(IStream *, GUID **, ULONG *) override { return E_NOTIMPL; }
};

class Factory final : public IClassFactory {
    std::atomic<long> refs{ 1 }; const bool hevc;
public:
    explicit Factory(bool x) : hevc(x) { objects++; } ~Factory() { objects--; }
    STDMETHODIMP QueryInterface(REFIID i, void **o) override { if (!o) return E_POINTER; *o = nullptr; if (i != __uuidof(IUnknown) && i != __uuidof(IClassFactory)) return E_NOINTERFACE; *o = (IClassFactory *)this; AddRef(); return S_OK; }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
    STDMETHODIMP_(ULONG) Release() override { long r = --refs; if (!r) delete this; return r; }
    STDMETHODIMP CreateInstance(IUnknown *a, REFIID i, void **o) override {
        if (!o) return E_POINTER; *o = nullptr; if (a) return CLASS_E_NOAGGREGATION; if (!VStream::present()) return MF_E_HW_MFT_FAILED_START_STREAMING; // no video unit: the program takes the next encoder, in software
        log_on(); say("new encoder %s", hevc ? "HEVC" : "H.264"); Encoder *e = new (std::nothrow) Encoder(hevc); if (!e) return E_OUTOFMEMORY; HRESULT hr = e->begin(); if (SUCCEEDED(hr)) hr = e->QueryInterface(i, o); e->Release(); return hr;
    }
    STDMETHODIMP LockServer(BOOL b) override { objects += b ? 1 : -1; return S_OK; }
};
STDAPI DllGetClassObject(REFCLSID c, REFIID i, void **o) { if (!o) return E_POINTER; *o = nullptr; const bool a = c == CLSID_F6EncH264, b = c == CLSID_F6EncHevc; if (!a && !b) return CLASS_E_CLASSNOTAVAILABLE; Factory *f = new (std::nothrow) Factory(b); if (!f) return E_OUTOFMEMORY; HRESULT hr = f->QueryInterface(i, o); f->Release(); return hr; }
STDAPI DllCanUnloadNow() { return objects ? S_FALSE : S_OK; }
BOOL WINAPI DllMain(HINSTANCE h, DWORD r, void *) { if (r == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(h); return TRUE; }
