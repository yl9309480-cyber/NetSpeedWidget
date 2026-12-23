// NetSpeedWidget - taskbar network speed display (Win32, no external deps)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <winsock2.h>
#include <ws2def.h>
#include <ws2ipdef.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "iphlpapi.lib")

static const wchar_t* kWndClass = L"NetSpeedWidgetWnd";
static const UINT_PTR kTimerId = 1;

static bool  g_havePrev = false;
static ULONG64 g_prevIn = 0, g_prevOut = 0;
static ULONGLONG g_prevTick = 0;
static double g_up = 0.0, g_down = 0.0;   // bytes / second
static COLORREF g_bg = RGB(243, 243, 243);  // sampled taskbar background
static COLORREF g_fg = RGB(0, 0, 0);        // matching text colour
static bool  g_shown = false;
static bool  g_needRender = true;
static int   g_lastX = -99999, g_lastY = -99999, g_lastW = 0, g_lastH = 0;
static int   g_taskbarH = 48;
static int   g_tick = 0;

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------
static bool ContainsNoCase(const wchar_t* hay, const wchar_t* needle)
{
    if (!hay || !needle || !*needle) return false;
    size_t nl = wcslen(needle);
    for (const wchar_t* p = hay; *p; ++p) {
        size_t i = 0;
        for (; i < nl && p[i]; ++i)
            if (towlower(p[i]) != towlower(needle[i])) break;
        if (i == nl) return true;
    }
    return false;
}

static bool IsCountedAdapter(const MIB_IF_ROW2& r)
{
    if (!r.InterfaceAndOperStatusFlags.HardwareInterface) return false;  // skip virtual adapters
    if (r.OperStatus != IfOperStatusUp) return false;
    if (r.MediaConnectState != MediaConnectStateConnected) return false;
    if (r.Type == IF_TYPE_SOFTWARE_LOOPBACK || r.Type == IF_TYPE_TUNNEL) return false;

    static const wchar_t* bad[] = {
        L"virtual", L"hyper-v", L"vethernet", L"vmware", L"loopback",
        L"npcap", L"wintun", L"wireguard", L"tap-windows", L"vpn",
        L"teredo", L"pseudo", L"bluetooth", L"wan miniport", L"tailscale",
        L"zerotier", L"radmin", L"hamachi", L"clash", L"mihomo", L"isatap"
    };
    for (const wchar_t* b : bad) {
        if (ContainsNoCase(r.Description, b) || ContainsNoCase(r.Alias, b)) return false;
    }
    return true;
}

static bool SampleTotals(ULONG64& inBytes, ULONG64& outBytes)
{
    inBytes = 0; outBytes = 0;
    PMIB_IF_TABLE2 table = nullptr;
    if (GetIfTable2(&table) != NO_ERROR || !table) return false;
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const MIB_IF_ROW2& r = table->Table[i];
        if (IsCountedAdapter(r)) {
            inBytes  += r.InOctets;
            outBytes += r.OutOctets;
        }
    }
    FreeMibTable(table);
    return true;
}

static void FormatSpeed(double bps, wchar_t* out, size_t cch)
{
    if (bps < 0) bps = 0;
    if (bps < 1024.0)                 swprintf(out, cch, L"%.0fB/s",  bps);
    else if (bps < 1048576.0)         swprintf(out, cch, L"%.1fKB/s", bps / 1024.0);
    else if (bps < 1073741824.0)      swprintf(out, cch, L"%.1fMB/s", bps / 1048576.0);
    else                              swprintf(out, cch, L"%.2fGB/s", bps / 1073741824.0);
}

static bool RegistryDarkTaskbar()
{
    DWORD light = 1, type = 0, sz = sizeof(light);
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0, KEY_READ, &k) == ERROR_SUCCESS) {
        if (RegQueryValueExW(k, L"SystemUsesLightTheme", nullptr, &type, (LPBYTE)&light, &sz) != ERROR_SUCCESS) {
            sz = sizeof(light);
            RegQueryValueExW(k, L"AppsUseLightTheme", nullptr, &type, (LPBYTE)&light, &sz);
        }
        RegCloseKey(k);
    }
    return light == 0;
}

