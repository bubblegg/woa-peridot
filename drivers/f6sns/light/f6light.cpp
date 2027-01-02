/* f6light - the helper of the sensor driver for the light sensor.
 *
 * The sensor sits UNDER the screen and sees the screen's own light too. Android takes that away with the picture around the sensor and the brightness; so do we. A driver cannot see the
 * picture, this program can. It looks at 150 x 125 pixels around the sensor, at most 4 times per second and only while Windows really wants light values, works out how bright they are together
 * and forgets them. Nothing is stored or sent.
 *
 *   f6light.exe         the Windows service "f6light": keeps one eye open in the session that is on the screen
 *   f6light.exe -eye    the eye itself, started by the service, as system: so it also sees the sign-in screen
 * For tests: HKLM\SOFTWARE\F6WoA, LightLog = 1 (DWORD) writes what it sees to C:\ProgramData\f6sns\light.log, read when the eye opens. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <wtsapi32.h>
#include <share.h>
#include <stdio.h>
#include "light_core.h"
#include "f6light_io.h"

static const int PANEL_W = 1220, PANEL_H = 2712;
static FILE* g_log;
static void say(const char* fmt, ...)
{
    if (!g_log) return;
    SYSTEMTIME t; GetLocalTime(&t); fprintf(g_log, "%02u:%02u:%02u.%03u ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list a; va_start(a, fmt); vfprintf(g_log, fmt, a); va_end(a); fputs("\r\n", g_log); fflush(g_log);
    if (ftell(g_log) > 1000000) { fclose(g_log); g_log = nullptr; }
}
static void log_open()
{
    DWORD on = 0, n = sizeof(on); wchar_t dir[MAX_PATH], path[MAX_PATH + 40];
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\F6WoA", L"LightLog", RRF_RT_REG_DWORD, nullptr, &on, &n) || !on) return;
    n = GetEnvironmentVariableW(L"ProgramData", dir, MAX_PATH); if (!n || n >= MAX_PATH) return;
    swprintf_s(path, L"%s\\f6sns\\light.log", dir); g_log = _wfsopen(path, L"wb", _SH_DENYWR);
}

/* ------------------------------------------------ the eye ------------------------------------------------ */
/* the kind of screen: \_SB.PNLT, which our start firmware fills in at every start (uefi\f6drivers\PlatformSecLib\F6Panel.h): 0 n16t 36 0f 0b, 1 n16t 42 02 0a, 2 n16t 42 0a 0c. -1: unknown */
static int panel_kind()
{
    HKEY at; int kind = -1;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\ACPI\\DSDT", 0, KEY_READ, &at)) return -1;
    for (int depth = 0; depth < 3; depth++) {                                                 /* maker, name, version: one of each */
        wchar_t name[64]; DWORD n = 64; HKEY next = nullptr; LSTATUS e = RegEnumKeyExW(at, 0, name, &n, nullptr, nullptr, nullptr, nullptr);
        if (!e) e = RegOpenKeyExW(at, name, 0, KEY_READ, &next);
        RegCloseKey(at); if (e) return -1;
        at = next;
    }
    DWORD size = 0;
    if (!RegQueryValueExW(at, L"00000000", nullptr, nullptr, nullptr, &size) && size > 16 && size < 0x400000) {
        BYTE* b = (BYTE*)HeapAlloc(GetProcessHeap(), 0, size);
        if (b && !RegQueryValueExW(at, L"00000000", nullptr, nullptr, b, &size))
            for (DWORD i = 0; i + 14 <= size; i++) if (!memcmp(b + i, "\x08PNLT\x0E", 6)) { unsigned long long v; memcpy(&v, b + i + 6, 8); if (v <= 2) kind = (int)v; break; }
        if (b) HeapFree(GetProcessHeap(), 0, b);
    }
    RegCloseKey(at); return kind;
}
static bool load(LightFile* f)
{
    wchar_t p[MAX_PATH]; DWORD n = GetModuleFileNameW(nullptr, p, MAX_PATH), got = 0; wchar_t* s = n && n < MAX_PATH ? wcsrchr(p, L'\\') : nullptr;
    if (!s || s - p > MAX_PATH - 12) return false;
    wcscpy_s(s + 1, MAX_PATH - (s + 1 - p), L"light.bin"); HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr); if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = ReadFile(h, f, sizeof(*f), &got, nullptr) && light_file_ok(f, got) && GetFileSize(h, nullptr) == sizeof(*f); CloseHandle(h); return ok;
}

