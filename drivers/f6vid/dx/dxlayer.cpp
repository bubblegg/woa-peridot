// SPDX-License-Identifier: GPL-2.0-only
// Thin layer in front of the graphics driver's Direct3D 11 part (qcdx11*.dll): every call goes straight through, only the video decoder functions are answered here, with the phone's video unit (driver f6vid).
// Windows' own decoders and the browsers use exactly these functions, so they need no changes.
#include <windows.h>
#include <d3d10umddi.h>
#include <initguid.h>
#include <d3d11.h>
#include <stdio.h>
#include <stdarg.h>
#include <atomic>
#include <new>
#include <algorithm>
#include <deque>
#include <vector>
#include <unordered_map>
#include "../user/vdec.h"
#include "h264.h"
#include "hevc.h"
#include "vp9.h"
#include "av1.h"

#if defined(_M_IX86)
#define REAL L"qcdx11x86um.dll"
#else
#define REAL L"qcdx11arm64xum.dll"
#endif
#define KEY L"SOFTWARE\\f6vid"

// ---------------------------------------------------------------- log (only when the registry names a folder)
static FILE *Log; static SRWLOCK LogLock = SRWLOCK_INIT;
static void say(const char *f, ...) { if (!Log) return; AcquireSRWLockExclusive(&LogLock); fprintf(Log, "%6lu %5lu ", GetTickCount() % 1000000, GetCurrentThreadId()); va_list a; va_start(a, f); vfprintf(Log, f, a); va_end(a); fputc('\n', Log); fflush(Log); ReleaseSRWLockExclusive(&LogLock); }

#ifdef SPY
#include "spy.h"
#endif

// ---------------------------------------------------------------- the real driver and its devices
struct Device {
    void *key;                      // the driver's private memory for the device
    D3D11_1DDI_DEVICEFUNCS f;       // the real functions; all versions begin with these, in this order
    PFND3D10DDI_RETRIEVESUBOBJECT sub;
    D3D11_1DDI_VIDEODEVICEFUNCS v;  // the real video functions
    PFND3DWDDM2_0DDI_QUERYVIDEOCAPABILITIES caps;
    SIZE_T view;                    // size of the driver's part of a decoder view
    // textures the unit's pictures go into and the views on them: whoever uses one gets the picture finished first
    struct Tex { UINT slices; bool shared, shown; UINT w, h; bool ten; }; struct Part { void *res; UINT first, count; };
    SRWLOCK guard = SRWLOCK_INIT; std::unordered_map<void *, Tex> tex; std::unordered_map<void *, Part> parts; std::atomic<int> texs{0};
    // Windows may destroy textures in any thread, also while this one puts a picture into it. Everything that touches pictures on their way (the decoders' lists, bound) holds this lock; order: use, then guard
    struct Use { CRITICAL_SECTION c; Use() { InitializeCriticalSection(&c); } ~Use() { DeleteCriticalSection(&c); } } use;
    Part bound[6][128] = {}; std::atomic<int> bounds{0};    // shader inputs that show such textures
    D3D11_1DDI_DEVICEFUNCS *table;              // the functions as Windows calls them; a driver may change them at any time from inside a call
    bool hot = false, draws = false;            // hot: a picture on its way belongs to a shader input, so the next drawing has to look. draws: the drawing functions are ours (only from the first such case on)
    std::vector<struct Decoder *> decs; std::atomic<int> active{0};   // decoders that have begun at least one picture, and how many
    void *x[21] = {};               // the real display functions
    D3D10DDI_HRTCORELAYER rt; PFND3D10DDI_SETERROR_CB error = nullptr;
};
struct Hold { Device *g; Hold(Device *d) : g(d) { EnterCriticalSection(&g->use.c); } ~Hold() { LeaveCriticalSection(&g->use.c); } Hold(const Hold &) = delete;
};
static HMODULE Real; static PFND3D10DDI_OPENADAPTER RealOpen; static D3D10_2DDI_ADAPTERFUNCS RealAdapter; static SRWLOCK Lock = SRWLOCK_INIT;
static std::atomic<Device *> Devices[64]; static std::atomic<int> Top;
static Device *of(D3D10DDI_HDEVICE h) { const int n = Top.load(std::memory_order_acquire); for (int i = 0; i < n; i++) { Device *d = Devices[i].load(std::memory_order_acquire); if (d && d->key == h.pDrvPrivate) return d; } return nullptr; }

// who had to wait for a picture
enum Who { W_SHADER, W_BOUND, W_COPY, W_SCALER, W_FLUSH, W_QUERY, W_PRESENT, W_PLANES, W_BLT, W_NEW, W_FULL, W_END, W_ROTATE, W_CLEAR, W_LIST, W_OTHER, W_N };
static const char *const WHO[W_N] = { "shader", "bound", "copy", "scaler", "flush", "query", "present", "planes", "blt", "new", "full", "end", "rotate", "clear", "list", "write" };
static void need(D3D10DDI_HDEVICE h, Device *g, void *res, UINT first, UINT count, Who w); // the pictures for these parts of the texture have to be there now (res = 0: all)
static void forget(Device *g, void *res);
static void take_draws(Device *g);

// ---------------------------------------------------------------- buffers for settings and compressed data: plain memory
struct Data { const void *mark; uint8_t *p; UINT size; };
static const int Mark = 0;          // its address in front of the private memory tells our buffers from the driver's resources
static Data *mine(D3D10DDI_HRESOURCE h) { Data *d = (Data *)h.pDrvPrivate; return d && d->mark == &Mark ? d : nullptr; }

static SIZE_T APIENTRY CalcResource(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATERESOURCE *a) { SIZE_T n = of(h)->f.pfnCalcPrivateResourceSize(h, a); return max(n, sizeof(Data)); }
static void APIENTRY CreateResource(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATERESOURCE *a, D3D10DDI_HRESOURCE r, D3D10DDI_HRTRESOURCE rt) {
    if (a->DecoderBufferType != D3D11_1DDI_VIDEO_DECODER_BUFFER_UNKNOWN && a->ResourceDimension == D3D10DDIRESOURCE_BUFFER) {
        Data *d = (Data *)r.pDrvPrivate; d->mark = &Mark; d->size = a->pMipInfoList ? a->pMipInfoList[0].TexelWidth : 0; d->p = (uint8_t *)VirtualAlloc(nullptr, d->size ? d->size : 1, MEM_COMMIT, PAGE_READWRITE);
        if (!d->p) { d->size = 0; if (Device *g = of(h); g->error) g->error(g->rt, E_OUTOFMEMORY); }
        say("buffer type %d size %u usage %u bind %X map %X", a->DecoderBufferType, d->size, a->Usage, a->BindFlags, a->MapFlags); return;
    }
    if (a->BindFlags & D3D11_DDI_BIND_DECODER && a->pMipInfoList) say("picture memory %ux%u format %d array %u bind %X misc %X", a->pMipInfoList[0].TexelWidth, a->pMipInfoList[0].TexelHeight, a->Format, a->ArraySize, a->BindFlags, a->MiscFlags);
    Device *g = of(h); if (a->BindFlags & D3D11_DDI_BIND_DECODER && a->ResourceDimension != D3D10DDIRESOURCE_BUFFER) {
        const UINT w = a->pMipInfoList ? a->pMipInfoList[0].TexelWidth : 0, high = a->pMipInfoList ? a->pMipInfoList[0].TexelHeight : 0; const bool ten = a->Format == DXGI_FORMAT_P010 || a->Format == DXGI_FORMAT_P016;
        AcquireSRWLockExclusive(&g->guard); try { g->tex[r.pDrvPrivate] = { max(1u, a->ArraySize), (a->MiscFlags & 0xFFF2) != 0, false, w, high, ten }; } catch (...) {} g->texs = (int)g->tex.size(); ReleaseSRWLockExclusive(&g->guard); }
    g->f.pfnCreateResource(h, a, r, rt);
}
static void APIENTRY DestroyResource(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE r) { if (Data *d = mine(r)) { if (d->p) VirtualFree(d->p, 0, MEM_RELEASE); d->p = nullptr; d->mark = nullptr; return; } Device *g = of(h); if (g->texs) forget(g, r.pDrvPrivate); g->f.pfnDestroyResource(h, r); }
static BOOL APIENTRY Busy(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE r) { return mine(r) ? FALSE : of(h)->f.pfnResourceIsStagingBusy(h, r); }
#define MAP(name) static void APIENTRY name(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE r, UINT s, D3D10_DDI_MAP m, UINT fl, D3D10DDI_MAPPED_SUBRESOURCE *o) { \
    if (Data *d = mine(r)) { o->pData = d->p; o->RowPitch = o->DepthPitch = d->size; return; } of(h)->f.pfn##name(h, r, s, m, fl, o); }