// Sample the taskbar background to the left of the widget, so the widget can
// paint an opaque patch with ClearType text that blends with the taskbar.
static void SampleColors(HWND hwnd)
{
    // Only trust pixels when the taskbar is fully on screen (not mid-slide).
    HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (IsWindow(tray)) {
        RECT tr = {};
        if (GetWindowRect(tray, &tr)) {
            HMONITOR mon = MonitorFromWindow(tray, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi = {};
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(mon, &mi)) {
                int top = tr.top > mi.rcMonitor.top ? tr.top : mi.rcMonitor.top;
                int bot = tr.bottom < mi.rcMonitor.bottom ? tr.bottom : mi.rcMonitor.bottom;
                if (bot - top < (tr.bottom - tr.top) - 3) return;
            }
        }
    }

    RECT wr = {};
    GetWindowRect(hwnd, &wr);
    int h = wr.bottom - wr.top;
    int ys[3] = {wr.top + h / 6, wr.top + h / 2, wr.bottom - h / 6};
    int xs[3] = {wr.left - 6, wr.left - 16, wr.left - 26};
    HDC dc = GetDC(nullptr);
    int rs = 0, gs = 0, bs = 0, n = 0;
    for (int yi = 0; yi < 3; ++yi) {
        for (int xi = 0; xi < 3; ++xi) {
            if (xs[xi] < 0) continue;
            COLORREF c = GetPixel(dc, xs[xi], ys[yi]);
            if (c == CLR_INVALID) continue;
            rs += GetRValue(c); gs += GetGValue(c); bs += GetBValue(c); ++n;
        }
    }
    ReleaseDC(nullptr, dc);
    if (n > 0) g_bg = RGB((rs + n / 2) / n, (gs + n / 2) / n, (bs + n / 2) / n);
    else       g_bg = RegistryDarkTaskbar() ? RGB(40, 40, 40) : RGB(243, 243, 243);
    int lum = (GetRValue(g_bg) * 299 + GetGValue(g_bg) * 587 + GetBValue(g_bg) * 114) / 1000;
    g_fg = (lum > 128) ? RGB(0, 0, 0) : RGB(255, 255, 255);
}