struct Screen {
    HANDLE lcd = INVALID_HANDLE_VALUE; HDESK desk = nullptr; HDC mem = nullptr; HBITMAP bmp = nullptr; unsigned* px = nullptr;
    unsigned area[AREA_W * AREA_H]; static const int SIDE = 320;
    /* 0 ... 2167, as the panel gets it: Windows' percent. -1: not known */
    int brightness()
    {
        BYTE b[3]; DWORD n = 0;                                                                /* which one counts (1 battery, 2 cable, 3 both), battery, cable */
        for (int i = 0; i < 2; i++) {
            if (lcd == INVALID_HANDLE_VALUE) lcd = CreateFileW(L"\\\\.\\LCD", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (lcd != INVALID_HANDLE_VALUE && DeviceIoControl(lcd, CTL_CODE(FILE_DEVICE_VIDEO, 0x126, METHOD_BUFFERED, FILE_ANY_ACCESS), nullptr, 0, b, 3, &n, nullptr) && n == 3) {
                int p = b[0] == 1 ? b[1] : b[2]; return p > 100 ? -1 : (p * BRIGHT_MAX + 50) / 100;
            }
            if (lcd != INVALID_HANDLE_VALUE) { CloseHandle(lcd); lcd = INVALID_HANDLE_VALUE; }
        }
        return -1;
    }
    /* the sign-in screen and the questions of Windows are desktops of their own */
    void follow()
    {
        HDESK d = OpenInputDesktop(0, FALSE, GENERIC_READ | DESKTOP_READOBJECTS); if (!d) return;
        if (SetThreadDesktop(d)) { if (desk) CloseDesktop(desk); desk = d; } else CloseDesktop(d);
    }
    bool grab(const LightSet& s)
    {
        DEVMODEW m = {}; m.dmSize = sizeof(m);
        if (!EnumDisplaySettingsExW(nullptr, ENUM_CURRENT_SETTINGS, &m, 0)) return false;
        const int turn = (int)m.dmDisplayOrientation, w = (int)m.dmPelsWidth, h = (int)m.dmPelsHeight; if (w <= 0 || h <= 0 || turn > 3) return false;
        /* upright pixel (x, y) of the panel -> place on the desktop, in 1/4096 */
        const auto place = [&](int x, int y, int& a, int& b) {
            const long long u = (2 * x + 1) * 2048LL, v = (2 * y + 1) * 2048LL, pw = PANEL_W * 4096LL, ph = PANEL_H * 4096LL; long long p, q, pp, qq;
            if (turn == 0) { p = u; pp = pw; q = v; qq = ph; } else if (turn == 1) { p = ph - v; pp = ph; q = u; qq = pw; } else if (turn == 2) { p = pw - u; pp = pw; q = ph - v; qq = ph; } else { p = v; pp = ph; q = pw - u; qq = pw; }
            a = (int)(p * w / pp); b = (int)(q * h / qq);
        };
        int ax, ay, bx, by; place(s.x0, s.y0, ax, ay); place(s.x0 + AREA_W - 1, s.y0 + AREA_H - 1, bx, by);
        const int l = min(ax, bx), t = min(ay, by), cw = abs(ax - bx) + 1, ch = abs(ay - by) + 1; if (cw > SIDE || ch > SIDE) return false;
        if (!mem) {
            BITMAPINFO bi = {}; bi.bmiHeader.biSize = sizeof(bi.bmiHeader); bi.bmiHeader.biWidth = SIDE; bi.bmiHeader.biHeight = -SIDE; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
            mem = CreateCompatibleDC(nullptr); bmp = mem ? CreateDIBSection(mem, &bi, DIB_RGB_COLORS, (void**)&px, nullptr, 0) : nullptr; if (!bmp) return false;
            SelectObject(mem, bmp);
        }
        HDC scr = GetDC(nullptr); if (!scr) return false;
        const bool ok = BitBlt(mem, 0, 0, cw, ch, scr, l, t, SRCCOPY) && GdiFlush(); ReleaseDC(nullptr, scr); if (!ok) return false;
        for (int y = 0; y < AREA_H; y++) for (int x = 0; x < AREA_W; x++) { int a, b; place(s.x0 + x, s.y0 + y, a, b); area[y * AREA_W + x] = px[(b - t) * SIDE + a - l]; }
        return true;
    }
};
static int eye()
{
    static LightFile file; static Screen scr; Light light;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); log_open();
    const int kind = panel_kind(), set = kind == 1 ? 1 : 0;
    if (!load(&file)) { say("light.bin is missing or damaged"); return 3; }
    light.use(&file.set[set]); say("screen %d, set %d, calibration of this phone: %s", kind, set, file.set[set].own ? "yes" : "no");
    if (kind < 0) say("the start firmware does not name the screen, taking set 0");
    for (ULONGLONG n = 0;;) {
        HANDLE dev = CreateFileW(F6LIGHT_DEVICE, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (dev == INVALID_HANDLE_VALUE) { Sleep(5000); continue; }                            /* the driver is not there yet, or is being replaced */
        f6light_in in = { sizeof(in), F6LIGHT_NONE }; f6light_out out; DWORD got;
        while (DeviceIoControl(dev, F6LIGHT_NEXT, &in, sizeof(in), &out, sizeof(out), &got, nullptr) && got == sizeof(out)) {
            float v, i; memcpy(&v, &out.value[0], 4); memcpy(&i, &out.value[1], 4); in.centilux = F6LIGHT_NONE;
            LARGE_INTEGER t0, t1, f; QueryPerformanceCounter(&t0);
            if (out.fresh) light.forget();
            const int br = scr.brightness(); scr.follow(); const bool seen = br >= 0 && scr.grab(file.set[set]);
            if (!seen) { say("no picture or no brightness (%d, %lu)", br, GetLastError()); continue; }
            light.picture(scr.area, br); const double raw = light.lux(v, i), lux = light.steady(raw); in.centilux = (unsigned)(lux * 100 + 0.5);
            QueryPerformanceCounter(&t1); QueryPerformanceFrequency(&f); n++;
            say("%llu brightness %d sensor %.0f %.0f screen %.0f %.0f lux %.1f steady %.1f | %.3f %.3f %.3f, %.1f ms", n, br, v, i, light.screen[0], light.screen[1], raw, lux, light.part[0], light.part[1], light.part[2], (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart);
        }
        say("the driver went away: %lu", GetLastError()); CloseHandle(dev); Sleep(2000);
    }
}

/* ------------------------------------------------ the service ------------------------------------------------ */
static SERVICE_STATUS_HANDLE g_svc; static HANDLE g_stop, g_change;
static void tell(DWORD state) { SERVICE_STATUS s = {}; s.dwServiceType = SERVICE_WIN32_OWN_PROCESS; s.dwCurrentState = state; s.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE : 0; SetServiceStatus(g_svc, &s); }
static DWORD WINAPI on_control(DWORD what, DWORD, void*, void*)
{
    if (what == SERVICE_CONTROL_STOP || what == SERVICE_CONTROL_SHUTDOWN) SetEvent(g_stop);
    else if (what == SERVICE_CONTROL_SESSIONCHANGE) SetEvent(g_change);
    else if (what != SERVICE_CONTROL_INTERROGATE) return ERROR_CALL_NOT_IMPLEMENTED;
    return NO_ERROR;
}
/* this program once more, with the rights of the service, but in the session that is on the screen */
static HANDLE open_eye(DWORD session, HANDLE job)
{
    HANDLE me = nullptr, t = nullptr; wchar_t exe[MAX_PATH], cmd[MAX_PATH + 16], desk[] = L"winsta0\\default"; PROCESS_INFORMATION p = {}; STARTUPINFOW si = {}; si.cb = sizeof(si); si.lpDesktop = desk;
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH); if (!n || n >= MAX_PATH) return nullptr;
    swprintf_s(cmd, L"\"%s\" -eye", exe);
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &me) && DuplicateTokenEx(me, TOKEN_ALL_ACCESS, nullptr, SecurityIdentification, TokenPrimary, &t) && SetTokenInformation(t, TokenSessionId, &session, sizeof(session)) &&
        CreateProcessAsUserW(t, exe, cmd, nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &p)) { AssignProcessToJobObject(job, p.hProcess); ResumeThread(p.hThread); CloseHandle(p.hThread); }
    if (t) CloseHandle(t);
    if (me) CloseHandle(me);
    return p.hProcess;
}
static void WINAPI serve(DWORD, wchar_t**)
{
    wchar_t name[] = L"f6light"; g_svc = RegisterServiceCtrlHandlerExW(name, on_control, nullptr); if (!g_svc) return;
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr); g_change = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim = {}; lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE; HANDLE job = CreateJobObjectW(nullptr, nullptr), child = nullptr; DWORD at = 0xFFFFFFFF;
    if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof(lim));
    tell(SERVICE_RUNNING);
    for (;;) {
        const DWORD now = WTSGetActiveConsoleSessionId(); bool done = false;
        if (child && now != at) { TerminateProcess(child, 0); WaitForSingleObject(child, 5000); CloseHandle(child); child = nullptr; }
        if (!child && now != 0xFFFFFFFF) { child = open_eye(now, job); at = now; }
        HANDLE h[3] = { g_stop, g_change, child }; const DWORD r = WaitForMultipleObjects(child ? 3 : 2, h, FALSE, child ? INFINITE : 10000);
        if (r == WAIT_OBJECT_0) break;
        if (r == WAIT_OBJECT_0 + 2) {                                                          /* the eye closed by itself: without its file it will never work, otherwise again a little later */
            DWORD code = 0; GetExitCodeProcess(child, &code); done = code == 3; CloseHandle(child); child = nullptr;
            if (WaitForSingleObject(g_stop, done ? INFINITE : 10000) == WAIT_OBJECT_0) break;
        }
    }
    if (child) { TerminateProcess(child, 0); CloseHandle(child); }
    tell(SERVICE_STOPPED);
}
int WINAPI wWinMain(HINSTANCE, HINSTANCE, wchar_t* line, int)
{
    if (wcsstr(line, L"-eye")) return eye();
    wchar_t name[] = L"f6light"; const SERVICE_TABLE_ENTRYW t[] = { { name, serve }, { nullptr, nullptr } };
    return StartServiceCtrlDispatcherW(t) ? 0 : (int)GetLastError();
}