#define UNMAP(name) static void APIENTRY name(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE r, UINT s) { if (!mine(r)) of(h)->f.pfn##name(h, r, s); }
MAP(DynamicIABufferMapNoOverwrite) MAP(DynamicIABufferMapDiscard) MAP(DynamicResourceMapDiscard) MAP(StagingResourceMap) MAP(ResourceMap)
UNMAP(DynamicIABufferUnmap) UNMAP(DynamicResourceUnmap) UNMAP(StagingResourceUnmap) UNMAP(ResourceUnmap)

// ---------------------------------------------------------------- the decoder
static bool Unit; // is the video unit there? otherwise no decoding is offered at all: the driver's own answer leads to garbage, Windows then takes its software decoders
static const struct { const GUID *g; uint32_t codec; bool ten; UINT raw; } KINDS[] = {
    { &D3D11_DECODER_PROFILE_H264_VLD_NOFGT, VD_AVC, false, 2 },
    { &D3D11_DECODER_PROFILE_HEVC_VLD_MAIN, VD_HEVC, false, 1 }, { &D3D11_DECODER_PROFILE_HEVC_VLD_MAIN10, VD_HEVC, true, 1 },
    { &D3D11_DECODER_PROFILE_VP9_VLD_PROFILE0, VD_VP9, false, 1 }, { &D3D11_DECODER_PROFILE_VP9_VLD_10BIT_PROFILE2, VD_VP9, true, 1 },
    { &D3D11_DECODER_PROFILE_AV1_VLD_PROFILE0, VD_AV1, false, 1 },
};
static decltype(&KINDS[0]) kind_of(const GUID &g) { for (auto &k : KINDS) if (*k.g == g) return &k; return nullptr; }
static bool takes(decltype(&KINDS[0]) k, DXGI_FORMAT f) { return k->codec == VD_AV1 ? f == DXGI_FORMAT_NV12 || f == DXGI_FORMAT_P010 : f == (k->ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12); }
static bool fits(const D3D11_1DDI_VIDEO_DECODER_DESC *d) {
    auto k = kind_of(d->Guid); const UINT w = d->SampleWidth, h = d->SampleHeight;
    return Unit && k && takes(k, d->OutputFormat) && w && h && max(w, h) <= 8192 && min(w, h) <= 4320 && (uint64_t)w * h <= 8192ull * 4320;
}
struct View { D3D10DDI_HRESOURCE res; UINT sub; UINT w, h; bool known, ten; };     // known: made by this device. Otherwise (opened from another one) nobody tells when it is used
static_assert(offsetof(D3DWDDM2_4DDI_VIDEODEVICEFUNCS, pfnVideoDecoderSubmitBuffers2) == offsetof(D3DWDDM2_0DDI_VIDEODEVICEFUNCS, pfnVideoDecoderSubmitBuffers1) && offsetof(D3DWDDM2_4DDI_VIDEODEVICEFUNCS, pfnQueryVideoCapabilities) == offsetof(D3DWDDM2_0DDI_VIDEODEVICEFUNCS, pfnQueryVideoCapabilities)
    && offsetof(D3DWDDM2_4DDI_VIDEODEVICEFUNCS, pfnVideoDecoderGetHandle) == offsetof(D3D11_1DDI_VIDEODEVICEFUNCS, pfnVideoDecoderGetHandle) && offsetof(D3DWDDM2_6DDI_DEVICEFUNCS, pfnDestroyDevice) == offsetof(D3D11_1DDI_DEVICEFUNCS, pfnDestroyDevice), "tables differ");
struct Decoder {
    decltype(&KINDS[0]) k; UINT w, h; bool ten; Vdec v; bool running = false, broken = false, waiting = true; uint32_t n = 0, shown = 0, twice = 0; View out = {}; Bytes pic, mat, slices, bits, packet, more; size_t step = 0; Avc avc; Hevc hevc; Vp9 vp9; Av1 av1;
    double busy = 0, copy = 0, build = 0, move = 0;
    struct Wait { uint32_t no; void *res; UINT sub; bool sent; UINT w, h; }; std::deque<Wait> wait; // pictures on their way, in the order they were handed in. Only the last one can be unsent: AV1 holds it back
    uint32_t count[W_N] = {}, forced = 0, kept = 0, since = 0; double time[W_N] = {}, all = 0;
};
struct DecoderSlot { Decoder *d; };
static void finish(D3D10DDI_HDEVICE hd, Device *g, Decoder *d, uint32_t no, Who w);
static Decoder *dec(D3D11_1DDI_HDECODE h) { return ((DecoderSlot *)h.pDrvPrivate)->d; }
static double now() { static LARGE_INTEGER f; if (!f.QuadPart) QueryPerformanceFrequency(&f); LARGE_INTEGER t; QueryPerformanceCounter(&t); return (double)t.QuadPart / f.QuadPart; }

