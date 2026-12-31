// One stream of the f6vid driver, see vstream.h
#include "vstream.h"
#include <initguid.h>
#include <cfgmgr32.h>
#include <stdarg.h>
#pragma comment(lib, "cfgmgr32.lib")

// by name first: sandboxed programs may not look for device interfaces
static HANDLE door(DWORD access) {
    HANDLE h = CreateFileW(F6VID_NAME, access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr); if (h != INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILE_NOT_FOUND) return h;
    static const GUID G = F6VID_GUID; WCHAR path[400] = L""; if (CM_Get_Device_Interface_ListW((LPGUID)&G, nullptr, path, ARRAYSIZE(path), CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || !path[0]) { SetLastError(ERROR_FILE_NOT_FOUND); return h; }
    return CreateFileW(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
}
bool VStream::present() { HANDLE h = door(GENERIC_READ); if (h == INVALID_HANDLE_VALUE) return false; CloseHandle(h); return true; }
bool VStream::start(uint32_t codec, uint32_t speed) {
    dev = door(GENERIC_READ); if (dev == INVALID_HANDLE_VALUE) return fail("video unit does not open: %lu", GetLastError()), false;
    wait.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr); call.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr); answer.resize(16384); bufs.reserve(256);
    vid_open_t o = { codec, speed }; if (!io(VID_OPEN, &o, sizeof o, nullptr, 0)) return fail("video unit takes no stream: %lu", GetLastError()), false;
    return true;
}
void VStream::shut() {
    if (dev != INVALID_HANDLE_VALUE) { if (waiting) { DWORD g; CancelIoEx(dev, &wait); GetOverlappedResult(dev, &wait, &g, TRUE); } CloseHandle(dev); dev = INVALID_HANDLE_VALUE; }
    if (wait.hEvent) CloseHandle(wait.hEvent); if (call.hEvent) CloseHandle(call.hEvent); wait = call = {}; bufs.clear(); batch.clear(); waiting = failed = false; gen = 0; why[0] = 0;
}
VdStatus VStream::fail(const char *f, ...) { if (!failed) { va_list a; va_start(a, f); vsnprintf(why, sizeof why, f, a); va_end(a); failed = true; } return VD_ERROR; }

bool VStream::io(DWORD code, const void *in, DWORD n, void *out, DWORD m, DWORD *got) {
    DWORD g = 0; if (!got) got = &g;
    if (DeviceIoControl(dev, code, (void *)in, n, out, m, nullptr, &call)) return GetOverlappedResult(dev, &call, got, TRUE);
    return GetLastError() == ERROR_IO_PENDING && GetOverlappedResult(dev, &call, got, TRUE);
}
static void line(FILE *f, char way, uint32_t type, uint32_t flags, uint32_t port, const uint32_t *v, uint32_t n) {
    fprintf(f, "%8.3f %c %08X flags %X port %u:", GetTickCount64() % 1000000 / 1e3, way, type, flags, port); for (uint32_t i = 0; i < n && i < 14; i++) fprintf(f, " %X", v[i]); fputc('\n', f);
}
void VStream::log_answer(const vid_packet_t *k) { if (trace) line(trace, '<', k->type, k->flags, k->port, (const uint32_t *)(k + 1), (k->size - sizeof *k) / 4); }
void VStream::item(uint32_t type, uint32_t flags, uint32_t port, uint32_t info, const void *data, uint32_t bytes) {
    if (trace) line(trace, '>', type, flags, port, (const uint32_t *)data, bytes / 4);
    vid_item_t h = { type, flags, port, info, bytes }; const uint32_t *a = (const uint32_t *)&h, *b = (const uint32_t *)data;
    batch.insert(batch.end(), a, a + sizeof h / 4); if (bytes) batch.insert(batch.end(), b, b + bytes / 4);
}
bool VStream::send() {
    if (failed) { batch.clear(); return false; }
    bool ok = batch.empty() || io(VID_SEND, batch.data(), (DWORD)batch.size() * 4, nullptr, 0); if (!ok) fail("command refused: %lu", GetLastError());
    batch.clear(); return ok;
}
VStream::Buf *VStream::alloc(uint32_t type, uint32_t size, uint32_t flags) { // may move the list: no reference to a buffer survives it
    vid_alloc_t a = { size, flags }; vid_buffer_t r = {}; if (!io(VID_ALLOC, &a, sizeof a, &r, sizeof r)) { fail("no memory for buffer kind %u (%u bytes): %lu", type, size, GetLastError()); return nullptr; }
    bufs.push_back({ type, r.id, size, gen, (uint8_t *)r.address, false, false, false }); return &bufs.back();
}
void VStream::drop(Buf &b) { io(VID_FREE, &b.id, 4, nullptr, 0); b.type = 0; }
VStream::Buf *VStream::find(uint32_t id) { for (Buf &b : bufs) if (b.id == id && b.type) return &b; return nullptr; }
void VStream::to_unit(Buf &b, uint32_t used, uint64_t time, uint32_t flags) {
    hfi_buffer_t h = {}; h.type = b.type; h.address = b.id; h.size = b.size; h.data_size = used; h.timestamp = time; h.flags = flags; uint32_t k = 0;
    for (Buf &c : bufs) if (&c == &b) break; else if (c.type == b.type && c.gen == b.gen) k++; // number within its kind
    h.index = k; item(CMD_BUFFER, HOST_INTR_REQUIRED, port_of(b.type), PAYLOAD_STRUCTURE, &h, sizeof h); b.unit = true;
}
int VStream::pump(DWORD ms) {
    if (failed) return -1;
    DWORD got = 0; const DWORD room = (DWORD)answer.size() * 4;
    if (!waiting) { ResetEvent(wait.hEvent); if (!DeviceIoControl(dev, VID_EVENT, nullptr, 0, answer.data(), room, nullptr, &wait) && GetLastError() != ERROR_IO_PENDING) return fail("the unit failed: %lu", GetLastError()), -1; waiting = true; }
    HANDLE both[2] = { wait.hEvent, wake }; DWORD w = WaitForMultipleObjects(wake ? 2 : 1, both, FALSE, ms); if (w != WAIT_OBJECT_0) return 0;
    waiting = false; if (!GetOverlappedResult(dev, &wait, &got, FALSE)) return fail("the unit failed: %lu", GetLastError()), -1;
    std::vector<uint32_t> copy(answer.begin(), answer.begin() + got / 4); // packet() may send, never pumps
    for (DWORD at = 0; at + sizeof(vid_packet_t) <= got;) { const vid_packet_t *k = (const vid_packet_t *)((const uint8_t *)copy.data() + at); if (k->size < sizeof *k || k->size > got - at) break; if (!packet(k)) return -1; at += k->size; }
    return 1;
}
bool VStream::until(const bool &flag, DWORD ms, const char *what) {
    ULONGLONG t = GetTickCount64() + ms; while (!flag) { ULONGLONG n = GetTickCount64(); if (n >= t) return fail("%s: no answer", what), false; if (pump((DWORD)(t - n)) < 0) return false; }
    return true;
}