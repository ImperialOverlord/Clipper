// What Windows says about the program in front, for capsrc.h: does it fill its screen, is that screen owned by a driver, and the window change
// that gives such a screen back (FullFix).
#pragma once
#include "capsrc.h"
#include <shellapi.h>

// "Does a driver own this screen?" - the question Direct3D itself asks before it shows a frame (D3DKMTCheckVidPnExclusiveOwnership)
struct ScreenOwner {
    struct Open { WCHAR name[32]; UINT adapter; LUID luid; UINT source; };
    struct Ask { UINT adapter, source; };
    typedef LONG(APIENTRY* Fn)(void*);
    Fn open = nullptr, ask = nullptr, shut = nullptr; HMONITOR mon = nullptr; Ask at{}; bool have = false, tried = false; int64_t next = 0;
    void close() { if (have && shut) shut(&at.adapter); have = false; mon = nullptr; }
    ~ScreenOwner() { close(); }
    bool owned(HMONITOR m, int64_t now, int64_t freq) {
        if (!tried) { tried = true; if (HMODULE g = GetModuleHandleW(L"gdi32.dll")) { open = (Fn)(void*)GetProcAddress(g, "D3DKMTOpenAdapterFromGdiDisplayName"); ask = (Fn)(void*)GetProcAddress(g, "D3DKMTCheckVidPnExclusiveOwnership"); shut = (Fn)(void*)GetProcAddress(g, "D3DKMTCloseAdapter"); } }
        if (!m || !open || !ask || !shut) return false;
        if (m != mon || !have) {
            if (m == mon && now < next) return false;                   // (it couldn't be asked: again in a second)
            close(); mon = m; next = now + freq;
            MONITORINFOEXW mi{}; mi.cbSize = sizeof mi; Open o{}; if (!GetMonitorInfoW(m, &mi)) return false;
            wcsncpy(o.name, mi.szDevice, 31); if (open(&o) < 0) return false;
            at = {o.adapter, o.source}; have = true;
        }
        const LONG r = ask(&at);
        if (r == (LONG)0xC01E0006) return true;                         // STATUS_GRAPHICS_PRESENT_OCCLUDED: another program has it to itself
        if (r < 0) { const HMONITOR k = mon; close(); mon = k; next = now + freq; }   // (the driver was changed, the screen unplugged)
        return false;
    }
};

struct FrontSee { HWND w = nullptr; HMONITOR mon = nullptr; CapBox box, screen; bool covers = false, fills = false, owned = false; };   // covers: as big as its screen; fills: and it's a program to capture (not the desktop, a browser, Clipper)
static inline CapBox capBox(const RECT& r) { return {r.left, r.top, r.right, r.bottom}; }
static std::vector<CapBox> allScreens() {
    std::vector<CapBox> v;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR, HDC, LPRECT r, LPARAM p) -> BOOL { ((std::vector<CapBox>*)p)->push_back(capBox(*r)); return TRUE; }, (LPARAM)&v);
    return v;
}
static DWORD winBuild() {
    static const DWORD b = [] { typedef LONG(WINAPI * Ver)(OSVERSIONINFOW*); OSVERSIONINFOW os{}; os.dwOSVersionInfoSize = sizeof os; auto v = (Ver)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"); if (v) v(&os); return os.dwBuildNumber; }();
    return b;
}
// a Direct3D game in true exclusive fullscreen: a change of its window would throw it out of that (an OpenGL or Vulkan game's only loses the screen to Windows' own drawing)
static bool d3dExclusive() { QUERY_USER_NOTIFICATION_STATE q{}; return SUCCEEDED(SHQueryUserNotificationState(&q)) && q == QUNS_RUNNING_D3D_FULL_SCREEN; }

// the windows made a pixel taller, put back when capture ends
struct FullFixWin {
    FullFix fx; std::vector<std::pair<HWND, std::pair<CapBox, CapBox>>> list;   // the window, its own size, its size now
    static void put(HWND w, const CapBox& b) { SetWindowPos(w, nullptr, b.l, b.t, b.r - b.l, b.b - b.t, SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS); }   // (never waits for the game)
    void back(HWND w, const CapBox& was, const CapBox& big) { RECT r{}; if (IsWindow(w) && GetWindowRect(w, &r) && capBox(r) == big) put(w, was); }   // (one that's changed since is left alone)
    // true: something was done
    int step(int64_t now, const FrontSee& f, bool stuck, bool pic) {
        const auto d = fx.step(now, (uint64_t)(uintptr_t)f.w, f.box, f.screen, stuck || fx.on ? allScreens() : std::vector<CapBox>(), stuck, pic);
        if (d == FullFix::Grow) { list.push_back({f.w, {fx.was, fx.big}}); put(f.w, fx.big); }
        if (d == FullFix::Restore) { back(f.w, fx.was, fx.big); for (size_t i = 0; i < list.size(); i++) if (list[i].first == f.w) list.erase(list.begin() + i--); }
        return d;
    }
    ~FullFixWin() { for (auto& e : list) back(e.first, e.second.first, e.second.second); }
};