static void APIENTRY ProfileCount(D3D10DDI_HDEVICE, UINT *n) { *n = Unit ? ARRAYSIZE(KINDS) : 0; }
static void APIENTRY Profile(D3D10DDI_HDEVICE, UINT i, GUID *g) { *g = i < ARRAYSIZE(KINDS) ? *KINDS[i].g : GUID{}; }
static void APIENTRY CheckFormat(D3D10DDI_HDEVICE, const GUID *g, DXGI_FORMAT f, BOOL *ok) { auto k = kind_of(*g); *ok = Unit && k && takes(k, f); }
static void APIENTRY ConfigCount(D3D10DDI_HDEVICE, const D3D11_1DDI_VIDEO_DECODER_DESC *d, UINT *n) { *n = fits(d); say("decoder wanted: %08lX %ux%u format %d: %s", d->Guid.Data1, d->SampleWidth, d->SampleHeight, d->OutputFormat, *n ? "yes" : "no"); }
static void APIENTRY Config(D3D10DDI_HDEVICE, const D3D11_1DDI_VIDEO_DECODER_DESC *d, UINT, D3D11_1DDI_VIDEO_DECODER_CONFIG *c) {
    *c = {}; static const GUID NoEncrypt = { 0x1b81beD0, 0xa0c7, 0x11d3, { 0xb9, 0x84, 0x00, 0xc0, 0x4f, 0x2e, 0x73, 0xc5 } };
    c->guidConfigBitstreamEncryption = c->guidConfigMBcontrolEncryption = c->guidConfigResidDiffEncryption = NoEncrypt; auto k = kind_of(d->Guid); c->ConfigBitstreamRaw = k ? k->raw : 1; c->ConfigMinRenderTargetBuffCount = 1;
}
static void APIENTRY BufferCount(D3D10DDI_HDEVICE, const D3D11_1DDI_VIDEO_DECODER_DESC *, UINT *n) { *n = 4; }
static void APIENTRY BufferInfo(D3D10DDI_HDEVICE, const D3D11_1DDI_VIDEO_DECODER_DESC *d, UINT i, D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO *o) {
    static const D3D11_1DDI_VIDEO_DECODER_BUFFER_TYPE T[4] = { D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, D3D11_1DDI_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX, D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL, D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM };
    *o = {}; if (i > 3) return; const UINT all = (d->SampleWidth * d->SampleHeight * 3 / 2 + 0xFFFF) & ~0xFFFFu; const UINT S[4] = { 4096, 4096, 0x20000, max(all, 0x100000u) }; o->Type = T[i]; o->Size = S[i]; o->Usage = D3D10_DDI_USAGE_DYNAMIC;
}
static SIZE_T APIENTRY CalcDecoder(D3D10DDI_HDEVICE, const D3D11_1DDIARG_CREATEVIDEODECODER *) { return sizeof(DecoderSlot); }
static bool start(Decoder *d) {
    d->v.close(); d->v.decode_order = true; d->running = d->v.open(d->k->codec, d->w, d->h, 0, 2) != VD_ERROR; d->waiting = true; d->avc.reset(); d->hevc.reset(); d->vp9.reset(); d->av1.reset(); d->wait.clear(); if (!d->running) say("video unit: %s", d->v.why); return d->running;
}
static HRESULT APIENTRY CreateDecoder(D3D10DDI_HDEVICE, const D3D11_1DDIARG_CREATEVIDEODECODER *a, D3D11_1DDI_HDECODE h, D3D11_1DDI_HRTDECODE) {
    if (!fits(&a->Desc)) return E_INVALIDARG; try { Decoder *d = new (std::nothrow) Decoder; if (!d) return E_OUTOFMEMORY; d->k = kind_of(a->Desc.Guid); d->ten = a->Desc.OutputFormat == DXGI_FORMAT_P010; d->w = a->Desc.SampleWidth; d->h = a->Desc.SampleHeight;
    say("decoder %ux%u kind %u raw %u", d->w, d->h, d->k->codec, a->Config.ConfigBitstreamRaw); d->step = d->k->codec == VD_AVC ? a->Config.ConfigBitstreamRaw == 2 ? sizeof(DXVA_Slice_H264_Short) : sizeof(DXVA_Slice_H264_Long) : d->k->codec == VD_AV1 ? sizeof(DXVA_Tile_AV1) : sizeof(DXVA_Slice_HEVC_Short);
    if (!start(d)) { delete d; return E_FAIL; } ((DecoderSlot *)h.pDrvPrivate)->d = d; return S_OK; } catch (...) { return E_OUTOFMEMORY; }
}
static void APIENTRY DestroyDecoder(D3D10DDI_HDEVICE hd, D3D11_1DDI_HDECODE h) {
    Decoder *d = dec(h); if (!d) return; Device *g = of(hd); Hold hold(g); try { while (d->running && !d->wait.empty()) { const size_t n = d->wait.size(); finish(hd, g, d, d->wait.back().no, W_END); if (d->wait.size() >= n) break; } } catch (...) {}
    for (size_t i = 0; i < g->decs.size(); i++) if (g->decs[i] == d) { g->decs.erase(g->decs.begin() + i); g->active = (int)g->decs.size(); break; }
    say("decoder ends: %u in, %u out, %u twice, %u wanted early, %.2f ms each", d->n, d->shown, d->twice, d->forced, d->shown ? d->all / d->shown * 1e3 : 0); delete d; ((DecoderSlot *)h.pDrvPrivate)->d = nullptr;
}
static HRESULT APIENTRY Extension(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE, const D3D11_1DDIARG_VIDEODECODEREXTENSION *a) { say("extension %u", a->Function); if (a->pPrivateOutputData) memset(a->pPrivateOutputData, 0, a->PrivateOutputDataSize); return a->Function == 7 ? S_OK : E_NOTIMPL; }
static HRESULT APIENTRY BeginFrame(D3D10DDI_HDEVICE hd, D3D11_1DDI_HDECODE h, const D3D11_1DDIARG_VIDEODECODERBEGINFRAME *a) {
    Decoder *d = dec(h); Device *g = of(hd); Hold hold(g); try { if (std::find(g->decs.begin(), g->decs.end(), d) == g->decs.end()) { g->decs.push_back(d); g->active = (int)g->decs.size(); } } catch (...) { return E_OUTOFMEMORY; }
    d->out = *(View *)((uint8_t *)a->hOutputView.pDrvPrivate + g->view); d->pic.clear(); d->mat.clear(); d->slices.clear(); d->bits.clear(); return S_OK;
}

static HRESULT take(Decoder *d, D3D10DDI_HRESOURCE r, UINT type, UINT off, UINT size) {
    Data *b = mine(r); if (!b || !b->p || off > b->size || size > b->size - off) { say("strange buffer: type %u offset %u size %u", type, off, size); return E_INVALIDARG; } const uint8_t *p = b->p + off;
    switch (type) {
    case D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS: d->pic.assign(p, p + size); break;
    case D3D11_1DDI_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX: d->mat.assign(p, p + size); break;
    case D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL: d->slices.insert(d->slices.end(), p, p + size); break;
    case D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM: d->bits.insert(d->bits.end(), p, p + size); break;
    } return S_OK;
}
// a picture may come in several calls; the places in the slice list count from the start of the data of their own call
struct Piece { size_t slices, bits; };
static void settle(Decoder *d, Piece p) { if (!p.bits) return; for (size_t i = p.slices; i + d->step <= d->slices.size(); i += d->step) { UINT v; memcpy(&v, &d->slices[i], 4); v += (UINT)p.bits; memcpy(&d->slices[i], &v, 4); } }
// the descriptions differ from version to version, but all have these four fields
template <class T> static HRESULT APIENTRY Submit(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE h, UINT n, const T *b) {
    try { Decoder *d = dec(h); Piece p = { d->slices.size(), d->bits.size() };
    for (UINT i = 0; i < n; i++) { if (b[i].pIV) return E_INVALIDARG; HRESULT e = take(d, b[i].hResource, b[i].BufferType, b[i].DataOffset, b[i].DataSize); if (FAILED(e)) return e; }
    settle(d, p); return S_OK; } catch (...) { return E_OUTOFMEMORY; }
}

// ---------------------------------------------------------------- pictures on their way
// The unit works on several pictures at the same time and needs 10 to 20 ms for each in 4K. So EndFrame only hands them in; a picture is put into its texture when it is done, at the latest when somebody
// uses the texture (need). All of this happens in the thread that has the device; Windows lets only one in at a time.
static void lost(Decoder *d) { d->running = false; d->wait.clear(); }