// ---------------------------------------------------------------------------
// render: opaque taskbar-coloured 32bpp DIB + ClearType text -> ULW
// ---------------------------------------------------------------------------
static void RenderAndUpdate(HWND hwnd)
{
    RECT wr = {};
    GetWindowRect(hwnd, &wr);
    int w = wr.right - wr.left, h = wr.bottom - wr.top;
    if (w < 8 || h < 8) return;

    wchar_t sUp[48], sDown[48], tUp[64], tDown[64];
    FormatSpeed(g_up, sUp, 48);
    FormatSpeed(g_down, sDown, 48);
    swprintf(tUp, 64, L"\x2191%ls", sUp);      // ↑
    swprintf(tDown, 64, L"\x2193%ls", sDown);  // ↓

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(mem, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        DeleteDC(mem); ReleaseDC(nullptr, screen);
        return;
    }
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    {
        RECT fr = {0, 0, w, h};
        HBRUSH br = CreateSolidBrush(g_bg);
        FillRect(mem, &fr, br);
        DeleteObject(br);
    }

    int basePx = (int)(13.0 * g_taskbarH / 48.0 + 0.5);
    if (basePx < 9) basePx = 9;
    HFONT font = nullptr;
    int px = basePx;
    for (; px >= 8; --px) {
        font = CreateFontW(-px, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        if (!font) continue;
        HGDIOBJ of = SelectObject(mem, font);
        SIZE a = {}, b = {};
        GetTextExtentPoint32W(mem, tUp, (int)wcslen(tUp), &a);
        GetTextExtentPoint32W(mem, tDown, (int)wcslen(tDown), &b);
        SelectObject(mem, of);
        int need = a.cx > b.cx ? a.cx : b.cx;
        if (need <= w - 4) break;
        DeleteObject(font);
        font = nullptr;
    }
    if (!font) {
        px = 8;
        font = CreateFontW(-px, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    }

    HGDIOBJ oldFont = SelectObject(mem, font);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, g_fg);
    RECT r1 = {0, 0, w, h / 2};
    RECT r2 = {0, h / 2, w, h};
    DrawTextW(mem, tUp,   -1, &r1, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    DrawTextW(mem, tDown, -1, &r2, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // GDI does not set the alpha byte of a 32bpp DIB: make the patch opaque.
    unsigned char* p = (unsigned char*)bits;
    for (int i = 0; i < w * h; ++i) p[i * 4 + 3] = 255;

    // For a child layered window ULW takes parent-client-relative coordinates.
    POINT ptDst = {wr.left, wr.top};
    HWND parent = GetParent(hwnd);
    MapWindowPoints(nullptr, parent ? parent : HWND_DESKTOP, &ptDst, 1);
    POINT ptSrc = {0, 0};
    SIZE sz = {w, h};
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(hwnd, screen, &ptDst, &sz, mem, &ptSrc, 0, &blend, ULW_ALPHA);

    SelectObject(mem, oldFont);
    DeleteObject(font);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
}

// ---------------------------------------------------------------------------
// layout: attach as child of Shell_TrayWnd, left of the battery widget
// ---------------------------------------------------------------------------
static int TaskbarVisibleHeight(HWND tray, const RECT& tr)
{
    HMONITOR mon = MonitorFromWindow(tray, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return tr.bottom - tr.top;
    int top = tr.top > mi.rcMonitor.top ? tr.top : mi.rcMonitor.top;
    int bot = tr.bottom < mi.rcMonitor.bottom ? tr.bottom : mi.rcMonitor.bottom;
    return bot > top ? bot - top : 0;
}

static void UpdateLayout(HWND hwnd)
{
    HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!IsWindow(tray)) return;

    if (GetParent(hwnd) != tray) {
        LONG_PTR st = GetWindowLongPtrW(hwnd, GWL_STYLE);
        st = (st & ~WS_POPUP) | WS_CHILD;
        SetWindowLongPtrW(hwnd, GWL_STYLE, st);
        SetParent(hwnd, tray);
        g_needRender = true;
    }

    RECT tr = {};
    GetWindowRect(tray, &tr);
    int th = tr.bottom - tr.top;
    if (th < 24) th = 48;
    g_taskbarH = th;
    int w = MulDiv(73, th, 48);
    int gapTop = MulDiv(4, th, 48);          // leave the taskbar's top border visible
    int gapBot = MulDiv(2, th, 48);
    int wh = th - gapTop - gapBot;

    // 贴在系统托盘图标区（TrayNotifyWnd）的左边
    int x = tr.right - w - 320;
    HWND tn = FindWindowExW(tray, nullptr, L"TrayNotifyWnd", nullptr);
    RECT nr = {};
    if (tn && GetWindowRect(tn, &nr)) x = nr.left - w;

    POINT pt = {x, tr.top + gapTop};
    MapWindowPoints(HWND_DESKTOP, tray, &pt, 1);

    bool visible = TaskbarVisibleHeight(tray, tr) >= 12;
    if (visible && !g_shown) {
        g_shown = true;
        g_needRender = true;
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    } else if (!visible && g_shown) {
        g_shown = false;
    }

    // When the auto-hide taskbar retracts we simply park the widget below the
    // parent (never SW_HIDE it): hiding a layered window drops its surface.
    int targetY = visible ? pt.y : pt.y + th;
    if (pt.x != g_lastX || targetY != g_lastY || w != g_lastW || wh != g_lastH) {
        SetWindowPos(hwnd, HWND_TOP, pt.x, targetY, w, wh,
                     SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        g_lastX = pt.x; g_lastY = targetY; g_lastW = w; g_lastH = wh;
        if (visible) g_needRender = true;
    }
}

// ---------------------------------------------------------------------------
// wnd proc
// ---------------------------------------------------------------------------
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_TIMER:
        if (wp == kTimerId) {
            g_tick++;
            UpdateLayout(hwnd);
            bool doRender = g_needRender && g_shown;
            if (g_tick % 5 == 0) {          // ~1 s
                ULONG64 inBytes = 0, outBytes = 0;
                if (SampleTotals(inBytes, outBytes)) {
                    ULONGLONG now = GetTickCount64();
                    if (g_havePrev && now > g_prevTick) {
                        double dt = (double)(now - g_prevTick) / 1000.0;
                        g_down = (inBytes  >= g_prevIn ) ? (double)(inBytes  - g_prevIn ) / dt : 0.0;
                        g_up   = (outBytes >= g_prevOut) ? (double)(outBytes - g_prevOut) / dt : 0.0;
                    }
                    g_prevIn = inBytes; g_prevOut = outBytes; g_prevTick = now;
                    g_havePrev = true;
                }
                doRender = g_shown;
            }
            if (doRender) {
                SampleColors(hwnd);
                RenderAndUpdate(hwnd);
                g_needRender = false;
            }
        }
        return 0;

    case WM_RBUTTONUP: {
        POINT pt;
        GetCursorPos(&pt);
        HMENU menu = CreatePopupMenu();
        if (menu) {
            AppendMenuW(menu, MF_STRING, 1, L"退出");
            HWND fg = GetParent(hwnd) ? GetParent(hwnd) : hwnd;
            SetForegroundWindow(fg);
            UINT cmd = (UINT)TrackPopupMenuEx(menu,
                            TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_BOTTOMALIGN | TPM_RIGHTALIGN,
                            pt.x, pt.y, hwnd, nullptr);
            PostMessageW(hwnd, WM_NULL, 0, 0);
            DestroyMenu(menu);
            if (cmd == 1) DestroyWindow(hwnd);
        }
        return 0;
    }

    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
        return 0;

    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;

    case WM_NCHITTEST:
        return HTCLIENT;

    case WM_SETTINGCHANGE:
        g_needRender = true;
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_DESTROY:
        KillTimer(hwnd, kTimerId);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void EnableDpiAwareness()
{
    HMODULE u = GetModuleHandleW(L"user32.dll");
    if (u) {
        typedef BOOL (WINAPI *PFN_SetProcessDpiAwarenessContext)(HANDLE);
        auto fn = (PFN_SetProcessDpiAwarenessContext)GetProcAddress(u, "SetProcessDpiAwarenessContext");
        if (fn) fn((HANDLE)-4 /* PER_MONITOR_AWARE_V2 */);
    }
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int)
{
    HANDLE mtx = CreateMutexW(nullptr, TRUE, L"Local\\NetSpeedWidget_SingleInstance");
    if (mtx && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mtx);
        return 0;
    }

    EnableDpiAwareness();
    if (RegistryDarkTaskbar()) { g_bg = RGB(40, 40, 40); g_fg = RGB(255, 255, 255); }

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = kWndClass;
    if (!RegisterClassExW(&wc)) return 1;

    HWND hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_NOACTIVATE,
        kWndClass, L"NetSpeedWidget", WS_POPUP,
        0, 0, 73, 48, nullptr, nullptr, hInst, nullptr);
    if (!hwnd) return 1;

    // Prime the counters
    ULONG64 inBytes = 0, outBytes = 0;
    if (SampleTotals(inBytes, outBytes)) {
        g_prevIn = inBytes; g_prevOut = outBytes; g_prevTick = GetTickCount64();
        g_havePrev = true;
    }

    UpdateLayout(hwnd);
    if (g_shown) {
        SampleColors(hwnd);
        RenderAndUpdate(hwnd);
        g_needRender = false;
    }
    SetTimer(hwnd, kTimerId, 200, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (mtx) CloseHandle(mtx);
    return 0;
}