static void upload(D3D10DDI_HDEVICE hd, Device *g, Decoder *d, const Decoder::Wait &w, const VdPicture &p) {
    if (p.ten != d->ten) { say("picture %u has the wrong depth", w.no); return; } if (!w.res) return; double t = now(), t0 = t;
    // the graphics driver wants the colours right below the brightness, the unit leaves a gap up to the next 32 rows
    uint8_t *y = (uint8_t *)p.y; const UINT W = min(min(p.width, d->w), w.w) & ~1u, rows = min(min(p.height, d->h), w.h) & ~1u; if (!W || !rows) return; if (p.uv != y + (size_t)p.pitch * rows) memmove(y + (size_t)p.pitch * rows, p.uv, (size_t)p.pitch * rows / 2); d->move += now() - t; t = now();
    D3D10_DDI_BOX box = { 0, 0, 0, (LONG)W, (LONG)rows, 1 }; D3D10DDI_HRESOURCE r; r.pDrvPrivate = w.res; g->f.pfnResourceUpdateSubresourceUP(hd, r, w.sub, &box, y, p.pitch, p.pitch * rows * 3 / 2, 0);
    d->copy += now() - t; d->shown++; if (!w.no) say("first picture: %ux%u pitch %u into part %u", p.width, p.height, p.pitch, w.sub);
    d->since++; if (Log && (d->shown == 8 || d->shown % 60 == 0)) {
        char s[400]; int n = 0; s[0] = 0; for (int i = 0; i < W_N; i++) if (d->count[i]) n += snprintf(s + n, sizeof s - n, ", %s %u x %.2f", WHO[i], d->count[i], d->time[i] / d->count[i] * 1e3);
        const double k = 1e3 / d->since; say("%u pictures: headers %.2f, handing in %.2f, colours %.2f, into the texture %.2f ms each; so far %u held back, %u wanted early, %u twice; waits%s", d->since, d->build * k, d->busy * k, d->move * k, d->copy * k, d->kept, d->forced, d->twice, s); d->since = 0;
        d->build = d->busy = d->move = d->copy = 0; memset(d->count, 0, sizeof d->count); memset(d->time, 0, sizeof d->time);
    }
}
// takes one picture from the unit. 1 = got one, 0 = none within the time, -1 = the unit failed
static int collect(D3D10DDI_HDEVICE hd, Device *g, Decoder *d, DWORD ms) {
    VdPicture p; const VdStatus s = d->v.get(&p, ms); if (s == VD_NONE || s == VD_FULL) return 0; if (s != VD_OK) { say("the unit fails: %s", d->v.why); lost(d); return -1; }
    if (p.time & 0x80000000u) { d->v.give(p); d->twice++; return 1; } // only for its store
    while (!d->wait.empty() && d->wait.front().sent && d->wait.front().no < p.time) { say("picture %u left out by the unit", d->wait.front().no); d->wait.pop_front(); }
    if (!d->wait.empty() && d->wait.front().no == p.time) { const Decoder::Wait w = d->wait.front(); d->wait.pop_front(); upload(hd, g, d, w, p); } else say("picture %llu nobody waits for", p.time);
    d->v.give(p); return 1;
}
static bool hand_in(D3D10DDI_HDEVICE hd, Device *g, Decoder *d, const Bytes &b, uint32_t no) {
    for (;;) { const VdStatus s = d->v.put(b.data(), b.size(), no, 1000); if (s == VD_OK) return true; if (s == VD_FULL) { const int k = collect(hd, g, d, 0); if (k > 0) continue; if (k < 0) return false; } say("picture %u not taken: %s", no, d->v.why); lost(d); return false; }
}
static bool waits_for(const Decoder *d, uint32_t no) { for (auto &w : d->wait) if (w.no == no) return true; return false; }
static void finish(D3D10DDI_HDEVICE hd, Device *g, Decoder *d, uint32_t no, Who who) {
    const double t1 = now(); if (!d->wait.empty() && d->wait.back().no == no && !d->wait.back().sent) { // still held back
        const char *bad = d->av1.force(d->packet); d->forced++; if (bad) { say("picture %u: %s", no, bad); d->wait.pop_back(); return; } d->wait.back().sent = true; if (!hand_in(hd, g, d, d->packet, no)) return; }
    for (ULONGLONG t0 = GetTickCount64(), quiet = 0; waits_for(d, no);) {
        const int k = collect(hd, g, d, 5); if (k < 0) break; if (k > 0) { quiet = 0; continue; } const ULONGLONG t = GetTickCount64();
        // the unit has given its input back and stays silent: it left the picture out (a reference is missing)
        if (!d->v.idle()) quiet = 0; else if (!quiet) quiet = t; else if (t - quiet > 100) { while (!d->wait.empty() && d->wait.front().sent && d->wait.front().no <= no) { say("picture %u left out by the unit", d->wait.front().no); d->wait.pop_front(); } break; }
        if (t - t0 > 2000) { say("picture %u does not come within 2 s", no); lost(d); break; }
    }
    d->count[who]++; const double dt = now() - t1; d->time[who] += dt; d->all += dt;
}
static void need(D3D10DDI_HDEVICE h, Device *g, void *res, UINT first, UINT count, Who who) {
    if (!g->active) return; Hold hold(g); UINT slices = 1; if (res) { AcquireSRWLockShared(&g->guard); auto i = g->tex.find(res); const bool there = i != g->tex.end(); if (there) slices = i->second.slices; ReleaseSRWLockShared(&g->guard); if (!there) return; first %= slices; }
    for (Decoder *d : g->decs) { bool any = false; uint32_t no = 0; for (auto &w : d->wait) if (!res || w.res == res && w.sub >= first && w.sub - first < count) { any = true; no = w.no; } if (any) try { finish(h, g, d, no, who); } catch (...) { say("no memory"); lost(d); } }
}
// what is finished anyway goes into its texture, without waiting
static void sweep(D3D10DDI_HDEVICE h, Device *g) { Hold hold(g); for (Decoder *d : g->decs) while (!d->wait.empty() && d->running && collect(h, g, d, 0) > 0); }
// another device may look at shared textures from now on. Those the display takes directly are handled when they are shown
static void publish(D3D10DDI_HDEVICE h, Device *g, Who who) {
    Hold hold(g);
    for (Decoder *d : g->decs) { bool any = false; uint32_t no = 0; for (auto &w : d->wait) if (w.res) { AcquireSRWLockShared(&g->guard); auto i = g->tex.find(w.res); if (i != g->tex.end() && i->second.shared && !i->second.shown) { any = true; no = w.no; } ReleaseSRWLockShared(&g->guard); } if (any) try { finish(h, g, d, no, who); } catch (...) { say("no memory"); lost(d); } }
}
static void forget(Device *g, void *res) {
    AcquireSRWLockExclusive(&g->guard); const bool was = g->tex.erase(res); g->texs = (int)g->tex.size(); ReleaseSRWLockExclusive(&g->guard); if (!was) return; Hold hold(g);
    for (Decoder *d : g->decs) { if (d->out.res.pDrvPrivate == res) d->out = {}; for (auto &w : d->wait) if (w.res == res) w.res = nullptr; } for (auto &s : g->bound) for (auto &b : s) if (b.res == res) { b = {}; g->bounds--; }
}

// the drawing functions
static void cool(D3D10DDI_HDEVICE h, Device *g) { Hold hold(g); g->hot = false; for (auto &s : g->bound) for (auto &b : s) if (b.res) need(h, g, b.res, b.first, b.count, W_BOUND); }
template <class F> struct Fn;
template <class... A> struct Fn<void(APIENTRY *)(D3D10DDI_HDEVICE, A...)> { template <void(APIENTRY *D3D11_1DDI_DEVICEFUNCS::*M)(D3D10DDI_HDEVICE, A...)> static void APIENTRY go(D3D10DDI_HDEVICE h, A... a) { Device *g = of(h); if (g->hot) cool(h, g); (g->f.*M)(h, a...); } };
static void take_draws(Device *g) {
    if (!g->table) return; auto t = g->table;      // each time: the driver may have put its own back
#define DRAW(n) { const auto ours = &Fn<decltype(t->n)>::template go<&D3D11_1DDI_DEVICEFUNCS::n>; if (t->n && t->n != ours) { g->f.n = t->n; t->n = ours; } }
    DRAW(pfnDraw) DRAW(pfnDrawIndexed) DRAW(pfnDrawInstanced) DRAW(pfnDrawIndexedInstanced) DRAW(pfnDrawAuto) DRAW(pfnDrawInstancedIndirect) DRAW(pfnDrawIndexedInstancedIndirect) DRAW(pfnDispatch) DRAW(pfnDispatchIndirect)
    if (!g->draws) { g->draws = true; say("drawing functions taken"); }
}

static void picture(D3D10DDI_HDEVICE hd, D3D11_1DDI_HDECODE h) {
    Decoder *d = dec(h); Device *g = of(hd); Hold hold(g); const View out = d->out; d->out = {}; if (!out.res.pDrvPrivate) { say("a picture ends that never began"); return; }
    void *const res = out.res.pDrvPrivate; const UINT sub = out.sub; const bool right = !out.known || out.ten == d->ten; if (!right) say("the texture has the wrong depth"); need(hd, g, res, sub, 1, W_NEW);
    const double t0 = now(); bool key, again, held; const uint32_t no = d->n++; const char *bad; Bytes before;
    auto build = [&] { d->packet.clear(); d->more.clear(); key = again = held = false; switch (d->k->codec) {
    case VD_AVC: return d->avc.picture(d->packet, d->pic, d->mat, d->slices, d->step, d->bits, &key);
    case VD_HEVC: return d->hevc.picture(d->packet, d->pic, d->mat, d->slices, d->step, d->bits, &key);
    case VD_AV1: return d->av1.picture(before, &again, d->packet, &held, d->pic, d->slices, d->step, d->bits, &key);
    default: return d->vp9.picture(d->packet, d->more, d->slices, d->step, d->bits, &key); } };
    bad = build(); double t = now(); d->build += t - t0;
    if (d->running && !before.empty()) { // AV1: now it is known what becomes of the picture before
        if (again) { if (!hand_in(hd, g, d, before, no | 0x80000000u)) return; } else if (!d->wait.empty() && !d->wait.back().sent) { d->wait.back().sent = true; if (!hand_in(hd, g, d, before, d->wait.back().no)) return; }
    } else if (!d->wait.empty() && !d->wait.back().sent && d->av1.late == Av1::NONE) d->wait.pop_back();
    if (bad) { say("picture %u: %s", no, bad); return; }
    if (!d->running) { if (!key || !start(d)) return; if ((bad = build())) { say("picture %u: %s", no, bad); return; } } // a fresh stream begins without references
    d->wait.push_back({ no, right ? res : nullptr, sub, !held, out.w, out.h }); d->kept += held;
    if (!held) { // VP9: the picture may be hidden, a second packet brings it out
        if (!hand_in(hd, g, d, d->packet, d->more.empty() ? no : ~0u)) return; if (!d->more.empty() && !hand_in(hd, g, d, d->more, no)) return; }
    d->busy += now() - t; sweep(hd, g); if (!d->running) return;
    if (g->bounds) for (auto &s : g->bound) for (auto &b : s) if (b.res == res && sub >= b.first && sub - b.first < b.count) { g->hot = true; take_draws(g); }
    if (!out.known) finish(hd, g, d, no, W_OTHER); if (d->wait.size() > 4) finish(hd, g, d, d->wait[d->wait.size() - 5].no, W_FULL);
}
static void APIENTRY EndFrame(D3D10DDI_HDEVICE hd, D3D11_1DDI_HDECODE h) { try { picture(hd, h); } catch (...) { say("no memory for a picture"); Hold hold(of(hd)); lost(dec(h)); } }
// the driver keeps its own view in front of ours: Windows clears pictures through it
static SIZE_T APIENTRY CalcView(D3D10DDI_HDEVICE h, const D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *a) { Device *g = of(h); return (g->view = ((g->v.pfnCalcPrivateVideoDecoderOutputViewSize(h, a) + 15) & ~(SIZE_T)15)) + sizeof(View); }
static HRESULT APIENTRY CreateView(D3D10DDI_HDEVICE h, const D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *a, D3D11_1DDI_HVIDEODECODEROUTPUTVIEW o, D3D11_1DDI_HRTVIDEODECODEROUTPUTVIEW rt) {
    if (a->MipSlice) return E_INVALIDARG; Device *g = of(h); HRESULT e = g->v.pfnCreateVideoDecoderOutputView(h, a, o, rt); if (FAILED(e)) { say("view: %08lX", e); return e; } View *v = (View *)((uint8_t *)o.pDrvPrivate + g->view); *v = { a->hDrvResource, a->FirstArraySlice, ~0u, ~0u, false, false };
    AcquireSRWLockShared(&g->guard); auto i = g->tex.find(a->hDrvResource.pDrvPrivate); if (i != g->tex.end()) { v->w = i->second.w; v->h = i->second.h; v->ten = i->second.ten; v->known = true; } ReleaseSRWLockShared(&g->guard); return S_OK;
}
static HRESULT APIENTRY Handle(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE, HANDLE *h) { *h = nullptr; return S_OK; }
static HRESULT APIENTRY NoSmaller(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE, D3DDDI_COLOR_SPACE_TYPE, const D3D11_1DDI_VIDEO_DECODER_DESC *, D3DDDI_COLOR_SPACE_TYPE, UINT) { return E_NOTIMPL; }
static HRESULT APIENTRY NoSmaller2(D3D10DDI_HDEVICE, D3D11_1DDI_HDECODE, const D3D11_1DDI_VIDEO_DECODER_DESC *, D3DDDI_COLOR_SPACE_TYPE) { return E_NOTIMPL; }
static void APIENTRY Caps(D3D10DDI_HDEVICE h, D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY q, UINT size, void *p) {
    say("video ability %d asked", q);
    switch ((int)q) {
    case D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_CAPS: { auto c = (D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS *)p; auto k = kind_of(c->DecodeProfile); D3D11_1DDI_VIDEO_DECODER_DESC d = { c->DecodeProfile, c->SampleWidth, c->SampleHeight, k && k->ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12 }; c->Caps = fits(&d) && !c->pCryptoType ? 0 : D3DWDDM2_0DDI_VIDEO_DECODER_CAP_UNSUPPORTED; return; }
    case D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_DOWNSAMPLING: { auto c = (D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLING *)p; c->Supported = c->RealTime = FALSE; return; }
    case D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_RECOMMEND_DECODER_DOWNSAMPLING: { auto c = (D3DWDDM2_0DDI_VIDEO_CAPABILITY_RECOMMEND_DECODER_DOWNSAMPLING *)p; *c->pOutputDesc = *c->pInputDesc; c->OutputColorSpace = c->InputColorSpace; return; }
    }
    if (Device *d = of(h)) if (d->caps) d->caps(h, q, size, p);
}

// ---------------------------------------------------------------- the users of finished pictures
static bool part_of(Device *g, void *view, Device::Part *p) { if (!view) return false; AcquireSRWLockShared(&g->guard); auto i = g->parts.find(view); const bool is = i != g->parts.end(); if (is) *p = i->second; ReleaseSRWLockShared(&g->guard); return is; }
static void add_part(Device *g, void *view, void *res, UINT first, UINT count) { AcquireSRWLockExclusive(&g->guard); auto i = g->tex.find(res); if (i != g->tex.end()) { try { g->parts[view] = { res, first, min(count, i->second.slices) }; } catch (...) {} } else g->parts.erase(view); ReleaseSRWLockExclusive(&g->guard); }
static void drop_part(Device *g, void *view) { AcquireSRWLockExclusive(&g->guard); g->parts.erase(view); ReleaseSRWLockExclusive(&g->guard); }
static_assert(offsetof(D3D11DDIARG_CREATESHADERRESOURCEVIEW, hDrvResource) == offsetof(D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW, hDrvResource) && offsetof(D3D11DDIARG_CREATESHADERRESOURCEVIEW, Tex2D) == offsetof(D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW, Tex2D)
    && offsetof(D3D10DDIARG_TEX2D_SHADERRESOURCEVIEW, FirstArraySlice) == offsetof(D3DWDDM2_0DDIARG_TEX2D_SHADERRESOURCEVIEW, FirstArraySlice) && offsetof(D3D10DDIARG_TEX2D_SHADERRESOURCEVIEW, ArraySize) == offsetof(D3DWDDM2_0DDIARG_TEX2D_SHADERRESOURCEVIEW, ArraySize)
    && offsetof(D3DWDDM2_4DDI_VIDEODEVICEFUNCS, pfnVideoProcessorBlt) == offsetof(D3D11_1DDI_VIDEODEVICEFUNCS, pfnVideoProcessorBlt) && offsetof(D3DWDDM2_6DDI_DEVICEFUNCS, pfnFlush) == offsetof(D3D11_1DDI_DEVICEFUNCS, pfnFlush), "tables differ");
static void APIENTRY CreateShaderView(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATESHADERRESOURCEVIEW *a, D3D10DDI_HSHADERRESOURCEVIEW v, D3D10DDI_HRTSHADERRESOURCEVIEW rt) { Device *g = of(h); if (g->texs) add_part(g, v.pDrvPrivate, a->hDrvResource.pDrvPrivate, a->Tex2D.FirstArraySlice, a->Tex2D.ArraySize); g->f.pfnCreateShaderResourceView(h, a, v, rt); }
static void APIENTRY DestroyShaderView(D3D10DDI_HDEVICE h, D3D10DDI_HSHADERRESOURCEVIEW v) { Device *g = of(h); if (!g->parts.empty()) drop_part(g, v.pDrvPrivate); g->f.pfnDestroyShaderResourceView(h, v); }
template <int S> static void APIENTRY SetViews(D3D10DDI_HDEVICE h, UINT at, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *v) {
    Device *g = of(h); if (g->texs.load(std::memory_order_relaxed) || g->bounds.load(std::memory_order_relaxed)) { Hold hold(g); for (UINT i = 0; i < n && at + i < 128; i++) { Device::Part p; const bool is = part_of(g, v[i].pDrvPrivate, &p); auto &b = g->bound[S][at + i]; if (b.res) g->bounds--; if (is) { b = p; g->bounds++; need(h, g, p.res, p.first, p.count, W_SHADER); } else b = {}; } }
    (S == 0 ? g->f.pfnPsSetShaderResources : S == 1 ? g->f.pfnVsSetShaderResources : S == 2 ? g->f.pfnGsSetShaderResources : S == 3 ? g->f.pfnHsSetShaderResources : S == 4 ? g->f.pfnDsSetShaderResources : g->f.pfnCsSetShaderResources)(h, at, n, v);
}
static void APIENTRY CopyRegion(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE d, UINT ds, UINT x, UINT y, UINT z, D3D10DDI_HRESOURCE s, UINT ss, const D3D10_DDI_BOX *b, UINT fl) { Device *g = of(h); need(h, g, s.pDrvPrivate, ss, 1, W_COPY); need(h, g, d.pDrvPrivate, 0, ~0u, W_COPY); g->f.pfnResourceCopyRegion(h, d, ds, x, y, z, s, ss, b, fl); }
static void APIENTRY ConvertRegion(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE d, UINT ds, UINT x, UINT y, UINT z, D3D10DDI_HRESOURCE s, UINT ss, const D3D10_DDI_BOX *b, UINT fl) { Device *g = of(h); need(h, g, s.pDrvPrivate, ss, 1, W_COPY); need(h, g, d.pDrvPrivate, 0, ~0u, W_COPY); g->f.pfnResourceConvertRegion(h, d, ds, x, y, z, s, ss, b, fl); }
static void APIENTRY Copy(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE d, D3D10DDI_HRESOURCE s) { Device *g = of(h); need(h, g, s.pDrvPrivate, 0, ~0u, W_COPY); need(h, g, d.pDrvPrivate, 0, ~0u, W_COPY); g->f.pfnResourceCopy(h, d, s); }
static void APIENTRY Convert(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE d, D3D10DDI_HRESOURCE s) { Device *g = of(h); need(h, g, s.pDrvPrivate, 0, ~0u, W_COPY); need(h, g, d.pDrvPrivate, 0, ~0u, W_COPY); g->f.pfnResourceConvert(h, d, s); }
static void APIENTRY Update(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE r, UINT s, const D3D10_DDI_BOX *b, const void *p, UINT a, UINT c, UINT fl) { Device *g = of(h); need(h, g, r.pDrvPrivate, s, 1, W_OTHER); g->f.pfnResourceUpdateSubresourceUP(h, r, s, b, p, a, c, fl); }
static void APIENTRY ClearAny(D3D10DDI_HDEVICE h, D3D11DDI_HANDLETYPE k, void *v, const FLOAT c[4], const D3D10_DDI_RECT *r, UINT n) { Device *g = of(h); if ((int)k == D3D11_1DDI_HT_VIDEODECODEROUTPUTVIEW) need(h, g, nullptr, 0, 0, W_CLEAR); g->f.pfnClearView(h, k, v, c, r, n); }
static void APIENTRY RunList(D3D10DDI_HDEVICE h, D3D11DDI_HCOMMANDLIST l) { Device *g = of(h); need(h, g, nullptr, 0, 0, W_LIST); g->f.pfnCommandListExecute(h, l); }
static void APIENTRY Relocate(D3D10DDI_HDEVICE h, D3D11_1DDI_DEVICEFUNCS *t) { Device *g = of(h); g->table = t; g->f.pfnRelocateDeviceFuncs(h, t); }
static void APIENTRY QueryEnd(D3D10DDI_HDEVICE h, D3D10DDI_HQUERY q) { Device *g = of(h); if (g->active) publish(h, g, W_QUERY); g->f.pfnQueryEnd(h, q); }
static BOOL APIENTRY Flush1(D3D10DDI_HDEVICE h, UINT fl) { Device *g = of(h); if (g->active) { sweep(h, g); publish(h, g, W_FLUSH); } return g->f.pfnFlush(h, fl); }
static BOOL APIENTRY Flush2(D3D10DDI_HDEVICE h, UINT k, UINT fl) { Device *g = of(h); if (g->active) { sweep(h, g); publish(h, g, W_FLUSH); } return ((PFND3DWDDM2_0DDI_FLUSH)g->f.pfnFlush)(h, k, fl); }
static HRESULT APIENTRY CreateScalerView(D3D10DDI_HDEVICE h, const D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *a, D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW v, D3D11_1DDI_HRTVIDEOPROCESSORINPUTVIEW rt) { Device *g = of(h); if (g->texs) add_part(g, v.pDrvPrivate, a->hDrvResource.pDrvPrivate, a->FirstArraySlice, max(1u, a->ArraySize)); return g->v.pfnCreateVideoProcessorInputView(h, a, v, rt); }
static void APIENTRY DestroyScalerView(D3D10DDI_HDEVICE h, D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW v) { Device *g = of(h); if (!g->parts.empty()) drop_part(g, v.pDrvPrivate); g->v.pfnDestroyVideoProcessorInputView(h, v); }
static HRESULT APIENTRY Scale(D3D10DDI_HDEVICE h, D3D11_1DDI_HVIDEOPROCESSOR p, D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW o, UINT frame, UINT n, const D3D11_1DDI_VIDEO_PROCESSOR_STREAM *s) {
    Device *g = of(h); if (g->active) for (UINT i = 0; i < n; i++) if (s[i].Enable) { auto one = [&](D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW v) { Device::Part q; if (part_of(g, v.pDrvPrivate, &q)) need(h, g, q.res, q.first, q.count, W_SCALER); };
        one(s[i].hInputSurface); one(s[i].hInputSurfaceRight); for (UINT k = 0; k < s[i].PastFrames; k++) { if (s[i].pPastSurfaces) one(s[i].pPastSurfaces[k]); if (s[i].pPastSurfacesRight) one(s[i].pPastSurfacesRight[k]); } for (UINT k = 0; k < s[i].FutureFrames; k++) { if (s[i].pFutureSurfaces) one(s[i].pFutureSurfaces[k]); if (s[i].pFutureSurfacesRight) one(s[i].pFutureSurfacesRight[k]); } }
    return g->v.pfnVideoProcessorBlt(h, p, o, frame, n, s);
}
// display functions: a table of their own, without a device in the call but in the first field of the argument
static void *RealX[21];
static void show(D3D10DDI_HDEVICE h, Device *g, UINT_PTR res, UINT sub, Who who) { if (!g->texs || !res) return; bool is = false; AcquireSRWLockExclusive(&g->guard); auto i = g->tex.find((void *)res); if (i != g->tex.end()) { is = true; if (!i->second.shown) say("the display takes the texture itself (%s)", WHO[who]); i->second.shown = true; } ReleaseSRWLockExclusive(&g->guard); if (is) need(h, g, (void *)res, sub, 1, who); }
template <int I> static HRESULT APIENTRY Display(void *a) {
    D3D10DDI_HDEVICE h; h.pDrvPrivate = (void *)*(UINT_PTR *)a; Device *g = of(h); auto f = (HRESULT(APIENTRY *)(void *))(g && g->x[I] ? g->x[I] : RealX[I]);
    if (g && g->active) {
        if (I == 0) { auto p = (DXGI_DDI_ARG_PRESENT *)a; show(h, g, (UINT_PTR)p->hSurfaceToPresent, p->SrcSubResourceIndex, W_PRESENT); }
        if (I == 5) { auto p = (DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *)a; for (UINT i = 0; i < p->Resources; i++) if (p->pResources[i]) need(h, g, (void *)p->pResources[i], 0, ~0u, W_ROTATE); }
        if (I == 6) { auto p = (DXGI_DDI_ARG_BLT *)a; need(h, g, (void *)p->hSrcResource, p->SrcSubresource, 1, W_BLT); }
        if (I == 8) { auto p = (DXGI_DDI_ARG_BLT1 *)a; need(h, g, (void *)p->hSrcResource, p->SrcSubresource, 1, W_BLT); }
        if (I == 14) { auto p = (DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY *)a; for (UINT i = 0; i < p->PresentPlaneCount; i++) if (p->pPresentPlanes[i].Enabled) show(h, g, (UINT_PTR)p->pPresentPlanes[i].hResource, p->pPresentPlanes[i].SubResourceIndex, W_PLANES); }
        if (I == 16) { auto p = (DXGI_DDI_ARG_PRESENT1 *)a; for (UINT i = 0; i < p->SurfacesToPresent; i++) show(h, g, (UINT_PTR)p->phSurfacesToPresent[i].hSurface, p->phSurfacesToPresent[i].SubResourceIndex, W_PRESENT); }
        if (I == 20) { auto p = (DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY1 *)a; for (UINT i = 0; i < p->PresentPlaneCount; i++) if (p->pPresentPlanes[i].Enabled) show(h, g, (UINT_PTR)p->pPresentPlanes[i].hResource, p->pPresentPlanes[i].SubResourceIndex, W_PLANES); }
        sweep(h, g);
    }
#ifdef SPY
    if (I == 0 || I == 14 || I == 16 || I == 20) { HRESULT e = f(a); spy::frame(); return e; }
#endif
    return f(a);
}
template <int I> static void hook_display(Device *d, void **t) { if (!t[I]) return; if (t[I] != (void *)Display<I>) RealX[I] = t[I]; d->x[I] = RealX[I]; t[I] = (void *)Display<I>; }

// ---------------------------------------------------------------- putting it in place
static HRESULT APIENTRY SubObject(D3D10DDI_HDEVICE h, UINT32 id, SIZE_T n, void *in, SIZE_T m, void *out) {
    Device *d = of(h); HRESULT e = d->sub(h, id, n, in, m, out); const bool video = id == D3D11_1DDI_VIDEO_FUNCTIONS || id == D3DWDDM2_0DDI_VIDEO_FUNCTIONS || id == D3DWDDM2_1DDI_VIDEO_FUNCTIONS || id == D3DWDDM2_4DDI_VIDEO_FUNCTIONS_RS4_0 || id == D3DWDDM2_4DDI_VIDEO_FUNCTIONS;
    say("sub object %u: %08lX", id, e); if (FAILED(e) || !video || !in || n < sizeof(D3D11_1DDI_VIDEO_INPUT)) return e;
    auto i = (D3D11_1DDI_VIDEO_INPUT *)in; auto f = i->p11VideoDeviceFuncs; if (!f) return e; if (f->pfnCreateVideoDecoder != CreateDecoder) d->v = *f; else say("table already ours, relocate %d", i->Relocate);
    f->pfnGetVideoDecoderProfileCount = ProfileCount; f->pfnGetVideoDecoderProfile = Profile; f->pfnCheckVideoDecoderFormat = CheckFormat; f->pfnGetVideoDecoderConfigCount = ConfigCount; f->pfnGetVideoDecoderConfig = Config; f->pfnGetVideoDecoderBufferTypeCount = BufferCount; f->pfnGetVideoDecoderBufferInfo = BufferInfo;
    f->pfnCalcPrivateVideoDecoderSize = CalcDecoder; f->pfnCreateVideoDecoder = CreateDecoder; f->pfnDestroyVideoDecoder = DestroyDecoder; f->pfnVideoDecoderExtension = Extension; f->pfnVideoDecoderBeginFrame = BeginFrame; f->pfnVideoDecoderEndFrame = EndFrame; f->pfnVideoDecoderSubmitBuffers = Submit<D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC>;
    f->pfnCalcPrivateVideoDecoderOutputViewSize = CalcView; f->pfnCreateVideoDecoderOutputView = CreateView; f->pfnVideoDecoderGetHandle = Handle; f->pfnCreateVideoProcessorInputView = CreateScalerView; f->pfnDestroyVideoProcessorInputView = DestroyScalerView; f->pfnVideoProcessorBlt = Scale;
    if (id != D3D11_1DDI_VIDEO_FUNCTIONS) {
        auto g = (D3DWDDM2_0DDI_VIDEODEVICEFUNCS *)f; if (g->pfnQueryVideoCapabilities != Caps) d->caps = g->pfnQueryVideoCapabilities;
        g->pfnQueryVideoCapabilities = Caps; g->pfnVideoDecoderEnableDownsampling = NoSmaller; g->pfnVideoDecoderUpdateDownsampling = NoSmaller2;
        if (id == D3DWDDM2_4DDI_VIDEO_FUNCTIONS_RS4_0 || id == D3DWDDM2_4DDI_VIDEO_FUNCTIONS) ((D3DWDDM2_4DDI_VIDEODEVICEFUNCS *)f)->pfnVideoDecoderSubmitBuffers2 = Submit<D3DWDDM2_4DDI_VIDEO_DECODER_BUFFER_DESC>;
        else g->pfnVideoDecoderSubmitBuffers1 = Submit<D3DWDDM2_0DDI_VIDEO_DECODER_BUFFER_DESC1>;
    }
    return e;
}
static void APIENTRY DestroyDevice(D3D10DDI_HDEVICE h) {
    Device *d = of(h); auto f = d->f.pfnDestroyDevice; AcquireSRWLockExclusive(&Lock); for (auto &x : Devices) if (x.load() == d) x.store(nullptr, std::memory_order_release); ReleaseSRWLockExclusive(&Lock); f(h); delete d;
}
static HRESULT APIENTRY CreateDevice(D3D10DDI_HADAPTER a, D3D10DDIARG_CREATEDEVICE *c) {
#ifdef SPY
    spy::start();
#endif
    HRESULT e = RealAdapter.pfnCreateDevice(a, c); say("device: interface %X version %X flags %X: %08lX", c->Interface, c->Version, c->Flags, e);
    if (FAILED(e) || c->Interface < D3D11_1_DDI_INTERFACE_VERSION || (c->Interface >> 16) != D3D11_DDI_MAJOR_VERSION || !c->ppfnRetrieveSubObject || !*c->ppfnRetrieveSubObject) return e;
    Device *d = new (std::nothrow) Device(); if (!d) return e; d->key = c->hDrvDevice.pDrvPrivate; d->f = *c->p11_1DeviceFuncs; d->sub = *c->ppfnRetrieveSubObject; d->rt = c->hRTCoreLayer; if (c->p11UMCallbacks) d->error = c->p11UMCallbacks->pfnSetErrorCb;
    AcquireSRWLockExclusive(&Lock); int i = 0; while (i < 64 && Devices[i].load()) i++; if (i < 64) { Devices[i].store(d, std::memory_order_release); if (i >= Top.load()) Top.store(i + 1, std::memory_order_release); } ReleaseSRWLockExclusive(&Lock); if (i == 64) { delete d; return e; }
    auto f = c->p11_1DeviceFuncs; f->pfnCalcPrivateResourceSize = CalcResource; f->pfnCreateResource = CreateResource; f->pfnDestroyResource = DestroyResource; f->pfnResourceIsStagingBusy = Busy; f->pfnDestroyDevice = DestroyDevice;
    f->pfnDynamicIABufferMapNoOverwrite = DynamicIABufferMapNoOverwrite; f->pfnDynamicIABufferMapDiscard = DynamicIABufferMapDiscard; f->pfnDynamicResourceMapDiscard = DynamicResourceMapDiscard; f->pfnStagingResourceMap = StagingResourceMap; f->pfnResourceMap = ResourceMap;
    f->pfnDynamicIABufferUnmap = DynamicIABufferUnmap; f->pfnDynamicResourceUnmap = DynamicResourceUnmap; f->pfnStagingResourceUnmap = StagingResourceUnmap; f->pfnResourceUnmap = ResourceUnmap;
    if (Unit) {
        d->table = f; f->pfnRelocateDeviceFuncs = Relocate;
        f->pfnCreateShaderResourceView = CreateShaderView; f->pfnDestroyShaderResourceView = DestroyShaderView; f->pfnPsSetShaderResources = SetViews<0>; f->pfnVsSetShaderResources = SetViews<1>; f->pfnGsSetShaderResources = SetViews<2>; f->pfnHsSetShaderResources = SetViews<3>; f->pfnDsSetShaderResources = SetViews<4>; f->pfnCsSetShaderResources = SetViews<5>;
        f->pfnResourceCopyRegion = CopyRegion; f->pfnResourceConvertRegion = ConvertRegion; f->pfnResourceCopy = Copy; f->pfnResourceConvert = Convert; f->pfnResourceUpdateSubresourceUP = Update; f->pfnClearView = ClearAny; if (f->pfnCommandListExecute) f->pfnCommandListExecute = RunList; f->pfnQueryEnd = QueryEnd;
        const bool w13 = c->Interface >= D3DWDDM1_3_DDI_INTERFACE_VERSION, w20 = c->Interface >= D3DWDDM2_0_DDI_INTERFACE_VERSION; if (w20) f->pfnFlush = (PFND3D11_1DDI_FLUSH)Flush2; else f->pfnFlush = Flush1;
        if (void **t = (void **)c->DXGIBaseDDI.pDXGIDDIBaseFunctions) { hook_display<0>(d, t); hook_display<5>(d, t); hook_display<6>(d, t); hook_display<8>(d, t); hook_display<14>(d, t); if (w13) hook_display<16>(d, t); if (w20) hook_display<20>(d, t); }
    }
    *c->ppfnRetrieveSubObject = SubObject; return e;
}

static void prepare() {
    WCHAR p[MAX_PATH], n[MAX_PATH] = L""; DWORD s = sizeof n; HMODULE me; GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&prepare, &me);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, KEY, L"Log", RRF_RT_REG_SZ, nullptr, n, &s) == ERROR_SUCCESS && n[0]) { swprintf_s(p, L"%s\\dx_%lu.txt", n, GetCurrentProcessId()); Log = _wfsopen(p, L"w", _SH_DENYWR); GetModuleFileNameW(nullptr, p, MAX_PATH); say("%ls", p); }
    GetModuleFileNameW(me, p, MAX_PATH); if (WCHAR *q = wcsrchr(p, L'\\')) { wcscpy_s(q + 1, MAX_PATH - (q + 1 - p), REAL); Real = LoadLibraryExW(p, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH); }
    s = sizeof n; if (!Real && RegGetValueW(HKEY_LOCAL_MACHINE, KEY, L"Driver", RRF_RT_REG_SZ, nullptr, n, &s) == ERROR_SUCCESS) { swprintf_s(p, L"%s\\%s", n, REAL); Real = LoadLibraryExW(p, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH); } // test: layer outside of the driver's folder
    if (Real) RealOpen = (PFND3D10DDI_OPENADAPTER)GetProcAddress(Real, "OpenAdapter10_2"); Unit = Vdec::present(); say("driver %s, video unit %s", RealOpen ? "loaded" : "MISSING", Unit ? "there" : "missing");
}
extern "C" HRESULT APIENTRY OpenAdapter10_2(D3D10DDIARG_OPENADAPTER *a) {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT; InitOnceExecuteOnce(&once, [](PINIT_ONCE, PVOID, PVOID *) -> BOOL { prepare(); return TRUE; }, nullptr, nullptr);
    if (!RealOpen) return E_FAIL; HRESULT e = RealOpen(a); if (FAILED(e)) return e;
    AcquireSRWLockExclusive(&Lock); if (a->pAdapterFuncs_2->pfnCreateDevice != CreateDevice) RealAdapter = *a->pAdapterFuncs_2; a->pAdapterFuncs_2->pfnCreateDevice = CreateDevice; ReleaseSRWLockExclusive(&Lock); return e;
}
