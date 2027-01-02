// Clipper - minimal replay-buffer clipper for Windows.
// DXGI Desktop Duplication -> D3D11 VideoProcessor (GPU scale + RGB->NV12) -> NVENC HEVC (zero-copy)
// WASAPI shared-mode capture/loopback -> raw PCM. Clips muxed to .mkv by a built-in muxer.
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define NOMINMAX
#include <windows.h>
#include <io.h>
#include <share.h>
#include <fcntl.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shellapi.h>
#include <commdlg.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <avrt.h>
#include <mmsystem.h>
#include <d3dcompiler.h>
#include <array>
#include <atomic>
#include <deque>
#include <mutex>
#include <future>
#include <thread>
#include <map>
#include <set>
#include "nvEncodeAPI.h"
#include "mkv.h"
#include "record_log.h"
#include "audioconv.h"
#include "blend.h"
#include "export.h"
#include "resolve_lua.h"
#include "resolve_fix_lua.h"

// ---------------------------------------------------------------- utils
template <class T> struct CP {
    T* p = nullptr;
    CP() {}
    ~CP() { reset(); }
    CP(const CP&) = delete;
    CP& operator=(const CP& o) { if (o.p) o.p->AddRef(); reset(); p = o.p; return *this; }   // (both hold it from here on)
    void reset() { if (p) { p->Release(); p = nullptr; } }
    T** operator&() { reset(); return &p; }
    T* operator->() const { return p; }
    operator T*() const { return p; }
};
static int64_t g_freq;
#include "wgc.h"
// The GPU scheduling priority of the whole Clipper process: realtime / high while it only records (a copy and the encoder - tiny),
// back to normal while it blends (blending is heavy GPU work: at realtime it starved the desktop and the mouse froze).
static std::atomic<bool> g_blendRunning{false};
// 1.48: high only while a game is in front (it's there to win against the game); on the desktop, normal - high there only
// competed with Windows' own drawing of the screen, and dragging a window lagged while the buffer and screen view ran
static std::atomic<bool> g_gameFront{false};
// any program that covers its whole monitor counts as a game too (found by the recorder a few times a second), so one Clipper
// doesn't know by name doesn't get ahead of it on the GPU
static std::atomic<bool> g_fullFront{false};
static bool gameFront() { return g_gameFront.load(std::memory_order_relaxed) || g_fullFront.load(std::memory_order_relaxed); }
static void setGpuPriority(bool high) {
    high = high && gameFront();
    static std::atomic<int> cur{-1}; const int want = high ? 1 : 0;
    if (cur.exchange(want) == want) return;
    if (HMODULE g32 = GetModuleHandleW(L"gdi32.dll")) {
        typedef LONG(APIENTRY * SPC)(HANDLE, int);                       // D3DKMTSetProcessSchedulingPriorityClass: 5 realtime (administrator), 4 high, 2 normal
        if (auto spc = (SPC)(void*)GetProcAddress(g32, "D3DKMTSetProcessSchedulingPriorityClass")) {
            // 1.48: high (4), never realtime (5): realtime (granted when run as administrator) is above DWM itself - with
            // the screen view's work added on top, the desktop's composition, and the pointer on a 360 Hz monitor, waited
            // behind Clipper. OBS has the same problem as administrator. High is still ahead of any game.
            if (high) spc(GetCurrentProcess(), 4);
            else spc(GetCurrentProcess(), 2);
        }
    }
}
static int g_restarts = 0; static std::wstring g_lastRestart; static ULONGLONG g_lastRestartT = 0;   // capture restarts (WM_RESTART), for diag()
static bool g_mixClips = false;
static bool g_nvSync = false;                                         // NVENC's events never came here: its frames are collected without them
static std::atomic<int> g_pvHz{60}, g_pvMhz{60000}, g_pvMaxW{1280}, g_pvMaxH{720};   // (pictures a second; the same in thousandths, as a monitor's 59.94)
static std::atomic<bool> g_yuv444{false};
static std::atomic<bool> g_pvReset{false};                            // the app opened the view or saw it stand still: its copies start afresh
static void engPublishView(const uint8_t* px, int pitch, int w, int h, int64_t t); static int viewDue(int64_t t, int64_t& last, int64_t period, int64_t frame);
// Which of the captured pictures the view takes: evenly spaced at its rate, whatever theirs is (144 a second shown at 60: two
// or three apart, never one or four), and every one of them when the view is as fast.
struct PvGate {
    int64_t due = 0;
    bool take(int64_t t, int64_t period) {
        if (due && t < due - period / 4) return false;
        due = due && t - due < period ? due + period : t + period;
        return true;
    }
};
static int64_t pvPeriod() { return g_freq * 1000 / std::max(1000, g_pvMhz.load(std::memory_order_relaxed)); }
static std::atomic<bool> g_capView{false};                            // the app's Home shows the screen (op capview): the recorder copies its picture out
static std::atomic<int64_t> g_rawX{0}, g_rawY{0}; static std::atomic<bool> g_rawSeen{false};   // raw mouse counts (startRawMouse)
// the pointer at every mouse report (screen pixels, QPC time): saved with clips so the cursor's path between frames is known,
// whatever the clip's frame rate (startRawMouse fills it; the last ~10 minutes at 1000 reports a second)
// rx, ry: the raw mouse counts so far (wrapping int32). The pointer position Windows reports only changes every few mouse
// reports (often ~2 per frame), the raw counts change at every one: the path between two pointer positions follows them.
struct PtrRep { int64_t t; int x, y; int32_t rx, ry; };
static std::mutex g_ptrM; static std::deque<PtrRep> g_ptrLog;
static std::atomic<bool> g_rawOn{false}; static std::atomic<HWND> g_rawWnd{nullptr}; static std::atomic<int> g_ptrKeepSec{1800}; static void rawMouse(bool on);
struct PtrAnchor { int64_t n, t; int lx, ly, sx, sy, geo; double kx, ky; bool vis; };   // a captured frame: its number, when, the live pointer then (in the picture and on the screen), which picture, its pixels per screen pixel, whether a pointer shows in it
// ptrPath: every mouse report after tFrom and within the frames' times, as a frame's number (between the two frames whose
// times it falls between) and in the capture's pixels (the frames' own live position minus the screen position at
// the same instant: the capture's origin and the pointer image's hotspot). tLast: the last report taken.
static void ptrPath(const std::vector<PtrAnchor>& fr, int64_t tFrom, std::vector<CursorData::PathPt>& out, int64_t& tLast) {
    if (fr.size() < 2 || std::none_of(fr.begin(), fr.end(), [](const PtrAnchor& a) { return a.vis; })) return;
    std::vector<PtrRep> rep;
    {   std::lock_guard<std::mutex> lk(g_ptrM);
        auto it = std::upper_bound(g_ptrLog.begin(), g_ptrLog.end(), std::max(tFrom, fr.front().t - 1), [](int64_t t, const PtrRep& r) { return t < r.t; });
        for (; it != g_ptrLog.end() && it->t <= fr.back().t; ++it) rep.push_back(*it);
    }
    // between two reports that moved the pointer, the reports in between are placed by the raw counts: the share of the
    // counts between the two (per axis; no counts on an axis: by time) - the mouse's own rate and curve, Windows' positions
    {   std::vector<size_t> key; for (size_t j = 0; j < rep.size(); j++) if (!j || rep[j].x != rep[key.back()].x || rep[j].y != rep[key.back()].y) key.push_back(j);
        std::vector<PtrRep> fx = rep;
        for (size_t q = 0; q + 1 < key.size(); q++) {
            const PtrRep& A = rep[key[q]]; const PtrRep& B = rep[key[q + 1]];
            const int32_t dX = (int32_t)((uint32_t)B.rx - (uint32_t)A.rx), dY = (int32_t)((uint32_t)B.ry - (uint32_t)A.ry);
            for (size_t j = key[q] + 1; j < key[q + 1]; j++) {
                const PtrRep& M = rep[j];
                const double ft = B.t > A.t ? (double)(M.t - A.t) / (double)(B.t - A.t) : 0.5;
                double gx = dX ? (double)(int32_t)((uint32_t)M.rx - (uint32_t)A.rx) / dX : ft, gy = dY ? (double)(int32_t)((uint32_t)M.ry - (uint32_t)A.ry) / dY : ft;
                gx = std::min(1.5, std::max(-0.5, gx)); gy = std::min(1.5, std::max(-0.5, gy));
                fx[j].x = (int)std::lround(A.x + gx * (B.x - A.x)); fx[j].y = (int)std::lround(A.y + gy * (B.y - A.y));
            }
        }
        rep.swap(fx);
    }
    // each frame's offset between the live pointer and the captured one; a frame without its own (the capture reports the
    // pointer only when it changed - most frames at a high fps) takes the last known one. Skipping those frames threw away
    // most of a 1000 Hz mouse's path, leaving ~125 points a second
    std::vector<double> offX(fr.size(), 0), offY(fr.size(), 0);
    { double cx = 0, cy = 0; bool any = false;
      for (size_t k = 0; k < fr.size(); k++) { if (fr[k].lx != INT32_MIN) { cx = fr[k].lx - fr[k].sx * fr[k].kx; cy = fr[k].ly - fr[k].sy * fr[k].ky; any = true; } offX[k] = cx; offY[k] = cy; }
      if (any) { size_t k0 = 0; while (fr[k0].lx == INT32_MIN) k0++; for (size_t k = 0; k < k0; k++) { offX[k] = offX[k0]; offY[k] = offY[k0]; } } }
    size_t i = 0;
    for (auto& r : rep) {
        while (i + 2 < fr.size() && fr[i + 1].t <= r.t) i++;
        const PtrAnchor& a = fr[i]; const PtrAnchor& b = fr[i + 1];
        if (r.t < a.t || r.t > b.t || b.t <= a.t || a.geo != b.geo || !(a.vis || b.vis)) continue;   // (nothing to draw between them; or something else was captured from b on: no way from one to the other)
        const double f = (double)(r.t - a.t) / (double)(b.t - a.t);
        const double pos = (double)a.n + f * (double)(b.n - a.n);
        const double ox = offX[i] + f * (offX[i + 1] - offX[i]), oy = offY[i] + f * (offY[i + 1] - offY[i]);
        out.push_back({(int64_t)std::llround(pos * 1e6), (int)std::lround(r.x * a.kx + ox), (int)std::lround(r.y * a.ky + oy)});
        tLast = r.t;
    }
}
// where the pointer was at a moment a little while ago (frames that are taken later than they were shown)
static void ptrThen(int64_t t, POINT& p) {
    std::lock_guard<std::mutex> lk(g_ptrM); if (g_ptrLog.empty() || g_ptrLog.back().t <= t) return;   // (it hasn't moved since)
    auto it = std::upper_bound(g_ptrLog.begin(), g_ptrLog.end(), t, [](int64_t v, const PtrRep& r) { return v < r.t; });
    if (it != g_ptrLog.begin()) --it; p = {it->x, it->y};
}
static HWND g_wnd;
#define WM_STATUS (WM_APP + 2)
#define WM_RESTART (WM_APP + 3)
#define WM_BLENDDONE (WM_APP + 4)
#define WM_PROBEDONE (WM_APP + 5)   // dropped files checked (background thread)
// text handed to the window, which deletes it - or this does, when the message can't be queued (full, or the window is going)
static void postText(UINT msg, WPARAM w, const std::wstring& t) { if (!g_wnd) return; auto* p = new std::wstring(t); if (!PostMessageW(g_wnd, msg, w, (LPARAM)p)) delete p; }
static void postStatus(const std::wstring& m) { postText(WM_STATUS, 0, m); }
static inline int64_t qpc() { LARGE_INTEGER l; QueryPerformanceCounter(&l); return l.QuadPart; }
static std::string utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
static std::wstring utf8to16(const std::string& u) {
    int n = MultiByteToWideChar(CP_UTF8, 0, u.data(), (int)u.size(), nullptr, 0);
    std::wstring w((size_t)std::max(0, n), L'\0'); if (n > 0) MultiByteToWideChar(CP_UTF8, 0, u.data(), (int)u.size(), &w[0], n);
    return w;
}
static std::wstring fmt(const wchar_t* f, ...) {
    wchar_t b[1024]; va_list a; va_start(a, f); _vsnwprintf(b, 1023, f, a); va_end(a); b[1023] = 0; return b;
}

// ---------------------------------------------------------------- settings
#define CLIPPER_VERSION "1.85"                                         // (the same as the app's: release488.go)
struct Settings {
    int monitor = 0, outW = 0, outH = 0, fps = 60, mbps = 50, preset = 1, clipSec = 30;
    WORD hotkey = MAKEWORD(VK_F10, HOTKEYF_ALT);
    WORD resolveKey = 0;
    WORD recordKey = 0;    // start / stop a recording (a global hotkey, like the clip hotkey)   // "To DaVinci" shortcut: only while Clipper is the active window (never a global hotkey)
    bool cursor = true;
    bool diskBuf = false;  // true: replay buffer in a temp file (Windows cache, can reach the drive); false: locked RAM
    bool deleteOriginals = false;  // after a verified frame-blended copy exists, move the original to the Recycle Bin
    bool audioPcm = false; // false = FLAC (lossless, small), true = PCM (lossless, plays everywhere)   // keep the video buffer in a temp file instead of process RAM
    int blurCfg = 1;       // which of the 3 Blur configs frame blending uses
    bool fpsMode = false;  // FPS game: camera model always on (first-person turns)
    bool autoBlur = true;  // auto blur: best quality settings, slow (on by default)
    int smartQuality = 2;  // Smart Blur Quality: 0 Fast, 1 Middle, 2 Perfect (never in the Blur configs)
    bool chainOn = false;  // configs in a row: each blurs what the one before made
    std::wstring chain = L"";   // which ones, first to last (a digit each)
    bool turbo = false;    // Turbo: a blur takes as much of the PC as it safely can
    int rev = 0;           // which settings upgrade has run
    bool dynBlur = true;   // dynamic config: each output frame only as much blur as its motion needs (no gap)
    int camMode = 1;      // camera model: 0 off, 1 auto, 2 on
    int noBlocks = 1;     // "Never show blocks": 0 off, 1 auto, 2 on (InterpEngine::smoothK)
    double customMb = 25; // the Custom size (MB)
    bool nowDate = true;  // exports dated when they were made (off: the original's dates, stampLikeOriginal)
    bool dragLock = true, evenTiming = true, hudSharp = true, linLight = false;   // the Clipper switches (second page under Blur)
    bool autoConfig = true;  // auto config: blur amount, interpolated fps, dedup worked out from each clip
    bool pathDebug = false;  // debug view: tint every pixel by how it was drawn
    bool av1 = false;        // blended clips as AV1 (RTX 40+), else HEVC
    bool h264 = false;       // record H.264 instead of HEVC (older AMD / Intel encoders keep up better at high fps)
    int capMethod = 1;       // 0 Desktop Duplication, 1 Windows Graphics Capture (wgc.h: queues every update, none lost)
    bool watchOn = false; std::wstring watchDir;   // auto-blend new video files that appear in this folder
    int outPreset = 0;       // output size for list blends (kSizePresets: original quality / Discord limits)
    bool copyDone = false;   // editor exports: copy the result to the clipboard when done
    bool export4k = false;   // exports scaled up to 4K (YouTube gives 4K uploads a higher bitrate)
    bool ftypeOn = false; int ftype = 0;   // exports as this file type (kFileTypes)
    bool trackWavs = false;  // save each audio track as a device-named WAV next to new clips and exports (for Resolve)
    int rc = 0, cq = 24;   // rc: 0 = constant quality (VBR, bitrate is the cap), 1 = CBR
    bool clipping = true;  // off: no capture at all (nothing recorded, no GPU encoder / RAM buffer) - only frame blending
    std::wstring dir;
    std::vector<std::wstring> tracks{L"out:default"};
    std::vector<int> trackMono;   // per track: 1 = recorded as mono (the same sound in both ears)
};
static std::wstring g_ini, g_defaultDir;
static std::wstring normDir(std::wstring d);
// the configs in a row, as the settings and the app say them ("132"): each once, as many as were picked
static std::wstring chainOf(const std::wstring& v) { std::wstring r; for (wchar_t d : v) if (d >= L'1' && d <= L'3' && r.find(d) == std::wstring::npos) r += d; return r; }
static void loadSettings(Settings& s) {
    auto I = [&](const wchar_t* k, int d) { return (int)GetPrivateProfileIntW(L"clipper", k, d, g_ini.c_str()); };
    auto S = [&](const wchar_t* k, const wchar_t* d) { static wchar_t b[4096]; GetPrivateProfileStringW(L"clipper", k, d, b, 4096, g_ini.c_str()); return std::wstring(b); };
    s.monitor = I(L"monitor", 0); s.outW = I(L"width", 0); s.outH = I(L"height", 0);
    s.fps = I(L"fps", 60); s.mbps = I(L"bitrate_mbps", 50); s.preset = I(L"preset", 1);
    s.clipSec = I(L"clip_seconds", 30); s.hotkey = (WORD)I(L"hotkey", s.hotkey); s.cursor = I(L"show_cursor", 1) != 0;
    s.rc = I(L"rate_control", 0) ? 1 : 0; s.cq = std::min(51, std::max(1, I(L"cq", 24)));
    s.diskBuf = I(L"buffer_temp_file", 0) != 0;          // default: locked RAM buffer (never touches the drive)
    s.audioPcm = I(L"audio_pcm", 0) != 0;
    s.deleteOriginals = I(L"delete_originals", 0) != 0;
    s.blurCfg = std::min(3, std::max(1, I(L"blur_config", 1)));
    s.fpsMode = I(L"fps_mode", 0) != 0; s.autoBlur = I(L"auto_blur", 1) != 0; s.smartQuality = std::max(0, std::min(2, I(L"smart_blur_quality", 2))); s.chainOn = I(L"config_chain", 0) != 0; s.chain = chainOf(S(L"config_chain_order", L"")); s.turbo = I(L"turbo", 0) != 0; s.dynBlur = I(L"dynamic_blur", 1) != 0; s.camMode = std::max(0, std::min(2, I(L"cam_model", 1))); s.noBlocks = std::max(0, std::min(2, I(L"no_blocks", 1))); s.nowDate = I(L"export_now_date", 1) != 0; s.dragLock = I(L"drag_lock", 1) != 0; s.evenTiming = I(L"even_timing", 1) != 0; s.hudSharp = I(L"hud_sharp", 1) != 0; s.linLight = I(L"linear_light", 0) != 0; s.autoConfig = I(L"auto_config", 1) != 0; s.pathDebug = I(L"path_debug", 0) != 0; s.av1 = I(L"av1_output", 0) != 0; s.h264 = I(L"rec_h264", 0) != 0; s.watchOn = I(L"watch_on", 0) != 0; s.outPreset = I(L"out_preset2", -1);
    if (s.outPreset < 0) { const int o = I(L"out_preset", 0); s.outPreset = o == 3 ? 4 : o == 4 ? 3 : o; }   // (older order: 500 MB came before 100 MB)
    { const int cm = I(L"custom_mb", 25); s.customMb = std::max(1, std::min(4000, cm)); } s.copyDone = I(L"copy_when_done", 0) != 0; s.export4k = I(L"export_4k", 0) != 0; s.ftypeOn = I(L"file_type_on", 0) != 0; s.ftype = std::max(0, std::min(4, I(L"file_type", 0))); s.trackWavs = I(L"track_wavs", 0) != 0; s.resolveKey = (WORD)I(L"resolve_key", 0); s.recordKey = (WORD)I(L"record_key", 0);
    s.clipping = I(L"clipping", 1) != 0;
    // upgrading from a build before Smart Blur really worked (its switch was ignored, so whatever it was set to meant nothing):
    // once, Smart Blur and Auto config are switched on - every install blurs the same way from here on
    s.rev = I(L"settings_rev", 0);
    if (s.rev < 2) { s.autoBlur = true; s.autoConfig = true; s.rev = 2; }
    s.capMethod = I(L"capture_method", 1) == 1 ? 1 : 0;
    if (s.rev < 5) { s.capMethod = 1; s.rev = 5; }   // Graphics Capture is the default: once more for anyone left on Desktop Duplication without choosing it. Picked after this, it stays
    PWSTR vid = nullptr; std::wstring def;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, 0, nullptr, &vid))) { def = std::wstring(vid) + L"\\Clips"; CoTaskMemFree(vid); }
    g_defaultDir = def;
    s.dir = S(L"save_dir", def.c_str());
    s.watchDir = S(L"watch_dir", s.dir.c_str());
    int n = I(L"track_count", -1);
    if (n >= 0) { s.tracks.clear(); s.trackMono.clear(); for (int i = 0; i < n; i++) { auto t = S(fmt(L"track%d", i).c_str(), L""); if (!t.empty()) { s.tracks.push_back(t); s.trackMono.push_back(I(fmt(L"track%d_mono", i).c_str(), 0) != 0); } } }
    s.trackMono.resize(s.tracks.size(), 0);
}
// All of it in one write. Settings this version doesn't know (a newer Clipper's) stay in the file
static void saveSettings(const Settings& s) {
    std::vector<std::pair<std::wstring, std::wstring>> kv;
    auto W = [&](const wchar_t* k, const std::wstring& v) { kv.push_back({k, v}); };
    W(L"saved_by", L"" CLIPPER_VERSION);                                    // (an older Clipper drops this: keep.go sees that it wrote the file)
    W(L"monitor", fmt(L"%d", s.monitor)); W(L"width", fmt(L"%d", s.outW)); W(L"height", fmt(L"%d", s.outH));
    W(L"fps", fmt(L"%d", s.fps)); W(L"bitrate_mbps", fmt(L"%d", s.mbps)); W(L"preset", fmt(L"%d", s.preset));
    W(L"clip_seconds", fmt(L"%d", s.clipSec)); W(L"hotkey", fmt(L"%d", s.hotkey)); W(L"save_dir", s.dir);
    W(L"show_cursor", s.cursor ? L"1" : L"0"); W(L"rate_control", fmt(L"%d", s.rc)); W(L"cq", fmt(L"%d", s.cq)); W(L"buffer_temp_file", s.diskBuf ? L"1" : L"0"); W(L"audio_pcm", s.audioPcm ? L"1" : L"0"); W(L"delete_originals", s.deleteOriginals ? L"1" : L"0");
    W(L"blur_config", fmt(L"%d", s.blurCfg));
    W(L"fps_mode", s.fpsMode ? L"1" : L"0"); W(L"auto_blur", s.autoBlur ? L"1" : L"0"); W(L"smart_blur_quality", fmt(L"%d", s.smartQuality)); W(L"config_chain", s.chainOn ? L"1" : L"0"); W(L"config_chain_order", s.chain); W(L"turbo", s.turbo ? L"1" : L"0"); W(L"settings_rev", fmt(L"%d", s.rev)); W(L"dynamic_blur", s.dynBlur ? L"1" : L"0"); W(L"cam_model", fmt(L"%d", s.camMode)); W(L"no_blocks", fmt(L"%d", s.noBlocks)); W(L"export_now_date", s.nowDate ? L"1" : L"0"); W(L"drag_lock", s.dragLock ? L"1" : L"0"); W(L"even_timing", s.evenTiming ? L"1" : L"0"); W(L"hud_sharp", s.hudSharp ? L"1" : L"0"); W(L"linear_light", s.linLight ? L"1" : L"0"); W(L"auto_config", s.autoConfig ? L"1" : L"0"); W(L"path_debug", s.pathDebug ? L"1" : L"0"); W(L"av1_output", s.av1 ? L"1" : L"0"); W(L"rec_h264", s.h264 ? L"1" : L"0"); W(L"watch_on", s.watchOn ? L"1" : L"0"); W(L"out_preset2", fmt(L"%d", s.outPreset)); W(L"custom_mb", fmt(L"%d", (int)std::lround(s.customMb))); W(L"copy_when_done", s.copyDone ? L"1" : L"0"); W(L"export_4k", s.export4k ? L"1" : L"0"); W(L"file_type_on", s.ftypeOn ? L"1" : L"0"); W(L"file_type", fmt(L"%d", s.ftype)); W(L"track_wavs", s.trackWavs ? L"1" : L"0"); W(L"resolve_key", fmt(L"%d", s.resolveKey)); W(L"record_key", fmt(L"%d", s.recordKey)); W(L"watch_dir", s.watchDir); W(L"capture_method", s.capMethod ? L"1" : L"0");
    W(L"clipping", s.clipping ? L"1" : L"0");
    W(L"track_count", fmt(L"%d", (int)s.tracks.size()));
    for (size_t i = 0; i < s.tracks.size(); i++) { W(fmt(L"track%d", (int)i).c_str(), s.tracks[i]); if (i < s.trackMono.size() && s.trackMono[i]) W(fmt(L"track%d_mono", (int)i).c_str(), L"1"); }
    std::vector<wchar_t> had(32767); const DWORD n = GetPrivateProfileSectionW(L"clipper", had.data(), (DWORD)had.size(), g_ini.c_str());
    for (const wchar_t* p = had.data(); n && *p; p += wcslen(p) + 1) {
        const wchar_t* e = wcschr(p, L'='); if (!e || e == p) continue;
        const std::wstring k(p, e);
        if (!_wcsnicmp(k.c_str(), L"track", 5) && k.size() > 5 && iswdigit(k[5])) continue;   // (a track that's gone)
        if (std::none_of(kv.begin(), kv.end(), [&](auto& x) { return !_wcsicmp(x.first.c_str(), k.c_str()); })) kv.push_back({k, e + 1});
    }
    std::wstring all; for (auto& x : kv) { all += x.first + L"=" + x.second; all += L'\0'; }
    all += L'\0'; WritePrivateProfileSectionW(L"clipper", all.c_str(), g_ini.c_str());
}

// ---------------------------------------------------------------- device enumeration
struct DevItem { std::wstring spec, label; };
static std::vector<DevItem> listAudioDevices() {
    std::vector<DevItem> v{{L"out:default", L"Default output (desktop audio)"}, {L"in:default", L"Default microphone"}};
    CP<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&en))) return v;
    for (int flow = 0; flow < 2; flow++) {
        CP<IMMDeviceCollection> col;
        if (FAILED(en->EnumAudioEndpoints(flow == 0 ? eRender : eCapture, DEVICE_STATE_ACTIVE, &col))) continue;
        UINT n = 0; col->GetCount(&n);
        for (UINT i = 0; i < n; i++) {
            CP<IMMDevice> d; if (FAILED(col->Item(i, &d))) continue;
            LPWSTR id = nullptr; d->GetId(&id);
            std::wstring name = L"?";
            CP<IPropertyStore> ps;
            if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps))) {
                PROPVARIANT pv; PropVariantInit(&pv);
                if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR) name = pv.pwszVal;
                PropVariantClear(&pv);
            }
            if (id) { v.push_back({std::wstring(L"id:") + id, (flow == 0 ? L"[Output] " : L"[Input] ") + name}); CoTaskMemFree(id); }
        }
    }
    return v;
}
struct MonItem { int adapter, output; std::wstring label; };
static std::vector<MonItem> listMonitors() {
    std::vector<MonItem> v;
    CP<IDXGIFactory1> f;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f))) return v;
    for (UINT a = 0;; a++) {
        CP<IDXGIAdapter1> ad; if (f->EnumAdapters1(a, &ad) != S_OK) break;
        DXGI_ADAPTER_DESC1 ademo{}; ad->GetDesc1(&ademo);
        for (UINT o = 0;; o++) {
            CP<IDXGIOutput> out; if (ad->EnumOutputs(o, &out) != S_OK) break;
            DXGI_OUTPUT_DESC d{}; out->GetDesc(&d);
            RECT r = d.DesktopCoordinates;
            v.push_back({(int)a, (int)o, fmt(L"%d: %s  %dx%d  (%s)", (int)v.size() + 1, d.DeviceName, r.right - r.left, r.bottom - r.top, ademo.Description)});
        }
    }
    return v;
}

#include "gamesrc48.h"
#include "capwin.h"
#include "viewcap48.h"
#include "keepbuf.h"
// ---------------------------------------------------------------- recorder
// Replay buffer. Packets are appended at ever-increasing logical offsets; consumers (video queue, each audio track) report
// the oldest offset they still need, and saves pin what they're reading.
//  RAM mode (default): 2 MB chunks of locked memory, taken as data arrives and given back as soon as nothing needs them, so
//    RAM = what's actually buffered (real bitrate x clip length), never the worst case. Locked chunks are never paged to disk.
//  Temp-file mode: a fixed-size ring in a delete-on-close temp file (Windows' cache; reaches the drive when Windows decides).
//  Either way it's still there after a crash (keepbuf.h): the next engine takes it over (adopt).
struct DiskRing {
    std::atomic<uint64_t> wpos{0};                       // total bytes ever appended (also used by the disk check)
    uint64_t cap = 0;                                    // file mode: ring size. RAM mode: hard ceiling on buffered bytes
    std::wstring path; bool locked = true;               // locked: every RAM chunk is pinned (false if Windows refused)
    // --- RAM mode
    static const uint64_t B = 2ull << 20;
    bool ram = false; std::mutex m;
    std::deque<uint8_t*> blocks; uint64_t base = 0;      // blocks[0] holds logical bytes [base*B, (base+1)*B)
    std::vector<uint8_t*> pool;                          // spare locked chunks (avoids alloc churn)
    keep::Journal jr; std::unordered_map<uint8_t*, keep::Piece> pieces;   // (pieces: with gm)
    std::unordered_map<uint8_t*, int> slotOf;            // each chunk's place in the journal (with m)
    void spare(uint8_t* c, int slot) { pool.push_back(c); slotOf[c] = slot; }                                          // (with m)
    void place(uint8_t* c) { blocks.push_back(c); jr.holds(slotOf[c], (int64_t)(base + blocks.size() - 1)); }          // (with m)
    std::map<int, uint64_t> floors; std::map<int, uint64_t> pins; int pinSeq = 0;
    SIZE_T wsMin0 = 0, wsMax0 = 0; uint64_t wsHave = 0; std::atomic<uint64_t> lockedBytes{0};
    // The lock covers the bookkeeping only. Bytes are copied in and out without it - capture, the audio tracks and a save never
    // wait for each other's copies - and while any copy runs (`copying`) no chunk is taken away. Getting memory from Windows,
    // locking it and giving it back (a millisecond or more for 2 MB) happens in prepare(), off the capture path.
    int copying = 0; std::mutex gm;                       // gm: chunks and the working set (never taken while holding m)
    // --- file mode
    HANDLE h = INVALID_HANDLE_VALUE, rh = INVALID_HANDLE_VALUE; std::mutex wm; LONG64 fileKept = 0;

    ~DiskRing() {
        if (rh != INVALID_HANDLE_VALUE && rh != h) CloseHandle(rh); if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        for (auto b : blocks) freeChunk(b);
        for (auto b : pool) freeChunk(b);
        blocks.clear(); pool.clear(); keep::drop(fileKept);
        if (ram && wsMin0) SetProcessWorkingSetSizeEx(GetCurrentProcess(), wsMin0, wsMax0, QUOTA_LIMITS_HARDWS_MIN_DISABLE | QUOTA_LIMITS_HARDWS_MAX_DISABLE);
    }
    bool inRam() const { return ram; }
    uint64_t ramBytes() { std::lock_guard<std::mutex> l(m); return (blocks.size() + pool.size()) * B; }
    bool openMem(uint64_t ceiling) {
        DWORD fl = 0; ram = true; cap = std::max<uint64_t>(ceiling, 8 * B);
        if (!GetProcessWorkingSetSizeEx(GetCurrentProcess(), &wsMin0, &wsMax0, &fl)) wsMin0 = wsMax0 = 0;
        int k; uint8_t* t = newChunk(k); if (!t) return false;
        spare(t, k); if (jr.p) jr.p->cap = cap; return true;
    }
    void setWs() {                                        // in steps of 64 MB: the call walks the whole working set
        const uint64_t step = 64ull << 20, need = lockedBytes + (8ull << 20);
        if (!wsMin0 || (need <= wsHave && need + 2 * step > wsHave)) return;
        wsHave = (need / step + 1) * step;
        SetProcessWorkingSetSizeEx(GetCurrentProcess(), wsMin0 + (SIZE_T)wsHave, wsMax0 + (SIZE_T)wsHave + (32u << 20), QUOTA_LIMITS_HARDWS_MIN_DISABLE | QUOTA_LIMITS_HARDWS_MAX_DISABLE);
    }
    uint8_t* newChunk(int& slot) {
        std::lock_guard<std::mutex> g(gm); slot = -1; keep::Piece q; uint8_t* p = nullptr;
        if (jr.p && (q.h = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, (DWORD)B, nullptr)) != nullptr) {   // the app holds it too: it outlives this process
            p = (uint8_t*)MapViewOfFile(q.h, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, (SIZE_T)B);
            if (!p) CloseHandle(q.h); else { q.shared = true; q.remote = keep::give(q.h); q.slot = slot = jr.add(q.remote); if (slot < 0) { keep::drop(q.remote); q.remote = 0; } pieces[p] = q; }
        }
        if (!p) p = (uint8_t*)VirtualAlloc(nullptr, (SIZE_T)B, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!p) return nullptr;
        lockedBytes += B; setWs();                        // locked pages need a working-set minimum that covers them
        if (!VirtualLock(p, (SIZE_T)B)) { locked = false; lockedBytes -= B; setWs(); }
        for (SIZE_T i = 0; i < B; i += 4096) *(volatile uint8_t*)(p + i) = 0;   // (every page there and writable now: storing a frame never waits for one)
        return p;
    }
    void freeChunk(uint8_t* p) {
        std::lock_guard<std::mutex> g(gm);
        if (VirtualUnlock(p, (SIZE_T)B)) { lockedBytes -= B; }
        if (auto it = pieces.find(p); it != pieces.end()) { jr.remove(it->second.slot); keep::drop(it->second.remote); UnmapViewOfFile(p); CloseHandle(it->second.h); pieces.erase(it); }
        else VirtualFree(p, 0, MEM_RELEASE);
        setWs();
    }
    // keeps two chunks ready and gives back what's spare beyond them (called by the audio threads and the encoder's collector)
    std::atomic<bool> preparing{false};
    void prepare() {
        if (!ram || preparing.exchange(true)) return;
        struct Off { std::atomic<bool>& f; ~Off() { f = false; } } off{preparing};
        for (int i = 0; i < 4; i++) {
            uint8_t* gone = nullptr; bool more = false;
            { std::lock_guard<std::mutex> l(m); if (pool.size() > 2) { gone = pool.back(); pool.pop_back(); slotOf.erase(gone); } else more = pool.size() < 2 && (blocks.size() + pool.size()) * B < cap + 4 * B; }
            if (gone) { freeChunk(gone); continue; }
            if (!more) return;
            int k; uint8_t* c = newChunk(k); if (!c) return;
            std::lock_guard<std::mutex> l(m); spare(c, k);
        }
    }
    struct Copy {                                         // chunks stay where they are while one of these is alive
        DiskRing& r; ~Copy() { std::lock_guard<std::mutex> l(r.m); r.copying--; }
    };
    // give back chunks nobody needs (caller holds m)
    void trimLocked() {
        if (copying) return;                              // (the next append or floor does it)
        uint64_t fl = wpos;
        for (auto& f : floors) fl = std::min(fl, f.second);
        for (auto& p : pins) fl = std::min(fl, p.second);
        // runaway guard: hard ceiling. A clip being saved (pinned) keeps its data up to twice that - saving 60 s can take a while
        // with a game loading the disk, and freeing the start of a clip while it's written cut clips short
        const uint64_t ceil = pins.empty() ? cap : cap * 2;
        if (wpos - std::min<uint64_t>(wpos, fl) > ceil) fl = wpos > ceil ? wpos - ceil : 0;
        while (!blocks.empty() && (base + 1) * B <= fl) { uint8_t* c = blocks.front(); jr.holds(slotOf[c], -1); pool.push_back(c); blocks.pop_front(); base++; }
        if (blocks.empty()) base = wpos / B;
    }
    void setFloor(int id, uint64_t off) { if (!ram) return; std::lock_guard<std::mutex> l(m); floors[id] = off; trimLocked(); }
    void dropFloor(int id) { if (!ram) return; std::lock_guard<std::mutex> l(m); floors.erase(id); trimLocked(); }
    int pin() {                                          // protect everything currently buffered until unpin()
        if (!ram) return 0; std::lock_guard<std::mutex> l(m);
        int id = ++pinSeq; pins[id] = base * B; return id;
    }
    void unpin(int id) { if (!ram || !id) return; std::lock_guard<std::mutex> l(m); pins.erase(id); trimLocked(); }

    bool open(uint64_t c) {
        static std::atomic<unsigned> seq{0};
        wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
        ULARGE_INTEGER freeB{}; if (GetDiskFreeSpaceExW(tmp, &freeB, nullptr, nullptr)) c = std::min<uint64_t>(c, std::max<uint64_t>(64ull << 20, freeB.QuadPart / 2));
        std::wstring p = fmt(L"%sClipper_%u_%u.buf", tmp, (unsigned)GetCurrentProcessId(), ++seq);
        h = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                        CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        path = p;
        rh = ReOpenFile(h, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
        if (rh == INVALID_HANDLE_VALUE) rh = h;
        cap = c; if (jr.p) { fileKept = keep::give(h); jr.p->file = 1; jr.p->cap = cap; InterlockedExchange64(&jr.p->fileH, fileKept); }
        return true;
    }
    // the buffer an engine that's gone left behind (journal slot of the app's list): its pieces, as they lie. nullptr: nothing usable (it's cleared away)
    static std::shared_ptr<DiskRing> adopt(int slot, LONG64 r) {
        auto g = std::make_shared<DiskRing>(); auto& j = g->jr; if (!j.adopt(slot, r)) return nullptr;
        const LONG tries = InterlockedIncrement(&j.p->tries); g->cap = j.p->cap;
        if (j.p->file) {
            g->fileKept = j.p->fileH; if (tries > 3) return nullptr;
            g->h = keep::borrow(j.p->fileH); if (!g->h) { g->h = INVALID_HANDLE_VALUE; return nullptr; } g->rh = g->h; g->wpos = (uint64_t)j.p->wpos; return g->cap ? g : nullptr;
        }
        g->ram = true; std::map<int64_t, uint8_t*> got;
        for (uint32_t i = 0; i < keep::kPieces; i++) {
            const LONG64 rh = j.p->piece[i].h, blk = j.p->piece[i].blk; if (!rh) continue;
            keep::Piece q; q.remote = rh; q.slot = (int)i; q.shared = true; q.h = keep::borrow(rh); uint8_t* v = q.h ? (uint8_t*)MapViewOfFile(q.h, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, (SIZE_T)B) : nullptr;
            if (!v) { if (q.h) CloseHandle(q.h); j.remove((int)i); keep::drop(rh); continue; }
            g->pieces[v] = q; g->slotOf[v] = (int)i;
            if (blk < 0 || tries > 3 || got.count(blk)) g->freeChunk(v); else got[blk] = v;
        }
        // the unbroken stretch up to the newest piece
        int64_t at = got.empty() ? 0 : got.rbegin()->first; while (at > 0 && got.count(at - 1)) at--;
        for (auto& q : got) if (q.first < at) g->freeChunk(q.second); else g->blocks.push_back(q.second);
        g->base = (uint64_t)at; g->wpos = (at + g->blocks.size()) * B; return g->blocks.empty() ? nullptr : g;
    }
    bool fileIo(HANDLE fh, bool write, uint64_t pos, uint8_t* b, uint32_t n) {
        while (n) {
            uint64_t ph = pos % cap; uint32_t chunk = (uint32_t)std::min<uint64_t>(n, cap - ph);
            OVERLAPPED o{}; o.Offset = (DWORD)ph; o.OffsetHigh = (DWORD)(ph >> 32);
            DWORD done = 0;
            BOOL ok = write ? WriteFile(fh, b, chunk, &done, &o) : ReadFile(fh, b, chunk, &done, &o);
            if (!ok || done != chunk) return false;
            b += chunk; n -= chunk; pos += chunk;
        }
        return true;
    }
    bool append(const void* d, uint32_t n, uint64_t& at) {
        if (!ram) {
            std::lock_guard<std::mutex> l(wm);
            if (n>=cap) return false;
            // Invalidate wrapped bytes BEFORE writing. Packet offsets are published
            // to the queues only after success. Readers need not block capture.
            at=wpos; wpos=at+n; if (jr.p) InterlockedExchange64(&jr.p->wpos, (LONG64)(at + n));
            return fileIo(h,true,at,(uint8_t*)d,n);
        }
        std::vector<uint8_t*> to; uint64_t end;           // the place is taken under the lock, then filled: nobody reads it before
        {                                                  // append has returned and the packet is in its queue
            std::unique_lock<std::mutex> l(m);
            for (;;) {
                at = wpos; end = at + n;
                if (blocks.empty()) base = at / B;
                while ((base + blocks.size()) * B < end && !pool.empty()) { uint8_t* c = pool.back(); pool.pop_back(); place(c); }
                if ((base + blocks.size()) * B >= end) break;
                int k; l.unlock(); uint8_t* c = newChunk(k); l.lock();   // (prepare() is behind: rare)
                if (!c) { trimLocked(); return false; }
                spare(c, k);
            }
            for (uint64_t b = at / B; b * B < end; b++) to.push_back(blocks[(size_t)(b - base)]);
            wpos = end; copying++;
        }
        { Copy c{*this}; const uint8_t* src = (const uint8_t*)d;
          for (uint64_t p = at; p < end;) { const uint64_t o = p % B, k = std::min<uint64_t>(end - p, B - o); memcpy(to[(size_t)(p / B - at / B)] + o, src, (size_t)k); src += k; p += k; } }
        std::lock_guard<std::mutex> l(m); trimLocked(); return true;
    }
    bool read(uint64_t off, uint32_t n, void* dst) {
        if (!ram) {
            const uint64_t end=wpos;
            return off<=end && n<=end-off && end-off<=cap &&
                   fileIo(rh,false,off,(uint8_t*)dst,n) && valid(off);
        }
        std::vector<const uint8_t*> from;
        { std::lock_guard<std::mutex> l(m);
          if (off < base * B || off > wpos || n > wpos - off) return false;
          for (uint64_t b = off / B; b * B < off + n; b++) from.push_back(blocks[(size_t)(b - base)]);
          copying++; }
        Copy c{*this}; uint8_t* out = (uint8_t*)dst;
        for (uint64_t p = off, end = off + n; p < end;) { const uint64_t o = p % B, k = std::min<uint64_t>(end - p, B - o); memcpy(out, from[(size_t)(p / B - off / B)] + o, (size_t)k); out += k; p += k; }
        return true;
    }
    bool has(uint64_t off, uint32_t n) { if (ram) { std::lock_guard<std::mutex> l(m); return off >= base * B && off <= wpos && n <= wpos - off; } return off + n <= wpos && wpos - off <= cap; }
    bool valid(uint64_t off) { if (ram) { std::lock_guard<std::mutex> l(m); return off >= base * B; } return wpos <= off + cap; }
};
// keeps buffered data alive while a save reads it
struct RingPin { std::shared_ptr<DiskRing> r; int id = 0; RingPin(std::shared_ptr<DiskRing> rr) : r(std::move(rr)) { if (r) id = r->pin(); } ~RingPin() { if (r) r->unpin(id); } };

// Default-device change notifications, so "Default output / microphone" tracks follow whatever Windows switches to.
static std::atomic<unsigned> g_defGen[2];   // [eRender, eCapture]
struct DevNotify final : IMMNotificationClient {
    LONG rc = 1;
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&rc); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&rc); if (!r) delete this; return (ULONG)r; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** pp) override {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMMNotificationClient)) { *pp = this; AddRef(); return S_OK; }
        *pp = nullptr; return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow f, ERole r, LPCWSTR) override { if (r == eConsole && (f == eRender || f == eCapture)) g_defGen[f]++; return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
};


struct AudioTrack {
    std::wstring spec, name;
    std::mutex m;
    std::deque<std::shared_ptr<APkt>> q;
    int rate = 48000, ch = 2;   // locked once the device first opens (or default 48k stereo silence)
    std::atomic<int> liveRate{0}, liveCh{0};   // current device format (0 = not connected)
    std::atomic<int> realRate{0};              // measured delivery rate when it differs from what the device reports
    bool loopback = false;
    bool mono = false;                         // recorded as mono: both channels get the same mix
    std::atomic<int> gain{100}, level{0};
    int ringId = 0;                            // this track's floor in the replay buffer
    std::thread th;
};

static bool g_capFlip = false;                                        // this session uses the other capture method (the chosen one kept failing)
#include "preview48.h"
#include "nvout48.h"
#include "ovshader48.h"
struct Recorder {
    Settings s;
    std::atomic<bool> run{false};
    std::wstring err;
    // d3d
    CP<IDXGIAdapter1> adapter; CP<IDXGIOutput1> output;
    CP<ID3D11Device> dev; CP<ID3D11DeviceContext> ctx;
    CP<IDXGIOutputDuplication> dup;
    CP<ID3D11VideoDevice> vdev; CP<ID3D11VideoContext> vctx;
    CP<ID3D11VideoProcessorEnumerator> vpe; CP<ID3D11VideoProcessor> vp;
    static const int NP = 64;                      // encoder input pool: the most slots (poolFor: how many are used)
    int poolFor(int least) const;
    CP<ID3D11Texture2D> bgra, nv12[NP];                // (AYUV when fmt444: full-colour 4:4:4)
    bool fmt444 = false, asked444 = false; int pvW = 0, pvH = 0; CP<ID3D11Texture2D> pvNv; CP<ID3D11VideoProcessorOutputView> pvOV;   // 4:4:4: the screen view's own NV12 copy
    ID3D11Texture2D* previewScaled();
    // Every conversion of the captured picture goes through here: the video processor scales it into its place, then the bars
    // round it (a source of another shape than the output) are painted black by us. The driver's own background colour isn't
    // enough: it is given as Y'CbCr black, and once the screen view has used the same processor for an RGB picture some drivers
    // read it as RGB - (16, 127, 127), teal bars, in the clips too.
    void convert(ID3D11VideoProcessorOutputView* out, ID3D11Texture2D* tex, int w, int h, const RECT& pic, bool rgb = false);
    std::map<ID3D11Texture2D*, std::pair<CP<ID3D11RenderTargetView>, CP<ID3D11RenderTargetView>>> barRTV; CP<ID3D11DeviceContext1> ctx1;
    // 1.48: the screen view as finished pixels: BGRA at exactly the view's size, made by the GPU's video processor and read
    // back a frame later (never waited for) - the app copies it onto its window like any picture: no swap chain of its own
    bool previewBgra(int64_t at, bool& work); std::shared_ptr<PvWork> pvw; bool pvAlone = true; PvGate pvGate; int64_t pvDueLast = 0; void pvDrop(); static const int PVN = 6; CP<ID3D11Texture2D> pvBg, pvSt2[PVN]; CP<ID3D11VideoProcessorOutputView> pvBgOV;
    std::atomic<int> pvSt[PVN] = {}; int64_t pvStT[PVN] = {};           // each copy: 0 free, 1 being made, 2 being sent, 3 sent
    int pvBW = 0, pvBH = 0; int64_t pvVer = -1, pvSentAt = 0; bool pvBgraBad = false;
    CP<ID3D11VideoProcessorInputView> inV; CP<ID3D11VideoProcessorOutputView> outV[NP];
    int npool = 1, bframes = 0; int64_t nSent = 0, nGot = 0, nReady = 0, ver = 0, slotVer[NP] = {};
    std::shared_ptr<DiskRing> ring;
    int srcW = 0, srcH = 0, encW = 0, encH = 0; DXGI_FORMAT srcFmt = DXGI_FORMAT_UNKNOWN;
    double refreshHz = 0; std::atomic<int> liveFps{-1};       // monitor refresh, measured new desktop frames per second
    // nvenc
    HMODULE nvdll = nullptr; NV_ENCODE_API_FUNCTION_LIST nv{}; void* enc = nullptr;
    NV_ENC_REGISTERED_PTR reg[NP] = {}; NV_ENC_OUTPUT_PTR bs[NP] = {}; NV_ENC_INPUT_PTR mapped[NP] = {};
    HANDLE ev[NP] = {}, evEnd = nullptr; bool nvAsync = true; NvOut nvo;   // each slot's "done" event; nvo collects the finished frames
    static std::map<std::wstring, int> fitLevel; std::wstring fitKey; EncFit fit{1, 2, false};   // how far down encFits this size and rate had to go (until Clipper closes)
    bool pickFit(bool nvenc, bool lighter);
    std::vector<uint8_t> hvcc;                     // the video track's CodecPrivate: hvcC (HEVC) or avcC (H.264)
    bool avc = false;                              // recording H.264
    // buffers
    std::mutex vm; std::deque<std::shared_ptr<VPkt>> vq;
    std::vector<std::unique_ptr<AudioTrack>> tracks;
    int64_t t0 = 0, t0hns = 0;
    std::thread vth;

    // cursor overlay (pointer data comes free with each Desktop Duplication frame)
    bool curOn = false;
    CP<ID3D11VertexShader> cvs; CP<ID3D11PixelShader> cps, cpsDown, cpsFlip; bool turnOver(ID3D11ShaderResourceView* from); CP<ID3D11SamplerState> csm; CP<ID3D11Buffer> cbDown; CP<ID3D11RenderTargetView> pvBgRTV; CP<ID3D11ShaderResourceView> bgraSRV;
    CP<ID3D11BlendState> cbAlpha, cbInvert, cbPremul; CP<ID3D11PixelShader> cpsOv; CP<ID3D11RasterizerState> crs;
    CP<ID3D11RenderTargetView> bgraRTV;
    CP<ID3D11ShaderResourceView> curSRV, invSRV; int curW = 0, curH = 0;
    CP<ID3D11Texture2D> patch; int patchW = 0, patchH = 0; bool patchValid = false; D3D11_BOX patchBox{};
    // ptr: is one showing (pointer.h); ptrIn: it's painted into the picture as it is now; ptrGen: the last picture of what was captured before (no pointer of what comes now on that)
    PtrSeen ptr; bool ptrIn = false, curBlank = false; uint64_t ptrGen = ~0ull; POINT ptrPos{}; std::vector<uint8_t> shapeBuf;
    void ptrForget(bool asks);
    // Desktop Duplication only reports the pointer when Windows composes a frame (can be ~60/s while e.g. Discord is
    // sharing), so on its own the cursor moves in steps. We read the live position every captured frame instead and
    // use DXGI's report only to confirm the mapping (output origin + hot spot) while the mouse is at rest.
    POINT outOrg{}, curHot{}, dxPos{}, lastLive{}; bool liveOk = false, liveCal = false, dxSeen = false; int64_t lastMoveT = 0;
    // software pointer: Windows paints the pointer into the desktop image itself and Desktop Duplication reports none (seen with
    // custom cursor themes such as WacOS's Mac cursor, pointer trails, Magnifier...). Clipper then takes the pointer's image from
    // GetCursorInfo and finds where Windows painted it in each new desktop image (a small readback around the live position,
    // matched against that image), so the clip gets the same exact cursor data as with a normal pointer.
    int64_t softSince = 0, softCheckT = 0; bool swMode = false; HCURSOR swCur = nullptr; int swId = 0;
    struct SwTpl { int id = 0, w = 0, h = 0; POINT hot{}; std::vector<uint32_t> col; std::vector<int> pts; };   // colour, sampled solid points
    std::shared_ptr<SwTpl> swT, swLast;                                 // the pointer as it is now (a readback keeps the one it was taken with); the last one found
    struct SwRd { CP<ID3D11Texture2D> st; int64_t n = -1; int ox = 0, oy = 0, w = 0, h = 0; bool busy = false, l = false, t = false, rr = false, b = false; std::shared_ptr<SwTpl> tp; };
    static const int SWN = 16, SWR = 160, SWMAX = 256;                    // readbacks in flight, search reach (px), largest pointer (WacOS's shake-to-find grows it 6x)
    SwRd swr[SWN]; int swHead = 0; POINT swPainted{}, swPrev{}; bool swVis = false, swHad = false; int64_t swMiss = 0, swTick = 0; uint64_t swHash = 0;
    void swShape(HCURSOR hc);
    bool wpShape(HCURSOR hc); HCURSOR wpCur = nullptr, wpBad = nullptr; uint64_t wpHash = 0; int64_t wpAt = 0;   // 1.48: Graphics Capture's pointer
    // 1.48: overlays drawn into the frames on the GPU before they're encoded (like OBS): the app's live layers, read from
    // its shared memory (ovPoll). Clips, recordings and the screen view have them as they happen - nothing is drawn in later.
    struct OvLayer { uint32_t id = 0, seq = ~0u; int tw = 0, th = 0; double X = 0, Y = 0, W = 0; CP<ID3D11Texture2D> tex; CP<ID3D11ShaderResourceView> srv;
                     CP<ID3D11Texture2D> patch; int pw = 0, ph = 0; D3D11_BOX box{}; uint64_t patchGen = ~0ull; bool drawn = false; };
    std::vector<OvLayer> ov; CP<ID3D11SamplerState> ovSm; bool shadersOk = false; uint64_t frameGen = 0;
    HANDLE ovMap = nullptr; const uint8_t* ovBase = nullptr; size_t ovSize = 0; std::wstring ovName; uint32_t ovGen = ~0u;
    bool ovPoll(); void ovDraw(); void ovClose();
    void swRequest(int64_t frame);
    void swCollect(bool wait);
    // exact cursor positions/images per encoded frame, saved into clips for frame blending
    struct CurSample { int64_t n; int x, y, shape, vis; int64_t rx, ry; int lx, ly; int64_t t = 0; int sx = 0, sy = 0, geo = 0; float kx = 1, ky = 1; };   // lx ly: live pointer (shape top-left); t: when (QPC); sx sy: the pointer on screen then; geo: which of geos; kx ky: the picture's pixels per screen pixel
    std::vector<PtrGeo> geos;                                           // every picture captured so far: its size and its place in the recorded one
    // how far the pointer's data has been written down: a recording's file and the kept buffer get it in pieces as it comes (pointer.h), a clip at once
    struct PtrMark { int64_t n = INT64_MIN, pathT = INT64_MIN; PtrAnchor an{}; bool has = false; std::set<int> had; };   // (had: the images written already, where every piece stays)
    void ptrTake(PtrMark& st, int64_t from, int64_t to, bool all, bool again, std::vector<CursorData>& out);
    PtrMark ptrKept; int ptrDue = 0; void keepPtr();
    std::mutex cm; std::map<int, CursorData::Shape> curShapes; int curShapeId = 0, shapeSeq = 0; std::deque<CurSample> curQ;
    int dstX = 0, dstY = 0, dstW = 0, dstH = 0;
    // Windows Graphics Capture (s.capMethod 1): the capture, an update already taken that belongs to a later frame
    wgc::MonitorCapture wg; bool useWgc = false; CP<wgc::Frame> wPend; int64_t wPendK = -1;
    bool initCursor();
    void buildCursor(const DXGI_OUTDUPL_POINTER_SHAPE_INFO& si, const uint8_t* b); int keepShape(CursorData::Shape&& sh);
    void drawCursor();

    // AMD / Intel (or NVENC unavailable): the GPU maker's hardware encoder through Windows (gpu_mf.h); hvcc then comes from its
    // first keyframe (guarded by vm). encName: what encodes, for the status line
    std::unique_ptr<gmf::MfVideoEncoder> mfe; UINT gpuVendor = 0; std::wstring gpuName, encName;
    // why a buffer can be empty: counted in the capture loop, shown when a save finds nothing (see diag())
    std::atomic<ULONGLONG> lastPacket{0};
    WPARAM generation=0;
    std::atomic<int64_t> stored{0};
    std::vector<std::pair<int64_t, std::wstring>> srcNotes;            // how what's captured changed while it ran: from which frame on (dgM)
    std::atomic<int64_t> dgFrames{0}, dgSent{0}, dgMerged{0}; std::atomic<int> dgLoop{0}, mergedPerS{0}; std::mutex dgM; std::wstring dgErr;
    std::wstring diag();
    bool initMf();
    void releaseNvenc(); HANDLE makeEvent(); void dropEvent(HANDLE& h);
    void storePkt(const uint8_t* d, size_t n, int64_t idx, bool key, int64_t keep);
    void mfDrain(std::vector<uint8_t>& tmp, int64_t keep, bool flushAll);
    bool start(const Settings& st);
    void stop();
    bool initNvenc();
    bool ensureSrc(const D3D11_TEXTURE2D_DESC& d);
    HRESULT openDup(); CP<IDXGIOutput1> dupOut; bool findOutput(const wchar_t* name, HMONITOR mon, CP<IDXGIOutput1>& o);   // dupOut: the screen Desktop Duplication reads
    void videoLoop();
    void drain(std::vector<uint8_t>& tmp, int64_t keep, int64_t upTo);
    void audioLoop(AudioTrack* t);
    bool snapshot(MkvJob& j, std::shared_ptr<DiskRing>& rg,int seconds,int64_t anchor=-1);
    int64_t newestIdx() { std::lock_guard<std::mutex> l(vm); return vq.empty() ? -1 : vq.back()->idx; }   // (the watchdog)
    // the screen view (app's Home, g_capView): ~30 times a second the encoder's NV12 picture is copied to a CPU-readable texture
    // (two in turn: the one read was copied a frame earlier and is long done, so nothing waits), shrunk on the CPU and put in
    // shared memory slot 2. Nothing at all happens while the view isn't shown.
    CP<ID3D11Texture2D> pvStage[2]; bool pvPend[2] = {false, false}; int pvIdx = 0; int64_t pvLast = 0; std::vector<uint8_t> pvY, pvUV;
    void capPreview(ID3D11Texture2D* src);
};
static std::mutex g_ovM; static std::wstring g_ovName; static std::atomic<uint32_t> g_ovNameGen{0};   // (op ovmap)
static std::atomic<bool> g_ovOk{false};                                // overlays are being drawn into the frames
static void engWriteOvReady48(bool ok);
static Recorder g_rec;
static std::vector<int> g_audioGains;

HRESULT Recorder::openDup() {
    dup.reset();
    IDXGIOutput1* o = dupOut ? dupOut.p : output.p; return o ? o->DuplicateOutput(dev, &dup) : DXGI_ERROR_NOT_FOUND;
}
// a screen of this graphics card, by its name or its handle, as Windows has it now (after a change of the screens the outputs known before are the old ones)
bool Recorder::findOutput(const wchar_t* name, HMONITOR mon, CP<IDXGIOutput1>& o) {
    DXGI_ADAPTER_DESC1 mine{}; if (!adapter || FAILED(adapter->GetDesc1(&mine))) return false;
    CP<IDXGIFactory1> f; if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f))) return false;
    for (UINT i = 0;; i++) {
        CP<IDXGIAdapter1> a; if (f->EnumAdapters1(i, &a) != S_OK) return false;
        DXGI_ADAPTER_DESC1 d{}; if (FAILED(a->GetDesc1(&d)) || memcmp(&d.AdapterLuid, &mine.AdapterLuid, sizeof(LUID))) continue;
        for (UINT k = 0;; k++) {
            CP<IDXGIOutput> x; if (a->EnumOutputs(k, &x) != S_OK) return false;
            DXGI_OUTPUT_DESC od{}; if (FAILED(x->GetDesc(&od)) || !od.AttachedToDesktop || !(mon ? od.Monitor == mon : !wcscmp(od.DeviceName, name))) continue;
            o.reset(); return SUCCEEDED(x->QueryInterface(__uuidof(IDXGIOutput1), (void**)&o));
        }
    }
}

bool Recorder::start(const Settings& st) {
    s = st; err.clear(); asked444 = g_yuv444;
    auto mons = listMonitors();
    if (mons.empty()) { err = L"No monitors found."; return false; }
    const MonItem& m = mons[std::min<size_t>(std::max(0, s.monitor), mons.size() - 1)];
    CP<IDXGIFactory1> f; CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f);
    if (!f || f->EnumAdapters1(m.adapter, &adapter) != S_OK) { err = L"Adapter not found."; return false; }
    { DXGI_ADAPTER_DESC1 ad{}; adapter->GetDesc1(&ad); gpuVendor = ad.VendorId; gpuName = ad.Description; }
    { CP<IDXGIOutput> o; adapter->EnumOutputs(m.output, &o); if (!o || FAILED(o->QueryInterface(__uuidof(IDXGIOutput1), (void**)&output))) { err = L"Output not found."; return false; } }
    D3D_FEATURE_LEVEL fl[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    const UINT dflags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS;
    HRESULT hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, dflags, fl, 2, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (hr == E_INVALIDARG) hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, dflags, fl + 1, 1, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (FAILED(hr)) { err = fmt(L"D3D11 device failed (0x%08X).", (unsigned)hr); return false; }
    if (FAILED(dev->QueryInterface(__uuidof(ID3D11VideoDevice), (void**)&vdev)) || FAILED(ctx->QueryInterface(__uuidof(ID3D11VideoContext), (void**)&vctx))) { err = L"D3D11 video processor unavailable."; return false; }
    // Ask for the GPU first: a game using the whole GPU delays DWM's desktop updates and our copies of them (fewer new desktop
    // images reach the recording). Clipper's own GPU work is a copy and the encoder, tiny next to a game.
    { CP<IDXGIDevice> xd; if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&xd))) xd->SetGPUThreadPriority(gameFront() ? 7 : 0); }
    setGpuPriority(!g_blendRunning);
    if (HMODULE dwm = LoadLibraryW(L"dwmapi.dll")) {                   // DWM's composition thread scheduled by MMCSS while Clipper runs
        typedef HRESULT(WINAPI * EM)(BOOL);
        if (auto em = (EM)(void*)GetProcAddress(dwm, "DwmEnableMMCSS")) em(TRUE);
    }
    DXGI_OUTDUPL_DESC dd{};
    if (s.capMethod == 1) {                                           // Graphics Capture: the screen's mode from Windows (Desktop Duplication isn't even opened: it can be taken by another app)
        DXGI_OUTPUT_DESC od{}; output->GetDesc(&od); MONITORINFOEXW mi{}; mi.cbSize = sizeof mi; DEVMODEW dm{}; dm.dmSize = sizeof dm;
        if (GetMonitorInfoW(od.Monitor, &mi) && EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmPelsWidth && dm.dmPelsHeight) {
            dd.ModeDesc.Width = dm.dmPelsWidth; dd.ModeDesc.Height = dm.dmPelsHeight; dd.ModeDesc.RefreshRate = {dm.dmDisplayFrequency, 1}; dd.Rotation = od.Rotation;
        }
    }
    if (!dd.ModeDesc.Width || (dd.Rotation != DXGI_MODE_ROTATION_IDENTITY && dd.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED)) {
        if (FAILED(openDup())) { err = L"Desktop Duplication failed (is another app using it, or is this a hybrid-GPU laptop?)."; return false; }
        dup->GetDesc(&dd);
    }
    srcW = dd.ModeDesc.Width; srcH = dd.ModeDesc.Height;
    { DXGI_OUTPUT_DESC od{}; output->GetDesc(&od); outOrg = {od.DesktopCoordinates.left, od.DesktopCoordinates.top};
      liveOk = (od.Rotation == DXGI_MODE_ROTATION_IDENTITY || od.Rotation == DXGI_MODE_ROTATION_UNSPECIFIED) && dd.Rotation != DXGI_MODE_ROTATION_ROTATE90 && dd.Rotation != DXGI_MODE_ROTATION_ROTATE270;
      liveCal = false; dxSeen = false; lastMoveT = 0; }
    refreshHz = dd.ModeDesc.RefreshRate.Denominator ? (double)dd.ModeDesc.RefreshRate.Numerator / dd.ModeDesc.RefreshRate.Denominator : 0;
    useWgc = s.capMethod == 1 && liveOk;                               // (started on the capture thread; Desktop Duplication was only for the screen's mode)
    if (useWgc) dup.reset();
    liveFps = -1;
    encW = s.outW > 0 ? s.outW : srcW; encH = s.outH > 0 ? s.outH : srcH;
    encW &= ~1; encH &= ~1;
    {   // 1.48: the most the codec's top level allows at this size (HEVC / H.264 level 6.2) - 1000 fps fits up to 1440p
        const int64_t lumaLim = 4278190080LL / std::max<int64_t>(1, (int64_t)encW * encH), mbLim = 16711680LL / std::max<int64_t>(1, (int64_t)((encW + 15) / 16) * ((encH + 15) / 16));
        const int lim = (int)std::max<int64_t>(30, s.h264 ? mbLim : lumaLim);
        if (s.fps > lim) { postStatus(fmt(L"%d fps is more than the encoder allows at %dx%d - recording at %d fps.", s.fps, encW, encH, lim)); s.fps = lim; }
    }
    mfe.reset(); encName.clear(); avc = s.h264;
    if (gmf::vendorOf(gpuVendor) == gmf::V_NVIDIA) {                 // NVIDIA: NVENC as always
        nvAsync = !g_nvSync;
        bool nvOk = initNvenc();
        if (!nvOk && nvAsync) { releaseNvenc(); nvAsync = false; nvOk = initNvenc(); }   // (a driver that won't signal its frames: collected the plain way)
        if (nvOk) encName = fmt444 ? L"NVENC 4:4:4" : L"NVENC";
        else { std::wstring nvErr = err; releaseNvenc();              // e.g. a driver too old for NVENC 12: Windows' encoder for this GPU instead
               if (!initMf()) { err = nvErr; return false; } }
    } else if (!initMf()) return false;                               // AMD / Intel
    {
        ring = std::make_shared<DiskRing>();
        uint64_t bps = (uint64_t)s.mbps * 125000ull + (uint64_t)s.tracks.size() * 800000ull; // video max + audio (up to 7.1)
        uint64_t cap = std::max<uint64_t>(32ull << 20, bps * (uint64_t)(s.clipSec + 6));   // RAM mode: only a ceiling, actual use follows the real bitrate
        if (ring->jr.create((uint64_t)((s.fps + 22 * (double)s.tracks.size()) * (s.clipSec + 10) * 1.3))) {   // (22: a track's blocks a second)
            keep::Head& k = *ring->jr.p; k.w = encW; k.h = encH; k.fps = s.fps; k.avc = avc; k.mbps = s.mbps; k.cq = s.cq; k.tracks = (uint32_t)std::min<size_t>(s.tracks.size(), keep::kTracks); }
        bool ok = s.diskBuf ? ring->open(cap) : ring->openMem(cap);
        if (!ok && !s.diskBuf) ok = ring->open(cap);   // not enough RAM for one block: temp file instead
        if (!ok) ring.reset();                          // last resort: per-packet heap memory
        if (ring) ring->setFloor(0, 0);                 // video queue
    }
    nSent = nGot = nReady = ver = 0; for (auto& v : slotVer) v = -1;
    ++generation; lastPacket=0;
    stored = 0; dgFrames = 0; dgSent = 0; { std::lock_guard<std::mutex> l(dgM); dgErr.clear(); srcNotes.clear(); }
    shadersOk = initCursor(); curOn = s.cursor && shadersOk; ptrForget(false); ptrGen = ~0ull; ptrKept = PtrMark(); ptrDue = 0;
    if (shadersOk) { D3D11_SAMPLER_DESC sd{}; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX;
                     ovSm.reset(); if (FAILED(dev->CreateSamplerState(&sd, &ovSm))) ovSm.reset(); }

    t0 = qpc(); t0hns = (int64_t)((double)t0 * 1e7 / (double)g_freq); if (ring && ring->jr.p) ring->jr.p->t0 = t0;
    run = true;
    for (auto& sp : s.tracks) {
        auto t = std::make_unique<AudioTrack>(); t->spec = sp; t->ringId = 1 + (int)tracks.size();
        if(tracks.size()<g_audioGains.size()) t->gain=g_audioGains[tracks.size()];
        t->mono = tracks.size() < s.trackMono.size() && s.trackMono[tracks.size()];
        if (ring) ring->setFloor(t->ringId, 0);            // registered before it writes anything
        AudioTrack* raw = t.get();
        tracks.push_back(std::move(t));
        raw->th = std::thread([this, raw] { audioLoop(raw); });
    }
    vth = std::thread([this] { videoLoop(); });
    return true;
}

void Recorder::stop() {
    run = false;
    if (vth.joinable()) vth.join();
    wPend.reset(); wg.stop(); useWgc = false;
    ovClose(); ovName.clear(); ovSm.reset(); if (g_ovOk.exchange(false)) engWriteOvReady48(false);   // (the app draws them in its view again)
    for (auto& t : tracks) if (t->th.joinable()) t->th.join();
    tracks.clear();
    mfe.reset();                                                       // Windows' encoder (before the device goes)
    if (enc) {
        for (int i = 0; i < NP; i++) {
            if (mapped[i]) nv.nvEncUnmapInputResource(enc, mapped[i]);
            if (reg[i]) nv.nvEncUnregisterResource(enc, reg[i]);
            if (bs[i]) nv.nvEncDestroyBitstreamBuffer(enc, bs[i]);
            mapped[i] = nullptr; reg[i] = nullptr; bs[i] = nullptr;
            dropEvent(ev[i]);
        }
        dropEvent(evEnd);
        nv.nvEncDestroyEncoder(enc);
    }
    enc = nullptr; ring.reset();
    { std::lock_guard<std::mutex> l(vm); vq.clear(); }
    inV.reset(); vp.reset(); vpe.reset(); bgra.reset();
    barRTV.clear(); ctx1.reset(); for (int i = 0; i < NP; i++) { outV[i].reset(); nv12[i].reset(); }
    pvOV.reset(); pvNv.reset(); pvDrop();
    bgraRTV.reset(); bgraSRV.reset(); patch.reset(); curSRV.reset(); invSRV.reset(); cvs.reset(); cps.reset(); cpsDown.reset(); cpsFlip.reset(); cbDown.reset(); pvBgRTV.reset(); csm.reset(); cbAlpha.reset(); cbInvert.reset(); cbPremul.reset(); cpsOv.reset(); crs.reset();
    curOn = false; ptrIn = false; patchValid = false; patchW = patchH = curW = curH = 0;
    swMode = swVis = swHad = false; for (auto& r : swr) { r.st.reset(); r.tp.reset(); r.busy = false; } swT.reset(); swLast.reset(); swCur = nullptr; swId = 0; swHash = 0;   // (nothing of the software pointer's outlives the device and the images it was found with)
    { std::lock_guard<std::mutex> l(cm); curQ.clear(); curShapes.clear(); curShapeId = 0; geos.clear(); }
    dup.reset(); dupOut.reset(); vctx.reset(); vdev.reset(); ctx.reset(); dev.reset(); output.reset(); adapter.reset();
    srcFmt = DXGI_FORMAT_UNKNOWN;
}

void Recorder::releaseNvenc() {
    if (enc) {
        for (int i = 0; i < NP; i++) {
            if (mapped[i]) nv.nvEncUnmapInputResource(enc, mapped[i]);
            if (reg[i]) nv.nvEncUnregisterResource(enc, reg[i]);
            if (bs[i]) nv.nvEncDestroyBitstreamBuffer(enc, bs[i]);
            mapped[i] = nullptr; reg[i] = nullptr; bs[i] = nullptr;
            dropEvent(ev[i]);
        }
        dropEvent(evEnd);
        nv.nvEncDestroyEncoder(enc);
    }
    enc = nullptr;
    barRTV.clear(); for (int i = 0; i < NP; i++) nv12[i].reset();
    hvcc.clear(); bframes = 0; npool = 1;
}
bool Recorder::initMf() {
    { CP<ID3D10Multithread> mt; if (SUCCEEDED(dev->QueryInterface(__uuidof(ID3D10Multithread), (void**)&mt))) mt->SetMultithreadProtected(TRUE); }   // the encoder works from its own threads
    // AMD's encoder keeps ~8 frames in flight: with a pool of 8 every 8th frame found its texture still in use and was dropped
    // (a clip from an RX 5600M at 3440x1440 / 144 fps lost exactly 1 frame in 8). 20 leaves room for any encoder's pipeline.
    bframes = 0; npool = poolFor(20);
    pickFit(false, false);
    for (int i = 0; i < npool; i++) {
        D3D11_TEXTURE2D_DESC td{}; td.Width = encW; td.Height = encH; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_NV12;
        td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
        nv12[i].reset();
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &nv12[i]))) { err = L"NV12 texture creation failed."; return false; }
    }
    mfe.reset(new gmf::MfVideoEncoder());
    // CBR as set; "constant quality" as a capped VBR (70% of the cap on average): a pure quality mode can ignore the cap, and the
    // replay buffer is sized from it
    if (!mfe->init(dev, gpuVendor, !avc, encW, encH, s.fps, s.rc == 1 ? 1 : 2, s.mbps, s.mbps * 0.7, s.cq, fit.preset, 2 * s.fps)) {
        err = mfe->err + L" (" + gpuName + L")"; mfe.reset(); return false;
    }
    { std::lock_guard<std::mutex> l(vm); hvcc.clear(); }              // from the first keyframe
    encName = mfe->name.empty() ? std::wstring(gmf::vendorName(gmf::vendorOf(gpuVendor))) + L" hardware encoder" : mfe->name;
    return true;
}
// one encoded frame (length-prefixed NALs) into the replay buffer
void Recorder::storePkt(const uint8_t* d, size_t n, int64_t idx, bool key, int64_t keep) {
    auto p = std::make_shared<VPkt>(); p->idx = idx; p->key = key;
    uint64_t off = 0;
    if (ring && ring->append(d, (uint32_t)n, off)) { p->size = (uint32_t)n; p->off = off; ring->jr.packet(key ? 1 : 0, idx, off, (uint32_t)n); }
    else p->d.assign(d, d + n);
    std::unique_lock<std::mutex> l(vm);
    if (key && ring && ring->jr.p && !ring->jr.p->cfgLen && !hvcc.empty() && hvcc.size() <= sizeof ring->jr.p->cfg) { memcpy(ring->jr.p->cfg, hvcc.data(), hvcc.size()); ring->jr.p->cfgLen = (uint32_t)hvcc.size(); }
    vq.push_back(std::move(p)); ++stored; lastPacket=GetTickCount64(); keep::frameIn();
    int64_t newest = vq.back()->idx;
    while (!vq.empty() && (vq.front()->idx < newest - keep || (vq.front()->d.empty() && ring && !ring->valid(vq.front()->off)))) vq.pop_front();
    if (ring) for (auto& v : vq) if (v->d.empty()) { ring->setFloor(0, v->off); break; }
    l.unlock(); if (curOn && ring && ring->jr.p && ++ptrDue >= std::max(4, s.fps / 4)) { ptrDue = 0; keepPtr(); }
    if (ring && nvo.on()) ring->prepare();                              // (on the collector's thread: capture isn't held up)
}
// the pointer's data for the last moment into the kept buffer, beside the frames it's about: what's found after a crash has it too
void Recorder::keepPtr() {
    std::vector<CursorData> ps; ptrTake(ptrKept, INT64_MIN, INT64_MAX, false, true, ps);
    for (auto& p : ps) { const std::vector<uint8_t> b = p.serialize(); uint64_t off = 0; if (ring->append(b.data(), (uint32_t)b.size(), off)) ring->jr.packet(keep::kPointer, p.samples.front().frame, off, (uint32_t)b.size()); }
}
// The pointer's data for the captured frames [from, to) after st, a piece for every picture captured. all: up to the newest frame; again: with
// the images of an earlier piece too (one that may not be there any more).
void Recorder::ptrTake(PtrMark& st, int64_t from, int64_t to, bool all, bool again, std::vector<CursorData>& out) {
    // copied out first: capture takes this lock for every frame, and working through a minute of positions held it up
    std::vector<CurSample> cq; std::map<int, CursorData::Shape> shapes; std::vector<PtrGeo> gs;
    {   std::lock_guard<std::mutex> l(cm);
        if (st.n != INT64_MIN) from = std::max(from, st.n + 1); if (swMode && !all && !curQ.empty()) to = std::min(to, curQ.back().n - SWN);   // (where Windows painted it is found a few frames later)
        const auto lo = std::partition_point(curQ.begin(), curQ.end(), [&](const CurSample& c) { return c.n < from; });
        cq.assign(lo, std::partition_point(lo, curQ.end(), [&](const CurSample& c) { return c.n < to; })); gs = geos;
        int was = -1; for (auto& c : cq) if (c.vis && c.shape != was) { was = c.shape; if (!again && !st.had.insert(was).second) continue; if (auto it = curShapes.find(was); it != curShapes.end()) shapes.emplace(was, it->second); }
    }
    for (size_t i = 0, j; i < cq.size(); i = j) {
        for (j = i + 1; j < cq.size() && cq[j].geo == cq[i].geo;) j++;
        st.n = cq[j - 1].n; if (cq[i].geo < 0 || cq[i].geo >= (int)gs.size()) continue;
        const PtrGeo& g = gs[(size_t)cq[i].geo]; CursorData cd; cd.srcW = g.sw; cd.srcH = g.sh; cd.dstX = g.dx; cd.dstY = g.dy; cd.dstW = g.dw; cd.dstH = g.dh; cd.encW = encW; cd.encH = encH; cd.hasRaw = g_rawSeen.load(); cd.hasLive = true;
        std::vector<PtrAnchor> an; an.reserve(j - i + 1); if (st.has && st.an.geo == cq[i].geo) an.push_back(st.an);
        std::set<int> ids; const CurSample* last = nullptr;
        for (size_t k = i; k < j; k++) {
            const CurSample& c = cq[k]; an.push_back({c.n, c.t, c.lx, c.ly, c.sx, c.sy, c.geo, c.kx, c.ky, c.vis != 0}); if (c.vis) ids.insert(c.shape);
            // (nothing changed since the last one: not written - a frame without its own has the one before's)
            if (last && k + 1 < j && c.x == last->x && c.y == last->y && c.shape == last->shape && c.vis == last->vis && c.rx == last->rx && c.ry == last->ry && c.lx == last->lx && c.ly == last->ly) continue;
            cd.samples.push_back({c.n, c.x, c.y, c.shape, c.vis, c.rx, c.ry, c.lx, c.ly}); last = &c;
        }
        ptrPath(an, st.pathT, cd.path, st.pathT); st.an = an.back(); st.has = true;
        for (int id : ids) if (auto it = shapes.find(id); it != shapes.end()) { cd.shapes.push_back(it->second); if (!again) shapes.erase(it); }
        out.push_back(std::move(cd));
    }
}
void Recorder::mfDrain(std::vector<uint8_t>& tmp, int64_t keep, bool flushAll) {
    std::vector<gmf::EncPkt> got;
    if (flushAll) mfe->flush(got); else mfe->poll(got);
    for (auto& p : got) {
        if (p.key) { std::lock_guard<std::mutex> l(vm);               // CodecPrivate: from the stream header + this keyframe (until one has an SPS)
            if (hvcc.empty()) { std::vector<uint8_t> src = mfe->seqHeader; src.insert(src.end(), p.data.begin(), p.data.end()); hvcc = avc ? mp4_avcc(src.data(), src.size()) : mkv_build_hvcc(src.data(), src.size()); } }
        mkv_annexb_to_len(p.data.data(), p.data.size(), tmp);
        if (!tmp.empty()) storePkt(tmp.data(), tmp.size(), p.idx, p.key, keep);
        nGot++;
    }
}
HANDLE Recorder::makeEvent() {
    HANDLE h = CreateEventW(nullptr, FALSE, FALSE, nullptr); if (!h) return nullptr;
    NV_ENC_EVENT_PARAMS p{}; p.version = NV_ENC_EVENT_PARAMS_VER; p.completionEvent = h;
    if (nv.nvEncRegisterAsyncEvent(enc, &p) != NV_ENC_SUCCESS) { CloseHandle(h); return nullptr; }
    return h;
}
void Recorder::dropEvent(HANDLE& h) {
    if (!h) return;
    NV_ENC_EVENT_PARAMS p{}; p.version = NV_ENC_EVENT_PARAMS_VER; p.completionEvent = h;
    nv.nvEncUnregisterAsyncEvent(enc, &p); CloseHandle(h); h = nullptr;
}
// The encoder's slots: about 70 ms of frames, so one held up that long (a game filling the GPU) costs none, within 256 MB of
// video memory. 60 fps needs few; 360 fps gets 26 or so.
int Recorder::poolFor(int least) const {
    const int64_t one = std::max<int64_t>(1, (int64_t)encW * encH * (fmt444 ? 4 : 3) / (fmt444 ? 1 : 2));
    const int byTime = s.fps / 14 + 3, byMem = (int)std::min<int64_t>(NP, (256ll << 20) / one);
    return std::min(NP, std::max(least, std::min(byTime, byMem)));
}
std::map<std::wstring, int> Recorder::fitLevel;
// what to ask the encoder for at this size, rate and preset. lighter: it couldn't keep up, one step down from now on (false: none left)
bool Recorder::pickFit(bool nvenc, bool lighter) {
    static std::mutex fm; std::lock_guard<std::mutex> l(fm);
    fitKey = fmt(L"%u %dx%d %d %d %d %d", gpuVendor, encW, encH, s.fps, s.preset, avc ? 1 : 0, g_yuv444 ? 1 : 0);
    const auto fits = encFits(std::min(7, std::max(1, s.preset)), nvenc); int& lv = fitLevel[fitKey];
    if (lighter) { if (lv + 1 >= (int)fits.size()) return false; lv++; }
    else fit = fits[std::min<size_t>((size_t)lv, fits.size() - 1)];
    return true;
}
bool Recorder::initNvenc() {
    if (!nvdll) nvdll = LoadLibraryW(L"nvEncodeAPI64.dll");
    if (!nvdll) { err = L"NVENC not found (nvEncodeAPI64.dll). NVIDIA driver required."; return false; }
    typedef NVENCSTATUS(NVENCAPI * PMax)(uint32_t*);
    typedef NVENCSTATUS(NVENCAPI * PCreate)(NV_ENCODE_API_FUNCTION_LIST*);
    auto getMax = (PMax)(void*)GetProcAddress(nvdll, "NvEncodeAPIGetMaxSupportedVersion");
    auto create = (PCreate)(void*)GetProcAddress(nvdll, "NvEncodeAPICreateInstance");
    uint32_t mv = 0;
    if (!getMax || !create || getMax(&mv) != NV_ENC_SUCCESS) { err = L"NVENC load failed."; return false; }
    if (((NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION) > mv) { err = L"NVIDIA driver too old for NVENC 12.0 (need 522+)."; return false; }
    nv = {}; nv.version = NV_ENCODE_API_FUNCTION_LIST_VER;
    if (create(&nv) != NV_ENC_SUCCESS) { err = L"NvEncodeAPICreateInstance failed."; return false; }
    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS op{}; op.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    op.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX; op.device = dev; op.apiVersion = NVENCAPI_VERSION;
    NVENCSTATUS r = nv.nvEncOpenEncodeSessionEx(&op, &enc);
    if (r != NV_ENC_SUCCESS) { enc = nullptr; err = fmt(L"NVENC session failed (%d). Monitor must be driven by the NVIDIA GPU.", (int)r); return false; }
    const GUID presets[7] = {NV_ENC_PRESET_P1_GUID, NV_ENC_PRESET_P2_GUID, NV_ENC_PRESET_P3_GUID, NV_ENC_PRESET_P4_GUID, NV_ENC_PRESET_P5_GUID, NV_ENC_PRESET_P6_GUID, NV_ENC_PRESET_P7_GUID};
    pickFit(true, false);
    GUID pg = presets[fit.preset - 1]; const NV_ENC_TUNING_INFO tune = fit.lowLatency ? NV_ENC_TUNING_INFO_LOW_LATENCY : NV_ENC_TUNING_INFO_HIGH_QUALITY;
    NV_ENC_PRESET_CONFIG pc{}; pc.version = NV_ENC_PRESET_CONFIG_VER; pc.presetCfg.version = NV_ENC_CONFIG_VER;
    const GUID codec = avc ? NV_ENC_CODEC_H264_GUID : NV_ENC_CODEC_HEVC_GUID;
    if (nv.nvEncGetEncodePresetConfigEx(enc, codec, pg, tune, &pc) != NV_ENC_SUCCESS) { err = avc ? L"H.264 not supported by this GPU's NVENC." : L"HEVC not supported by this GPU's NVENC."; return false; }
    NV_ENC_CONFIG cfg = pc.presetCfg;
    cfg.version = NV_ENC_CONFIG_VER;
    cfg.profileGUID = avc ? NV_ENC_H264_PROFILE_HIGH_GUID : NV_ENC_HEVC_PROFILE_MAIN_GUID;
    auto caps = [&](NV_ENC_CAPS c) { NV_ENC_CAPS_PARAM cp{}; cp.version = NV_ENC_CAPS_PARAM_VER; cp.capsToQuery = c; int v = 0;
                                     if (nv.nvEncGetEncodeCaps(enc, codec, &cp, &v) != NV_ENC_SUCCESS) v = 0; return v; };
    // 1.48 4:4:4: only when NVENC encodes it and the video processor can write AYUV (else 4:2:0 as always)
    fmt444 = false;
    if (g_yuv444 && caps(NV_ENC_CAPS_SUPPORT_YUV444_ENCODE)) {
        UINT fs = 0;
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC pcd{}; pcd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        pcd.InputFrameRate = {(UINT)s.fps, 1}; pcd.InputWidth = encW; pcd.InputHeight = encH;
        pcd.OutputFrameRate = {(UINT)s.fps, 1}; pcd.OutputWidth = encW; pcd.OutputHeight = encH; pcd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
        CP<ID3D11VideoProcessorEnumerator> probe; UINT vf = 0;
        if (SUCCEEDED(dev->CheckFormatSupport(DXGI_FORMAT_AYUV, &fs)) && (fs & D3D11_FORMAT_SUPPORT_RENDER_TARGET) && vdev &&
            SUCCEEDED(vdev->CreateVideoProcessorEnumerator(&pcd, &probe)) && SUCCEEDED(probe->CheckVideoProcessorFormat(DXGI_FORMAT_AYUV, &vf)) &&
            (vf & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT))
            fmt444 = true;
    }
    if (fmt444) cfg.profileGUID = avc ? NV_ENC_H264_PROFILE_HIGH_444_GUID : NV_ENC_HEVC_PROFILE_FREXT_GUID;
    bframes = std::min(fit.maxB, std::max(0, caps(NV_ENC_CAPS_NUM_MAX_BFRAMES)));   // HEVC B-frames: RTX 20 series and newer
    npool = poolFor(std::min(24, bframes + 1 + std::max(4, s.fps / 25)));
    cfg.gopLength = 2 * s.fps; cfg.frameIntervalP = bframes + 1;           // 2 s closed GOP
    uint32_t br = (uint32_t)s.mbps * 1000000u;
    if (s.rc == 1) {                                  // CBR: always spends the full bitrate
        cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
        cfg.rcParams.averageBitRate = br; cfg.rcParams.maxBitRate = br;
    } else {                                          // constant quality, capped at the bitrate: bits only where needed
        cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR;
        cfg.rcParams.averageBitRate = 0; cfg.rcParams.maxBitRate = br;
        cfg.rcParams.targetQuality = (uint8_t)s.cq; cfg.rcParams.targetQualityLSB = 0;
    }
    cfg.rcParams.vbvBufferSize = br; cfg.rcParams.vbvInitialDelay = br;
    cfg.rcParams.multiPass = NV_ENC_MULTI_PASS_DISABLED;
    cfg.rcParams.enableLookahead = 0; cfg.rcParams.enableAQ = 0; cfg.rcParams.enableTemporalAQ = 0;
    if (avc) {
        auto& a = cfg.encodeCodecConfig.h264Config;
        a.useBFramesAsRef = (bframes && (caps(NV_ENC_CAPS_SUPPORT_BFRAME_REF_MODE) & 2)) ? NV_ENC_BFRAME_REF_MODE_MIDDLE : NV_ENC_BFRAME_REF_MODE_DISABLED;
        a.level = NV_ENC_LEVEL_H264_62;                // never let an auto-picked level cap the bitrate / frame rate
        a.idrPeriod = cfg.gopLength; a.repeatSPSPPS = 1; a.chromaFormatIDC = fmt444 ? 3 : 1; a.outputAUD = 0;
        auto& vu = a.h264VUIParameters;
        vu.videoSignalTypePresentFlag = 1; vu.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED; vu.videoFullRangeFlag = 0;
        vu.colourDescriptionPresentFlag = 1; vu.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
        vu.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709; vu.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
    }
    auto& h = cfg.encodeCodecConfig.hevcConfig;
    if (!avc) {
    h.useBFramesAsRef = (bframes && (caps(NV_ENC_CAPS_SUPPORT_BFRAME_REF_MODE) & 2)) ? NV_ENC_BFRAME_REF_MODE_MIDDLE : NV_ENC_BFRAME_REF_MODE_DISABLED;
    h.level = NV_ENC_LEVEL_HEVC_62; h.tier = NV_ENC_TIER_HEVC_HIGH;   // never let an auto-picked level cap the bitrate
    h.idrPeriod = cfg.gopLength; h.repeatSPSPPS = 1; h.chromaFormatIDC = fmt444 ? 3 : 1; h.pixelBitDepthMinus8 = 0; h.outputAUD = 0;
    auto& vui = h.hevcVUIParameters;
    vui.videoSignalTypePresentFlag = 1; vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED; vui.videoFullRangeFlag = 0;
    vui.colourDescriptionPresentFlag = 1; vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
    vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709; vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
    }
    if (nvAsync && !caps(NV_ENC_CAPS_ASYNC_ENCODE_SUPPORT)) nvAsync = false;
    NV_ENC_INITIALIZE_PARAMS ip{}; ip.version = NV_ENC_INITIALIZE_PARAMS_VER;
    ip.encodeGUID = codec; ip.presetGUID = pg; ip.tuningInfo = tune;
    ip.encodeWidth = encW; ip.encodeHeight = encH; ip.darWidth = encW; ip.darHeight = encH;
    ip.maxEncodeWidth = encW; ip.maxEncodeHeight = encH;
    ip.frameRateNum = s.fps; ip.frameRateDen = 1; ip.enablePTD = 1; ip.enableEncodeAsync = nvAsync ? 1 : 0; ip.encodeConfig = &cfg;
    r = nv.nvEncInitializeEncoder(enc, &ip);
    if (r != NV_ENC_SUCCESS) { err = fmt(L"NVENC init failed (%d). Try a lower resolution/fps/bitrate.", (int)r); return false; }
    for (int i = 0; i < npool; i++) {
        D3D11_TEXTURE2D_DESC td{}; td.Width = encW; td.Height = encH; td.MipLevels = 1; td.ArraySize = 1; td.Format = fmt444 ? DXGI_FORMAT_AYUV : DXGI_FORMAT_NV12;
        td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &nv12[i]))) { err = L"NV12 texture creation failed."; return false; }
        NV_ENC_REGISTER_RESOURCE rr{}; rr.version = NV_ENC_REGISTER_RESOURCE_VER;
        rr.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX; rr.width = encW; rr.height = encH;
        rr.resourceToRegister = nv12[i]; rr.bufferFormat = fmt444 ? NV_ENC_BUFFER_FORMAT_AYUV : NV_ENC_BUFFER_FORMAT_NV12; rr.bufferUsage = NV_ENC_INPUT_IMAGE;
        if (nv.nvEncRegisterResource(enc, &rr) != NV_ENC_SUCCESS) { err = L"NVENC register texture failed."; return false; }
        reg[i] = rr.registeredResource;
        NV_ENC_CREATE_BITSTREAM_BUFFER cb{}; cb.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
        if (nv.nvEncCreateBitstreamBuffer(enc, &cb) != NV_ENC_SUCCESS) { err = L"NVENC bitstream buffer failed."; return false; }
        bs[i] = cb.bitstreamBuffer;
        if (nvAsync && !(ev[i] = makeEvent())) { err = L"NVENC event failed."; return false; }
    }
    if (nvAsync && !(evEnd = makeEvent())) { err = L"NVENC event failed."; return false; }
    uint8_t buf[2048]; uint32_t sz = 0;
    NV_ENC_SEQUENCE_PARAM_PAYLOAD sp{}; sp.version = NV_ENC_SEQUENCE_PARAM_PAYLOAD_VER;
    sp.inBufferSize = sizeof buf; sp.spsppsBuffer = buf; sp.outSPSPPSPayloadSize = &sz;
    if (nv.nvEncGetSequenceParams(enc, &sp) != NV_ENC_SUCCESS) { err = L"NVENC sequence params failed."; return false; }
    hvcc = avc ? mp4_avcc(buf, sz) : mkv_build_hvcc(buf, sz, fmt444 ? 3 : 1);
    return true;
}
// 4:4:4: the encoder's pictures are AYUV, so the screen view gets its own NV12 copy (GPU), only while it's shown
// 1.48: the screen view on the GPU, nothing copied: the picture is drawn into a texture the app opens itself
// (a shared handle in the slot's header, fmt 1). No read-back, no upload - the capture never waits on it. False when
// the app hasn't asked for it or this GPU can't (then the copied picture as before).
// The picture read back for the screen view goes to the app's memory on a thread of its own: at a high recording rate a big
// view's copy took longer than a whole frame, on the thread that captures.
struct PvSend {
    std::mutex m; std::condition_variable cv; bool up = false;
    struct Job { const uint8_t* px; int pitch, w, h; int64_t t; std::atomic<int>* st; }; std::deque<Job> q;
    void add(const Job& j) {
        std::lock_guard<std::mutex> l(m);
        if (!up) { up = true; std::thread([this] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);   // (a millisecond or two a picture: waiting for its turn on a busy CPU was longer)
            for (;;) {
                Job j; { std::unique_lock<std::mutex> l(m); cv.wait(l, [&] { return !q.empty(); }); j = q.front(); q.pop_front(); }
                engPublishView(j.px, j.pitch, j.w, j.h, j.t); j.st->store(3);
            } }).detach(); }
        q.push_back(j); cv.notify_one();
    }
};
static PvSend& pvSend() { static PvSend* p = new PvSend; return *p; }   // (never destroyed: its thread outlives everything)
void Recorder::pvDrop() {                                             // the view's textures go (a picture being sent first: a millisecond or two)
    for (int i = 0; i < PVN; i++) {
        while (pvSt[i].load() == 2) Sleep(0);
        if (pvSt[i].load() == 3 && ctx && pvSt2[i]) ctx->Unmap(pvSt2[i], 0);
        pvSt[i] = 0; pvSt2[i].reset();
    }
    pvBgOV.reset(); pvBgRTV.reset(); pvBg.reset(); pvBW = pvBH = 0; pvVer = -1;
    if (pvw) { pvw->quit = true; SetEvent(pvw->ev); pvw.reset(); }     // (its thread ends by itself)
}
// at: the time of the frame that's in bgra. work: something was given to the GPU (it goes out with the frame's own work)
bool Recorder::previewBgra(int64_t at, bool& work) {
    if (g_pvReset.exchange(false)) { if (pvBg) pvDrop(); pvVer = -1; pvLast = 0; pvBgraBad = false; }
    if (!g_capView.load(std::memory_order_relaxed)) { if (pvBg || pvw) pvDrop(); pvAlone = true; return false; }
    const int64_t now = qpc();
    const auto due = [&] {                                              // is this frame one that's shown?
        if (pvVer < 0) return true;
        if (pvVer == ver && now - pvSentAt < g_freq / 2) return false;   // (nothing changed: no picture to make; one twice a second says it's alive)
        if ((int64_t)g_pvMhz.load(std::memory_order_relaxed) >= (int64_t)s.fps * 985) return true;
        const int d = viewDue(at, pvDueLast, pvPeriod(), g_freq / std::max(1, s.fps));
        return d > 0 || (d < 0 && pvGate.take(at, pvPeriod()));
    };
    if (pvAlone && bgra) {                                               // on its own thread and device: one GPU copy here, nothing else
        if (pvw && pvw->stuck()) { pvDrop(); pvAlone = false; fprintf(stderr, "screen view: this graphics card can't share the picture - copied by the recorder\n"); fflush(stderr); }
        else if (!pvw && !(pvw = PvWork::make(dev, adapter, bgra))) pvAlone = false;
        if (pvw) {
            if (pvw->ready.load(std::memory_order_acquire) && due() && pvw->give(ctx, bgra, at)) { pvVer = ver; pvSentAt = now; work = true; }
            return true;
        }
    }
    if (!inV || pvBgraBad) return false;
    // copies made earlier: read once they're done (never waited for), sent by pvSend, then free again
    for (int i = 0; i < PVN; i++) if (pvSt[i].load() == 3) { ctx->Unmap(pvSt2[i], 0); pvSt[i] = 0; }
    for (;;) {                                                          // (oldest first: never an older picture after a newer one)
        int i = -1; for (int k = 0; k < PVN; k++) if (pvSt[k].load() == 1 && (i < 0 || pvStT[k] < pvStT[i])) i = k;
        if (i < 0) break;
        D3D11_MAPPED_SUBRESOURCE m{};
        const HRESULT hr = ctx->Map(pvSt2[i], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) break;
        if (hr != S_OK) { pvSt[i] = 0; continue; }
        pvSt[i] = 2; pvSend().add({(const uint8_t*)m.pData, (int)m.RowPitch, pvBW, pvBH, pvStT[i], &pvSt[i]});
    }
    if (pvBg && !due()) return true;
    const bool shader = cpsDown && cbDown && bgraSRV && ovSm && cvs;   // (the GPU's own filter; the video processor otherwise)
    const int sw = shader ? srcW : encW, sh = shader ? srcH : encH;
    const int mw = std::max(64, g_pvMaxW.load(std::memory_order_relaxed)), mh = std::max(36, g_pvMaxH.load(std::memory_order_relaxed));
    const double k = std::min({shader ? 2.0 : 1.0, (double)mw / sw, (double)mh / sh});   // (a view bigger than the screen too: enlarged here, on the GPU, not by the app)
    const int pw = std::max(2, (int)(sw * k) & ~1), ph = std::max(2, (int)(sh * k) & ~1);
    if (!pvBg || pvBW != pw || pvBH != ph) {
        pvDrop();
        D3D11_TEXTURE2D_DESC td{}; td.Width = pw; td.Height = ph; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
        D3D11_TEXTURE2D_DESC sd = td; sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        bool ok = SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &pvBg));
        for (auto& t : pvSt2) ok = ok && SUCCEEDED(dev->CreateTexture2D(&sd, nullptr, &t));
        if (ok && shader) ok = SUCCEEDED(dev->CreateRenderTargetView(pvBg, nullptr, &pvBgRTV));
        else if (ok) {
            UINT vf = 0; D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov{}; ov.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
            ok = vp && vpe && SUCCEEDED(vpe->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &vf)) && (vf & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) &&
                 SUCCEEDED(vdev->CreateVideoProcessorOutputView(pvBg, vpe, &ov, &pvBgOV));
        }
        if (!ok) { pvDrop(); pvBgraBad = true; return false; }
        pvBW = pw; pvBH = ph;
    }
    int fr = -1; for (int i = 0; i < PVN && fr < 0; i++) if (pvSt[i].load() == 0) fr = i;
    if (fr < 0) return true;                                            // (all still on their way: this one's skipped)
    if (shader) {
        // the desktop as captured (pointer and overlays in it), filtered down by the GPU - the encoder's video processor isn't
        // touched (switching its settings back and forth 60 times a second for the view slowed the encoder's own work)
        const float cb[4] = {1.0f / (4.0f * pw), 1.0f / (4.0f * ph), 0, 0};
        ctx->UpdateSubresource(cbDown, 0, nullptr, cb, 0, 0);
        D3D11_VIEWPORT vpt{0.f, 0.f, (float)pw, (float)ph, 0.f, 1.f};
        ID3D11RenderTargetView* rtv = pvBgRTV; ID3D11SamplerState* smp = ovSm; ID3D11ShaderResourceView* srv = bgraSRV; ID3D11Buffer* cbp = cbDown;
        ctx->IASetInputLayout(nullptr); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx->VSSetShader(cvs, nullptr, 0); ctx->PSSetShader(cpsDown, nullptr, 0); ctx->PSSetSamplers(0, 1, &smp); ctx->PSSetConstantBuffers(0, 1, &cbp);
        ctx->RSSetState(crs); ctx->RSSetViewports(1, &vpt); ctx->OMSetRenderTargets(1, &rtv, nullptr); ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        ctx->PSSetShaderResources(0, 1, &srv);
        ctx->Draw(4, 0);
        ID3D11ShaderResourceView* nullSrv = nullptr; ctx->PSSetShaderResources(0, 1, &nullSrv);
        ID3D11RenderTargetView* nullRtv = nullptr; ctx->OMSetRenderTargets(1, &nullRtv, nullptr);
    } else {
        int dx, dy, dw, dh;
        { std::lock_guard<std::mutex> l(cm); dx = dstX; dy = dstY; dw = dstW; dh = dstH; }
        RECT d{(LONG)((int64_t)dx * pw / encW), (LONG)((int64_t)dy * ph / encH), (LONG)((int64_t)(dx + dw) * pw / encW), (LONG)((int64_t)(dy + dh) * ph / encH)}, f{0, 0, pw, ph};
        vctx->VideoProcessorSetStreamDestRect(vp, 0, TRUE, &d); vctx->VideoProcessorSetOutputTargetRect(vp, TRUE, &f);
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE rgb{}, ycc{}; rgb.RGB_Range = 0;
        ycc.YCbCr_Matrix = 1; ycc.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        vctx->VideoProcessorSetOutputColorSpace(vp, &rgb);
        convert(pvBgOV, pvBg, pw, ph, d, true);
        vctx->VideoProcessorSetOutputColorSpace(vp, &ycc);
        RECT d0{dx, dy, dx + dw, dy + dh}, f0{0, 0, encW, encH};
        vctx->VideoProcessorSetStreamDestRect(vp, 0, TRUE, &d0); vctx->VideoProcessorSetOutputTargetRect(vp, TRUE, &f0);
    }
    ctx->CopyResource(pvSt2[fr], pvBg);
    work = true;                                                         // (on its way now: it waited for the next change of the screen otherwise)
    pvSt[fr] = 1; pvStT[fr] = at; pvVer = ver; pvSentAt = now;
    return true;
}
void Recorder::convert(ID3D11VideoProcessorOutputView* out, ID3D11Texture2D* tex, int w, int h, const RECT& pic, bool rgb) {
    D3D11_VIDEO_COLOR bg{};
    if (rgb) { bg.RGBA.A = 1.f; vctx->VideoProcessorSetOutputBackgroundColor(vp, FALSE, &bg); }
    D3D11_VIDEO_PROCESSOR_STREAM st{}; st.Enable = TRUE; st.pInputSurface = inV;
    vctx->VideoProcessorBlt(vp, out, 0, 1, &st);
    if (rgb) { bg = {}; bg.YCbCr.Y = 16.f / 255.f; bg.YCbCr.Cb = bg.YCbCr.Cr = 0.5f; bg.YCbCr.A = 1.f; vctx->VideoProcessorSetOutputBackgroundColor(vp, TRUE, &bg); }
    if (pic.left <= 0 && pic.top <= 0 && pic.right >= w && pic.bottom >= h) return;   // the picture fills the frame
    if (!ctx1 && FAILED(ctx->QueryInterface(__uuidof(ID3D11DeviceContext1), (void**)&ctx1))) return;
    D3D11_TEXTURE2D_DESC td{}; tex->GetDesc(&td); const bool nv = td.Format == DXGI_FORMAT_NV12;
    if (barRTV.size() > 16) barRTV.clear();
    auto& v = barRTV[tex];
    if (!v.first) {
        D3D11_RENDER_TARGET_VIEW_DESC rd{}; rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        rd.Format = nv ? DXGI_FORMAT_R8_UNORM : td.Format == DXGI_FORMAT_AYUV ? DXGI_FORMAT_R8G8B8A8_UNORM : td.Format;
        if (FAILED(dev->CreateRenderTargetView(tex, &rd, &v.first))) { barRTV.erase(tex); return; }
        if (nv) { rd.Format = DXGI_FORMAT_R8G8_UNORM; if (FAILED(dev->CreateRenderTargetView(tex, &rd, &v.second))) { barRTV.erase(tex); return; } }
    }
    const D3D11_RECT bars[4] = {{0, 0, pic.left, h}, {pic.right, 0, w, h}, {pic.left, 0, pic.right, pic.top}, {pic.left, pic.bottom, pic.right, h}};
    D3D11_RECT full[4], half[4]; UINT n = 0;
    for (auto& b : bars) if (b.right > b.left && b.bottom > b.top) { full[n] = b; half[n] = {(b.left + 1) / 2, (b.top + 1) / 2, b.right / 2, b.bottom / 2}; n++; }
    // black: video range Y 16, U and V 128 (in a 4:4:4 AYUV texture red is V, green U, blue Y)
    const float y[4] = {16.f / 255.f, 0, 0, 1}, uv[4] = {128.f / 255.f, 128.f / 255.f, 0, 1}, ay[4] = {128.f / 255.f, 128.f / 255.f, 16.f / 255.f, 1}, k[4] = {0, 0, 0, 1};
    ctx1->ClearView(v.first, nv ? y : td.Format == DXGI_FORMAT_AYUV ? ay : k, full, n);
    if (nv) { UINT m = 0; D3D11_RECT q[4]; for (UINT i = 0; i < n; i++) if (half[i].right > half[i].left && half[i].bottom > half[i].top) q[m++] = half[i]; if (m) ctx1->ClearView(v.second, uv, q, m); }
}
// 1.48: the screen view's picture, made on the GPU at the size the app shows it (its width, from pvhz) - the copy read
// back and sent to the app is then a fraction of the recording's frame. 4:4:4 needs its own NV12 copy at any size.
// Null when the encoder's own NV12 picture serves (no view, or already small enough).
ID3D11Texture2D* Recorder::previewScaled() {
    if (!g_capView.load(std::memory_order_relaxed) || !vp || !vpe || !inV) return nullptr;
    const int maxW = std::max(320, g_pvMaxW.load(std::memory_order_relaxed));
    int pw = encW, ph = encH;
    if (encW > maxW) { pw = maxW & ~1; ph = std::max(2, (int)((int64_t)encH * pw / encW) & ~1); }
    if (pw == encW && !fmt444) return nullptr;
    {   // only when a picture is due (capPreview's own pace): never a blit for each of 360 frames a second
        const int hz = std::max(1, std::min(g_pvHz.load(std::memory_order_relaxed) > 0 ? g_pvHz.load(std::memory_order_relaxed) : 30, std::max(1, s.fps)));
        if (pvNv && qpc() - pvLast < g_freq / hz - g_freq / 4000) return pvNv;
    }
    if (!pvNv || pvW != pw || pvH != ph) {
        pvOV.reset(); pvNv.reset();
        D3D11_TEXTURE2D_DESC td{}; td.Width = pw; td.Height = ph; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_NV12;
        td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov{}; ov.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &pvNv)) || FAILED(vdev->CreateVideoProcessorOutputView(pvNv, vpe, &ov, &pvOV))) { pvNv.reset(); pvOV.reset(); return nullptr; }
        pvW = pw; pvH = ph;
    }
    int dx, dy, dw, dh;
    { std::lock_guard<std::mutex> l(cm); dx = dstX; dy = dstY; dw = dstW; dh = dstH; }
    const bool scaled = pw != encW || ph != encH;
    if (scaled) {   // (the encoder's place in the frame, scaled; put back after)
        RECT d{(LONG)((int64_t)dx * pw / encW), (LONG)((int64_t)dy * ph / encH), (LONG)((int64_t)(dx + dw) * pw / encW), (LONG)((int64_t)(dy + dh) * ph / encH)}, f{0, 0, pw, ph};
        vctx->VideoProcessorSetStreamDestRect(vp, 0, TRUE, &d); vctx->VideoProcessorSetOutputTargetRect(vp, TRUE, &f);
    }
    convert(pvOV, pvNv, pw, ph, RECT{(LONG)((int64_t)dx * pw / encW), (LONG)((int64_t)dy * ph / encH), (LONG)((int64_t)(dx + dw) * pw / encW), (LONG)((int64_t)(dy + dh) * ph / encH)});
    if (scaled) {
        RECT d{dx, dy, dx + dw, dy + dh}, f{0, 0, encW, encH};
        vctx->VideoProcessorSetStreamDestRect(vp, 0, TRUE, &d); vctx->VideoProcessorSetOutputTargetRect(vp, TRUE, &f);
    }
    return pvNv;
}

// (Re)build the source copy texture + video processor when the desktop format/size changes.
bool Recorder::ensureSrc(const D3D11_TEXTURE2D_DESC& d) {
    if (bgra && (int)d.Width == srcW && (int)d.Height == srcH && d.Format == srcFmt) return true;
    barRTV.clear(); inV.reset(); for (auto& o : outV) o.reset(); pvOV.reset(); pvNv.reset(); pvDrop(); vp.reset(); vpe.reset(); bgra.reset(); bgraRTV.reset(); bgraSRV.reset(); pvBgRTV.reset(); patch.reset(); patchW = patchH = 0; patchValid = false;
    srcW = d.Width; srcH = d.Height; srcFmt = d.Format;
    pvBgraBad = false; pvLast = 0;                       // 1.48: a new source (game / screen): the view tries again
    D3D11_TEXTURE2D_DESC td{}; td.Width = srcW; td.Height = srcH; td.MipLevels = 1; td.ArraySize = 1; td.Format = srcFmt;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &bgra))) return false;
    if (shadersOk && FAILED(dev->CreateRenderTargetView(bgra, nullptr, &bgraRTV))) { curOn = false; bgraRTV.reset(); }
    if (shadersOk && FAILED(dev->CreateShaderResourceView(bgra, nullptr, &bgraSRV))) bgraSRV.reset();   // (the screen view's filter reads it)
    for (auto& l : ov) { l.patch.reset(); l.pw = l.ph = 0; l.drawn = false; }   // (a new source: the overlays are drawn on it afresh)
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate = {(UINT)s.fps, 1}; cd.InputWidth = srcW; cd.InputHeight = srcH;
    cd.OutputFrameRate = {(UINT)s.fps, 1}; cd.OutputWidth = encW; cd.OutputHeight = encH;
    cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
    if (FAILED(vdev->CreateVideoProcessorEnumerator(&cd, &vpe)) || FAILED(vdev->CreateVideoProcessor(vpe, 0, &vp))) return false;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv{}; iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov{}; ov.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (FAILED(vdev->CreateVideoProcessorInputView(bgra, vpe, &iv, &inV))) return false;
    for (int i = 0; i < npool; i++) if (FAILED(vdev->CreateVideoProcessorOutputView(nv12[i], vpe, &ov, &outV[i]))) return false;
    ver++;
    // keep aspect ratio, letterbox if needed
    double sc = std::min((double)encW / srcW, (double)encH / srcH);
    int dw = std::min(encW, ((int)(srcW * sc + 0.5)) & ~1), dh = std::min(encH, ((int)(srcH * sc + 0.5)) & ~1);
    RECT src{0, 0, srcW, srcH}, dst{(encW - dw) / 2, (encH - dh) / 2, (encW - dw) / 2 + dw, (encH - dh) / 2 + dh}, full{0, 0, encW, encH};
    { std::lock_guard<std::mutex> l(cm); dstX = dst.left; dstY = dst.top; dstW = dw; dstH = dh; const PtrGeo g{srcW, srcH, dstX, dstY, dw, dh}; if (geos.empty() || !(geos.back() == g)) geos.push_back(g); }
    vctx->VideoProcessorSetStreamFrameFormat(vp, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    vctx->VideoProcessorSetStreamAutoProcessingMode(vp, 0, FALSE);
    vctx->VideoProcessorSetStreamSourceRect(vp, 0, TRUE, &src);
    vctx->VideoProcessorSetStreamDestRect(vp, 0, TRUE, &dst);
    vctx->VideoProcessorSetOutputTargetRect(vp, TRUE, &full);
    D3D11_VIDEO_COLOR bg{}; bg.YCbCr.Y = 16.f / 255.f; bg.YCbCr.Cb = 0.5f; bg.YCbCr.Cr = 0.5f; bg.YCbCr.A = 1.f;
    vctx->VideoProcessorSetOutputBackgroundColor(vp, TRUE, &bg);
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE ics{}, ocs{};
    ics.RGB_Range = 0;                                   // full-range RGB in
    ocs.YCbCr_Matrix = 1; ocs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235; // BT.709 limited out
    vctx->VideoProcessorSetStreamColorSpace(vp, 0, &ics);
    vctx->VideoProcessorSetOutputColorSpace(vp, &ocs);
    return true;
}

// One-time setup: two tiny shaders (compiled once at start by the d3dcompiler that ships with Windows).
bool Recorder::initCursor() {
    static const char hlsl[] =
        "struct O{float4 p:SV_Position;float2 t:TEXCOORD;};"
        "O vs(uint i:SV_VertexID){O o;float2 t=float2(i&1,i>>1);o.t=t;o.p=float4(t.x*2-1,1-t.y*2,0,1);return o;}"
        "Texture2D tx;SamplerState sm;"
        "float4 ps(O i):SV_Target{return tx.Sample(sm,i.t);}"
        "float4 pf(O i):SV_Target{return float4(tx.Sample(sm,float2(i.t.x,1-i.t.y)).rgb,1);}"   // (rows turned over: a picture from OpenGL)
        // 1.48: the screen view's downscale - 4x4 bilinear taps over each output pixel's footprint (a box of up to 8x8 source pixels)
        "cbuffer C:register(b0){float2 st;float2 pad;};"
        "float4 pd(O i):SV_Target{float4 c=0;[unroll]for(int y=0;y<4;y++)[unroll]for(int x=0;x<4;x++)c+=tx.Sample(sm,i.t+st*(float2(x,y)-1.5));return float4(c.rgb/16,1);}";   // (1.48: opaque - a game hands over any alpha)
    HMODULE dc = LoadLibraryW(L"d3dcompiler_47.dll");
    if (!dc) return false;
    bool ok = false;
    if (auto compile = (pD3DCompile)(void*)GetProcAddress(dc, "D3DCompile")) {
        CP<ID3DBlob> vb, pb;
        ok = SUCCEEDED(compile(hlsl, sizeof hlsl - 1, nullptr, nullptr, nullptr, "vs", "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vb, nullptr)) &&
             SUCCEEDED(compile(hlsl, sizeof hlsl - 1, nullptr, nullptr, nullptr, "ps", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &pb, nullptr)) &&
             SUCCEEDED(dev->CreateVertexShader(vb->GetBufferPointer(), vb->GetBufferSize(), nullptr, &cvs)) &&
             SUCCEEDED(dev->CreatePixelShader(pb->GetBufferPointer(), pb->GetBufferSize(), nullptr, &cps));
        CP<ID3DBlob> po; cpsOv.reset();
        if (ok && SUCCEEDED(compile(kOvPs, sizeof kOvPs - 1, nullptr, nullptr, nullptr, "ov", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &po, nullptr))) dev->CreatePixelShader(po->GetBufferPointer(), po->GetBufferSize(), nullptr, &cpsOv);
        CP<ID3DBlob> fb; cpsFlip.reset();
        if (ok && SUCCEEDED(compile(hlsl, sizeof hlsl - 1, nullptr, nullptr, nullptr, "pf", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &fb, nullptr))) dev->CreatePixelShader(fb->GetBufferPointer(), fb->GetBufferSize(), nullptr, &cpsFlip);
        CP<ID3DBlob> db;
        if (ok && SUCCEEDED(compile(hlsl, sizeof hlsl - 1, nullptr, nullptr, nullptr, "pd", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &db, nullptr))) {
            cpsDown.reset(); dev->CreatePixelShader(db->GetBufferPointer(), db->GetBufferSize(), nullptr, &cpsDown);
            D3D11_BUFFER_DESC bd{}; bd.ByteWidth = 16; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            cbDown.reset(); if (FAILED(dev->CreateBuffer(&bd, nullptr, &cbDown))) cpsDown.reset();
        }
    }
    FreeLibrary(dc);                                  // compiler no longer needed: unload it
    if (!ok) return false;
    D3D11_SAMPLER_DESC sd{}; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(dev->CreateSamplerState(&sd, &csm))) return false;
    D3D11_BLEND_DESC bd{}; auto& rt = bd.RenderTarget[0];
    rt.BlendEnable = TRUE; rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D11_BLEND_ZERO; rt.DestBlendAlpha = D3D11_BLEND_ONE; rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    rt.SrcBlend = D3D11_BLEND_SRC_ALPHA; rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;          // normal alpha
    if (FAILED(dev->CreateBlendState(&bd, &cbAlpha))) return false;
    rt.SrcBlend = D3D11_BLEND_ONE; cbPremul.reset(); dev->CreateBlendState(&bd, &cbPremul);     // colour already multiplied by its alpha (overlays)
    rt.SrcBlend = D3D11_BLEND_INV_DEST_COLOR; rt.DestBlend = D3D11_BLEND_INV_SRC_COLOR;     // XOR/invert (I-beam etc.)
    if (FAILED(dev->CreateBlendState(&bd, &cbInvert))) return false;
    D3D11_RASTERIZER_DESC rd{}; rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
    return SUCCEEDED(dev->CreateRasterizerState(&rd, &crs));
}

// a picture whose rows run bottom-up into bgra, the right way round (one draw, as cheap as the copy it stands for)
bool Recorder::turnOver(ID3D11ShaderResourceView* from) {
    if (!cpsFlip || !cvs || !bgraRTV || !csm || !crs) return false;
    D3D11_VIEWPORT v{0, 0, (float)srcW, (float)srcH, 0, 1}; const float bf[4] = {}; ID3D11ShaderResourceView* none = nullptr;
    ctx->OMSetRenderTargets(1, &bgraRTV.p, nullptr); ctx->OMSetBlendState(nullptr, bf, 0xffffffff); ctx->RSSetState(crs); ctx->RSSetViewports(1, &v);
    ctx->IASetInputLayout(nullptr); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP); ctx->VSSetShader(cvs, nullptr, 0); ctx->PSSetShader(cpsFlip, nullptr, 0);
    ctx->PSSetShaderResources(0, 1, &from); ctx->PSSetSamplers(0, 1, &csm.p); ctx->Draw(4, 0); ctx->PSSetShaderResources(0, 1, &none);
    ID3D11RenderTargetView* nort = nullptr; ctx->OMSetRenderTargets(1, &nort, nullptr);
    return true;
}
// Runs only when the cursor *shape* changes. Converts any DD shape type into an alpha image + optional invert mask.
void Recorder::buildCursor(const DXGI_OUTDUPL_POINTER_SHAPE_INFO& si, const uint8_t* b) {
    curSRV.reset(); invSRV.reset(); curW = curH = 0; curBlank = false;
    curHot = {(LONG)si.HotSpot.x, (LONG)si.HotSpot.y};
    int w = (int)si.Width, h = (int)(si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME ? si.Height / 2 : si.Height);
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024) return;
    std::vector<uint32_t> col((size_t)w * h, 0), inv((size_t)w * h, 0);
    bool hasInv = false;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t& c = col[(size_t)y * w + x]; uint32_t& v = inv[(size_t)y * w + x];
            if (si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) {
                c = *(const uint32_t*)(b + (size_t)y * si.Pitch + x * 4);
            } else if (si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
                int bit = 7 - (x & 7);
                int a = (b[(size_t)y * si.Pitch + x / 8] >> bit) & 1, xr = (b[(size_t)(y + h) * si.Pitch + x / 8] >> bit) & 1;
                if (!a) c = xr ? 0xFFFFFFFFu : 0xFF000000u;
                else if (xr) { v = 0xFFFFFFFFu; hasInv = true; }
            } else { // masked color
                uint32_t px = *(const uint32_t*)(b + (size_t)y * si.Pitch + x * 4), rgb = px & 0xFFFFFFu;
                if (!(px >> 24)) c = 0xFF000000u | rgb;
                else if (rgb) { v = 0xFF000000u | rgb; hasInv = true; }
            }
        }
    auto make = [&](const std::vector<uint32_t>& px, CP<ID3D11ShaderResourceView>& srv) {
        D3D11_TEXTURE2D_DESC td{}; td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sd{px.data(), (UINT)w * 4, 0};
        CP<ID3D11Texture2D> t;
        if (SUCCEEDED(dev->CreateTexture2D(&td, &sd, &t))) dev->CreateShaderResourceView(t, nullptr, &srv);
    };
    make(col, curSRV);
    if (hasInv) make(inv, invSRV);
    if (curSRV) {
        curW = w; curH = h;
        CursorData::Shape sh; sh.w = w; sh.h = h;
        sh.bgra.resize((size_t)w * h * 4); memcpy(sh.bgra.data(), col.data(), sh.bgra.size());
        sh.inv.resize((size_t)w * h); for (size_t q = 0; q < sh.inv.size(); q++) sh.inv[q] = inv[q] ? 255 : 0;
        curBlank = ptrBlank(sh);                                // (nothing on it: some games show this instead of hiding the pointer)
        std::lock_guard<std::mutex> l(cm);
        curShapeId = keepShape(std::move(sh));
    }
}
// a pointer's image for the clips: its number (the one it has already, if it's been seen before). Images no buffered frame uses any more go. (with cm)
int Recorder::keepShape(CursorData::Shape&& sh) {
    for (auto& q : curShapes) if (q.second.w == sh.w && q.second.h == sh.h && q.second.bgra == sh.bgra && q.second.inv == sh.inv) return q.first;
    const int id = sh.id = ++shapeSeq; curShapes[id] = std::move(sh); if (curShapes.size() < 64) return id;
    std::set<int> used{id, swId, curShapeId}; int was = -1; for (auto& c : curQ) if (c.shape != was) used.insert(was = c.shape);
    for (auto it = curShapes.begin(); it != curShapes.end();) it = used.count(it->first) ? std::next(it) : curShapes.erase(it);
    return id;
}

// something else is captured from here on (the screen, a game's window, a game's own frames): nothing that was known about the pointer holds for
// it. asks: it comes without one and without a word about it, so Windows is asked at every frame.
void Recorder::ptrForget(bool asks) {
    if (swMode) swCollect(true);                                        // (still about the last one's frames)
    ptr.source(asks); dxSeen = liveCal = false; lastLive = {}; lastMoveT = 0; wpCur = wpBad = nullptr; wpHash = 0;
    softSince = 0; swMode = swVis = swHad = false; swMiss = 0; for (auto& r : swr) { r.busy = false; r.tp.reset(); }
}
// ---- software pointer
// The pointer's image, as Windows has it: colour + alpha (or the AND/XOR masks), the same conversion Desktop Duplication's
// shapes get, registered as a cursor shape for the clip. Matching uses up to 256 of its solid pixels.
// Called with the same handle again too: SetSystemCursor (WacOS's shake-to-find) swaps the image behind the system arrow's handle,
// so the handle alone doesn't say the image changed. Unchanged image (hash): nothing to do.
// 1.48: Windows' pointer image as a Desktop Duplication pointer shape (colour with alpha; otherwise "masked colour": alpha 0
// = the colour, 255 = inverts what's under it), for Graphics Capture without the pointer: drawn by drawCursor like
// Duplication's. False: no usable image. The same image again (hash): nothing rebuilt.
bool Recorder::wpShape(HCURSOR hc) {
    ICONINFO ii{}; if (!GetIconInfo(hc, &ii)) { const HICON mine = CopyIcon((HICON)hc); const bool ok = mine && GetIconInfo(mine, &ii); if (mine) DestroyIcon(mine); if (!ok) return false; }   // (another program's: a copy of it can be read where it can't)
    HDC dc = GetDC(nullptr);
    auto bits = [&](HBITMAP hb, int& w, int& h, std::vector<uint32_t>& px) {
        BITMAP bm{}; if (!hb || !GetObjectW(hb, sizeof bm, &bm)) return false;
        w = bm.bmWidth; h = bm.bmHeight; if (w <= 0 || h <= 0 || w > 1024 || h > 2048) return false;
        BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        px.assign((size_t)w * h, 0); return GetDIBits(dc, hb, 0, (UINT)h, px.data(), &bi, DIB_RGB_COLORS) == h; };
    int cw = 0, ch = 0, mw = 0, mh = 0; std::vector<uint32_t> cpx, mpx;
    const bool hasCol = bits(ii.hbmColor, cw, ch, cpx), hasMask = bits(ii.hbmMask, mw, mh, mpx);
    ReleaseDC(nullptr, dc);
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    DXGI_OUTDUPL_POINTER_SHAPE_INFO si{}; std::vector<uint32_t> px;
    si.HotSpot = {(LONG)ii.xHotspot, (LONG)ii.yHotspot};
    if (hasCol) {
        bool anyA = false; for (uint32_t v : cpx) if (v >> 24) { anyA = true; break; }
        px = cpx; si.Width = cw; si.Height = ch;
        if (anyA) si.Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR;
        else {
            si.Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR;
            for (size_t q = 0; q < px.size(); q++) {
                const bool andBit = hasMask && mw == cw && mh >= ch && (mpx[q] & 0xFFFFFF);
                px[q] = (andBit ? 0xFF000000u : 0u) | (px[q] & 0xFFFFFF);
            }
        }
    } else if (hasMask && mh >= 2) {                                    // monochrome: AND over XOR
        const int w = mw, h = mh / 2; si.Width = w; si.Height = h; si.Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR;
        px.assign((size_t)w * h, 0);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            const bool a = (mpx[(size_t)y * w + x] & 0xFFFFFF) != 0, xr = (mpx[(size_t)(y + h) * w + x] & 0xFFFFFF) != 0;
            px[(size_t)y * w + x] = (a ? 0xFF000000u : 0u) | (xr ? 0xFFFFFFu : 0u);
        }
    } else return false;
    si.Pitch = si.Width * 4;
    uint64_t hv = 1469598103934665603ull; auto mix = [&](uint64_t v) { hv = (hv ^ v) * 1099511628211ull; };
    mix(si.Width); mix(si.Height); mix(si.Type); mix((uint64_t)si.HotSpot.x); mix((uint64_t)si.HotSpot.y); for (uint32_t v : px) mix(v);
    if (hv == wpHash && curSRV) return true;
    buildCursor(si, (const uint8_t*)px.data());
    wpHash = curSRV ? hv : 0;
    return curSRV;
}
void Recorder::swShape(HCURSOR hc) {
    swCur = hc;
    ICONINFO ii{}; if (!GetIconInfo(hc, &ii)) return;
    HDC dc = GetDC(nullptr);
    auto bits = [&](HBITMAP hb, int& w, int& h, std::vector<uint32_t>& px) {
        BITMAP bm{}; if (!hb || !GetObjectW(hb, sizeof bm, &bm)) return false;
        w = bm.bmWidth; h = bm.bmHeight; if (w <= 0 || h <= 0 || w > 1024 || h > 2048) return false;
        BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        px.assign((size_t)w * h, 0); return GetDIBits(dc, hb, 0, (UINT)h, px.data(), &bi, DIB_RGB_COLORS) == h; };
    int cw = 0, ch = 0, mw = 0, mh = 0; std::vector<uint32_t> cpx, mpx;
    const bool hasCol = bits(ii.hbmColor, cw, ch, cpx), hasMask = bits(ii.hbmMask, mw, mh, mpx);
    ReleaseDC(nullptr, dc);
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    int w = 0, h = 0; std::vector<uint32_t> col; std::vector<uint8_t> inv;
    if (hasCol) {
        w = cw; h = ch; col = cpx; inv.assign((size_t)w * h, 0);
        bool anyA = false; for (uint32_t v : col) if (v >> 24) { anyA = true; break; }
        if (!anyA) for (size_t q = 0; q < col.size(); q++) {             // no alpha: the AND mask says what's see-through
            const bool see = hasMask && mw == w && mh >= h && (mpx[q] & 0xFFFFFF);
            col[q] = see ? 0 : (0xFF000000u | (col[q] & 0xFFFFFF));
        }
    } else if (hasMask && mh >= 2) {                                    // monochrome: AND over XOR, both in the mask
        w = mw; h = mh / 2; col.assign((size_t)w * h, 0); inv.assign((size_t)w * h, 0);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            const bool a = (mpx[(size_t)y * w + x] & 0xFFFFFF) != 0, xr = (mpx[(size_t)(y + h) * w + x] & 0xFFFFFF) != 0;
            if (!a) col[(size_t)y * w + x] = xr ? 0xFFFFFFFFu : 0xFF000000u; else if (xr) inv[(size_t)y * w + x] = 255;
        }
    } else return;
    if (w > SWMAX || h > SWMAX) { swId = 0; swT.reset(); swHash = 0; return; }
    uint64_t hv = 1469598103934665603ull; auto mix = [&](uint64_t v) { hv = (hv ^ v) * 1099511628211ull; };
    mix((uint64_t)w); mix((uint64_t)h); mix((uint64_t)ii.xHotspot); mix((uint64_t)ii.yHotspot);
    for (uint32_t v : col) mix(v); for (uint8_t v : inv) mix(v);
    if (swT && hv == swHash) return;                                    // same image
    swId = 0; swT.reset(); swHash = hv;
    std::vector<int> solid; for (int q = 0; q < w * h; q++) if ((col[q] >> 24) >= 240 && !inv[q]) solid.push_back(q);
    if (solid.size() < 12) return;                                       // nothing to recognise it by
    auto t = std::make_shared<SwTpl>();
    const size_t step = std::max<size_t>(1, solid.size() / 256); for (size_t q = 0; q < solid.size(); q += step) t->pts.push_back(solid[q]);
    for (size_t i = 0; i < t->pts.size(); i++) std::swap(t->pts[i], t->pts[(i * 7919 + 13) % t->pts.size()]);   // spread out: a wrong offset fails sooner
    t->w = w; t->h = h; t->hot = {(LONG)ii.xHotspot, (LONG)ii.yHotspot}; t->col = col;
    CursorData::Shape sh; sh.w = w; sh.h = h; sh.bgra.resize((size_t)w * h * 4); memcpy(sh.bgra.data(), col.data(), sh.bgra.size()); sh.inv = inv;
    std::lock_guard<std::mutex> l(cm); t->id = swId = keepShape(std::move(sh)); swT = t;
}
// a new desktop image is in bgra (before Clipper draws anything): copy the area the pointer can be in to a staging texture
void Recorder::swRequest(int64_t frame) {
    if (!swT) return;
    SwRd& r = swr[swHead];
    if (r.busy) swCollect(true);                                        // the oldest must be read before its texture is reused
    if (r.busy) return;
    POINT cp; if (!GetCursorPos(&cp)) return;
    const SwTpl& t = *swT;
    const int cx = cp.x - outOrg.x - t.hot.x, cy = cp.y - outOrg.y - t.hot.y;   // the shape's top-left, live
    const int x0 = std::max(0, cx - SWR), y0 = std::max(0, cy - SWR), x1 = std::min(srcW, cx + t.w + SWR), y1 = std::min(srcH, cy + t.h + SWR);
    if (x1 - x0 < t.w / 2 || y1 - y0 < t.h / 2) return;               // (mostly) off this screen
    if (!r.st) {
        D3D11_TEXTURE2D_DESC td{}; td.Width = SWMAX + 2 * SWR; td.Height = SWMAX + 2 * SWR; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &r.st))) return;
    }
    D3D11_BOX b{(UINT)x0, (UINT)y0, 0, (UINT)x1, (UINT)y1, 1};
    ctx->CopySubresourceRegion(r.st, 0, 0, 0, 0, bgra, 0, &b);
    r.n = frame; r.ox = x0; r.oy = y0; r.w = x1 - x0; r.h = y1 - y0; r.busy = true; r.tp = swT;
    r.l = x0 == 0; r.t = y0 == 0; r.rr = x1 == srcW; r.b = y1 == srcH;  // touches a screen edge: the pointer may stick out past it
    swHead = (swHead + 1) % SWN;
}
// read finished copies, oldest first: find the pointer (smallest colour difference over its solid pixels, every offset in the
// area, with the shape the copy was taken with) and patch the samples from that frame on. At a screen edge the pointer may be
// partly off screen: up to half of its points may fall outside (each counts as a middling difference).
void Recorder::swCollect(bool wait) {
    for (int k = 0; k < SWN; k++) {
        SwRd& r = swr[(swHead + k) % SWN];
        if (!r.busy) continue;
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx->Map(r.st, 0, D3D11_MAP_READ, wait ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) { if (wait) { r.busy = false; r.tp.reset(); continue; } return; }
        const uint8_t* base = (const uint8_t*)m.pData;
        auto search = [&](const SwTpl& t, int& bx, int& by) -> bool {
        const int N = (int)t.pts.size(), thr = N * 3 * 24;              // within ~24 levels per channel on average
        auto cost = [&](int ox, int oy, int lim) {
            int c = 0, out = 0, i = 0;
            for (int q : t.pts) {
                const int x = ox + q % t.w, y = oy + q / t.w; i++;
                if (x < 0 || y < 0 || x >= r.w || y >= r.h) { if (++out * 2 > N) return lim; c += 3 * 20; }
                else { const uint8_t* px = base + (size_t)y * m.RowPitch + (size_t)x * 4; const uint32_t v = t.col[q];
                       c += std::abs(px[0] - (int)(v & 255)) + std::abs(px[1] - (int)((v >> 8) & 255)) + std::abs(px[2] - (int)((v >> 16) & 255)); }
                if (c >= lim || c > i * 3 * 24 + 3 * 48) return lim;     // already worse than a match can be: next offset
            }
            return c; };
        const int oxA = r.l ? -t.w / 2 : 0, oxB = r.rr ? r.w - t.w / 2 : r.w - t.w, oyA = r.t ? -t.h / 2 : 0, oyB = r.b ? r.h - t.h / 2 : r.h - t.h;
        // start at the live position (the middle): with a good first guess most candidates stop after a few pixels; only matches
        // under the threshold matter. Then every 1 px offset (a thin arrow 1 px off already scores badly, so a coarser grid can
        // miss it)
        bx = std::min(std::max(oxA, (r.w - t.w) / 2), oxB); by = std::min(std::max(oyA, (r.h - t.h) / 2), oyB); int best = std::min(cost(bx, by, INT32_MAX), thr);
        if (swHad) {                                                    // and where it was going (the painted pointer lags the live one)
            const int px = std::min(std::max(oxA, (int)(2 * swPainted.x - swPrev.x) - r.ox), oxB), py = std::min(std::max(oyA, (int)(2 * swPainted.y - swPrev.y) - r.oy), oyB);
            const int c = cost(px, py, best); if (c < best) { best = c; bx = px; by = py; }
        }
        for (int oy = oyA; oy <= oyB; oy++) for (int ox = oxA; ox <= oxB; ox++) { int c = cost(ox, oy, best); if (c < best) { best = c; bx = ox; by = oy; } }
            return N > 0 && best < thr; };
        // the image the copy was taken with; if that misses, the pointer's image may have changed right then (a shake, arrow ->
        // hand): the current one, then the last one that matched
        int bx = 0, by = 0; std::shared_ptr<SwTpl> used = r.tp; bool found = search(*r.tp, bx, by);
        if (!found && swT && swT != r.tp && swT->w <= r.w && swT->h <= r.h) { found = search(*swT, bx, by); if (found) used = swT; }
        if (!found && swLast && swLast != r.tp && swLast != swT && swLast->w <= r.w && swLast->h <= r.h) { found = search(*swLast, bx, by); if (found) used = swLast; }
        if (found) swLast = used;
        ctx->Unmap(r.st, 0); r.busy = false;
        const int id = used->id; r.tp.reset();
        // not found: no position at all for that frame (a stale one would lift the wrong spot and leave the real pointer in)
        if (found) { swPrev = swHad ? swPainted : POINT{r.ox + bx, r.oy + by}; swPainted = {r.ox + bx, r.oy + by}; swVis = swHad = true; swMiss = 0; }
        else { swMiss++; swVis = swHad = false; }
        std::lock_guard<std::mutex> l(cm);
        for (auto it = curQ.rbegin(); it != curQ.rend() && it->n >= r.n; ++it) { it->x = swPainted.x; it->y = swPainted.y; it->vis = swVis ? 1 : 0; it->shape = id; }
    }
}

// ---- 1.48: overlays on the GPU. The app's shared memory: "OV48", a generation (odd while it rewrites the list), the count,
// then 64-byte entries {id, seq, w, h, X, Y, W (doubles: as the app places them), offset[2], cur} and the pictures (BGRA,
// straight alpha, two per layer: the app writes the one not in use, then flips cur and adds 2 to seq).
void Recorder::ovClose() {
    if (ovBase) UnmapViewOfFile(ovBase);
    if (ovMap) CloseHandle(ovMap);
    ovBase = nullptr; ovMap = nullptr; ovSize = 0; ovGen = ~0u; ov.clear();
}
bool Recorder::ovPoll() {
    // (every frame: one atomic read when nothing changed - the name is only looked at when the app sent a new one)
    static thread_local uint32_t seenGen = ~0u;
    const uint32_t ng = g_ovNameGen.load(std::memory_order_acquire);
    std::wstring name = ovName;
    if (ng != seenGen) { std::lock_guard<std::mutex> l(g_ovM); name = g_ovName; seenGen = ng; }
    if (name != ovName) {
        const bool had = !ov.empty(); ovClose(); ovName = name;
        if (!name.empty() && (ovMap = OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str()))) {
            ovBase = (const uint8_t*)MapViewOfFile(ovMap, FILE_MAP_READ, 0, 0, 0);
            MEMORY_BASIC_INFORMATION mbi{}; if (ovBase && VirtualQuery(ovBase, &mbi, sizeof mbi)) ovSize = mbi.RegionSize;
            if (!ovBase || ovSize < 4096) ovClose(), ovName = name;
        }
        if (had) return true;
    }
    if (!ovBase || !bgraRTV) return false;
    auto u32 = [&](size_t o) { return *(const volatile uint32_t*)(ovBase + o); };
    auto f64 = [&](size_t o) { double v; memcpy(&v, (const void*)(ovBase + o), 8); return v; };
    if (u32(0) != 0x3834564Fu) return false;                          // "OV48"
    bool changed = false;
    const uint32_t gen = u32(4);
    if (gen != ovGen && !(gen & 1)) {
        const uint32_t n = std::min<uint32_t>(u32(8), 8);
        std::vector<OvLayer> next(n);
        for (uint32_t i = 0; i < n; i++) {
            const size_t e = 16 + i * 64; auto& l = next[i];
            l.id = u32(e); l.tw = (int)u32(e + 8); l.th = (int)u32(e + 12); l.X = f64(e + 16); l.Y = f64(e + 24); l.W = f64(e + 32);
        }
        if (u32(4) != gen) return false;                               // (rewritten meanwhile: next time)
        // what the old list drew comes off first (the pointer, then the overlays in reverse): ovDraw only knows the new list
        if (patchValid) { D3D11_BOX cs{0, 0, 0, patchBox.right - patchBox.left, patchBox.bottom - patchBox.top, 1}; ctx->CopySubresourceRegion(bgra, 0, patchBox.left, patchBox.top, 0, patch, 0, &cs); patchValid = false; }
        for (auto it = ov.rbegin(); it != ov.rend(); ++it) if (it->drawn && it->patchGen == frameGen && it->patch) {
            D3D11_BOX src{0, 0, 0, it->box.right - it->box.left, it->box.bottom - it->box.top, 1};
            ctx->CopySubresourceRegion(bgra, 0, it->box.left, it->box.top, 0, it->patch, 0, &src);
        }
        for (auto& l : next)                                            // (the same layer: its textures move over)
            for (auto& o : ov) if (o.id == l.id && o.tw == l.tw && o.th == l.th && o.tex) {
                std::swap(l.tex.p, o.tex.p); std::swap(l.srv.p, o.srv.p); std::swap(l.patch.p, o.patch.p); l.seq = o.seq; l.pw = o.pw; l.ph = o.ph; break; }
        ov.swap(next); ovGen = gen; changed = true;
    }
    for (size_t i = 0; i < ov.size(); i++) {
        auto& l = ov[i]; const size_t e = 16 + i * 64;
        const uint32_t seq = u32(e + 4);
        if (seq == l.seq || (seq & 1) || l.tw <= 0 || l.th <= 0 || l.tw > 4096 || l.th > 4096) continue;
        const uint32_t cur = u32(e + 48) & 1, off = u32(e + 40 + cur * 4);
        if ((size_t)off + (size_t)l.tw * l.th * 4 > ovSize) continue;
        if (!l.tex) {
            D3D11_TEXTURE2D_DESC td{}; td.Width = l.tw; td.Height = l.th; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &l.tex)) || FAILED(dev->CreateShaderResourceView(l.tex, nullptr, &l.srv))) { l.tex.reset(); l.srv.reset(); continue; }
        }
        ctx->UpdateSubresource(l.tex, 0, nullptr, ovBase + off, (UINT)l.tw * 4, 0);
        if (u32(e + 4) - seq < 4) l.seq = seq;                          // (written twice more while read: read again next time)
        changed = true;
    }
    return changed;
}
// the overlays onto the frame (before the pointer, which goes on top): what was drawn last time comes off first (pointer,
// then overlays in reverse) - only from the same image (frameGen), a new one has nothing on it yet
void Recorder::ovDraw() {
    if (patchValid) {
        D3D11_BOX src{0, 0, 0, patchBox.right - patchBox.left, patchBox.bottom - patchBox.top, 1};
        ctx->CopySubresourceRegion(bgra, 0, patchBox.left, patchBox.top, 0, patch, 0, &src);
        patchValid = false;
    }
    for (auto it = ov.rbegin(); it != ov.rend(); ++it) {
        if (it->drawn && it->patchGen == frameGen && it->patch) {
            D3D11_BOX src{0, 0, 0, it->box.right - it->box.left, it->box.bottom - it->box.top, 1};
            ctx->CopySubresourceRegion(bgra, 0, it->box.left, it->box.top, 0, it->patch, 0, &src);
        }
        it->drawn = false;
    }
    const bool ok = bgraRTV && ovSm && cvs && cps;
    if (g_ovOk.exchange(ok) != ok) engWriteOvReady48(ok);
    if (!ok) return;
    for (auto& l : ov) {
        if (!l.srv || l.tw <= 0 || l.th <= 0 || l.W <= 0) continue;
        const double f = std::min(srcW * l.W / l.tw, (double)srcH / l.th);   // (the app's dims48: width W of the frame, never taller)
        const int w = std::max(2, (int)std::lround(f * l.tw / 2) * 2), h = std::max(2, (int)std::lround(f * l.th / 2) * 2);
        const int x = (int)std::lround(std::clamp(l.X, 0.0, 1.0) * (srcW - w)), y = (int)std::lround(std::clamp(l.Y, 0.0, 1.0) * (srcH - h));
        const int x0 = std::max(0, x), y0 = std::max(0, y), x1 = std::min(srcW, x + w), y1 = std::min(srcH, y + h);
        if (x1 <= x0 || y1 <= y0) continue;
        if (!l.patch || l.pw < x1 - x0 || l.ph < y1 - y0) {
            l.patch.reset(); l.pw = x1 - x0; l.ph = y1 - y0;
            D3D11_TEXTURE2D_DESC td{}; td.Width = l.pw; td.Height = l.ph; td.MipLevels = 1; td.ArraySize = 1; td.Format = srcFmt;
            td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &l.patch))) { l.patch.reset(); l.pw = l.ph = 0; continue; }
        }
        l.box = {(UINT)x0, (UINT)y0, 0, (UINT)x1, (UINT)y1, 1};
        ctx->CopySubresourceRegion(l.patch, 0, 0, 0, 0, bgra, 0, &l.box);
        l.patchGen = frameGen; l.drawn = true;
        D3D11_VIEWPORT vpt{(float)x, (float)y, (float)w, (float)h, 0.f, 1.f};
        ID3D11RenderTargetView* rtv = bgraRTV; ID3D11SamplerState* smp = ovSm; ID3D11ShaderResourceView* srv = l.srv;
        ctx->IASetInputLayout(nullptr); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        const bool pre = cpsOv && cbPremul;                     // (see ovshader48.h; without it: as it was)
        ctx->VSSetShader(cvs, nullptr, 0); ctx->PSSetShader(pre ? cpsOv : cps, nullptr, 0); ctx->PSSetSamplers(0, 1, &smp);
        ctx->RSSetState(crs); ctx->RSSetViewports(1, &vpt); ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->PSSetShaderResources(0, 1, &srv); ctx->OMSetBlendState(pre ? cbPremul : cbAlpha, nullptr, 0xFFFFFFFF);
        ctx->Draw(4, 0);
    }
    ID3D11ShaderResourceView* nullSrv = nullptr; ctx->PSSetShaderResources(0, 1, &nullSrv);
    ID3D11RenderTargetView* nullRtv = nullptr; ctx->OMSetRenderTargets(1, &nullRtv, nullptr);
}

// Per encoded frame (only when the desktop or cursor changed): restore the old patch, save the new one, draw 1-2 tiny quads.
void Recorder::drawCursor() {
    if (patchValid) {
        D3D11_BOX src{0, 0, 0, patchBox.right - patchBox.left, patchBox.bottom - patchBox.top, 1};
        ctx->CopySubresourceRegion(bgra, 0, patchBox.left, patchBox.top, 0, patch, 0, &src);
        patchValid = false;
    }
    ptrIn = false; if (!ptr.shows() || !curSRV || curBlank || !bgraRTV || frameGen == ptrGen) return;
    int x0 = std::max(0L, ptrPos.x), y0 = std::max(0L, ptrPos.y);
    int x1 = std::min(srcW, (int)ptrPos.x + curW), y1 = std::min(srcH, (int)ptrPos.y + curH);
    if (x1 <= x0 || y1 <= y0) { ptrIn = true; return; }                 // (there, beside the picture)
    if (!patch || patchW < curW || patchH < curH) {
        patch.reset(); patchW = std::max(curW, 64); patchH = std::max(curH, 64);
        D3D11_TEXTURE2D_DESC td{}; td.Width = patchW; td.Height = patchH; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = srcFmt; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &patch))) { patchW = patchH = 0; return; }
    }
    patchBox = {(UINT)x0, (UINT)y0, 0, (UINT)x1, (UINT)y1, 1};
    ctx->CopySubresourceRegion(patch, 0, 0, 0, 0, bgra, 0, &patchBox);
    patchValid = true;
    D3D11_VIEWPORT vpt{(float)ptrPos.x, (float)ptrPos.y, (float)curW, (float)curH, 0.f, 1.f};
    ID3D11RenderTargetView* rtv = bgraRTV;
    ID3D11SamplerState* smp = csm;
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->VSSetShader(cvs, nullptr, 0);
    ctx->PSSetShader(cps, nullptr, 0);
    ctx->PSSetSamplers(0, 1, &smp);
    ctx->RSSetState(crs);
    ctx->RSSetViewports(1, &vpt);
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ID3D11ShaderResourceView* srv = curSRV;
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->OMSetBlendState(cbAlpha, nullptr, 0xFFFFFFFF);
    ctx->Draw(4, 0);
    if (invSRV) {
        srv = invSRV;
        ctx->PSSetShaderResources(0, 1, &srv);
        ctx->OMSetBlendState(cbInvert, nullptr, 0xFFFFFFFF);
        ctx->Draw(4, 0);
    }
    ID3D11ShaderResourceView* nullSrv = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSrv);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);   // free bgra for the video processor
    ptrIn = true;
}

// Where each captured frame's time goes, with the screen view and without, in engine.log when capture stops: a frame has to be
// done with before the next is due, or it costs one.
struct LoopTimes {
    enum { Draw, View, Submit, Encode, Drain, Parts };
    struct Side { double sum[Parts] = {}, worst[Parts] = {}, total = 0, most = 0; int64_t n = 0, skipped = 0, by[Parts + 1] = {}; } side[2]; int on = 0, slow = Parts;
    double now[Parts] = {}; int64_t last = 0, from = 0;
    void begin(int64_t t, bool view) { on = view; last = from = t; for (auto& x : now) x = 0; }
    void waited(int64_t t) { last = from = t; }
    void mark(int part) { const int64_t t = qpc(); now[part] += (double)(t - last); last = t; }
    void end() {
        auto& s = side[on]; const double all = (double)(qpc() - from); s.n++; s.total += all; s.most = std::max(s.most, all); slow = 0;
        for (int i = 0; i < Parts; i++) { s.sum[i] += now[i]; s.worst[i] = std::max(s.worst[i], now[i]); if (now[i] > now[slow]) slow = i; }
        if (now[slow] * 2 < all) slow = Parts;                        // (none of them: the thread wasn't running)
    }
    void skipped(int64_t k) { side[on].skipped += k; side[on].by[slow] += k; }
    void report() const {
        const double ms = 1000.0 / g_freq;
        for (int v = 0; v < 2; v++) if (const auto& s = side[v]; s.n > 200)
            fprintf(stderr, "capture %s the screen view: %lld frames, %lld skipped (%.2f%%); ms a frame %.2f, most %.1f: pointer %.2f/%.1f, view %.3f/%.1f, submit %.2f/%.1f, encode %.2f/%.1f, waiting for the encoder %.2f/%.1f; "
                "skipped after pointer %lld, view %lld, submit %lld, encode %lld, waiting for the encoder %lld, other %lld\n", v ? "with" : "without", (long long)s.n, (long long)s.skipped, 100.0 * s.skipped / (double)(s.n + s.skipped),
                s.total / s.n * ms, s.most * ms, s.sum[0] / s.n * ms, s.worst[0] * ms, s.sum[1] / s.n * ms, s.worst[1] * ms, s.sum[2] / s.n * ms, s.worst[2] * ms, s.sum[3] / s.n * ms, s.worst[3] * ms, s.sum[4] / s.n * ms, s.worst[4] * ms,
                (long long)s.by[0], (long long)s.by[1], (long long)s.by[2], (long long)s.by[3], (long long)s.by[4], (long long)s.by[5]);
        fflush(stderr);
    }
};
static bool recOn();
static bool encoderShared();                                          // a save is encoding parts of a clip right now
static bool coversMonitor(HWND w) {
    RECT r{}; MONITORINFO mi{}; mi.cbSize = sizeof mi; HMONITOR m = w ? MonitorFromWindow(w, MONITOR_DEFAULTTONULL) : nullptr;
    return m && GetWindowRect(w, &r) && GetMonitorInfoW(m, &mi) && r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top && r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom;
}
// a window that covers its monitor: not the desktop, Clipper, a browser or a video player (nothing there to win the GPU from)
static bool likelyGame(HWND w) {
    wchar_t c[64] = {}; GetClassNameW(w, c, 64);
    for (const wchar_t* n : {L"Progman", L"WorkerW", L"Shell_TrayWnd", L"XamlExplorerHostIslandWindow", L"MultitaskingViewFrame", L"Chrome_WidgetWin_1", L"MozillaWindowClass"}) if (!_wcsicmp(c, n)) return false;
    DWORD pid = 0; GetWindowThreadProcessId(w, &pid);
    HANDLE p = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr; if (!p) return true;   // (a game that hides from others)
    wchar_t path[MAX_PATH] = {}; DWORD len = MAX_PATH; const bool ok = QueryFullProcessImageNameW(p, 0, path, &len) != FALSE; CloseHandle(p);
    const wchar_t* e = ok ? wcsrchr(path, L'\\') : nullptr; if (!e) return true;
    if (!_wcsnicmp(e + 1, L"Clipper", 7)) return false;
    for (const wchar_t* n : {L"explorer.exe", L"vlc.exe", L"mpv.exe", L"mpc-hc64.exe", L"mpc-be64.exe", L"Microsoft.Media.Player.exe", L"LockApp.exe", L"obs64.exe"}) if (!_wcsicmp(e + 1, n)) return false;
    return true;
}
void Recorder::videoLoop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    // Windows' own class for this kind of thread: well under a millisecond of work a frame, never behind a busy program
    struct Mm { DWORD task = 0; HANDLE h = AvSetMmThreadCharacteristicsW(L"Capture", &task); Mm() { if (h) AvSetMmThreadPriority(h, AVRT_PRIORITY_HIGH); } ~Mm() { if (h) AvRevertMmThreadCharacteristics(h); } } mm;
    LoopTimes lt; EncLag lag; lag.freq = g_freq;
    const int fps = s.fps; int gpuPrio = -100;
    // how many updates Windows keeps for us, and so how many frames capture can be late without losing one (Graphics Capture)
    const int wgBuf = fps >= 120 && (int64_t)srcW * srcH <= 2560ll * 1600 ? 12 : 8;
    const int64_t wgLate = fps >= 120 ? std::min(wgBuf - 1, fps / 25) : std::max(1, fps / 50);
    wg.every = std::max(11000, 10000000 / (fps * 5));                 // (never under a millisecond: Windows then gives about 50 a second)
    // (five updates a frame at most: each still nearest its own time, without a copy of all 360 a second for a 60 fps clip)
    const int64_t keep = (int64_t)(s.clipSec + 1) * fps + 16;  // clip + half a keyframe interval (the save starts at the nearest keyframe) + B-frame slack
    int64_t n = 0, dupFailSince = 0, fpsWin = qpc(), fpsCount = 0, loopCount = 0;
    bool have = false, dirty = false, curDirty = false, srcErr = false, encErr = false, restartAsked = false; int encStall = 0; float kx = 1, ky = 1;
    std::vector<uint8_t> tmp;
    if (enc && nvAsync) nvo.start(&nv, enc, bs, ev, npool, [this, keep, au = std::vector<uint8_t>()](const uint8_t* d, size_t len, int64_t idx, bool key) mutable {
        mkv_annexb_to_len(d, len, au);
        if (!au.empty()) storePkt(au.data(), au.size(), idx, key, keep);
        else postStatus(L"Encoder returned an empty frame. Check the saved clip for gaps.");
    }, [] { postStatus(L"NVENC failed to return a frame. Check the saved clip for gaps."); });
    // One precise wake-up per output frame (no global timer-resolution change needed on Windows 10 1803+).
    HANDLE tmr = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    const bool coarse = !tmr;
    if (coarse) { tmr = CreateWaitableTimerW(nullptr, FALSE, nullptr); timeBeginPeriod(1); }
    auto askRestart = [&](const wchar_t* why) {
        if (!restartAsked) { restartAsked = true; postText(WM_RESTART, generation, why); }
    };
    // Desktop images are taken the moment DWM makes them (AcquireNextFrame waits on Windows' own event), each filed under the slot of
    // its own timestamp. Polling once per slot (as before) lost an update whenever two arrived between two polls - at 360 Hz the
    // slots are 2.8 ms apart, so a little timer jitter or encoder work in between cost 10-40% of the updates.
    CP<ID3D11Texture2D> nextTex; int64_t nextK = -1;             // an image that already belongs to a later slot
    int64_t lastPT = 0, lastK = -1;                              // the previous image's timestamp and slot
    if (useWgc) {
        RoInitialize(RO_INIT_MULTITHREADED);
        DXGI_OUTPUT_DESC od{}; output->GetDesc(&od);
        if (!wg.start(dev, od.Monitor, wgBuf)) {
            postStatus(L"Windows Graphics Capture: " + wg.err + L" - using Desktop Duplication instead.");
            fprintf(stderr, "capture: Graphics Capture won't start: %s\n", utf8(wg.err).c_str());
            useWgc = false;
        } else if (!wg.rateLifted && fps > 60) {
            // 1.48: this Windows gives Graphics Capture at most 60 updates a second (lifting it needs Windows 11 24H2): a 360 fps
            // recording came out near 60. Desktop Duplication takes every update the screen makes.
            wPend.reset(); wg.stop(); useWgc = false;
            postStatus(L"Windows Graphics Capture is limited to 60 fps on this Windows version (24H2 lifts it) - using Desktop Duplication for " + std::to_wstring(fps) + L" fps.");
        }
    }
    {
        typedef LONG(WINAPI * Ver)(OSVERSIONINFOW*); OSVERSIONINFOW os{}; os.dwOSVersionInfoSize = sizeof os;
        if (auto v = (Ver)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")) v(&os);
        fprintf(stderr, "capture: %s (chosen: %s%s), %d fps, screen %dx%d at %.2f Hz, Windows build %lu%s\n", useWgc ? "Graphics Capture" : "Desktop Duplication", (s.capMethod == 1) != g_capFlip ? "Graphics Capture" : "Desktop Duplication",
                g_capFlip ? ", it had stopped twice" : "", fps, srcW, srcH, refreshHz, os.dwBuildNumber, s.capMethod == 1 && !useWgc && !wg.rateLifted ? " (its Graphics Capture gives 60 updates a second at most)" : ""); fflush(stderr);
    }
    // ---- what's captured: the screen (gsCur 0) - or, while an opted-in game is in front (gamesrc48.h), only the game: its window (1) or its
    // own frames (2, hook48.dll). One capture at a time: the screen's is stopped while the game's runs (a hook takes over only once its first
    // frame is in - nothing freezes meanwhile). Which of Windows' two ways reads a screen, and when that changes: capsrc.h.
    const POINT monOrg = outOrg; dupOut = output;
    HMONITOR monH = nullptr; wchar_t monName[32] = L""; { DXGI_OUTPUT_DESC od{}; if (output && SUCCEEDED(output->GetDesc(&od))) { monH = od.Monitor; wcsncpy(monName, od.DeviceName, 31); } }
    CapPolicy pol; pol.f = g_freq; pol.wgc = useWgc && monH; QuietWatch quiet; quiet.start(g_freq, qpc());
    ScreenOwner own[2]; FrontSee front; int64_t lookAt = 0, picAt = qpc(); HWND likelyFor = nullptr; bool likely = false, pic = false; FullFixWin fix; bool toldStuck = false;
    HMONITOR dupMon = monH;                                    // the screen Desktop Duplication reads: the recorded one, or the one a game fills
    int gsCur = 0, gsWant = 0; int64_t gsWantAt = 0, gsOrgAt = 0, gsHookT0 = 0; HWND gsWin = nullptr; uint32_t gsPid = 0;
    bool gsHook = false, gsHookWait = false, gsScr = false; std::shared_ptr<HookConn48> gsConn; long gsSeq = -1;   // gsScr: the game's picture is read from the screen it fills
    int64_t shownT = 0;                                        // when the picture that's in hand was on the screen: one from another source never goes back before it
    long gsGen = -1; CP<ID3D11Texture2D> gsTex[HK_RING]; CP<ID3D11ShaderResourceView> gsSrv[HK_RING]; CP<ID3D11Query> gsRead[HK_RING]; bool gsBusy[HK_RING] = {}; CP<ID3D11Fence> gsFence; int64_t gsSlot = -1;
    // the graphics card finishes a game's frame some time after the game showed it: a hook's frames are taken that much later (gsLag), each for
    // the slot it was made for - looked at right away, some would be missed and the one before them recorded twice
    int64_t gsLat = 0, gsLag = 0, gsSeen[HK_RING] = {};
    int64_t gsHeard = 0, gsBadAt = 0; bool gsRest = false; long gsRestSeq = 0;   // the hook has gone quiet: the game's window or screen meanwhile
    bool gsWinCapped = false; HWND gsNoWin = nullptr, gsFar = nullptr;          // window capture is held to 60 a second on this Windows / won't start for this window
    // how what's captured changed while recording, for the clip's comment and engine.log
    auto note = [&](const wchar_t* w) { std::lock_guard<std::mutex> l(dgM); if (srcNotes.empty() || srcNotes.back().second != w) { srcNotes.push_back({n, w}); if (srcNotes.size() > 400) srcNotes.erase(srcNotes.begin()); fprintf(stderr, "capture: frame %lld: %ls\n", (long long)n, w); fflush(stderr); } };
    SIZE gsCli{};                                              // (a game's own frames can be of another size than its window: scaled by Windows or the game)
    auto gsOrigin = [&] {
        if (!gsWin) return;
        POINT o{}; gsCli = {};
        if (gsCur == 1) {                                       // (Graphics Capture takes the window's visible frame)
            typedef HRESULT(WINAPI * DwmAttr_t)(HWND, DWORD, void*, DWORD);
            static DwmAttr_t da = (DwmAttr_t)(void*)GetProcAddress(LoadLibraryW(L"dwmapi.dll"), "DwmGetWindowAttribute");
            RECT r{}; if (!(da && SUCCEEDED(da(gsWin, 9 /*DWMWA_EXTENDED_FRAME_BOUNDS*/, &r, sizeof r)))) GetWindowRect(gsWin, &r);
            o = {r.left, r.top};
        } else { ClientToScreen(gsWin, &o); RECT c{}; if (GetClientRect(gsWin, &c)) gsCli = {c.right, c.bottom}; }
        if (o.x != outOrg.x || o.y != outOrg.y) { outOrg = o; curDirty = true; }
    };
    // what's captured changed: the pointer is looked for afresh. (One that was showing when a game's own frames took over stayed "there": drawn
    // into every frame at the same spot, though the game had hidden it)
    auto newSource = [&] { ptrForget(gsHook || (useWgc && wg.cursorOff)); ptrGen = frameGen; curDirty = true; };
    auto wgOff = [&] { wPend.reset(); wPendK = -1; if (useWgc) wg.stop(); useWgc = false; };
    auto srcOff = [&] { wgOff(); dup.reset(); nextTex.reset(); nextK = -1; };
    auto gsFree = [&] { for (int i = 0; i < HK_RING; i++) { gsTex[i].reset(); gsSrv[i].reset(); if (gsBusy[i] && gsConn && gsConn->hdr) gsConn->hdr->f[i].busy = 0; gsBusy[i] = false; } gsFence.reset(); gsGen = -1; };
    auto gsHookOff = [&] {
        if (gsConn && gsConn->hdr && gsConn->hdr->taken > 0) { const Hook48Hdr* h = gsConn->hdr; fprintf(stderr, "hook: %hs, %ld frames taken, %.1f us of the game's time each, %ld passed over (all textures in use)\n", h->msg, h->taken, h->spent / 10.0 / h->taken, h->missed); fflush(stderr); }
        if (gsConn && gsConn->hdr) gsConn->hdr->active = 0;
        gsFree(); gsHook = gsHookWait = gsRest = false;
    };
    // the recorded screen again (keepScreen, below, opens it the right way)
    auto toScreen = [&] {
        gsHookOff();
        if (gsCur != 0 || dupMon != monH) { srcOff(); dupOut = output; dupMon = monH; outOrg = monOrg; pol.next = 0; pol.lost = pol.tries = 0; g_pvReset = true; newSource(); note(L"the screen"); }
        gsCur = 0; gsWin = nullptr; gsScr = false;
    };
    // the game's own picture without a hook: its window - or, when it fills a screen, that screen (the same picture. Window capture of such a
    // window can stop without a word, and takes the pointer away from the player: capsrc.h). false: neither can be had
    auto readGame = [&](HWND w) -> bool {
        if (front.covers && front.w == w && front.mon) {
            CP<IDXGIOutput1> o; if (front.mon == monH) o = output; else findOutput(L"", front.mon, o);
            if (o) {
                srcOff(); dupOut = o; dupMon = front.mon; outOrg = {front.screen.l, front.screen.t}; pol.next = 0; pol.lost = pol.tries = 0; gsScr = true; gsWin = w; g_pvReset = true; newSource();
                note(L"the game, from the screen it fills"); return true;
            }
            if (front.owned) {                                  // (another graphics card's screen: only a hook sees this one)
                if (gsFar != w) { gsFar = w; postStatus(L"Game Capture: this game is in exclusive fullscreen on a screen of another graphics card, where only Hook can read it. Set it to borderless - the chosen screen is recorded meanwhile."); }
                return false;
            }
        }
        if (gsWinCapped || w == gsNoWin) return false;
        RoInitialize(RO_INIT_MULTITHREADED); srcOff();
        if (!wg.startWindow(dev, w, wgBuf)) { postStatus(L"Game Capture (window): " + wg.err + L"."); gsNoWin = w; return false; }
        if (!wg.rateLifted && fps > 60) {                      // (60 a second at most on this Windows: the screen's capture records more)
            useWgc = true; wgOff(); gsWinCapped = true;
            postStatus(L"Game Capture (window): Windows limits window capture to 60 fps here (24H2 lifts it) - capturing the screen for " + std::to_wstring(fps) + L" fps."); return false;
        }
        useWgc = true; gsScr = false; gsWin = w; g_pvReset = true; newSource(); quiet.start(g_freq, qpc()); note(L"the game's window"); return true;
    };
    auto toWindow = [&](HWND w) {
        if (gsHook || gsHookWait) gsHookOff();
        gsCur = 1; if (!readGame(w)) toScreen(); else gsOrigin();
    };
    // a hook's frames (Direct3D 11 textures the game filled, GPU to GPU): the newest finished one that belongs to this slot or an earlier one
    auto takeHook = [&](bool& gpuWork) {
        Hook48Hdr* h = gsConn ? gsConn->hdr : nullptr; if (!h) return;
        for (int i = 0; i < HK_RING; i++) if (gsBusy[i] && (!gsRead[i] || ctx->GetData(gsRead[i], nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_FALSE)) { gsBusy[i] = false; h->f[i].busy = 0; }   // (read: the game may write there again)
        h->at = n; const long sq = h->seq; if (sq == gsSeq && gsGen == h->gen) return;
        auto fail = [&](const wchar_t* why) {                  // (never stuck on its last frame: its window instead)
            gsConn->err = why; gsConn->state = 3; gsHookOff(); postStatus(L"Game Capture (hook): " + gsConn->err + L" - using window capture for this game.");
            gsCur = 1; if (!gsWin || !readGame(gsWin)) toScreen();
        };
        if (gsGen != h->gen) {                                  // (the game made its textures afresh: a new size, fullscreen on or off, its graphics started again)
            gsFree(); gsGen = h->gen; gsSlot = -1;
            const int cnt = std::min<int>(h->ring, HK_RING); HANDLE gp = nullptr; CP<ID3D11Device1> d1; CP<ID3D11Device5> d5; bool ok = cnt > 0;
            if (h->nt || h->fenceHandle) gp = OpenProcess(PROCESS_DUP_HANDLE, FALSE, gsPid);
            auto mine = [&](uint64_t v) { HANDLE x = nullptr; if (!gp || !DuplicateHandle(gp, (HANDLE)(uintptr_t)v, GetCurrentProcess(), &x, 0, FALSE, DUPLICATE_SAME_ACCESS)) x = nullptr; return x; };
            if (h->nt) ok = ok && gp && SUCCEEDED(dev->QueryInterface(__uuidof(ID3D11Device1), (void**)&d1));
            for (int i = 0; ok && i < cnt; i++) {
                if (h->nt) { HANDLE x = mine(h->handle[i]); ok = x && SUCCEEDED(d1->OpenSharedResource1(x, __uuidof(ID3D11Texture2D), (void**)&gsTex[i])); if (x) CloseHandle(x); }
                else ok = SUCCEEDED(dev->OpenSharedResource((HANDLE)(uintptr_t)h->handle[i], __uuidof(ID3D11Texture2D), (void**)&gsTex[i]));
                D3D11_QUERY_DESC q{D3D11_QUERY_EVENT, 0}; if (ok && !gsRead[i] && FAILED(dev->CreateQuery(&q, &gsRead[i]))) gsRead[i].reset();
            }
            if (ok && h->fenceHandle) {
                HANDLE x = mine(h->fenceHandle); if (!x || FAILED(dev->QueryInterface(__uuidof(ID3D11Device5), (void**)&d5)) || FAILED(d5->OpenSharedFence(x, __uuidof(ID3D11Fence), (void**)&gsFence))) gsFence.reset(); if (x) CloseHandle(x);
            }
            ok = ok && gsFence;
            if (gp) CloseHandle(gp);
            if (gsGen != h->gen) { gsFree(); return; }          // (made again meanwhile)
            if (!ok) {                                          // (it may be letting go of them right now, for a new size: looked at again at the next frame. A second of that: it can't be had)
                gsFree(); const int64_t t = qpc(); if (!gsBadAt) gsBadAt = t;
                if (t - gsBadAt < g_freq) return;
                gsBadAt = 0; fail(L"Clipper couldn't open the game's frames (the game may run on another graphics card)"); return;
            }
            gsBadAt = 0;
        }
        // finished, for this slot or one before it, and newer than the last one
        if (!gsFence) { gsGen = -1; return; }
        const uint64_t done = gsFence->GetCompletedValue(); int best = -1; int64_t bs = gsSlot;
        {
            const int64_t t = qpc(), one = g_freq / fps; gsLat -= gsLat >> 7;
            for (int i = 0; i < (int)std::min<uint32_t>(h->ring, HK_RING); i++) if (h->f[i].slot >= 0 && h->f[i].slot != gsSeen[i] && h->f[i].fence <= done) { gsSeen[i] = h->f[i].slot; gsLat = std::max(gsLat, std::min(t - h->f[i].qpc, g_freq / 10)); }
            gsLag = std::clamp<int64_t>(gsLat + one / 8, 0, std::min<int64_t>(g_freq / 20, ((int64_t)h->ring - 4) * one));
        }
        for (int i = 0; i < (int)std::min<uint32_t>(h->ring, HK_RING); i++) { const Hook48Frame& f = h->f[i]; const int64_t k = f.slot; if (k > bs && k <= n && f.fence <= done && !gsBusy[i] && gsTex[i] && f.qpc > shownT) { bs = k; best = i; } }
        if (best < 0) return;
        InterlockedExchange(&h->f[best].busy, 1); if (h->f[best].slot != bs || gsGen != h->gen) { h->f[best].busy = 0; return; }   // (written again in that moment)
        D3D11_TEXTURE2D_DESC d; gsTex[best]->GetDesc(&d);
        if (!ensureSrc(d)) { h->f[best].busy = 0; gsSeq = sq; return; }
        if (h->flip) { if (!gsSrv[best] && FAILED(dev->CreateShaderResourceView(gsTex[best], nullptr, &gsSrv[best]))) gsSrv[best].reset(); if (!gsSrv[best] || !turnOver(gsSrv[best])) { h->f[best].busy = 0; fail(L"Clipper couldn't read the game's frames"); return; } }
        else ctx->CopyResource(bgra, gsTex[best]);
        gsBusy[best] = true; if (gsRead[best]) ctx->End(gsRead[best]);
        shownT = h->f[best].qpc; gsSlot = bs; bool more = false; for (uint32_t i = 0; i < h->ring && i < HK_RING; i++) more |= h->f[i].slot > bs; if (!more) gsSeq = sq;
        gsHeard = qpc(); pic = have = dirty = gpuWork = true; patchValid = false; frameGen++; fpsCount++; if (swMode) swRequest(n);
    };
    // what's in front decides - each loop (a few microseconds); a change holds 80 ms first (alt-tabbing back and forth
    // doesn't restart capture with every flicker)
    auto gsTick = [&](int64_t now) {
        const int gm = g_gsMode.load(std::memory_order_relaxed); const uint32_t gp = g_gsPid.load(std::memory_order_relaxed);
        int want = 0; HWND fw = nullptr;
        if (gm && gp) {
            fw = GetForegroundWindow(); DWORD fp = 0;
            if (fw) GetWindowThreadProcessId(fw, &fp);
            if (fp == gp && !IsIconic(fw)) want = gm;
        }
        if (want == 2 && gsConn && gsPid == gp && gsConn->state.load() == 3) want = 1;   // (its hook failed: its window)
        if (want == 1 && front.w == fw && front.covers && front.mon == monH) want = 0;   // it fills the recorded screen: that's the same picture
        if (want == 1 && (gsWinCapped || fw == gsNoWin || (fw == gsFar && front.w == fw && front.owned))) want = 0;
        if (want != gsWant) { gsWant = want; gsWantAt = now; }
        if (gsConn && gsConn->hdr) gsConn->hdr->wnd = (uint32_t)(uintptr_t)(want == 2 && gsPid == gp ? fw : nullptr);
        if (gsHookWait) {                                      // loading the hook: the screen stays until its first frame
            Hook48Hdr* h = gsConn->hdr;
            if (gsWant != 2) { gsHookOff(); }
            else if (gsConn->state.load() == 2 && h) {
                if (!h->active) { h->maxFps = (uint32_t)std::max(1, fps); h->t0 = t0 - g_freq / (2 * fps); for (auto& f : h->f) f.busy = 0; h->taken = h->missed = 0; h->spent = 0; h->at = 0; gsHookT0 = now; gsSeq = h->seq; gsBadAt = 0; h->active = 1; }
                if (h->seq != gsSeq && h->status == HK_OK) {
                    srcOff(); gsHook = true; gsHookWait = false; gsCur = 2; gsScr = false; dupMon = monH; dupOut = output; gsWin = fw; gsSeq = -1; gsSlot = -1; gsHeard = now; gsOrigin(); g_pvReset = true; newSource(); note(L"the game's own frames");
                    postStatus(fmt(L"Game Capture: %hs", h->msg));
                } else if (now - gsHookT0 > 4 * g_freq || h->status == HK_UNSUPPORTED || h->status == HK_ERROR) {
                    gsConn->err = h->msg[0] ? utf8to16(h->msg) : L"no frame came from the game";
                    gsConn->state = 3; gsHookOff();
                    postStatus(L"Game Capture (hook): " + gsConn->err + L" - using window capture for this game.");
                }
            } else if (gsConn->state.load() == 3) { gsHookOff(); postStatus(L"Game Capture (hook): " + gsConn->err + L" - using window capture for this game."); }
            else if (now - gsWantAt > 8 * g_freq) { gsConn->state = 3; gsConn->err = L"loading took too long"; gsHookOff(); }
            return;
        }
        if (gsCur == 2 && gsConn && gsConn->hdr && !gsConn->hdr->dllAlive) { gsConn->state = 0; toScreen(); return; }   // (unloaded: loaded again next time)
        // its own frames have stopped coming while it's in front (its graphics start afresh, it loads, it shows them another way): what can be
        // seen of it otherwise meanwhile - the hook stays, and takes over again once frames come
        if (gsCur == 2 && gsWant == 2 && gsConn && gsConn->hdr) {
            const Hook48Hdr* h = gsConn->hdr;
            if (h->seq != gsSeq && !gsRest) gsHeard = std::max(gsHeard, h->qpc);
            if (!gsRest && now - gsHeard > g_freq * 7 / 10) { gsRestSeq = h->seq; gsRest = true; gsHook = false; if (!readGame(fw)) { gsHook = true; gsHeard = now; gsRest = false; } }
            else if (gsRest && h->seq - gsRestSeq > 3 && now - h->qpc < g_freq / 4) { srcOff(); dupMon = monH; dupOut = output; gsRest = false; gsHook = true; gsScr = false; gsSeq = -1; gsHeard = now; gsWin = fw; gsOrigin(); newSource(); note(L"the game's own frames"); }
        }
        const bool winChanged = gsCur != 0 && gsWant == gsCur && fw && fw != gsWin;
        const bool fillsNow = front.covers && front.w == fw && front.mon != monH, byScr = (gsCur == 1 || gsRest) && gsWant == gsCur && fw == gsWin && front.w == fw && gsScr != (gsRest ? front.covers : fillsNow);   // (it went fullscreen, or came out of it)
        if ((gsWant != gsCur || winChanged || byScr) && (now - gsWantAt >= g_freq * 8 / 100 || (useWgc && front.owned))) {   // (at once where a Graphics Capture session would take the pointer)
            if (gsWant == 0 || (gsCur == 2 && gsPid != gp)) toScreen();   // (straight from one hooked game to another: its own hook, at the next look)
            else if (gsWant == 1) toWindow(fw);
            else if (gsRest) { if (!readGame(fw)) { gsRest = false; gsHook = true; gsHeard = now; } }
            else if (gsCur == 2) { gsWin = fw; gsOrigin(); }   // (another window of the same game: the hook stays in)
            else { gsPid = gp; gsConn = hookConn48(gp, fps); gsHookWait = true; gsHookT0 = now; }
        }
        if (gsCur != 0 && !gsScr && now - gsOrgAt > g_freq / 4) { gsOrgAt = now; gsOrigin(); }   // (the window moved)
    };
    // the program in front (60 times a second, a few microseconds)
    auto look = [&](int64_t now) {
        if (now - lookAt < g_freq / 60) return; lookAt = now;
        FrontSee f; f.w = GetForegroundWindow(); f.mon = f.w ? MonitorFromWindow(f.w, MONITOR_DEFAULTTONULL) : nullptr; MONITORINFO mi{}; mi.cbSize = sizeof mi; RECT r{};
        if (f.mon && GetWindowRect(f.w, &r) && GetMonitorInfoW(f.mon, &mi)) { f.box = capBox(r); f.screen = capBox(mi.rcMonitor); f.covers = r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top && r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom; }
        if (f.covers && f.w != likelyFor) { likelyFor = f.w; likely = likelyGame(f.w); }
        f.fills = f.covers && likely;
        f.owned = own[0].owned(f.mon, now, g_freq) || (monH != f.mon && own[1].owned(monH, now, g_freq));   // (whichever screen: an open Graphics Capture session takes the pointer from both)
        if (f.fills != front.fills || f.w != front.w) { g_fullFront = f.fills; setGpuPriority(!g_blendRunning); }
        if (f.owned != front.owned) note(f.owned ? L"a game owns the screen (exclusive fullscreen)" : L"no game owns the screen any more");
        front = f; pol.see(now, f.fills || g_gameFront.load(std::memory_order_relaxed), f.owned);
        LASTINPUTINFO li{sizeof li}; const int64_t idle = GetLastInputInfo(&li) ? (int64_t)(GetTickCount() - li.dwTime) * g_freq / 1000 : INT64_MAX;
        // an owned screen that can't be read, although it's asked for afresh each time: the game's window a pixel taller (FullFix)
        if (!gsHook && !useWgc && (f.fills || fix.fx.on)) {
            const bool blind = f.owned && (pol.stuck(now) || (now - picAt > g_freq * 3 / 2 && idle < g_freq * 3 / 2)), can = winBuild() >= 26100 && GetSystemMetrics(SM_CMONITORS) > 1 && !(blind && d3dExclusive());
            if (blind || fix.fx.on) {
                const int d = can || fix.fx.on ? fix.step(now, f, blind && can, pic) : 0; pic = false;
                if (d == FullFix::Grow) { pol.lost = pol.tries = 0; pol.next = now; picAt = now; note(L"this Windows can't read the game's exclusive fullscreen: its window is one pixel taller while Clipper records"); }
                else if (blind && !fix.fx.on && !toldStuck) { toldStuck = true; note(L"this screen can't be read: no picture from it");
                    postStatus(L"This game's exclusive fullscreen can't be recorded on this Windows. Set it to borderless (or use Hook) - the recording has a still picture meanwhile."); }
            }
        }
        if (pic && !f.owned) { pic = false; toldStuck = false; }
        // gone quiet: a still screen - or capture that stopped without a word (a monitor taken away, a driver's hiccup), one frozen picture from
        // then on. It's read the other way, or opened again, and starts with the picture as it is
        if (have && !gsHook && !gsHookWait && (useWgc || dup) && quiet.ask(now, idle, f.covers)) {
            if (!useWgc) { dup.reset(); pol.next = now; }
            else if (gsCur == 0) pol.dupUntil = now + 20 * g_freq;
            else if (gsWin) { wPend.reset(); wPendK = -1; wg.stop(); if (!wg.startWindow(dev, gsWin, wgBuf)) { useWgc = false; toScreen(); } }
        }
    };
    // while a screen is read (the recorded one, or the one a game fills): read the right way, and running
    auto keepScreen = [&](int64_t now) {
        if (gsHook || (gsCur != 0 && !gsScr)) return;
        if (pol.dup(now) || dupMon != monH) {
            if (dup || !pol.may(now)) { if (useWgc && pol.owned) wgOff(); return; }
            const HRESULT hr = openDup();
            if (SUCCEEDED(hr)) {
                pol.opened(); dupFailSince = 0; quiet.sound(now); const bool over = useWgc; wgOff(); if (over) { newSource(); note(L"read with Desktop Duplication"); }
                POINT cp; if (curOn && liveOk && GetCursorPos(&cp)) { ptrPos = dxPos = {cp.x - outOrg.x - curHot.x, cp.y - outOrg.y - curHot.y}; liveCal = dxSeen = false; curDirty = true; }   // (the pointer: where it is now, until it's reported)
                return;
            }
            pol.failed(now); if (useWgc && pol.owned) wgOff();
            if (dev->GetDeviceRemovedReason() != S_OK) { askRestart(L"GPU driver was reset - restarting capture."); return; }
            if (useWgc) { pol.dupNotUntil = now + 5 * g_freq; return; }   // (another program has it: Graphics Capture carries on while Windows draws the screen)
            if (hr == E_ACCESSDENIED || hr == DXGI_ERROR_SESSION_DISCONNECTED) { dupFailSince = 0; return; }   // the lock screen, a UAC prompt: until it's gone
            if (!dupFailSince) dupFailSince = now;
            if (pol.tries % 8 == 4 && dupMon == monH) {        // the screens were changed: this one as Windows has it now
                CP<IDXGIOutput1> o; if (findOutput(monName, nullptr, o)) { DXGI_OUTPUT_DESC od{}; o->GetDesc(&od); output = o; dupOut = o; monH = dupMon = od.Monitor; }
            }
            if (now - dupFailSince > 5 * g_freq) {
                if (dupMon != monH) { gsNoWin = nullptr; toScreen(); return; }
                if (pol.wgc && !pol.owned) { pol.dupNotUntil = now + 10 * g_freq; return; }
                if (!pol.owned) askRestart(L"Display changed - restarting capture.");
            }
        } else if (!useWgc) {
            if (monH && wg.start(dev, monH, wgBuf)) { dup.reset(); nextTex.reset(); nextK = -1; useWgc = true; quiet.start(g_freq, now); newSource(); note(L"read with Graphics Capture"); }
            else {
                CP<IDXGIOutput1> o; if (findOutput(monName, nullptr, o)) { DXGI_OUTPUT_DESC od{}; o->GetDesc(&od); output = o; dupOut = o; monH = dupMon = od.Monitor; }
                pol.dupUntil = now + 5 * g_freq;
            }
        }
    };
    // the slot (frame index) of an update made at QPC time pt
    auto slotOf = [&](int64_t pt) {
        int64_t k = ((pt - t0) * fps + g_freq / 2) / g_freq;                 // the slot nearest its own time
        // updates at least 3/4 of a slot apart always get their own slots (with the recording at the refresh rate, the update
        // times can sit right on a slot boundary, and rounding would put two in one slot and lose one)
        if (lastK >= 0 && k <= lastK && (pt - lastPT) * fps * 4 >= g_freq * 3) k = lastK + 1;
        k = std::min(k, (qpc() - t0) * fps / g_freq + 1);
        lastPT = pt; lastK = std::max(k, n);
        return k;
    };
    // a Windows Graphics Capture update into bgra (as the image of slot n)
    auto takeWgc = [&](wgc::Frame* f, bool& gpuWork) {
        CP<ID3D11Texture2D> t; quiet.sound(qpc());
        if (wgc::MonitorCapture::texture(f, t)) {
            D3D11_TEXTURE2D_DESC d; t->GetDesc(&d);
            picAt = qpc(); pic = true; shownT = wgc::MonitorCapture::qpcOf(f, g_freq);
            if (ensureSrc(d)) { ctx->CopyResource(bgra, t); have = dirty = gpuWork = true; patchValid = false; frameGen++; fpsCount++; if (swMode) swRequest(n); }
            else if (!srcErr) { srcErr = true; std::wstring e = fmt(L"GPU video processor can't scale %dx%d -> %dx%d.", (int)d.Width, (int)d.Height, encW, encH); { std::lock_guard<std::mutex> l(dgM); dgErr = e; } postStatus(L"ERROR: " + e); }
        }
        wgc::closeObj(f);
    };
    auto sleepUntil = [&](int64_t t) {
        const int64_t now2 = qpc(); if (t <= now2) return;
        LARGE_INTEGER li; li.QuadPart = -(LONGLONG)((t - now2) * 10000000 / g_freq);
        if (li.QuadPart < 0 && tmr && SetWaitableTimer(tmr, &li, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(tmr, 1000);
    };
    // one Desktop Duplication frame, waiting up to ms: 0 nothing new, 1 a new image for slot n (now in bgra), 2 a new image for a
    // later slot (in nextTex: slot n can't get a newer one), -1 duplication lost
    auto acquire = [&](UINT ms, bool& gpuWork) -> int {
        DXGI_OUTDUPL_FRAME_INFO fi; CP<IDXGIResource> res;
        HRESULT hr = dup->AcquireNextFrame(ms, &fi, &res);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) return 0;
        if (hr != S_OK) {
            dup.reset(); pol.loss(qpc());                      // access lost (mode change, UAC, fullscreen switch): opened again at once
            if (dev->GetDeviceRemovedReason() != S_OK) askRestart(L"GPU driver was reset - restarting capture.");
            return -1;
        }
        int r = 0;
        if (curOn) {
            if (fi.LastMouseUpdateTime.QuadPart != 0) {
                if (ptr.say(fi.PointerPosition.Visible != FALSE)) curDirty = true; dxPos = fi.PointerPosition.Position; dxSeen = true;
                if (!liveCal) { ptrPos = dxPos; curDirty = true; }
            }
            if (fi.PointerShapeBufferSize) {
                shapeBuf.resize(fi.PointerShapeBufferSize);
                UINT req = 0; DXGI_OUTDUPL_POINTER_SHAPE_INFO si{};
                if (SUCCEEDED(dup->GetFramePointerShape((UINT)shapeBuf.size(), shapeBuf.data(), &req, &si))) { buildCursor(si, shapeBuf.data()); curDirty = true; }
            }
        }
        if (fi.LastPresentTime.QuadPart != 0) {                // image changed (not just the cursor)
            quiet.sound(qpc()); pol.picture(); picAt = qpc(); pic = true; shownT = fi.LastPresentTime.QuadPart;
            if (fi.AccumulatedFrames > 1) dgMerged += fi.AccumulatedFrames - 1;
            CP<ID3D11Texture2D> tex;
            if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex))) {
                D3D11_TEXTURE2D_DESC d; tex->GetDesc(&d);
                ID3D11Texture2D* was = bgra.p;
                if (ensureSrc(d)) {
                    if (bgra.p != was) { nextTex.reset(); nextK = -1; }
                    const int64_t k = slotOf(fi.LastPresentTime.QuadPart);
                    if (k > n && !nextTex) {
                        D3D11_TEXTURE2D_DESC nd; bgra->GetDesc(&nd); nd.BindFlags = 0; nd.MiscFlags = 0;
                        if (FAILED(dev->CreateTexture2D(&nd, nullptr, &nextTex))) nextTex.reset();
                    }
                    if (k > n && nextTex) { ctx->CopyResource(nextTex, tex); nextK = k; gpuWork = true; r = 2; }
                    else { ctx->CopyResource(bgra, tex); have = dirty = gpuWork = true; patchValid = false; frameGen++; if (swMode) swRequest(n); r = 1; }
                    fpsCount++;
                }
                else if (!srcErr) { srcErr = true; std::wstring e = fmt(L"GPU video processor can't scale %dx%d -> %dx%d.", (int)d.Width, (int)d.Height, encW, encH); { std::lock_guard<std::mutex> l(dgM); dgErr = e; } postStatus(L"ERROR: " + e); }
            }
        }
        dup->ReleaseFrame();
        return r;
    };
    while (run) {
        int64_t now = qpc();
        // Running late: with Graphics Capture nothing is lost yet - Windows keeps the last updates (wgBuf) with their times - so the
        // frames are caught up on. With Desktop Duplication they're gone: those slots are skipped, every other keeps its true time.
        { int64_t slot = (now - t0) * fps / g_freq; const int64_t wait = useWgc ? wgLate : gsHook ? gsLag * fps / g_freq + 3 : 0; if (slot - n > wait) { lt.skipped(slot - n); n = slot; } }
        lt.begin(now, g_capView.load(std::memory_order_relaxed));
        bool gpuWork = false;
        look(now); gsTick(now);
        { const int ga = gsHookWait ? 3 : gsCur; if (g_gsActive.load(std::memory_order_relaxed) != ga) g_gsActive.store(ga); }
        if (nextK >= 0 && nextK <= n) {                         // the image that came in early for this slot
            ctx->CopyResource(bgra, nextTex); nextK = -1; have = dirty = gpuWork = true; patchValid = false; frameGen++; if (swMode) swRequest(n);
        }
        keepScreen(now);
        // Windows Graphics Capture that never delivered a first image (2 s): Desktop Duplication instead, or the buffer stays empty
        if (useWgc && !have && now - t0 > 2 * g_freq) {
            wgOff(); pol.wgc = false; pol.next = 0; newSource();
            postStatus(L"Windows Graphics Capture delivered no image - using Desktop Duplication for this session.");
            fprintf(stderr, "capture: no image from Graphics Capture in 2 s, Desktop Duplication for now\n"); fflush(stderr);
        }
        // this slot is final half a slot after its time, or as soon as an image for a later slot arrives
        const int64_t dl = t0 + n * g_freq / fps + g_freq / (2 * fps);
        if (useWgc) {                                           // queued updates: sleep to the slot's end, then take every one made by then
            if (wPend && wPendK <= n) { takeWgc(wPend, gpuWork); wPend.reset(); wPendK = -1; }
            if (!wPend) {
                sleepUntil(dl);
                CP<wgc::Frame> f;
                while (wg.next(f)) {
                    const int64_t k = slotOf(wgc::MonitorCapture::qpcOf(f, g_freq));
                    if (k > n) { wPend.p = f.p; f.p = nullptr; wPendK = k; break; }   // the next slot's: kept for it
                    takeWgc(f, gpuWork);
                }
            }
        } else if (nextK < 0) for (;;) {
            now = qpc(); if (!dup || now >= dl) break;
            const UINT ms = (UINT)((dl - now) * 1000 / g_freq);
            const int r = acquire(ms, gpuWork);
            if (r == 2 || r < 0) break;
            if (ms == 0 && r == 0) { sleepUntil(dl); if (dup && acquire(0, gpuWork) < 0) {} break; }
        }
        if (!useWgc && !dup) sleepUntil(dl + (gsHook ? gsLag : 0));
        if (gsHook) takeHook(gpuWork);
        now = qpc();
        lt.waited(now);
        loopCount++;
        // ahead of everything on the GPU only while a game is in front; on the desktop as any app: ahead of Windows' own drawing
        // of the screen, a pointer that Windows draws itself (big or custom pointers, HDR) waited for Clipper and lagged
        if (const int gp = gameFront() ? 7 : 0; gp != gpuPrio) {
            gpuPrio = gp; CP<IDXGIDevice> xd; if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&xd))) xd->SetGPUThreadPriority(gp);
        }
        if (now - fpsWin >= g_freq) { liveFps = (int)(fpsCount * g_freq / (now - fpsWin)); dgLoop = (int)(loopCount * g_freq / (now - fpsWin)); mergedPerS = (int)(dgMerged.exchange(0) * g_freq / (now - fpsWin)); fpsCount = 0; loopCount = 0; fpsWin = now; } // new frames Windows gave us
        // ---- the pointer. Desktop Duplication says itself when it changes; a game's own frames (hook) and Graphics Capture without its pointer say
        // nothing about it: Windows is asked at every frame (ptr.asks). Whatever the source, one that Windows isn't showing is never drawn.
        if (curOn) {
            if (const bool asks = gsHook || (useWgc && wg.cursorOff); asks != ptr.asks) { ptrForget(asks); curDirty = true; }
            const bool look = now - softCheckT > g_freq / 30; CURSORINFO ci{}; ci.cbSize = sizeof ci;
            const bool got = (ptr.asks || look || swMode) && GetCursorInfo(&ci) && ci.hCursor, shown = got && (ci.flags & CURSOR_SHOWING) && !(ci.flags & 2 /*CURSOR_SUPPRESSED*/);
            kx = ky = 1; if (gsHook && gsCli.cx > 0 && gsCli.cy > 0) { kx = (float)srcW / gsCli.cx; ky = (float)srcH / gsCli.cy; }
            auto inPic = [&](POINT p) { return POINT{(LONG)std::lround((p.x - outOrg.x) * kx) - curHot.x, (LONG)std::lround((p.y - outOrg.y) * ky) - curHot.y}; };
            if (ptr.asks) {
                // (its image: when the handle changes, and four times a second - some apps change the image behind the same handle. One that can't be
                //  read isn't drawn - unless it's the one that was read before)
                if (shown && (ci.hCursor == wpBad ? now - wpAt > g_freq / 10 : ci.hCursor != wpCur || now - wpAt > g_freq / 4)) { wpAt = now; if (wpShape(ci.hCursor)) { wpCur = ci.hCursor; wpBad = nullptr; } else if (ci.hCursor != wpCur || !curSRV) { wpCur = nullptr; wpBad = ci.hCursor; } }
                const bool vis = shown && wpCur == ci.hCursor && curSRV;
                if (vis) { POINT at = ci.ptScreenPos; if (gsHook && gsLag > g_freq / 250) ptrThen(t0 + n * g_freq / fps, at); const POINT np = inPic(at); if (np.x != ptrPos.x || np.y != ptrPos.y) { ptrPos = np; curDirty = true; } }
                if (ptr.say(vis)) curDirty = true;
            } else {
                // software pointer (see swMode): its image can change every frame (WacOS grows it when shaken)
                if (swMode && got && (ci.hCursor != swCur || swMiss > 0 || ++swTick % 3 == 0)) swShape(ci.hCursor);
                if (look) {
                    if (ptr.look(shown)) curDirty = true;
                    bool onThis = false;
                    if (shown) { DXGI_OUTPUT_DESC od{}; if (output && SUCCEEDED(output->GetDesc(&od))) { const RECT& r = od.DesktopCoordinates; onThis = ci.ptScreenPos.x >= r.left && ci.ptScreenPos.x < r.right && ci.ptScreenPos.y >= r.top && ci.ptScreenPos.y < r.bottom; } }
                    if (ptr.shows()) { softSince = 0; if (swMode) { swMode = false; swVis = false; } }      // a real hardware pointer again
                    else if (shown && onThis) { if (!softSince) softSince = now; if (!swMode && (useWgc || now - softSince > g_freq / 20) && srcFmt == DXGI_FORMAT_B8G8R8A8_UNORM) { swMode = true; swShape(ci.hCursor); } }   // (this Windows' Graphics Capture always has it in the picture)
                    if (swMode && (!shown || !onThis)) swVis = false;
                }
                if (liveOk && ptr.shows()) {                    // Desktop Duplication: the live position for this frame
                    POINT cp;
                    if (GetCursorPos(&cp)) {
                        const POINT np = inPic(cp);
                        if (np.x != lastLive.x || np.y != lastLive.y) { lastLive = np; lastMoveT = now; }
                        else if (dxSeen && now - lastMoveT > g_freq / 20) {     // at rest 50 ms: DXGI has caught up, check the mapping
                            bool agree = std::abs(dxPos.x - np.x) <= 1 && std::abs(dxPos.y - np.y) <= 1;
                            if (agree != liveCal) { liveCal = agree; if (!agree) { ptrPos = dxPos; curDirty = true; } }
                        }
                        if (liveCal && (np.x != ptrPos.x || np.y != ptrPos.y)) { ptrPos = np; curDirty = true; }
                    }
                }
            }
            if (look) softCheckT = now;
        }
        if (have) {
            dgFrames++; bool tooSlow = false;
            const bool ovCh = ovPoll();
            if (dirty || curDirty || ovCh) { ovDraw(); if (curOn) drawCursor(); dirty = curDirty = false; ver++; gpuWork = true; }
            if (curOn) {                                        // where the cursor is in this frame (exact), for frame blending later
                if (swMode) swCollect(false);                   // where Windows painted it (found a frame or two later; patched in)
                std::lock_guard<std::mutex> l(cm);
                POINT lp{INT32_MIN, 0}, sp{0, 0}; const int64_t lt = qpc(); { POINT cp; if (GetCursorPos(&cp)) { const POINT hot = swMode && swT ? swT->hot : curHot; lp = {(LONG)std::lround((cp.x - outOrg.x) * kx) - hot.x, (LONG)std::lround((cp.y - outOrg.y) * ky) - hot.y}; sp = cp; } }
                const int geo = (int)geos.size() - 1;
                if (swMode) curQ.push_back({n, (int)swPainted.x, (int)swPainted.y, swId, swVis && swId != 0 ? 1 : 0, g_rawX.load(), g_rawY.load(), (int)lp.x, (int)lp.y, lt, (int)sp.x, (int)sp.y, geo, kx, ky});   // patched when the readback is in
                else curQ.push_back({n, (int)ptrPos.x, (int)ptrPos.y, curShapeId, ptrIn ? PTR_PAINTED : 0, g_rawX.load(), g_rawY.load(), (int)lp.x, (int)lp.y, lt, (int)sp.x, (int)sp.y, geo, kx, ky});
                while (!curQ.empty() && curQ.front().n < n - keep) curQ.pop_front();
            }
            lt.mark(LoopTimes::Draw);
            if (mfe) {                                          // Windows' hardware encoder (AMD / Intel)
                int sl = (int)(nSent % npool);
                // this slot's texture is free once the frame it held last has come out of the encoder, and the encoder takes a frame
                // when it has asked for one. Both can take a moment (its signals come through callbacks): wait for them, but only as
                // long as there's time before the next frame is due - that time is slept through anyway, so the game never waits
                // (Graphics Capture: Windows keeps what comes meanwhile, so nearly as long as that lasts)
                const int64_t nextDue = t0 + (n + (useWgc ? std::max<int64_t>(1, wgLate - 1) : 1) + (gsHook ? gsLag * fps / g_freq : 0)) * g_freq / fps, asked = qpc();
                auto msLeft = [&] { const int64_t left = nextDue - qpc(); return left > 0 ? (int)(left * 1000 / g_freq) : 0; };
                const bool slotFree = (nSent < npool || mfe->nOut >= nSent - npool + 1 || mfe->waitOut(nSent - npool + 1, msLeft()))
                                      && (mfe->wantsInput() || mfe->waitInput(msLeft()));
                const int64_t got48 = qpc();
                if (slotFree) {
                    if (slotVer[sl] != ver) {
                        convert(outV[sl], nv12[sl], encW, encH, RECT{dstX, dstY, dstX + dstW, dstY + dstH});
                        slotVer[sl] = ver; gpuWork = true;
                    }
                    if (!previewBgra(t0 + n * g_freq / fps, gpuWork)) { ID3D11Texture2D* pv = previewScaled(); capPreview(pv ? pv : nv12[sl]); }
                    if (gpuWork) ctx->Flush();
                    if (mfe->encode(nv12[sl], n)) { nSent++; dgSent++; }
                    else if (dev->GetDeviceRemovedReason() != S_OK) askRestart(L"GPU driver was reset - restarting capture.");
                    else if (!encErr) { encErr = true; std::wstring e = mfe->err.empty() ? std::wstring(L"the hardware encoder failed.") : mfe->err; { std::lock_guard<std::mutex> l(dgM); dgErr = e; } postStatus(L"ERROR: " + e); }
                } else if (gpuWork) ctx->Flush();
                tooSlow = lag.frame(qpc(), slotFree ? got48 - asked : g_freq / fps);
                mfDrain(tmp, keep, false);
            } else {
            int sl = (int)(nSent % npool);
            const int64_t asked = qpc(); bool stuck = false;
            if (nvAsync) {                                      // its slot's last frame is out: normally long ago
                for (int w = 0; !nvo.room(nSent, 50) && run && w < 20; w++) {}
                if (nSent - nvo.out < npool) { if (mapped[sl]) { nv.nvEncUnmapInputResource(enc, mapped[sl]); mapped[sl] = nullptr; } }
                else stuck = true;
            } else if (mapped[sl]) drain(tmp, keep, nSent - npool + 1);    // collect the oldest output to free this slot
            tooSlow = lag.frame(qpc(), qpc() - asked);
            lt.mark(LoopTimes::Drain);
            bool took = false; NVENCSTATUS mapErr = NV_ENC_SUCCESS;
            if (!mapped[sl]) {
                if (slotVer[sl] != ver) {                       // only convert if this slot holds an older image
                    convert(outV[sl], nv12[sl], encW, encH, RECT{dstX, dstY, dstX + dstW, dstY + dstH});
                    slotVer[sl] = ver; gpuWork = true;
                }
                lt.mark(LoopTimes::Submit);
                if (!previewBgra(t0 + n * g_freq / fps, gpuWork)) { ID3D11Texture2D* pv = previewScaled(); capPreview(pv ? pv : fmt444 ? nullptr : nv12[sl]); }
                lt.mark(LoopTimes::View);
                if (gpuWork) ctx->Flush();                      // submit now; also lets D3D free released objects
                lt.mark(LoopTimes::Submit);
                NV_ENC_MAP_INPUT_RESOURCE mp{}; mp.version = NV_ENC_MAP_INPUT_RESOURCE_VER; mp.registeredResource = reg[sl];
                if ((mapErr = nv.nvEncMapInputResource(enc, &mp)) == NV_ENC_SUCCESS) {
                    mapped[sl] = mp.mappedResource;
                    NV_ENC_PIC_PARAMS pp{}; pp.version = NV_ENC_PIC_PARAMS_VER;
                    pp.inputWidth = encW; pp.inputHeight = encH; pp.inputPitch = encW;
                    pp.inputBuffer = mp.mappedResource; pp.bufferFmt = mp.mappedBufferFmt;
                    pp.pictureStruct = NV_ENC_PIC_STRUCT_FRAME; pp.outputBitstream = bs[sl]; pp.inputTimeStamp = (uint64_t)n; if (nvAsync) pp.completionEvent = ev[sl];
                    NVENCSTATUS es = nv.nvEncEncodePicture(enc, &pp);
                    if (es == NV_ENC_SUCCESS || es == NV_ENC_ERR_NEED_MORE_INPUT) {
                        nSent++; dgSent++; took = true;
                        if (nvAsync) { if (es == NV_ENC_SUCCESS) nvo.push(nSent); }
                        else if (es == NV_ENC_SUCCESS) { nReady = nSent; drain(tmp, keep, nSent - (npool - bframes - 1)); }  // fetch outputs ~40 ms late: by then they're done
                    } else {
                        nv.nvEncUnmapInputResource(enc, mapped[sl]); mapped[sl] = nullptr;
                        if (dev->GetDeviceRemovedReason() != S_OK) askRestart(L"GPU driver was reset - restarting capture.");
                        else if (!encErr) { encErr = true; std::wstring e = fmt(L"NVENC encode failed (%d).", (int)es); { std::lock_guard<std::mutex> l(dgM); dgErr = e; } postStatus(L"ERROR: " + e); }
                    }
                }
            }
            lt.mark(LoopTimes::Encode);
            // NVENC refusing every frame (a slot it never gives back, or mapping failing) used to go unnoticed: the buffer stayed
            // empty while capture looked fine. Half a second of that: say why and start the encoder over.
            if (took) encStall = 0;
            else if ((encStall = stuck ? std::max(30, fps / 2) : encStall + 1) == std::max(30, fps / 2)) {
                std::wstring e = mapped[sl] ? fmt(L"NVENC stopped returning frames (slot %d of %d held, %lld sent, %lld out)", sl, npool, (long long)nSent, (long long)(nvAsync ? nvo.out.load() : nGot))
                                            : fmt(L"NVENC refused the frames (map error %d)", (int)mapErr);
                { std::lock_guard<std::mutex> l(dgM); dgErr = e; }
                if (nvAsync && nvo.out == 0) g_nvSync = true;    // (not one event came)
                if (dev->GetDeviceRemovedReason() != S_OK) askRestart(L"GPU driver was reset - restarting capture.");
                else if (g_restarts < 3 || GetTickCount64() - g_lastRestartT > 30000) askRestart((e + L" - restarting capture.").c_str());   // not in a loop
            }
            }
            if (tooSlow) {                                      // (not while a blur or a save uses the encoder too: that passes)
                lag.reset();
                if (!g_blendRunning && !encoderShared() && pickFit(!mfe, true)) {
                    fprintf(stderr, "capture: the encoder can't keep up with %d fps at %dx%d (preset %d, %d B-frames), a lighter setting from now on\n", fps, encW, encH, fit.preset, bframes); fflush(stderr);
                    if (!recOn()) askRestart(L"The encoder couldn't keep up with this frame rate - a faster encoder setting is used now.");   // (a running recording isn't cut: the next one has it)
                }
            }
        } else if (gpuWork) ctx->Flush();
        lt.end();
        n++;
    }
    lt.report();
    gsHookOff(); g_gsActive = 0;
    if (useWgc) { wPend.reset(); wg.stop(); }                  // ends on the thread it ran on
    if (enc && nSent > (nvAsync ? nvo.out.load() : nGot)) {                                 // flush frames still held for B-frame reordering
        NV_ENC_PIC_PARAMS pp{}; pp.version = NV_ENC_PIC_PARAMS_VER; pp.encodePicFlags = NV_ENC_PIC_FLAG_EOS; if (nvAsync) pp.completionEvent = evEnd;
        if (nv.nvEncEncodePicture(enc, &pp) == NV_ENC_SUCCESS) { nReady = nSent; if (nvAsync) nvo.push(nSent); }
    }
    if (enc && !nvAsync) drain(tmp, keep, nSent);
    nvo.finish();
    g_fullFront = false; setGpuPriority(!g_blendRunning);
    if (mfe) mfDrain(tmp, keep, true);                                // the frames still in Windows' encoder
    if (tmr) CloseHandle(tmr);
    if (coarse) timeEndPeriod(1);
}

// All frames sent so far are encoded: collect them in order (decode order; PTS comes back in outputTimeStamp).
void Recorder::drain(std::vector<uint8_t>& tmp, int64_t keep, int64_t upTo) {
    for (; nGot < upTo && nGot < nReady; nGot++) {
        int k = (int)(nGot % npool);
        NV_ENC_LOCK_BITSTREAM lb{}; lb.version = NV_ENC_LOCK_BITSTREAM_VER; lb.outputBitstream = bs[k];
        if (nv.nvEncLockBitstream(enc, &lb) == NV_ENC_SUCCESS) {
            const auto idx = (int64_t)lb.outputTimeStamp; const bool key = lb.pictureType == NV_ENC_PIC_TYPE_IDR;
            mkv_annexb_to_len((const uint8_t*)lb.bitstreamBufferPtr, lb.bitstreamSizeInBytes, tmp);
            nv.nvEncUnlockBitstream(enc, bs[k]);
            if (!tmp.empty()) storePkt(tmp.data(), tmp.size(), idx, key, keep);
            else postStatus(L"Encoder returned an empty frame. Check the saved clip for gaps.");
        } else {
            postStatus(L"NVENC failed to return a frame. Check the saved clip for gaps.");
        }
        if (mapped[k]) { nv.nvEncUnmapInputResource(enc, mapped[k]); mapped[k] = nullptr; }
    }
}

static IMMDevice* openAudioDevice(IMMDeviceEnumerator* en, const std::wstring& spec, bool& loopback, std::wstring& name) {
    IMMDevice* d = nullptr;
    if (spec == L"out:default") { en->GetDefaultAudioEndpoint(eRender, eConsole, &d); loopback = true; }
    else if (spec == L"in:default") { en->GetDefaultAudioEndpoint(eCapture, eConsole, &d); loopback = false; }
    else if (spec.rfind(L"id:", 0) == 0 && SUCCEEDED(en->GetDevice(spec.c_str() + 3, &d))) {
        CP<IMMEndpoint> ep; EDataFlow fl = eCapture;
        if (FAILED(d->QueryInterface(__uuidof(IMMEndpoint), (void**)&ep)) || FAILED(ep->GetDataFlow(&fl))) { d->Release(); return nullptr; }
        loopback = fl == eRender;
    }
    if (d) {
        CP<IPropertyStore> ps;
        if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps))) {
            PROPVARIANT pv; PropVariantInit(&pv);
            if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR) name = pv.pwszVal;
            PropVariantClear(&pv);
        }
    }
    return d;
}

void Recorder::audioLoop(AudioTrack* t) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD task = 0; HANDLE mm = AvSetMmThreadCharacteristicsW(L"Audio", &task);
    CP<IMMDeviceEnumerator> en;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&en);
    CP<IAudioClient> ac; CP<IAudioCaptureClient> cc;
    bool locked = false;                 // track format is fixed for the session
    int rate = 48000, ch = 2;            // always stereo 48 kHz (every track the same: see open())
    bool devOK = false; int devFmt = AC_F32, devCh = 2, devRate = 48000, srcRate = 48000;
    int64_t written = 0, nextTry = 0, pendStart = 0;
    const int flow = t->spec == L"out:default" ? 0 : t->spec == L"in:default" ? 1 : -1;
    unsigned gen = flow >= 0 ? g_defGen[flow].load() : 0;
    std::vector<int16_t> pend; pend.reserve(48000 / 20 * 2 + 16);
    AudioConverter cv;
    // real-rate check: some Bluetooth/USB drivers deliver audio at a different rate than they report
    double drift=0;
    int64_t measStart = 0, measFrames = 0; int pendingRate = 0, pendingHits = 0;
    std::shared_ptr<DiskRing> rg = ring;                       // audio goes to the disk buffer too (when enabled)
    MonoMixer mono;                                            // mono tracks (see audiodec.h)
    Declick edge;
    auto flushPend = [&]() {
        int peak=0;
        const int volume=t->gain.load(std::memory_order_relaxed);
        for(auto& sample:pend){
            if(volume!=100){ const int v=(int)sample*volume; sample=(int16_t)std::clamp((v+(v<0?-50:50))/100,-32768,32767); }   // (to the nearest: cutting towards zero bends the quiet end)
            peak=std::max(peak,std::abs((int)sample));
        }
        t->level=std::max(t->level.load()*3/4, std::min(100,peak*100/32767));
        auto p = std::make_shared<APkt>(); p->start = pendStart;
        uint64_t off = 0; uint32_t bytes = (uint32_t)(pend.size() * 2);
        if (rg && rg->append(pend.data(), bytes, off)) { p->off = off; p->bytes = bytes; pend.clear();
            if (rg->jr.p && t->ringId <= (int)keep::kTracks) { keep::Track& k = rg->jr.p->track[t->ringId - 1]; if (!k.rate) { const std::string nm = utf8(t->name).substr(0, sizeof k.name - 1); memcpy(k.name, nm.c_str(), nm.size() + 1); k.ch = ch; k.flac = !s.audioPcm && ch <= 8; k.rate = rate; }
                             rg->jr.packet(1 + (uint32_t)t->ringId, pendStart, off, bytes); } }
        else { p->d.swap(pend); pend.clear(); }                // RAM (or disk write failed)
        std::lock_guard<std::mutex> l(t->m);
        t->q.push_back(std::move(p));
        int64_t lim = written - ((int64_t)(s.clipSec + 1) * rate + rate / 2);   // same window as video + encoder latency
        while (!t->q.empty()) {
            auto& f = t->q.front();
            if (f->start + f->frames(ch) < lim || (f->d.empty() && rg && !rg->valid(f->off))) t->q.pop_front(); else break;
        }
        if (rg) { uint64_t fl = UINT64_MAX; for (auto& f : t->q) if (f->d.empty()) { fl = f->off; break; } if (fl != UINT64_MAX) rg->setFloor(t->ringId, fl); }
    };
    auto push = [&](const int16_t* d, int64_t fr) {           // d == nullptr -> silence; stored in ~50 ms blocks
        const int64_t blockF = std::max(1, rate / 20);
        while (fr > 0) {
            if (pend.empty()) pendStart = written;
            int64_t k = std::min(fr, std::max<int64_t>(1, blockF - (int64_t)pend.size() / ch));
            size_t o = pend.size(); pend.resize(o + (size_t)k * ch);
            if (d) { memcpy(&pend[o], d, (size_t)k * ch * 2); d += k * ch; edge.sound(&pend[o], k, ch); }
            else { memset(&pend[o], 0, (size_t)k * ch * 2); edge.silence(&pend[o], k, ch); }
            written += k; fr -= k;
            if ((int64_t)pend.size() / ch >= blockF) flushPend();
        }
    };
    auto open = [&]() -> bool {
        cc.reset(); ac.reset();
        bool loop = false; std::wstring name;
        CP<IMMDevice> d; d.p = en ? openAudioDevice(en, t->spec, loop, name) : nullptr;
        if (!d) return false;
        { std::lock_guard<std::mutex> l(t->m); if (t->name.empty()) t->name = name; }
        WAVEFORMATEX* wf = nullptr;
        if (FAILED(d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&ac)) || FAILED(ac->GetMixFormat(&wf)) ||
            FAILED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, loop ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0, 5000000 /*500 ms*/, 0, wf, nullptr))) {
            if (wf) CoTaskMemFree(wf);
            ac.reset(); return false;
        }
        bool devFloat = wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
        if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) devFloat = ((WAVEFORMATEXTENSIBLE*)wf)->SubFormat.Data1 == 3;
        int devBits = wf->wBitsPerSample, align = wf->nBlockAlign;
        devCh = std::max<int>(1, wf->nChannels); devRate = std::max<int>(1, (int)wf->nSamplesPerSec);
        CoTaskMemFree(wf);
        devFmt = devFloat ? AC_F32 : devBits == 16 ? AC_S16 : devBits == 24 ? AC_S24 : AC_S32;
        devOK = (devFloat ? devBits == 32 : (devBits == 16 || devBits == 24 || devBits == 32)) && align == devCh * devBits / 8;
        // Every track is standard stereo at 48 kHz, fixed for the session - also for devices running at 44.1 kHz: editors like
        // DaVinci Resolve play all tracks of a file at the first track's rate, so a 44.1 kHz track 1 made every 48 kHz track
        // ~8% slow and low. Anything else (44.1/96 kHz, mono mics, 5.1/7.1, Bluetooth 16 kHz) goes through the resampler.
        if (!locked) {
            rate = 48000; ch = 2;
            locked = true; std::lock_guard<std::mutex> l(t->m); t->rate = rate; t->ch = ch;
        }
        t->loopback = loop; t->liveRate = devRate; t->liveCh = devCh; t->realRate = 0;
        srcRate = devRate; cv.setup(srcRate, devCh, devFmt, rate, ch);
        drift=0; measStart = 0; measFrames = 0; pendingRate = 0;
        if (FAILED(ac->GetService(__uuidof(IAudioCaptureClient), (void**)&cc)) || FAILED(ac->Start())) { cc.reset(); ac.reset(); return false; }
        return true;
    };
    if (!open()) { locked = true; nextTry = qpc() + g_freq; }  // keep 48k stereo silence, retry each second

    while (run) {
        if (flow >= 0 && g_defGen[flow].load() != gen) {      // Windows switched the default device: follow it
            gen = g_defGen[flow].load();
            if (ac) ac->Stop();
            cc.reset(); ac.reset(); nextTry = 0; t->liveRate = 0; t->liveCh = 0;
        }
        if (!ac && qpc() >= nextTry) { if (!open()) nextTry = qpc() + g_freq; }
        if (rg) rg->prepare();                                 // (memory for the buffer, ahead of the capture that fills it)
        Sleep(40);                                             // 500 ms device buffer, so ~25 wakeups/s is plenty
        if (ac) {
            UINT32 pk = 0; HRESULT hr; int64_t got = 0; bool brk = false;
            while (SUCCEEDED(hr = cc->GetNextPacketSize(&pk)) && pk) {
                BYTE* data; UINT32 fr; DWORD fl; UINT64 dpos, qpos;
                hr = cc->GetBuffer(&data, &fr, &fl, &dpos, &qpos);
                if (FAILED(hr)) break;
                got += fr; if (fl & (AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY | AUDCLNT_BUFFERFLAGS_SILENT)) brk = true;
                int64_t m = 0;
                if (fr && devOK) m = cv.process(data, fr, (fl & AUDCLNT_BUFFERFLAGS_SILENT) != 0);
                else if (fr) { m = (int64_t)fr * rate / srcRate; cv.out.assign((size_t)m * ch, 0); }  // unsupported sample type: silence
                cc->ReleaseBuffer(fr);
                if (m <= 0) continue;
                int64_t diff = 0;
                if (!(fl & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) && qpos) diff = ((int64_t)qpos - t0hns) * rate / 10000000 - written;
                if (diff > 2 * rate || diff < -rate * 3 / 10) diff = 0;      // implausible timestamp: don't trust it
                int64_t tol = rate / 50, skip = 0;
                // Follow WASAPI's packet clock, never its bursty wall-clock delivery.
                // A four-second servo removes slow skew; hard gaps still take the old path.
                bool validClock=qpos && !(fl&(AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR|AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY));
                if(validClock && std::abs(diff)<tol) {
                    const double want=std::max(-0.002,std::min(0.002,diff/(rate*4.0)));
                    drift+=(want-drift)*std::min(1.0,fr/(srcRate*0.75));
                    if(!cv.resample && std::abs(drift)>0.00025) {
                        cv.follow(srcRate,rate);
                    }
                    if(cv.resample) cv.rs.step=(double)srcRate/rate*(1.0-drift);
                } else {
                    drift=0;
                    if(cv.resample) cv.rs.step=(double)srcRate/rate;
                }
                if (diff > tol) push(nullptr, diff);                          // gap -> silence
                else if (diff < -tol) skip = std::min<int64_t>(-diff, m);     // small overlap with our silence fill -> trim
                if (m > skip) { if (t->mono && ch == 2) mono.run16(cv.out.data() + skip * ch, m - skip, rate); push(cv.out.data() + skip * ch, m - skip); }
            }
            // Measure the real delivery rate over ~4 s of continuous audio; if it's >5% off what the device claims
            // (seen with some Bluetooth / USB drivers), convert from the measured rate instead (twice in a row to be sure).
            // Only for inputs: a loopback capture (what plays through an output, incl. virtual devices like Sonar) comes from the
            // Windows mixer at exactly its stated rate, but delivers in bursts (nothing while quiet) - measuring it read too few
            // samples per second, "corrected" a 48 kHz device to 44.1 kHz and made that track ~9% slower and lower pitched.
            // Inputs: only uninterrupted stretches count (no gap, no silent / discontinuity flag), and it must hold 3 times in a row.
            if (SUCCEEDED(hr) && !t->loopback) {
                int64_t nowq = qpc();
                if (!got || brk) { measStart = 0; measFrames = 0; }
                else if (!measStart) { measStart = nowq; measFrames = 0; }
                else {
                    measFrames += got;
                    double secs = (double)(nowq - measStart) / g_freq;
                    if (secs >= 4.0) {
                        int real = ac_standard_rate(measFrames / secs);
                        double ratio = (measFrames / secs) / srcRate;
                        if ((ratio > 1.05 || ratio < 0.95) && real != srcRate) {
                            if (pendingRate == real && ++pendingHits >= 3) { srcRate = real; cv.setup(srcRate, devCh, devFmt, rate, ch); t->realRate = real; pendingRate = 0; pendingHits = 0; }
                            else if (pendingRate != real) { pendingRate = real; pendingHits = 1; }
                        } else { pendingRate = 0; pendingHits = 0; }
                        measStart = nowq; measFrames = 0;
                    }
                }
            }
            if (FAILED(hr)) { cc.reset(); ac.reset(); nextTry = qpc() + g_freq; t->liveRate = 0; t->liveCh = 0; } // device unplugged etc.
        }
        // keep the timeline continuous when the device delivers nothing (loopback goes quiet when nothing plays)
        int64_t target = (qpc() - t0) * rate / g_freq - rate / 5;
        // (the PC slept: hours of silence would be written in one go. What's older than the buffer reaches goes anyway: skipped)
        if (const int64_t most = (int64_t)(s.clipSec + 3) * rate; target - written > 2 * most) { if (!pend.empty()) flushPend(); written = target - most; }
        if (target > written) push(nullptr, target - written);
    }
    if (ac) ac->Stop();
    cc.reset(); ac.reset(); en.reset();
    if (mm) AvRevertMmThreadCharacteristics(mm);
    CoUninitialize();
}

std::wstring Recorder::diag() {
    size_t pk = 0, keys = 0; bool hdr = false;
    { std::lock_guard<std::mutex> l(vm); pk = vq.size(); for (auto& v : vq) keys += v->key; hdr = !hvcc.empty(); }
    std::wstring e; { std::lock_guard<std::mutex> l(dgM); e = dgErr; }
    std::wstring r = fmt(L"[capture %s, %lld frames captured, %lld sent to %s, %zu encoded in the buffer, %zu keyframes, stream header %s, screen %d new fps (%d/s merged by Windows), capture loop %d/s of %d%s%s%s]",
        run ? (useWgc ? L"running (Windows Graphics Capture)" : L"running (Desktop Duplication)") : L"stopped", (long long)dgFrames.load(), (long long)dgSent.load(), encName.empty() ? L"the encoder" : encName.c_str(), pk, keys, hdr ? L"ok" : L"missing", liveFps.load(), mergedPerS.load(), dgLoop.load(), s.fps, swMode ? L", Mac-style pointer mode" : L"",
        e.empty() ? L"" : L", error: ", e.c_str());
    if (run && dgFrames == 0) r += L" - no desktop image has come in: Windows isn't giving Clipper this screen (wrong monitor picked, or another app is capturing it exclusively)";
    else if (run && dgSent == 0) r += L" - frames come in but the encoder takes none";
    else if (run && pk == 0) r += L" - the encoder takes frames but returns nothing";
    else if (run && keys == 0) r += L" - no keyframe yet";
    if (run && dgLoop > 0 && dgLoop < s.fps * 3 / 4) r += L" - the capture loop can't keep up";
    if (g_restarts) r += fmt(L" [capture restarted %d times since Clipper opened, last %.0f s ago: %s]", g_restarts, (GetTickCount64() - g_lastRestartT) / 1000.0, g_lastRestart.c_str());
    return r;
}
static void engPublish(int i, const uint8_t* y, const uint8_t* uv, int pitch, int w, int h, int64_t t, int item = 0);
void Recorder::capPreview(ID3D11Texture2D* src) {
    if (!g_capView.load(std::memory_order_relaxed) || !src) {
        if (pvStage[0] || pvStage[1]) {
            pvStage[0].reset(); pvStage[1].reset();
            pvPend[0] = pvPend[1] = false;
            std::vector<uint8_t>().swap(pvY); std::vector<uint8_t>().swap(pvUV);
        }
        return;
    }
    // 1.48: as often as the window's monitor refreshes (never above the recording's own rate), at full size when the app
    // draws it on the GPU; the copy waits on nothing, so capture never does
    const int hz = std::max(1, std::min(g_pvHz.load(std::memory_order_relaxed) > 0 ? g_pvHz.load(std::memory_order_relaxed) : 30, std::max(1, s.fps)));
    const int64_t now = qpc(); if (now - pvLast < g_freq / hz - g_freq / 4000) return; pvLast = now;
    const int r = pvIdx ^ 1;
    if (pvPend[r] && pvStage[r]) {                                     // the copy made last time: read, shrink, publish
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(ctx->Map(pvStage[r], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) {
            D3D11_TEXTURE2D_DESC d; pvStage[r]->GetDesc(&d);
            const int maxW = std::max(320, g_pvMaxW.load(std::memory_order_relaxed));
            const int W = (int)d.Width, H = (int)d.Height, f = std::max(1, (W + maxW - 1) / maxW);   // at most the view's width
            const int w2 = (W / f) & ~1, h2 = (H / f) & ~1;
            if (f == 1) {
                // Already at preview size. Publish the mapped planes without a staging vector.
                auto y = static_cast<const uint8_t*>(m.pData);
                engPublish(2, y, y + (size_t)m.RowPitch*H, (int)m.RowPitch, w2, h2, now);
                ctx->Unmap(pvStage[r], 0);
            } else {
            pvY.resize((size_t)w2 * h2); pvUV.resize((size_t)w2 * (h2 / 2));
            const uint8_t* Y = (const uint8_t*)m.pData; const uint8_t* UV = Y + (size_t)m.RowPitch * H; const size_t P = m.RowPitch;
            const int ff = f * f;
            for (int y = 0; y < h2; y++) for (int x = 0; x < w2; x++) {
                int sum = 0; for (int dy = 0; dy < f; dy++) { const uint8_t* row = Y + (size_t)(y * f + dy) * P + (size_t)x * f; for (int dx = 0; dx < f; dx++) sum += row[dx]; }
                pvY[(size_t)y * w2 + x] = (uint8_t)(sum / ff);
            }
            for (int y = 0; y < h2 / 2; y++) for (int x = 0; x < w2 / 2; x++) {
                int su = 0, sv = 0; for (int dy = 0; dy < f; dy++) { const uint8_t* row = UV + (size_t)(y * f + dy) * P + (size_t)x * f * 2; for (int dx = 0; dx < f; dx++) { su += row[2 * dx]; sv += row[2 * dx + 1]; } }
                pvUV[(size_t)y * w2 + 2 * x] = (uint8_t)(su / ff); pvUV[(size_t)y * w2 + 2 * x + 1] = (uint8_t)(sv / ff);
            }
            ctx->Unmap(pvStage[r], 0);
            engPublish(2, pvY.data(), pvUV.data(), w2, w2, h2, now);
            }
            pvPend[r] = false;
        }
    }
    if (pvStage[pvIdx]) {   // (a new size - the view was resized, or scaling began: copies made afresh)
        D3D11_TEXTURE2D_DESC a, b; pvStage[pvIdx]->GetDesc(&a); src->GetDesc(&b);
        if (a.Width != b.Width || a.Height != b.Height || a.Format != b.Format) { pvStage[0].reset(); pvStage[1].reset(); pvPend[0] = pvPend[1] = false; }
    }
    if (!pvStage[pvIdx]) {
        D3D11_TEXTURE2D_DESC d; src->GetDesc(&d);
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0; d.MipLevels = 1; d.ArraySize = 1;
        if (FAILED(dev->CreateTexture2D(&d, nullptr, &pvStage[pvIdx]))) { pvStage[pvIdx].reset(); return; }
    }
    ctx->CopyResource(pvStage[pvIdx], src); pvPend[pvIdx] = true; pvIdx ^= 1;
}
bool Recorder::snapshot(MkvJob& j, std::shared_ptr<DiskRing>& rg,int seconds,int64_t anchor) {
    if (!run && vq.empty()) return false;
    rg = ring;
    j.w = encW; j.h = encH; j.fps = s.fps;
    {
        std::lock_guard<std::mutex> l(vm);
        j.hvcc = hvcc; j.avc = avc;
        if (vq.empty() || j.hvcc.empty()) return false;               // (Windows' encoder: not until its first keyframe)
        int64_t newest = 0;
        for (size_t i = vq.size() > 8 ? vq.size() - 8 : 0; i < vq.size(); i++) newest = std::max(newest, vq[i]->idx);
        int64_t target = anchor>=0 ? anchor : newest - (int64_t)seconds*s.fps;
        int best = -1;                                           // keyframe nearest to the requested start
        for (size_t i = 0; i < vq.size(); i++)
            if (vq[i]->key && (best < 0 || std::llabs(vq[i]->idx - target) < std::llabs(vq[best]->idx - target))) best = (int)i;
        if (best < 0) return false;
        j.video.assign(vq.begin() + best, vq.end());
    }
    int64_t v0 = j.video.front()->idx, v1 = v0 + 1;
    for (auto& v : j.video) v1 = std::max(v1, v->idx + 1);
    if (curOn) { PtrMark st; std::vector<CursorData> ps; ptrTake(st, v0, v1, true, true, ps); j.cursorBlob = ptrWhole(std::move(ps), v0, v1, s.fps); }
    for (auto& t : tracks) {
        MkvAudioTrack a;
        std::lock_guard<std::mutex> l(t->m);
        a.rate = t->rate; a.ch = t->ch; a.name = utf8(t->name);
        a.flac = !s.audioPcm && a.ch <= 8;                      // both choices are lossless
        int64_t s0 = v0 * a.rate / s.fps, s1 = v1 * a.rate / s.fps;
        for (auto& c : t->q) if (c->start + c->frames(a.ch) > s0 && c->start < s1) a.pk.push_back(c);
        j.audio.push_back(std::move(a));
    }
    return true;
}

// ---------------------------------------------------------------- GUI
enum { IDC_MON = 100, IDC_RES, IDC_FPS, IDC_BR, IDC_PRESET, IDC_LEN, IDC_HK, IDC_DIR, IDC_BROWSE,
       IDC_TRACKS, IDC_DEVS, IDC_ADD, IDC_REM, IDC_APPLY, IDC_CLIP, IDC_OPEN, IDC_STATUS, IDC_CURSOR, IDC_RC, IDC_CQ, IDC_DISK, IDC_AFMT, IDC_BLEND, IDC_BLURCFG, IDC_DELORIG, IDC_CFGSEL, IDC_HQ, IDC_CLIPONOFF, IDC_AUTO, IDC_AUTOCFG,
       IDC_QUEUE, IDC_ADDFILES, IDC_TAB_CLIPS, IDC_QREMOVE, IDC_QCLEAR, IDC_EXPLORER, IDC_AV1, IDC_PATHDBG, IDC_WATCH, IDC_WATCHDIR, IDC_WATCHBR,
       IDC_TAB_LIB, IDC_COPYRES, IDC_OUTPRESET, IDC_TAB_REC, IDC_RECSTATE, IDC_CLIPSLBL, IDC_TRKMONO, IDC_TRKWAV, IDC_RESOLVE, IDC_RESKEY, IDC_RECKEY, IDC_RECORD, IDC_HWINFO, IDC_CODEC, IDC_CAPMETHOD, IDC_DYNBLUR, IDC_CAMAUTO, IDC_DRAGLOCK, IDC_EVENTIME, IDC_HUDSHARP, IDC_LINLIGHT, IDC_NOWDATE, IDC_CUSTOMMB, IDC_BLENDKEEP, IDC_NOBLOCKS, IDC_SBQUAL, IDC_CHAIN, IDC_CHAINLIST, IDC_TURBO };
enum { IDL_TITLE = 700, IDL_SEARCH, IDL_REFRESH, IDL_LIST, IDL_OPEN, IDL_ADD, IDL_COPY, IDL_SHOW, IDL_DELETE, IDL_WAVS, IDL_RESOLVE, IDL_CLEARWAVS, IDL_INFO, IDL_DELNOW };
enum { IDE_PANE0 = 500, IDE_PANE1, IDE_SLIDER, IDE_TIME, IDE_PREV, IDE_NEXT, IDE_PLAY, IDE_IN, IDE_OUT, IDE_CLEAR, IDE_PREVIEW, IDE_QUARTER,
       IDE_BLUR, IDE_TRIMONLY, IDE_WAVE, IDE_TRKLBL, IDE_TRKLIST, IDE_TRKMONO, IDE_COPY, IDE_QUEUE, IDE_K4, IDE_FTON, IDE_FTYPE, IDE_LAST };
#define WM_CLIPDONE (WM_APP + 1)
static HFONT g_font;
static double g_dpi = 1.0;
static Settings g_set;
static bool g_clipOnly = false;                                       // the app's Clipping only (op cliponly): no blur, Open plays, no auto-blur
// the size an export is made to fit (MB) and the word for it in file names: the Custom size from the app's slider
static double presetMb(int pr) { return pr == kCustomPreset ? g_set.customMb : (pr > 0 && pr < kNumSizePresets ? kSizePresets[pr].mb : 0); }
static std::wstring presetTag(int pr) { return pr == kCustomPreset ? fmt(L"%dMB", (int)std::lround(g_set.customMb)) : (pr > 0 && pr < kNumSizePresets ? std::wstring(kSizePresets[pr].tag) : L""); }
static std::vector<DevItem> g_devs;
static std::vector<std::wstring> g_trackSpecs;
static std::vector<int> g_trackMono;          // parallel to g_trackSpecs
static std::atomic<int> g_saving{0}, g_busyJobs{0};
struct BusyJob { BusyJob() { ++g_busyJobs; } ~BusyJob() { --g_busyJobs; } };   // (work on a thread of its own: the engine isn't let go before it's done)
static void captureSignal(int kind);
static void savedScene48(const std::wstring&,int64_t,int64_t);
static int64_t frameTime48(const MkvJob& job,bool end) {
    if(job.video.empty())return g_rec.t0;
    int64_t slot=job.video.front()->idx;
    if(end)for(auto& frame:job.video)slot=std::max(slot,frame->idx+1);
    return g_rec.t0+slot*g_freq/std::max(1,job.fps);
}
struct ClipDone { std::wstring msg, path; int fps = 0; bool recording=false,extended=false,segment=false,pre=false; };   // pre: its popup showed at the press
static std::atomic<bool> g_blendCancel{false};
static std::thread g_blendThread;

static HWND H(int id) { return GetDlgItem(g_wnd, id); }
static int S(int v) { return (int)(v * g_dpi + 0.5); }
// Every control remembers its layout in 96-DPI units, so the whole window can be re-laid out when it moves to a monitor
// with different scaling (Windows only resizes the frame; the controls and font are ours to redo).
struct CtlPos { HWND h; int x, y, w, hgt; };
static std::vector<CtlPos> g_layout;
static std::vector<HWND> g_clipCtls, g_libCtls, g_recCtls, g_boldCtls, *g_ctlGroup = nullptr;   // the three pages (the header and status line: all)
static HFONT g_fontBold;
static int g_trkY = 0;                                      // top of the Audio group's track boxes (logical px)
static int g_parkItem = 0; static bool g_parkLib = false;   // unloaded while in a game (see park)
static int g_page = 0;                                      // 0 clips (list, editor, blur, export), 1 library, 2 recording
static HWND g_tip;                                          // hover tips for every control of the main window
static const int kClientW = 1040, kClientH = 640;  // header with the pages, the page, the status line
static HWND ctl(const wchar_t* cls, const wchar_t* txt, DWORD st, int x, int y, int w, int h, int id, DWORD ex = 0) {
    HWND c = CreateWindowExW(ex, cls, txt, WS_CHILD | WS_VISIBLE | st, S(x), S(y), S(w), S(h), g_wnd, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
    g_layout.push_back({c, x, y, w, h});
    if (g_ctlGroup) g_ctlGroup->push_back(c);
    return c;
}
static HFONT makeBold(HFONT f) { LOGFONTW lf{}; GetObjectW(f, sizeof lf, &lf); lf.lfWeight = FW_SEMIBOLD; return CreateFontIndirectW(&lf); }
// UI font for a given DPI (Windows 10 1607+: exact per-monitor metrics; older: scale the system font)
static HFONT makeFont(UINT dpi) {
    typedef BOOL(WINAPI * PSPIDpi)(UINT, UINT, PVOID, UINT, UINT);
    static PSPIDpi spiDpi = (PSPIDpi)(void*)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SystemParametersInfoForDpi");
    NONCLIENTMETRICSW ncm{sizeof ncm};
    if (spiDpi && spiDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, dpi)) return CreateFontIndirectW(&ncm.lfMessageFont);
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0);
    HDC dc = GetDC(nullptr); int sys = GetDeviceCaps(dc, LOGPIXELSY); ReleaseDC(nullptr, dc);
    ncm.lfMessageFont.lfHeight = MulDiv(ncm.lfMessageFont.lfHeight, (int)dpi, sys);
    return CreateFontIndirectW(&ncm.lfMessageFont);
}
static UINT windowDpi(HWND w) {
    typedef UINT(WINAPI * PGetDpi)(HWND);
    static PGetDpi getDpi = (PGetDpi)(void*)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    if (getDpi && w) { UINT d = getDpi(w); if (d) return d; }
    HDC dc = GetDC(nullptr); UINT d = (UINT)GetDeviceCaps(dc, LOGPIXELSY); ReleaseDC(nullptr, dc); return d;
}
static void windowSizeFor(UINT dpi, int& w, int& h) {
    typedef BOOL(WINAPI * PAdj)(LPRECT, DWORD, BOOL, DWORD, UINT);
    static PAdj adj = (PAdj)(void*)GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi");
    DWORD ws = (DWORD)GetWindowLongPtrW(g_wnd, GWL_STYLE), ex = (DWORD)GetWindowLongPtrW(g_wnd, GWL_EXSTYLE);
    RECT rc{0, 0, MulDiv(kClientW, (int)dpi, 96), MulDiv(kClientH, (int)dpi, 96)};
    if (adj) adj(&rc, ws, FALSE, ex, dpi); else AdjustWindowRectEx(&rc, ws, FALSE, ex);
    w = rc.right - rc.left; h = rc.bottom - rc.top;
}
// re-lay out every control for a new DPI (prefer: suggested window rect from WM_DPICHANGED)
static void edTrackBoxes();
static void applyDpi(UINT dpi, const RECT* suggested) {
    g_dpi = dpi / 96.0;
    HFONT old = g_font, oldB = g_fontBold; g_font = makeFont(dpi); g_fontBold = makeBold(g_font);
    HDWP dw = BeginDeferWindowPos((int)g_layout.size());
    for (auto& c : g_layout) {
        SendMessageW(c.h, WM_SETFONT, (WPARAM)g_font, FALSE);
        if (dw) dw = DeferWindowPos(dw, c.h, nullptr, S(c.x), S(c.y), S(c.w), S(c.hgt), SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (dw) EndDeferWindowPos(dw);
    SendMessageW(GetDlgItem(g_wnd, IDC_TRACKS), LB_SETHORIZONTALEXTENT, (WPARAM)S(2000), 0);
    if (g_tip) { SendMessageW(g_tip, WM_SETFONT, (WPARAM)g_font, FALSE); SendMessageW(g_tip, TTM_SETMAXTIPWIDTH, 0, S(380)); }
    int w, h; windowSizeFor(dpi, w, h);
    if (suggested) SetWindowPos(g_wnd, nullptr, suggested->left, suggested->top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    else SetWindowPos(g_wnd, nullptr, 0, 0, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
    for (HWND b : g_boldCtls) SendMessageW(b, WM_SETFONT, (WPARAM)g_fontBold, FALSE);
    SendMessageW(GetDlgItem(g_wnd, IDC_QUEUE), LB_SETITEMHEIGHT, 0, S(40));
    if (old) DeleteObject(old);
    if (oldB) DeleteObject(oldB);
    edTrackBoxes();
    InvalidateRect(g_wnd, nullptr, TRUE);
}
static void status(const std::wstring& s) { SetWindowTextW(H(IDC_STATUS), s.c_str()); }
static std::wstring devLabel(const std::wstring& spec) {
    for (auto& d : g_devs) if (d.spec == spec) return d.label;
    return L"(not connected) " + spec;
}
static std::wstring chName(int c) { return c == 1 ? L"MONO" : c == 2 ? L"stereo" : c == 6 ? L"5.1" : c == 8 ? L"7.1" : fmt(L"%d ch", c); }
static void refreshTracks() {
    HWND lb = H(IDC_TRACKS);
    int sel = (int)SendMessageW(lb, LB_GETCURSEL, 0, 0);
    bool running = g_rec.run && g_rec.tracks.size() == g_trackSpecs.size();
    std::vector<std::wstring> lines;
    for (size_t i = 0; i < g_trackSpecs.size(); i++) {
        std::wstring dl = devLabel(g_trackSpecs[i]);
        const bool mono = i < g_trackMono.size() && g_trackMono[i];
        std::wstring l = fmt(L"Track %d: %s", (int)i + 1, dl.c_str()) + (mono ? L"  [mono]" : L"");
        if (dl.rfind(L"[Input]", 0) == 0 && (dl.find(L"Hands-Free") != std::wstring::npos || dl.find(L"Hands Free") != std::wstring::npos))
            l += L"  (Bluetooth hands-free mic: using it forces the headset's audio to mono)";
        if (running) {
            AudioTrack* t = g_rec.tracks[i].get();
            int r = t->liveRate, c = t->liveCh;
            if (!r) l += L"   -  not connected (recording silence)";
            else {
                l += fmt(L"   -  device %.1f kHz %s", r / 1000.0, chName(c).c_str());
                if (int rr = t->realRate) l += fmt(L" (really delivers %.1f kHz - corrected)", rr / 1000.0);
                l += fmt(L" -> saved %.1f kHz %s", t->rate / 1000.0, t->mono ? L"mono (same in both ears)" : L"stereo");
                if (t->loopback && (c < 2 || r <= 16000)) l += L"  <-- Bluetooth hands-free mode (its mic is in use): mono/low quality until it switches back";
            }
        }
        lines.push_back(l);
    }
    int n = (int)SendMessageW(lb, LB_GETCOUNT, 0, 0);
    bool same = n == (int)lines.size();
    for (int i = 0; same && i < n; i++) { wchar_t b[1024]; if ((int)SendMessageW(lb, LB_GETTEXTLEN, i, 0) >= 1023) { same = false; break; } SendMessageW(lb, LB_GETTEXT, i, (LPARAM)b); same = lines[i] == b; }
    if (same) return;                                          // nothing changed: no repaint
    SendMessageW(lb, WM_SETREDRAW, FALSE, 0);
    SendMessageW(lb, LB_RESETCONTENT, 0, 0);
    for (auto& l : lines) SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)l.c_str());
    if (sel >= 0 && sel < (int)lines.size()) SendMessageW(lb, LB_SETCURSEL, sel, 0);
    SendMessageW(lb, LB_SETHORIZONTALEXTENT, (WPARAM)S(2000), 0);
    SendMessageW(lb, WM_SETREDRAW, TRUE, 0); InvalidateRect(lb, nullptr, TRUE);
}
static int getInt(int id) { wchar_t b[64]; GetWindowTextW(H(id), b, 64); return _wtoi(b); }

static void fillControls() {
    auto mons = listMonitors();
    SendMessageW(H(IDC_MON), CB_RESETCONTENT, 0, 0);
    for (auto& m : mons) SendMessageW(H(IDC_MON), CB_ADDSTRING, 0, (LPARAM)m.label.c_str());
    SendMessageW(H(IDC_MON), CB_SETCURSEL, std::min<int>(g_set.monitor, (int)mons.size() - 1), 0);
    { const std::wstring rt = g_set.outW > 0 ? fmt(L"%dx%d", g_set.outW, g_set.outH) : std::wstring(L"Native");   // the list's own entry when there is one (so it shows as picked), else typed
      const int ri = (int)SendMessageW(H(IDC_RES), CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)rt.c_str());
      if (ri >= 0) SendMessageW(H(IDC_RES), CB_SETCURSEL, ri, 0); else SetWindowTextW(H(IDC_RES), rt.c_str()); }
    SetWindowTextW(H(IDC_FPS), fmt(L"%d", g_set.fps).c_str());
    SetWindowTextW(H(IDC_BR), fmt(L"%d", g_set.mbps).c_str());
    SendMessageW(H(IDC_PRESET), CB_SETCURSEL, g_set.preset - 1, 0);
    SetWindowTextW(H(IDC_LEN), fmt(L"%d", g_set.clipSec).c_str());
    SendMessageW(H(IDC_HK), HKM_SETHOTKEY, g_set.hotkey, 0);
    SendMessageW(H(IDC_RESKEY), HKM_SETHOTKEY, g_set.resolveKey, 0);
    SendMessageW(H(IDC_RECKEY), HKM_SETHOTKEY, g_set.recordKey, 0);
    SendMessageW(H(IDC_RC), CB_SETCURSEL, g_set.rc, 0);
    SendMessageW(H(IDC_CODEC), CB_SETCURSEL, g_set.h264 ? 1 : 0, 0);
    SendMessageW(H(IDC_CAPMETHOD), CB_SETCURSEL, g_set.capMethod, 0);
    SetWindowTextW(H(IDC_CQ), fmt(L"%d", g_set.cq).c_str());
    SendMessageW(H(IDC_CFGSEL), CB_SETCURSEL, g_set.blurCfg - 1, 0);
    SendMessageW(H(IDC_HQ), BM_SETCHECK, g_set.fpsMode ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(H(IDC_AUTO), BM_SETCHECK, g_set.autoBlur ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(H(IDC_SBQUAL), CB_SETCURSEL, g_set.smartQuality, 0);
    SendMessageW(H(IDC_CHAIN), BM_SETCHECK, g_set.chainOn ? BST_CHECKED : BST_UNCHECKED, 0); SetWindowTextW(H(IDC_CHAINLIST), g_set.chain.c_str()); SendMessageW(H(IDC_TURBO), BM_SETCHECK, g_set.turbo ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(H(IDC_DYNBLUR), BM_SETCHECK, g_set.dynBlur ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(H(IDC_NOBLOCKS), CB_SETCURSEL, g_set.noBlocks == 1 ? 0 : g_set.noBlocks == 2 ? 1 : 2, 0);   // the list: Auto, On, Off
    SendMessageW(H(IDC_CAMAUTO), CB_SETCURSEL, g_set.camMode == 0 ? 0 : g_set.camMode == 2 ? 1 : 2, 0);   // the list: Off, On, Auto
    SendMessageW(H(IDC_DRAGLOCK), BM_SETCHECK, g_set.dragLock ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(H(IDC_EVENTIME), BM_SETCHECK, g_set.evenTiming ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(H(IDC_HUDSHARP), BM_SETCHECK, g_set.hudSharp ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(H(IDC_LINLIGHT), BM_SETCHECK, g_set.linLight ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(H(IDC_AUTOCFG), BM_SETCHECK, g_set.autoConfig ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(H(IDC_AV1), BM_SETCHECK, g_set.av1 ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(H(IDC_OUTPRESET), CB_SETCURSEL, std::max(0, std::min(kNumSizePresets - 1, g_set.outPreset)), 0);
    SendMessageW(H(IDC_PATHDBG), BM_SETCHECK, g_set.pathDebug ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(H(IDC_WATCH), BM_SETCHECK, g_set.watchOn ? BST_CHECKED : BST_UNCHECKED, 0);
    SetWindowTextW(H(IDC_WATCHDIR), g_set.watchDir.c_str());
    SendMessageW(H(IDC_DELORIG), BM_SETCHECK, g_set.deleteOriginals ? BST_CHECKED : BST_UNCHECKED, 0);
    SetWindowTextW(H(IDC_CUSTOMMB), fmt(L"%d", (int)std::lround(g_set.customMb)).c_str());
    SendMessageW(H(IDC_NOWDATE), BM_SETCHECK, g_set.nowDate ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(H(IDE_COPY), BM_SETCHECK, g_set.copyDone ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(H(IDE_K4), BM_SETCHECK, g_set.export4k ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(H(IDE_FTON), BM_SETCHECK, g_set.ftypeOn ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(H(IDE_FTYPE), CB_SETCURSEL, std::max(0, std::min(4, g_set.ftype)), 0); EnableWindow(H(IDE_FTYPE), g_set.ftypeOn);
    SendMessageW(H(IDC_AFMT), CB_SETCURSEL, g_set.audioPcm ? 1 : 0, 0);
    SendMessageW(H(IDC_DISK), BM_SETCHECK, g_set.diskBuf ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(H(IDC_CURSOR), BM_SETCHECK, g_set.cursor ? BST_CHECKED : BST_UNCHECKED, 0);
    SetWindowTextW(H(IDC_DIR), g_set.dir.c_str());
    g_devs = listAudioDevices();
    SendMessageW(H(IDC_DEVS), CB_RESETCONTENT, 0, 0);
    for (auto& d : g_devs) SendMessageW(H(IDC_DEVS), CB_ADDSTRING, 0, (LPARAM)d.label.c_str());
    SendMessageW(H(IDC_DEVS), CB_SETCURSEL, 0, 0);
    g_trackSpecs = g_set.tracks; g_trackMono = g_set.trackMono; g_trackMono.resize(g_trackSpecs.size(), 0);
    refreshTracks();
}

static void startRecorder(bool autoRetry);
static void recStop(const wchar_t* why = nullptr, bool endingCapture=false);
static void updateBlendButton();
static void updateClipButton();
// the recording settings as they stand on the page. A box left empty (or with nonsense in it) keeps what's in use
static Settings pageSettings() {
    Settings s = g_set;
    s.monitor = std::max(0, (int)SendMessageW(H(IDC_MON), CB_GETCURSEL, 0, 0));
    wchar_t rb[64]; GetWindowTextW(H(IDC_RES), rb, 64);
    int w = 0, h = 0;
    if (swscanf(rb, L"%dx%d", &w, &h) == 2 && w >= 128 && h >= 128 && w <= 8192 && h <= 8192) { s.outW = w & ~1; s.outH = h & ~1; }
    else { s.outW = s.outH = 0; }
    auto num = [](int id, int now, int most) { const int v = getInt(id); return v < 1 ? now : std::min(most, v); };
    s.fps = num(IDC_FPS, g_set.fps, 1000);  // 1.48: up to 1000 (clips keep millisecond times: 1000 is the most that stays exact)
    s.mbps = num(IDC_BR, g_set.mbps, 1000);
    s.preset = (int)SendMessageW(H(IDC_PRESET), CB_GETCURSEL, 0, 0) + 1; if (s.preset < 1) s.preset = 1;
    s.clipSec = num(IDC_LEN, g_set.clipSec, 1800);
    s.hotkey = (WORD)SendMessageW(H(IDC_HK), HKM_GETHOTKEY, 0, 0);
    s.recordKey = (WORD)SendMessageW(H(IDC_RECKEY), HKM_GETHOTKEY, 0, 0);
    s.cursor = SendMessageW(H(IDC_CURSOR), BM_GETCHECK, 0, 0) == BST_CHECKED;
    s.diskBuf = SendMessageW(H(IDC_DISK), BM_GETCHECK, 0, 0) == BST_CHECKED;
    s.audioPcm = SendMessageW(H(IDC_AFMT), CB_GETCURSEL, 0, 0) == 1;
    s.rc = SendMessageW(H(IDC_RC), CB_GETCURSEL, 0, 0) == 1 ? 1 : 0;
    s.h264 = SendMessageW(H(IDC_CODEC), CB_GETCURSEL, 0, 0) == 1;
    if (const LRESULT m = SendMessageW(H(IDC_CAPMETHOD), CB_GETCURSEL, 0, 0); m == 0 || m == 1) s.capMethod = (int)m;   // (nothing picked: as it was, never the first in the list)
    s.cq = num(IDC_CQ, g_set.cq, 51);
    wchar_t db[MAX_PATH]; GetWindowTextW(H(IDC_DIR), db, MAX_PATH); s.dir = normDir(db);
    if (s.dir.empty()) s.dir = g_defaultDir;
    if (!(s.dir.size() > 2 && (s.dir[1] == L':' || !s.dir.compare(0, 2, L"\\\\")))) s.dir = g_set.dir;   // (half a path)
    s.tracks = g_trackSpecs; g_trackMono.resize(g_trackSpecs.size(), 0); s.trackMono = g_trackMono; s.clipping = g_set.clipping;
    return s;
}
static void applyAndStart(bool filled = false) {                        // filled: the page was filled just now
    g_set = pageSettings(); saveSettings(g_set);
    if (!filled) fillControls(); updateClipButton();

    startRecorder(false);
}

static std::wstring hotkeyText(WORD hk) {
    std::wstring t; BYTE mods = HIBYTE(hk), vk = LOBYTE(hk); if (!vk) return L"";
    if (mods & HOTKEYF_CONTROL) t += L"Ctrl+"; if (mods & HOTKEYF_SHIFT) t += L"Shift+"; if (mods & HOTKEYF_ALT) t += L"Alt+";
    wchar_t n[64] = {}; LONG sc = (LONG)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) << 16; if (mods & HOTKEYF_EXT) sc |= 1 << 24;
    if (GetKeyNameTextW(sc, n, 64) > 0) t += n; else t += fmt(L"key %d", vk);
    return t;
}
static bool g_recPending=false, g_saveKeyOK=false, g_recordKeyOK=false;
static std::atomic<int> g_keyWatch{0};                                // (see watchKeys)
// Distinguish a user request from a segment rollover. The UI thread owns
// transitions, the encoder only publishes lastPacket when a packet is stored.
static bool g_resuming=false;
static ULONGLONG g_requestAt=0,g_failureAt=0;
static int g_failures=0;
static std::atomic<bool> g_lowSpace{false};
static bool canResume(ULONGLONG now){
    if(!g_failures || now-g_failureAt>45000){g_failures=0; g_failureAt=now;}
    return ++g_failures<=10;                                          // (a lock screen, a UAC prompt or a driver update can take several tries: the recording carries on after)
}
static bool recordReady(ULONGLONG now){
    if(!g_rec.run || g_rec.lastPacket.load()+1500<now) return false;
    std::lock_guard<std::mutex> guard(g_rec.vm);
    return !g_rec.hvcc.empty() && std::any_of(g_rec.vq.rbegin(),g_rec.vq.rend(),[](auto& v){return v->key;});
}
static void clearRequest(){
    g_recPending=false;
    g_resuming=false;
    KillTimer(g_wnd,63);
}
static void awaitCapture(bool resume){
    g_recPending=true;
    g_resuming=resume;
    g_requestAt=GetTickCount64();
    SetTimer(g_wnd,63,100,nullptr);
}
static bool failedWrite();
static std::wstring recHeader();                            // the recording's part of the header ("REC 0:12:34"), empty when not recording
static bool recOn();
static int clipLength();
static void updateClipButton() {
    SetWindowTextW(H(IDC_CLIPONOFF), g_set.clipping ? L"Stop clipping" : L"Start clipping"); EnableWindow(H(IDC_CLIP), g_set.clipping);
    SetWindowTextW(H(IDC_RECORD), recOn() ? L"\x25A0  Stop recording" : L"\x25CF  Record");
    std::wstring hk = g_saveKeyOK ? hotkeyText(g_set.hotkey) : L"", rh = recHeader();
    SetWindowTextW(H(IDC_RECSTATE), !rh.empty() ? rh.c_str()
                 : g_recPending ? L"Waiting for capture to start recording..." : g_set.clipping && !g_rec.run ? L"Starting replay buffer..." : g_set.clipping ? (fmt(L"\x25CF  Clipping %d fps, last %d s", g_rec.s.fps, clipLength()) + (hk.empty() ? L"" : L"  \x00B7  " + hk + L" saves")).c_str()
                                  : L"Replay buffer off");
}
static ULONGLONG g_clipWant=0;
static int g_pendingSeconds=0;
static std::wstring g_bufferDir,g_bufferGame,g_pendingDir,g_pendingGame;

// Only the engine's UI thread mutates profiles. User defaults stay in g_set.
static bool g_engine=false;
static int g_profileFps, g_profileMbps, g_profileCQ, g_profileLength, g_extension;
static std::wstring g_profileDir,g_profileGame;
// whose clip a file is, kept inside it: the app's stable number for the game with the name it had (the number is what counts: a game
// renamed later is still the same one). The app says so for the game in front ("profile") and for each clip opened ("gameof").
static std::mutex g_gameM; static std::map<std::wstring,std::wstring> g_gameIds;            // name -> number
static std::map<std::wstring,std::pair<std::wstring,std::wstring>> g_gameOf;                 // clip (lower case) -> number, name
static std::wstring lowerPath(std::wstring p) { for (auto& c : p) c = (wchar_t)towlower(c); return p; }
static std::wstring gameLine(const std::wstring& id, std::wstring name) {
    if (id.empty()) return L""; for (auto& c : name) if (c < 32 || c == L'[' || c == L']') c = L' ';
    return L"Game: " + name + L" [clipper-game:" + id + L"]";
}
static std::wstring gameLineOf(const std::wstring& name) { std::lock_guard<std::mutex> l(g_gameM); auto i = g_gameIds.find(name); return i == g_gameIds.end() || name.empty() ? L"" : gameLine(i->second, name); }
static std::pair<std::wstring,std::wstring> gameOfClip(const std::wstring& path) { std::lock_guard<std::mutex> l(g_gameM); auto i = g_gameOf.find(lowerPath(path)); return i == g_gameOf.end() ? std::pair<std::wstring,std::wstring>() : i->second; }
static void setGameOf(const std::wstring& path, const std::pair<std::wstring,std::wstring>& g) { std::lock_guard<std::mutex> l(g_gameM); if (g.first.empty()) g_gameOf.erase(lowerPath(path)); else g_gameOf[lowerPath(path)] = g; }
// 1.48: the buffer is sized for the longest clip any profile asks for (switching games never restarts it for a length),
// an encoder change waits for the game to stay in front 2 s, and FFmpeg (from the app) stitches a restart's two parts
static int g_profileMaxLen = 0; static std::wstring g_ffmpeg48;
// A clip is named after its game, or "Desktop"; a full recording says so after it ("Overwatch 2 recording_2026-...")
static std::wstring clipBase(const std::wstring& game,const SYSTEMTIME& t,bool recording=false) {
    std::wstring prefix=game.empty()?L"Desktop":game;
    for(auto& ch:prefix) if(ch<32||wcschr(L"<>:\"/\\|?*",ch)) ch=L'-';
    if(prefix.size()>90) {
        prefix.resize(90);
        if(IS_HIGH_SURROGATE(prefix.back()))prefix.pop_back();
    }
    if(recording) prefix+=L" recording";
    return prefix+fmt(L"_%04d-%02d-%02d_%02d-%02d-%02d", t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond);
}
static void rememberBufferProfile(){
    g_bufferDir=g_profileDir.empty()?g_set.dir:g_profileDir;
    g_bufferGame=g_profileGame;
}
static std::vector<std::wstring> g_profileDirs;
static std::vector<std::pair<WORD,int>> g_extraKeys;
static int clipLength() { return g_profileLength ? g_profileLength : g_set.clipSec; }
// The capture settings: the running game's (1.48: locked from when it first comes to the front until it closes - see the
// app's studioTick), otherwise the desktop's. Footage from before a game opened is joined into its clips (saveClip / encode48)
static Settings effectiveCapture() {
    Settings sc=g_set;
    if(g_profileFps) sc.fps=g_profileFps;
    if(g_profileMbps) sc.mbps=g_profileMbps;
    if(g_profileCQ) sc.cq=g_profileCQ;
    sc.clipSec=std::max(clipLength(),g_profileMaxLen);
    for(auto& key:g_extraKeys) sc.clipSec=std::max(sc.clipSec,key.second);
    sc.clipSec+=g_extension;
    return sc;
}
static void extraKeys(bool on) {
    for(int i=0;i<8;i++) UnregisterHotKey(g_wnd,100+i);
    if(!on) return;
    for(size_t i=0;i<g_extraKeys.size();i++){
        WORD key=g_extraKeys[i].first;
        BYTE m=HIBYTE(key);
        UINT mods=MOD_NOREPEAT | ((m&HOTKEYF_ALT)?MOD_ALT:0) |
            ((m&HOTKEYF_CONTROL)?MOD_CONTROL:0) | ((m&HOTKEYF_SHIFT)?MOD_SHIFT:0);
        if(!RegisterHotKey(g_wnd,100+(int)i,mods,LOBYTE(key)))
            postStatus(L"Replay shortcut unavailable: "+hotkeyText(key));
    }
}
static void dropRescue48();
static void applyCaptureProfile(){
    if(!g_set.clipping||!g_rec.run||recOn()||g_recPending) return;
    auto cfg=effectiveCapture();
    auto& cur=g_rec.s;
    const bool encoder=cfg.fps!=cur.fps||cfg.mbps!=cur.mbps||cfg.cq!=cur.cq||g_rec.asked444!=g_yuv444.load();
    if(!encoder && cfg.clipSec<=cur.clipSec){ rememberBufferProfile(); return; }   // (a shorter clip: the buffer already holds it)
    // 1.48: the app locks capture to a game's settings for as long as it runs: this restarts capture only when a game
    // opens or closes (or its settings are changed) - what was buffered before is kept and joined into the next clips
    startRecorder(false);
}
static bool registerReplay487(unsigned key); static void watchKeys();
static void saveKeys(){                                                // the shortcuts, registered afresh
    UnregisterHotKey(g_wnd,1); UnregisterHotKey(g_wnd,2); g_recordKeyOK=false;
    if(LOBYTE(g_set.recordKey)){
        const BYTE m=HIBYTE(g_set.recordKey); const UINT mods=MOD_NOREPEAT|((m&HOTKEYF_ALT)?MOD_ALT:0)|((m&HOTKEYF_CONTROL)?MOD_CONTROL:0)|((m&HOTKEYF_SHIFT)?MOD_SHIFT:0);
        g_recordKeyOK=RegisterHotKey(g_wnd,2,mods,LOBYTE(g_set.recordKey))!=FALSE;
    }
    g_saveKeyOK=LOBYTE(g_set.hotkey)&&registerReplay487(g_set.hotkey);
    extraKeys(true); watchKeys();
}
// A setting on the Recording page was changed: in use right away (half a second after the last change, so typing or clicking through a
// list restarts capture once). Capture restarts only for what needs it - not for a shortcut, a folder or a shorter clip - and what it
// had buffered joins the next clips as always. While recording, or while Simple setup is open, it waits for the end of that.
static bool g_applyHold=false;
static void applySoon(){ SetTimer(g_wnd,64,500,nullptr); }
static void applyPage(){
    if(g_applyHold||recOn()||g_recPending) return;                     // (the timer comes by again)
    KillTimer(g_wnd,64);
    const Settings s=pageSettings(), was=effectiveCapture(), old=g_set;
    g_set=s;
    const Settings now=effectiveCapture();
    auto key=[](const Settings& q){ return std::make_tuple(std::make_tuple(q.monitor,q.outW,q.outH,q.fps,q.mbps,q.preset,q.cursor,q.diskBuf),std::make_tuple(q.audioPcm,q.rc,q.cq,q.h264,q.capMethod,q.tracks,q.trackMono)); };
    const bool any=key(s)!=key(old)||s.clipSec!=old.clipSec||s.hotkey!=old.hotkey||s.recordKey!=old.recordKey||s.dir!=old.dir, keys=s.hotkey!=old.hotkey||s.recordKey!=old.recordKey;
    if(any) saveSettings(s);
    fillControls(); updateClipButton();                                // (a box with something impossible in it shows what's in use again)
    if(!any) return;
    if(g_set.clipping&&(!g_rec.run||key(now)!=key(was))) startRecorder(false);
    else {
        if(g_set.clipping&&keys) saveKeys();
        applyCaptureProfile();
        status(L"Changed. It's in use now.");
    }
}
static void stopRecorder() {
    extraKeys(false); g_keyWatch = 0;
    clearRequest(); g_clipWant=0;
    if (recOn()) recStop(L"clipping was turned off",true);
    KillTimer(g_wnd, 3); KillTimer(g_wnd, 11); KillTimer(g_wnd, 62); g_rec.stop(); UnregisterHotKey(g_wnd, 1); UnregisterHotKey(g_wnd, 2);
    dropRescue48();                                                   // 1.48: everything capture held goes: the kept part, the
    rawMouse(false);                                                  // pointer log and its 1000-a-second mouse reports
    SetTimer(g_wnd, 1, 1500, nullptr);                                // (then the unused memory back to Windows)
    SetWindowTextW(g_wnd, L"Clipper");
    status(L"Replay buffer off. Turn it on to save clips, or press Record to start recording.");
}
static bool g_recTurnedOn = false;   // 1.48: Record switched the replay buffer on (it was off)
static void toggleClipping() {
    g_recTurnedOn = false;                                            // (you set it yourself: it stays as you set it)
    g_set.clipping = !g_set.clipping; saveSettings(g_set); updateClipButton();
    if (g_set.clipping) startRecorder(false); else stopRecorder();
}
// ---- this PC's parts, checked once when Clipper opens (in the background): which GPU / CPU does what
#define WM_HWINFO (WM_APP + 41)
static gmf::Hardware g_hw; static std::atomic<bool> g_hwReady{false};
// An AMD or Intel graphics card blurs through its driver's OpenCL (clrt.h). Without that the blur runs on the processor, and the app says so first
static bool clThere() { static const bool on = [] { wchar_t d[MAX_PATH]{}; const UINT n = GetSystemDirectoryW(d, MAX_PATH); return n && n < MAX_PATH && GetFileAttributesW((std::wstring(d) + L"\\OpenCL.dll").c_str()) != INVALID_FILE_ATTRIBUTES; }(); return on; }
static bool noBlurGpu() {
    if (!g_hwReady || g_hw.cudaUsable || clThere()) return false;
    for (auto& g : g_hw.gpus) if (g.vendor == gmf::V_AMD || g.vendor == gmf::V_INTEL) return true;
    return false;
}
static void updateHwInfo() {
    if (!g_hwReady || !g_wnd) return;
    std::wstring gp; for (auto& g : g_hw.gpus) { if (!gp.empty()) gp += L" + "; gp += g.name; if (g.vram >= (512ull << 20)) gp += fmt(L" (%.0f GB)", g.vram / 1073741824.0); }
    if (gp.empty()) gp = L"no GPU found";
    std::wstring rec = !g_rec.encName.empty() ? g_rec.encName : g_set.clipping ? L"starting..." : L"off";
    std::wstring t = L"This PC: " + gp + L"; " + (g_hw.cpu.empty() ? std::wstring(L"CPU") : g_hw.cpu) + fmt(L" (%d threads).\n", g_hw.threads)
                   + L"Recording on: " + rec + L".  Blur: " + (g_hw.cudaUsable ? std::wstring(L"NVIDIA GPU (CUDA)") : noBlurGpu() ? fmt(L"CPU engine on %d threads (this GPU's driver has no OpenCL)", g_hw.threads) : !g_hw.gpus.empty() && clThere() ? std::wstring(L"your GPU (OpenCL)")
                                                                     : fmt(L"CPU engine on %d threads, encoded on the GPU", g_hw.threads)) + L".";
    if (g_clipOnly) t = L"Capture engine: " + rec;
    SetWindowTextW(H(IDC_HWINFO), t.c_str());
}
static void hwCheckAsync() {
    std::thread([] {
        gmf::Hardware h = gmf::detectHardware();
        // shown only: an NVIDIA GPU means the CUDA paths (CUDA itself is loaded when a blur / the editor first needs it, not here -
        // nothing extra sits in memory while you play)
        for (auto& g : h.gpus) if (g.vendor == gmf::V_NVIDIA) h.cudaUsable = true;
        g_hw = h; g_hwReady = true;
        if (g_wnd) PostMessageW(g_wnd, WM_HWINFO, 0, 0);
        if (h.cudaUsable) {                               // the blur kernels compiled for this GPU now, not at the first blur
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
            // (well after start-up, and never while the screen is captured: starting CUDA holds the driver, and a capture or the
            // screen view started meanwhile waited for it)
            for (int i = 0; i < 30 || ((g_rec.run.load() || g_capView.load()) && i < 600); i++) Sleep(1000);
            gpuPrewarm();
        } else if (clThere() && !h.gpus.empty()) {        // AMD / Intel: the same, in a process of its own (the driver's compiler leaves with it)
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
            for (int i = 0; i < 30 || ((g_rec.run.load() || g_capView.load()) && i < 600); i++) Sleep(1000);
            wchar_t me[MAX_PATH]{}; GetModuleFileNameW(nullptr, me, MAX_PATH); std::wstring cmd = L"\"" + std::wstring(me) + L"\" --gpu-prepare";
            STARTUPINFOW si{}; si.cb = sizeof si; PROCESS_INFORMATION pi{};
            if (CreateProcessW(me, &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW | IDLE_PRIORITY_CLASS, nullptr, nullptr, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
        }
    }).detach();
}
// ---- the watchdog: while clipping is on, the buffer always fills. Whatever happened (a blur using the GPU's encoder, a
// display or driver change, capture that silently stopped delivering, a start that failed, clipping turned off and on
// quickly), capture is started again: not running -> started; running but no new frame for 6 s -> restarted.
static int64_t g_watchIdx = -2; static ULONGLONG g_watchT = 0;
// What was buffered when capture had to be restarted: kept (its packets and the buffer file they live in stay alive through the
// pins) so the next Save clip still has it - saved next to the new clip as "..._before_restart" - instead of it being lost with
// the old capture. Dropped once it's older than the clip length.
// 1.48: every restart's part is kept (switching games switches the encoder, so tabbing in and out restarts capture each
// time): the next clip joins all the parts that fall in its length into one file at the clip's settings. Only one part used
// to be kept - tabbing in and out quickly lost the rest, and a save right after a restart gave just a short
// "..._before_restart" file.
// 1.48: a part also gets ready in the background the moment it's kept (prepParts48): written out, and encoded to the settings
// of the game now in front - when you save in that game, the slow part (decoding 360 fps footage) is already done
struct PartFile48 {
    std::mutex m; std::wstring raw, conv; int cfps = 0, cmbps = 0, ccq = 0, crc = -1; bool cavc = false; double dur = 0;
    std::condition_variable cv; std::wstring busyFor;                  // (being encoded now, for these settings: a save waits for it)
    ~PartFile48() { if (!raw.empty()) DeleteFileW(raw.c_str()); if (!conv.empty()) DeleteFileW(conv.c_str()); }
};
struct RescueBuf { int64_t first=0,last=0; std::wstring folder,game; std::shared_ptr<MkvJob> job; std::shared_ptr<DiskRing> rg; std::shared_ptr<RingPin> pin; ULONGLONG t = 0; int mbps = 0, cq = 0; std::shared_ptr<PartFile48> pf; };
static void prepPart48(const RescueBuf& r);
struct Target48;
static std::wstring targetKey48(const Target48& t);
static std::deque<RescueBuf> g_rescues;                                // oldest first
static void dropRescue48() { g_rescues.clear(); }
static void pruneRescues48() {
    const ULONGLONG keep = (ULONGLONG)(std::max(clipLength(), g_profileMaxLen) + 10) * 1000, now = GetTickCount64();
    while (!g_rescues.empty() && (now - g_rescues.front().t > keep || g_rescues.size() > 12)) g_rescues.pop_front();
}
static void rescueBuffer() {
    if (!g_rec.run && g_rec.vq.empty()) return;
    auto j = std::make_shared<MkvJob>(); std::shared_ptr<DiskRing> rg; auto pin = std::make_shared<RingPin>(g_rec.ring);
    if (g_rec.snapshot(*j, rg,std::max(clipLength(), g_profileMaxLen)) && !j->video.empty()) {
        RescueBuf r; r.first=frameTime48(*j,false); r.last=frameTime48(*j,true); r.folder=g_bufferDir; r.game=g_bufferGame; r.job = j; r.rg = rg; r.pin = pin;
        r.t = GetTickCount64(); r.mbps = g_rec.s.mbps; r.cq = g_rec.s.cq; r.pf = std::make_shared<PartFile48>();
        prepPart48(r);
        g_rescues.push_back(std::move(r)); pruneRescues48();
    }
}
// what an engine that went down had buffered (keepbuf.h): a part kept from before a restart like any other, so the next clip reaches back
// across the crash. A clip it was saving is saved after all
static bool g_redo = false; static std::wstring g_redoBase;            // (a clip whose popup showed already: saved after all under its own name, without another)
static std::wstring joinPath(const std::wstring& dir, const std::wstring& name);
static bool fileThere(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
static void adoptBuffers() {
    if (!keep::on()) return; std::vector<RescueBuf> got; const int64_t now = qpc();
    for (uint32_t i = 0; i < keep::kRootSlots; i++) {
        const LONG64 rh = keep::env().root->j[i]; if (!rh) continue;
        auto rg = DiskRing::adopt((int)i, rh); if (!rg) continue; keep::Head& h = *rg->jr.p;
        if (!h.w || !h.h || h.w > 32768 || h.h > 32768 || !h.fps || h.fps > 2000 || !h.cfgLen || h.cfgLen > sizeof h.cfg || h.t0 > now) continue;
        auto j = std::make_shared<MkvJob>(); j->w = h.w; j->h = h.h; j->fps = h.fps; j->avc = h.avc != 0; j->hvcc.assign(h.cfg, h.cfg + h.cfgLen);
        for (uint32_t k = 0; k < std::min(h.tracks, keep::kTracks); k++) { const keep::Track& t = h.track[k]; MkvAudioTrack a; const bool ok = t.rate && t.rate <= 768000 && t.ch && t.ch <= 64; a.rate = ok ? t.rate : 48000; a.ch = ok ? t.ch : 2; a.flac = t.flac && a.ch <= 8; a.name.assign(t.name, strnlen(t.name, sizeof t.name)); j->audio.push_back(std::move(a)); }
        const int64_t n = h.n; int64_t v0 = 0, v1 = 0, bad = 0; std::vector<CursorData> ps;
        for (int64_t k = std::max<int64_t>(0, n - (int64_t)h.entries); k < n; k++) {
            const keep::Entry x = rg->jr.e[(uint64_t)k % h.entries]; if (x.seq != k + 1 || !x.size || (x.kind >= 2 + j->audio.size() && x.kind != keep::kPointer) || !rg->has(x.off, x.size)) { bad++; continue; }
            if (x.kind == keep::kPointer) { std::vector<uint8_t> b(x.size); CursorData c; if (rg->read(x.off, x.size, b.data()) && c.parse(b)) ps.push_back(std::move(c)); continue; }
            if (x.kind < 2) { if (j->video.empty() && !x.kind) continue; auto v = std::make_shared<VPkt>(); v->idx = x.pts; v->key = x.kind == 1; v->size = x.size; v->off = x.off; if (j->video.empty()) v0 = v1 = x.pts; v1 = std::max(v1, x.pts + 1); j->video.push_back(std::move(v)); }
            else { auto c = std::make_shared<APkt>(); c->start = x.pts; c->bytes = x.size; c->off = x.off; j->audio[x.kind - 2].pk.push_back(std::move(c)); }
        }
        if ((int64_t)j->video.size() < h.fps / 2) continue; j->cursorBlob = ptrWhole(std::move(ps), v0, v1, h.fps);
        for (auto& a : j->audio) { const int64_t s0 = v0 * a.rate / h.fps, s1 = v1 * a.rate / h.fps; a.pk.erase(std::remove_if(a.pk.begin(), a.pk.end(), [&](const std::shared_ptr<APkt>& c) { return c->start + c->frames(a.ch) <= s0 || c->start >= s1; }), a.pk.end()); }
        RescueBuf b; b.first = h.t0 + v0 * g_freq / h.fps; b.last = std::min(now, h.t0 + v1 * g_freq / h.fps); b.folder.assign(h.dir, wcsnlen(h.dir, 600)); b.game.assign(h.game, wcsnlen(h.game, 200)); if (b.folder.empty()) b.folder = g_set.dir;
        b.job = j; b.rg = rg; b.pin = std::make_shared<RingPin>(rg); b.t = GetTickCount64() - (ULONGLONG)((now - b.last) * 1000 / g_freq); b.mbps = h.mbps; b.cq = h.cq; b.pf = std::make_shared<PartFile48>();
        const std::wstring sdir(h.saveDir, wcsnlen(h.saveDir, 600)), sbase(h.saveBase, wcsnlen(h.saveBase, 260));
        if (InterlockedExchange(&h.saving, 0) > 0 && !g_clipWant && !fileThere(joinPath(sdir, sbase + L".mkv"))) { g_redoBase = sbase; g_clipWant = GetTickCount64(); g_pendingSeconds = std::min(3600, std::max(1, (int)h.saveSec)); g_pendingDir.assign(h.saveDir, wcsnlen(h.saveDir, 600)); g_pendingGame.assign(h.saveGame, wcsnlen(h.saveGame, 200)); if (g_pendingDir.empty()) g_pendingDir = b.folder; }
        fwprintf(stderr, L"kept from the engine before: %.1f s of video (%lld packets, %lld not whole)%ls\n", (double)j->video.size() / h.fps, (long long)n, (long long)bad, g_clipWant ? L", and the clip it was saving" : L"");
        got.push_back(std::move(b));
    }
    std::sort(got.begin(), got.end(), [](const RescueBuf& a, const RescueBuf& b) { return a.last < b.last; });
    for (auto& b : got) { prepPart48(b); g_rescues.push_back(std::move(b)); } pruneRescues48(); fflush(stderr);
    if (g_clipWant) { if (g_rescues.empty()) g_clipWant = 0; else { g_redo = true; SetTimer(g_wnd, 65, 2500, nullptr); } }   // (once the app has said which game's settings)
}
// (while one of these lives, a clip is being saved from r: an engine that dies meanwhile leaves word of it)
struct SaveMark { std::shared_ptr<DiskRing> r;
    SaveMark(std::shared_ptr<DiskRing> rg, int sec, const std::wstring& dir, const std::wstring& game, const std::wstring& base) : r(std::move(rg)) { if (r && r->jr.p) { keep::Head& h = *r->jr.p; keep::Journal::text(h.saveDir, 600, dir); keep::Journal::text(h.saveGame, 200, game); keep::Journal::text(h.saveBase, 260, base); h.saveSec = sec; InterlockedIncrement(&h.saving); } }
    ~SaveMark() { if (r && r->jr.p) InterlockedDecrement(&r->jr.p->saving); } };
static int g_deadRestarts = 0;
static ULONGLONG g_liveSince = 0;                                     // when the current capture's frames started coming                                        // watchdog restarts in a row that brought no frames back
static void saveClip(int seconds=0);
// 1.48: Exit means gone. Clipper used to wait for everything (a capture that wouldn't stop, a save still encoding) and
// stayed in Task Manager with no window. In-flight saves and a recording get their time; then the process ends, whatever
// still runs (FFmpeg children go with it: their job closes). Every Game Capture hook is told to unhook first.
static std::atomic<bool> g_quitWatch{false};
static bool recOn();
static void engQuitWatch48() {
    hookQuitAll48();
    if (g_quitWatch.exchange(true)) return;
    const bool rec = recOn();
    std::thread([rec] {
        const ULONGLONG t0 = GetTickCount64(), most = rec ? 600000 : 15000;   // (a recording being written: up to 10 minutes)
        while (GetTickCount64() - t0 < most) {
            Sleep(100);
            if (GetTickCount64() - t0 > 3000 && g_saving.load() <= 0 && !recOn()) break;   // (nothing left to finish)
        }
        fwprintf(stderr, L"exit: ended after %.1f s\n", (GetTickCount64() - t0) / 1000.0); fflush(stderr);
        TerminateProcess(GetCurrentProcess(), 0);
    }).detach();
}
static bool g_forceRestart = false;                                   // the watchdog: restart even though capture claims to run
// Pending recording declared beside the header state.                                     // Record pressed while capture was (re)starting: starts once it runs
static void recStart();
static bool registerReplay487(unsigned key){
    const BYTE m=HIBYTE(key);
    const UINT mods=MOD_NOREPEAT | ((m&HOTKEYF_ALT)?MOD_ALT:0) | ((m&HOTKEYF_CONTROL)?MOD_CONTROL:0) | ((m&HOTKEYF_SHIFT)?MOD_SHIFT:0);
    return RegisterHotKey(g_wnd,1,mods,LOBYTE(key))!=FALSE;
}
// A shortcut another program has taken (Windows gives it to one program only): the keys are watched directly until it's free, so a
// press still saves the clip. bit 0: Save clip, bit 1: Record.
static std::atomic<WORD> g_keyOf[2];
static void watchKeys() {
    g_keyOf[0] = g_set.hotkey; g_keyOf[1] = g_set.recordKey;
    g_keyWatch = !g_set.clipping ? 0 : (!g_saveKeyOK && LOBYTE(g_set.hotkey) ? 1 : 0) | (!g_recordKeyOK && LOBYTE(g_set.recordKey) ? 2 : 0);
    static bool started = false;
    if (!g_keyWatch || started) return;
    started = true;
    std::thread([] {
        bool was[2] = {true, true};
        for (;;) {
            const int on = g_keyWatch;
            if (!on) { was[0] = was[1] = true; Sleep(500); continue; }
            auto down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
            for (int i = 0; i < 2; i++) {
                const WORD k = g_keyOf[i]; const BYTE m = HIBYTE(k);
                const bool d = (on >> i & 1) && down(LOBYTE(k)) && down(VK_MENU) == ((m & HOTKEYF_ALT) != 0) && down(VK_CONTROL) == ((m & HOTKEYF_CONTROL) != 0) && down(VK_SHIFT) == ((m & HOTKEYF_SHIFT) != 0);
                if (d && !was[i]) PostMessageW(g_wnd, WM_HOTKEY, i + 1, 0);
                was[i] = d;
            }
            Sleep(8);
        }
    }).detach();
}
static void recWatch() {
    if (!g_set.clipping) return;
    static ULONGLONG nextKeyTry=0;
    if(!g_recordKeyOK && LOBYTE(g_set.recordKey) && GetTickCount64()>=nextKeyTry){   // (tried again like the other one)
        const BYTE m=HIBYTE(g_set.recordKey);
        const UINT mods=MOD_NOREPEAT | ((m&HOTKEYF_ALT)?MOD_ALT:0) | ((m&HOTKEYF_CONTROL)?MOD_CONTROL:0) | ((m&HOTKEYF_SHIFT)?MOD_SHIFT:0);
        g_recordKeyOK=RegisterHotKey(g_wnd,2,mods,LOBYTE(g_set.recordKey))!=FALSE;
        if(!g_recordKeyOK && g_saveKeyOK) nextKeyTry=GetTickCount64()+2000;
    }
    watchKeys();
    if(!g_saveKeyOK && LOBYTE(g_set.hotkey) && GetTickCount64()>=nextKeyTry){
        nextKeyTry=GetTickCount64()+2000;
        if((g_saveKeyOK=registerReplay487(g_set.hotkey))){
            updateClipButton();postStatus(L"Save clip shortcut restored.");
        }
    }
    pruneRescues48();
    // (1.48: a save that's still going doesn't hold back a capture that's dead for over 15 s - saves keep what they read)
    if (!g_rec.run) { static ULONGLONG downAt = 0; if (!downAt) downAt = GetTickCount64();
        if (!g_saving || GetTickCount64() - downAt > 15000) { downAt = 0; startRecorder(true); } return; }
    const int64_t n = g_rec.newestIdx(); const ULONGLONG now = GetTickCount64();
        // a Save clip that found nothing: saved the moment there's something - the part kept from before a restart, or the new buffer
    if (g_clipWant) {
        if (now - g_clipWant > 120000) { g_clipWant = 0; status(L"Gave up on the clip you asked for 2 minutes ago - capture never delivered. " + g_rec.diag()); captureSignal(5); }
        // (what was kept from before: at once; only a new buffer: once it holds a few seconds - the time right after the press)
        else if (g_saving <= 32 && (!g_rescues.empty() || (n >= 0 && g_liveSince && now - g_liveSince > 5000))) saveClip(g_pendingSeconds);
    }
    if (n != g_watchIdx) { if (n >= 0) { if (g_watchIdx < 0 || !g_liveSince) g_liveSince = now; else if(now-g_liveSince>=5000)g_deadRestarts=0; } else g_liveSince = 0; g_watchIdx = n; g_watchT = now; return; }
    if (now - g_watchT > 3000 && (!g_saving || now - g_watchT > 15000)) {                         // 3 s without a new frame (the encoder repeats the last one on a still screen): capture has stopped
        g_restarts++; g_lastRestart = L"no new frames for 3 s"; g_lastRestartT = now;
        rescueBuffer();
        const bool wasRec = recOn();
        // the same method failing twice in a row: the other one for this session (Graphics Capture <-> Desktop Duplication)
        if (++g_deadRestarts >= 2) { g_capFlip = !g_capFlip; g_deadRestarts = 0; }
        g_liveSince = 0;
        status(std::wstring(L"Capture had stopped delivering frames - restarted it") +
               (g_deadRestarts == 0 ? (((g_set.capMethod == 1) != g_capFlip) ? L" with Windows Graphics Capture" : L" with Desktop Duplication") : L"") +
               L" (what was buffered is kept for the next Save clip" + (wasRec ? L"; the recording carries on in a new file)." : L")."));
        g_forceRestart = true; startRecorder(true);
        
    }
}
static void startRecorder(bool autoRetry) {
    if (!g_set.clipping) { stopRecorder(); return; }      // clipping turned off: stay off (display changes, retries, Apply)
    g_view48.stop();                                       // 1.48: one capture at a time (the view's own ends first)
    const Settings s = effectiveCapture();
    // a retry (a timer left from an earlier failed start - e.g. right after switching the capture method) never restarts a capture
    // that's running fine: that stopped a recording a moment after it began
    if (autoRetry && g_rec.run && !g_forceRestart) return;
    g_forceRestart = false;
    if (recOn()) {
        const bool resume=autoRetry && !g_lowSpace && canResume(GetTickCount64());
        if(resume) awaitCapture(true);
        recStop(resume?L"capture interrupted, saving segment":L"capture changed or repeatedly failed",true);
        if(g_resuming && (g_lowSpace || failedWrite())) clearRequest();
        if(autoRetry && !g_recPending)
            postStatus(L"Recording stopped after repeated capture or storage failures. Check the saved segments and start again manually.");
    }
    if (!autoRetry) { g_capFlip = false; }                            // (turned on, applied or another game: the chosen method again)
    rescueBuffer();                                                   // (whatever was buffered survives the restart: see RescueBuf)
    g_rec.stop();
    g_watchIdx = -1; g_watchT = GetTickCount64(); g_liveSince = 0;                      // the watchdog starts counting from now (a stale count stopped a fresh capture - and its recording - at once)
    UnregisterHotKey(g_wnd, 1); UnregisterHotKey(g_wnd, 2);
    extraKeys(false);
    g_saveKeyOK=g_recordKeyOK=false;
    if (LOBYTE(s.recordKey)) {
        BYTE m2 = HIBYTE(s.recordKey); UINT mods2 = MOD_NOREPEAT;
        if (m2 & HOTKEYF_ALT) mods2 |= MOD_ALT; if (m2 & HOTKEYF_CONTROL) mods2 |= MOD_CONTROL; if (m2 & HOTKEYF_SHIFT) mods2 |= MOD_SHIFT;
        if (!(g_recordKeyOK=RegisterHotKey(g_wnd, 2, mods2, LOBYTE(s.recordKey))!=FALSE)) postStatus(L"Another program uses the recording shortcut too - it still works here.");
    }
    std::wstring hkMsg;
    if (LOBYTE(s.hotkey)) {
        if (!(g_saveKeyOK=registerReplay487(s.hotkey))) hkMsg = L"  [another program uses this shortcut too]";
    } else hkMsg = L"  [no hotkey set]";
    extraKeys(true);
    watchKeys();
    Settings sc = s; if (g_capFlip) sc.capMethod ^= 1;                // (the other method when the chosen one kept failing - see recWatch)
    rawMouse(true);
    rememberBufferProfile();
    if (!g_rec.start(sc)) {
        if (sc.capMethod == 0 && (!autoRetry || ++g_deadRestarts >= 2)) { g_capFlip = !g_capFlip; g_deadRestarts = 0; }   // Desktop Duplication won't start: Graphics Capture next try (which doesn't fail here: see videoLoop)
        status(L"ERROR: " + g_rec.err + (autoRetry ? L" (retrying...)" : L""));
        g_rec.stop(); updateClipButton();
        SetTimer(g_wnd, 3, autoRetry ? 5000 : 2000, nullptr);   // clipping is on: it keeps trying until capture runs (never left off)
        return;
    }
    if (g_rec.ring && g_rec.ring->jr.p) { keep::Journal::text(g_rec.ring->jr.p->dir, 600, g_bufferDir); keep::Journal::text(g_rec.ring->jr.p->game, 200, g_bufferGame); }
    KillTimer(g_wnd, 3); updateClipButton();
    SetTimer(g_wnd, 1, 4000, nullptr);   // trim once startup is done
    updateHwInfo();
    SetTimer(g_wnd, 2, 120000, nullptr);
    SetTimer(g_wnd, 4, 2000, nullptr);
    SetTimer(g_wnd, 11, 1500, nullptr);  // the watchdog (recWatch)
    g_watchIdx = -2; g_watchT = GetTickCount64();
    if (s.cursor && !g_rec.curOn) hkMsg += L"  [cursor overlay unavailable: d3dcompiler_47.dll]";
    if (g_rec.refreshHz > 1 && s.fps > g_rec.refreshHz + 1)
        hkMsg += fmt(L"  [FPS is above this monitor's %.0f Hz: the extra frames are duplicates]", g_rec.refreshHz);
    std::wstring rcs = s.rc == 1 ? fmt(L"CBR %d Mbps", s.mbps) : fmt(L"CQ %d (max %d Mbps)", s.cq, s.mbps);
    status(fmt(L"Buffering %dx%d @ %d fps (monitor %.0f Hz), %s %s on %s, last %d s, %d audio track(s)%s.%s",
               g_rec.encW, g_rec.encH, s.fps, g_rec.refreshHz, g_rec.avc ? L"H.264" : L"HEVC", rcs.c_str(), g_rec.encName.c_str(), s.clipSec, (int)s.tracks.size(), (std::wstring(g_rec.curOn ? L", cursor" : L"") + (g_rec.bframes ? L", B-frames" : L"") + (g_rec.ring && !g_rec.ring->inRam() ? L", buffer in temp file" : L", buffer in locked RAM")).c_str(), hkMsg.c_str()));
}

// ---- saving: written to a local staging file first, then renamed (same drive) or copied (any other drive).
// A slow USB stick, SD card or network share can never stall capture or let the buffer overwrite the clip,
// a missing / full / read-only destination falls back to Videos\Clips, and "Saved" means it's flushed to the device.
static std::wstring normDir(std::wstring d) {
    while (!d.empty() && (d.back() == L' ' || d.back() == L'\t')) d.pop_back();
    while (!d.empty() && (d.front() == L' ' || d.front() == L'\t' || d.front() == L'"')) d.erase(d.begin());
    while (!d.empty() && d.back() == L'"') d.pop_back();
    for (auto& c : d) if (c == L'/') c = L'\\';
    while (d.size() > 3 && d.back() == L'\\') d.pop_back();
    if (d.size() == 2 && d[1] == L':') d += L'\\';
    return d;
}
static std::wstring joinPath(const std::wstring& dir, const std::wstring& name) { return (!dir.empty() && dir.back() == L'\\') ? dir + name : dir + L"\\" + name; }
static std::wstring workDir48(const std::wstring& dir); static std::wstring dirOf48(const std::wstring& p);
static bool onNetwork(const std::wstring& d) { return d.size() > 1 && ((d[0] == L'\\' && d[1] == L'\\' && d.compare(0, 4, L"\\\\?\\")) || (d[1] == L':' && GetDriveTypeW((d.substr(0, 2) + L"\\").c_str()) == DRIVE_REMOTE)); }
static bool ensureDir(const std::wstring& d) {
    if (d.empty()) return false;
    auto make = [](const std::wstring& f) { SHCreateDirectoryExW(nullptr, f.c_str(), nullptr); const DWORD a = GetFileAttributesW(f.c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0; };
    if (!onNetwork(d)) return make(d);
    // on the network: a drive that's away takes up to a minute to say so. Asked on a thread of its own, four seconds at most, and not again for a while
    static std::mutex m; static std::map<std::wstring, ULONGLONG> away;
    { std::lock_guard<std::mutex> l(m); auto i = away.find(d); if (i != away.end() && GetTickCount64() - i->second < 15000) return false; }
    try {
        auto p = std::make_shared<std::promise<bool>>(); auto f = p->get_future(); std::thread([p, d, make] { p->set_value(make(d)); }).detach();
        if (f.wait_for(std::chrono::seconds(4)) == std::future_status::ready) return f.get();
    } catch (const std::exception&) { return make(d); }
    std::lock_guard<std::mutex> l(m); away[d] = GetTickCount64(); return false;
}
// Somewhere a file of this size fits, when its own folder is full, gone or can't be written: the default folder, then a "Clipper"
// folder on the fixed drive with the most room. Empty: nowhere. avoid: a folder whose drive has just failed.
static uint64_t freeOn(const std::wstring& d) { ULARGE_INTEGER f{}; return GetDiskFreeSpaceExW(d.c_str(), &f, nullptr, nullptr) ? f.QuadPart : 0; }
static bool canWriteIn(const std::wstring& d) {
    if (!ensureDir(d)) return false;
    static std::atomic<unsigned> seq{0};
    const std::wstring p = joinPath(d, fmt(L".clipper-probe-%lu-%u", GetCurrentProcessId(), ++seq));
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0; const bool ok = WriteFile(h, "x", 1, &n, nullptr) && n == 1 && FlushFileBuffers(h); CloseHandle(h); return ok;
}
static std::wstring roomyDir(uint64_t need, const std::wstring& avoid) {
    auto root = [](const std::wstring& d) { wchar_t v[MAX_PATH]{}; return GetVolumePathNameW(d.c_str(), v, MAX_PATH) ? std::wstring(v) : d.substr(0, 3); };
    const std::wstring bad = avoid.empty() ? std::wstring() : root(avoid);
    if ((bad.empty() || _wcsicmp(root(g_defaultDir).c_str(), bad.c_str())) && ensureDir(g_defaultDir) && freeOn(g_defaultDir) >= need && canWriteIn(g_defaultDir)) return g_defaultDir;
    std::vector<std::pair<uint64_t, std::wstring>> at;
    for (DWORD m = GetLogicalDrives(), i = 0; i < 26; i++) if (m >> i & 1) {
        const std::wstring r = std::wstring(1, (wchar_t)(L'A' + i)) + L":\\";
        if (GetDriveTypeW(r.c_str()) != DRIVE_FIXED || (!bad.empty() && !_wcsicmp(r.c_str(), bad.c_str()))) continue;
        const uint64_t f = freeOn(r); if (f >= need) at.push_back({f, r + L"Clipper"});
    }
    std::sort(at.rbegin(), at.rend());
    for (auto& a : at) if (canWriteIn(a.second)) return a.second;
    return {};
}
static std::wstring uniqueSaveId() {
    static std::atomic<unsigned> seq{0};
    return fmt(L"%u_%llu_%u", (unsigned)GetCurrentProcessId(), (unsigned long long)GetTickCount64(), ++seq);
}
static FILE* newOutput(const std::wstring& path) {
    int fd = _wsopen(path.c_str(), _O_BINARY | _O_WRONLY | _O_CREAT | _O_EXCL, _SH_DENYRW, 0600);
    if (fd < 0) return nullptr;
    FILE* f = _fdopen(fd, "wb");
    if (!f) { _close(fd); DeleteFileW(path.c_str()); }
    return f;
}
static bool writeClip(const MkvJob& job, const std::wstring& path) {
    FILE* f = newOutput(path);
    if (!f) return false;
    setvbuf(f, nullptr, _IOFBF, 1 << 20);
    bool ok = mkv_write(job, f) && !fflush(f) && !ferror(f) && !_commit(_fileno(f));
    ok = (fclose(f) == 0) && ok;
    if (!ok) DeleteFileW(path.c_str());
    return ok;
}
// Move the staged file into dir as base.mkv (or base_2.mkv, ...). Returns the final path, or empty on failure.
static std::wstring placeFile(const std::wstring& stage, const std::wstring& dir, const std::wstring& base) {
    if (!ensureDir(dir)) return {};
    for (int i = 1; i < 1000; i++) {
        std::wstring dst = joinPath(dir, i == 1 ? base + L".mkv" : base + fmt(L"_%d.mkv", i));
        if (MoveFileExW(stage.c_str(), dst.c_str(), MOVEFILE_WRITE_THROUGH)) return dst;      // same drive: instant rename
        DWORD e = GetLastError();
        if (e == ERROR_ALREADY_EXISTS || e == ERROR_FILE_EXISTS) continue;
        // 1.48: the clip held open for a moment (antivirus scanning the new file, the indexer, a thumbnailer) - tried
        // again for up to 15 s instead of giving up and leaving the clip in the hidden work folder
        for (int k = 0; k < 60 && (e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION || e == ERROR_ACCESS_DENIED); k++) {
            Sleep(k < 10 ? 50 : 250);
            if (MoveFileExW(stage.c_str(), dst.c_str(), MOVEFILE_WRITE_THROUGH)) return dst;
            e = GetLastError();
        }
        if (e == ERROR_ALREADY_EXISTS || e == ERROR_FILE_EXISTS) continue;
        if (e != ERROR_NOT_SAME_DEVICE) return {};
        COPYFILE2_EXTENDED_PARAMETERS cp{}; cp.dwSize = sizeof cp;
        cp.dwCopyFlags = COPY_FILE_FAIL_IF_EXISTS | COPY_FILE_NO_BUFFERING;                     // other drive: copy without polluting the cache
        const auto local = dst + L"." + uniqueSaveId() + L".part";
        HRESULT hr = CopyFile2(stage.c_str(), local.c_str(), &cp);
        if (FAILED(hr)) return {};
        HANDLE h = CreateFileW(local.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        bool ok = h != INVALID_HANDLE_VALUE && FlushFileBuffers(h);
        if (h != INVALID_HANDLE_VALUE) ok = CloseHandle(h) && ok;
        if (!ok || !MoveFileExW(local.c_str(), dst.c_str(), MOVEFILE_WRITE_THROUGH)) {
            DWORD reason = GetLastError(); DeleteFileW(local.c_str());
            if (ok && (reason == ERROR_ALREADY_EXISTS || reason == ERROR_FILE_EXISTS)) continue;
            return {};
        }
        DeleteFileW(stage.c_str());
        return dst;
    }
    return {};
}

// Replay chains own only metadata, not the packets. New presses take fresh
// snapshots from the same ring, anchored at the exact original keyframe.
struct ReplayChain {
    std::weak_ptr<DiskRing> ring;
    ULONGLONG start=0;
    int seconds=0;
    bool mix=false;
    int64_t anchor=0;
    std::wstring dir,game;
    std::atomic<unsigned> turn{0};
    unsigned issued=0;
    std::wstring last;
    size_t frames=0;
    BY_HANDLE_FILE_INFORMATION saved{};
};
static bool clipIdentity(const std::wstring& file,BY_HANDLE_FILE_INFORMATION& f){
    HANDLE h=CreateFileW(file.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,
                         OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(h==INVALID_HANDLE_VALUE)return false;
    bool ok=GetFileInformationByHandle(h,&f) && f.nNumberOfLinks==1 &&
            !(f.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT);
    CloseHandle(h); return ok;
}
static bool sameClip(const ReplayChain& chain) {
    BY_HANDLE_FILE_INFORMATION b{};
    auto& a=chain.saved;
    return !chain.last.empty() && clipIdentity(chain.last,b) &&
           a.dwVolumeSerialNumber==b.dwVolumeSerialNumber && a.nFileIndexHigh==b.nFileIndexHigh &&
           a.nFileIndexLow==b.nFileIndexLow && !CompareFileTime(&a.ftLastWriteTime,&b.ftLastWriteTime) &&
           a.nFileSizeHigh==b.nFileSizeHigh && a.nFileSizeLow==b.nFileSizeLow;
}
static std::wstring publishClip(MkvJob& job, const std::wstring& dir, const std::wstring& base, std::wstring& msg, std::shared_ptr<RingPin>& pin, ReplayChain* chain=nullptr, bool* extended=nullptr) {
    wchar_t tp[MAX_PATH]{};
    DWORD len = GetTempPathW(MAX_PATH, tp);
    const auto name = L"Clipper28_" + uniqueSaveId() + L"~" + base + L".mkv.part";
    std::wstring stage;
    for (const auto& folder : {dir, len && len < MAX_PATH ? std::wstring(tp) : std::wstring(), g_defaultDir}) {
        if (!ensureDir(folder)) continue;
        auto path = joinPath(folder, name);
        if (writeClip(job, path)) { stage = path; break; }
    }
    // Not one of them: another drive with room, then all of them again a few times - a drive waking up or a network folder coming
    // back takes some seconds, and the clip's data is held in the buffer until then
    if (stage.empty()) {
        uint64_t need = 64ull << 20; for (auto& v : job.video) need += v->size + v->d.size();
        for (int k = 0; k < 4 && stage.empty(); k++) {
            if (k) Sleep(1000 * k);
            for (const auto& folder : {roomyDir(need + need / 10, dir), dir, g_defaultDir}) {
                if (folder.empty() || !ensureDir(folder)) continue;
                auto path = joinPath(folder, name);
                if (writeClip(job, path)) { stage = path; break; }
            }
        }
    }
    if (stage.empty()) { msg = L"SAVE FAILED. Cannot read the replay buffer or write the clip. Check free space."; return {}; }
    job.load = {}; job.video.clear(); job.audio.clear(); job.cursorBlob.clear(); pin.reset();
    // Only completed, committed files receive this marker. A crash while
    // publishing to another volume leaves a uniquely recoverable local copy.
    auto ready = stage.substr(0,stage.size()-5) + L".ready";
    if (MoveFileExW(stage.c_str(),ready.c_str(),MOVEFILE_WRITE_THROUGH)) stage=ready;
    if(chain && sameClip(*chain) &&
       MoveFileExW(stage.c_str(),chain->last.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)){
        *extended=true; msg=L"Clip extended: "+chain->last;
        return chain->last;
    }
    auto dst = placeFile(stage, dir, base);
    if (!dst.empty()) msg = L"Saved: " + dst;
    else if (_wcsicmp(dir.c_str(), g_defaultDir.c_str()) && !(dst = placeFile(stage, g_defaultDir, base)).empty())
        msg = L"Save folder unavailable. Saved to: " + dst;
    else if (!(dst = placeFile(stage, dirOf48(stage), base)).empty())
        msg = L"Save folder unavailable. Saved to: " + dst;
    else {
        auto keep = stage.substr(0,stage.rfind(L'.'));
        if (!MoveFileExW(stage.c_str(), keep.c_str(), MOVEFILE_WRITE_THROUGH)) keep = stage;
        msg = L"Could not move clip. Complete file kept at " + keep;
    }
    return dst;
}

// what a clip left half made when the engine went down while saving it: staged pieces ("Clipper28_<id>~<name>.mkv.part") and work files
static void dropHalves(const std::wstring& dir, const std::wstring& base) {
    wchar_t tp[MAX_PATH]{}; GetTempPathW(MAX_PATH, tp); std::set<std::wstring> at{dir, joinPath(dir, L".clipper-tmp"), g_defaultDir, joinPath(g_defaultDir, L".clipper-tmp"), tp};
    const std::wstring mine = std::to_wstring(GetCurrentProcessId()) + L"_";
    for (auto& d : at) for (const wchar_t* like : {L"Clipper28_*~", L".clipper-main-*~"}) {
        WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(joinPath(d, like + base + L".mkv*").c_str(), &fd); if (h == INVALID_HANDLE_VALUE) continue;
        do if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !wcsstr(fd.cFileName, mine.c_str())) DeleteFileW(joinPath(d, fd.cFileName).c_str()); while (FindNextFileW(h, &fd)); FindClose(h);
    }
}
// frames a clip should have but doesn't (the PC couldn't keep up): said when it's saved, so it never goes unnoticed
static std::wstring missingFramesNote(const MkvJob& j) {
    if (j.video.size() < 2) return {};
    int64_t a = INT64_MAX, b = INT64_MIN; for (auto& v : j.video) { a = std::min(a, v->idx); b = std::max(b, v->idx); }
    const int64_t span = b - a + 1, have = (int64_t)j.video.size(); if (span <= have) return {};
    const double pct = 100.0 * (double)(span - have) / (double)span;
    if (pct < 1.0) return {};
    // what it did keep up with: the fps that fits, rounded down to a common rate, with 10% headroom
    const double kept = j.fps * (double)have / (double)span * 0.9; int rec = 30;
    for (int r : {1000, 960, 720, 500, 480, 360, 300, 240, 200, 180, 165, 144, 120, 100, 90, 75, 60, 50, 40, 30}) if (r <= kept) { rec = r; break; }
    const double mpx = (double)j.w * j.h * rec / 1e6;
    return fmt(L"  [%.0f%% of the frames are missing (%lld of %lld): about %.0f fps came through at %dx%d. Set FPS to %d (or a smaller resolution) for clips with every frame - that's what makes blur clean (%.0f Mpixels/s)]",
               pct, (long long)(span - have), (long long)span, j.fps * (double)have / (double)span, j.w, j.h, rec, mpx);
}
// a blur's report (blend.h), as one line for the app: what comes before the details
static std::wstring shortReport(std::wstring s) {
    const size_t cut = s.find(L"" REPORT_CUT); if (cut == std::wstring::npos) return s;
    s.resize(cut); while (!s.empty() && s.back() == L'\n') s.pop_back();
    for (size_t i = 0; (i = s.find(L'\n', i)) != std::wstring::npos;) s.replace(i, 1, L", ");
    return s;
}
// how this was captured, for the comment stored in each saved file (Explorer: Properties > Details > Comments)
static std::wstring captureInfo() {
    const Settings& s = g_rec.s;
    std::wstring rc = s.rc == 1 ? fmt(L"CBR %d Mbps", s.mbps) : fmt(L"CQ %d (max %d Mbps)", s.cq, s.mbps);
    return fmt(L"Captured by Clipper: %dx%d @ %d fps (monitor %.0f Hz, screen delivering %d new fps), %s %s on %s, %s, clip length %d s.",
               g_rec.encW, g_rec.encH, s.fps, g_rec.refreshHz, g_rec.liveFps.load(), g_rec.avc ? L"H.264" : L"HEVC", rc.c_str(), g_rec.encName.c_str(),
               s.capMethod == 1 ? L"Windows Graphics Capture" : L"Desktop Duplication", s.clipSec);
}
// a recorded file's comment: what matters first, then the details
// how a clip's frames a..b were captured, where that changed on the way (fullscreen on or off, a hook that fell silent, a screen that couldn't be read)
static std::wstring captureChanges(int64_t a, int64_t b, int fps) {
    if (b < a || !g_rec.run || g_rec.s.fps != fps) return L"";
    std::wstring r, first; std::lock_guard<std::mutex> l(g_rec.dgM); int k = 0;
    for (auto& e : g_rec.srcNotes) { if (e.first <= a) first = e.second; else if (e.first <= b && k++ < 24) r += fmt(L"\r\n  %.1f s: ", (double)(e.first - a) / fps) + e.second; }
    if (first.empty() && r.empty()) return L"";
    return L"\r\nCaptured from: " + (first.empty() ? std::wstring(L"the screen") : first) + r;
}
static std::string clipComment(const MkvJob& j, std::wstring note, const std::wstring& how, const std::wstring& game) {
    int64_t a = INT64_MAX, b = INT64_MIN; for (auto& v : j.video) { a = std::min(a, v->idx); b = std::max(b, v->idx); }
    while (!note.empty() && note[0] == L' ') note.erase(0, 1);
    return utf8(L"Recorded with Clipper " CLIPPER_VERSION "\r\n" + (game.empty() ? L"" : game + L"\r\n") + fmt(L"%dx%d, %d fps, %.1f s\r\n", j.w, j.h, j.fps, b >= a ? (double)(b - a + 1) / std::max(1, j.fps) : 0.0) + (note.empty() ? L"" : note + L"\r\n") + L"" REPORT_CUT "\r\n" + how + captureChanges(a, b, j.fps));
}
// the rescued buffer (see RescueBuf), written as its own clip next to the new one
// 1.48: one clip across a capture restart. The part before it (trimmed from a keyframe so the whole is about the clip length)
// and the part after it are joined by FFmpeg without re-encoding; if they can't be, both files are kept in the same folder.
// 1.48: FFmpeg below normal priority (idle starved it while a game ran: a clip took a minute) with two threads and the GPU's
// decoder and encoder, in a job that ends it with the engine
static bool runHidden48(std::wstring cmd, DWORD ms) {
    static HANDLE job = [] {
        HANDLE j = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{}; li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (j && !SetInformationJobObject(j, JobObjectExtendedLimitInformation, &li, sizeof li)) { CloseHandle(j); j = nullptr; }
        return j; }();
    STARTUPINFOW si{}; si.cb = sizeof si; PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) return false;
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    DWORD code = 1;
    if (WaitForSingleObject(pi.hProcess, ms) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return code == 0;
}
static void trimRescue48(MkvJob& j, double keepSec) {
    if (j.video.size() < 2 || keepSec <= 0) return;
    int64_t last = 0; for (auto& v : j.video) last = std::max(last, v->idx);
    const int64_t from = last - (int64_t)(keepSec * j.fps);
    size_t cut = 0;
    for (size_t k = 0; k < j.video.size(); k++) if (j.video[k]->key && j.video[k]->idx <= from) cut = k;
    if (cut) { const int64_t was = j.video.front()->idx; j.video.erase(j.video.begin(), j.video.begin() + cut); j.cursorBlob = ptrCut(j.cursorBlob, j.video.front()->idx - was, INT64_MAX); }   // (the pointer's data counts from the first frame)
}
// a file FFmpeg made: on the disk before it takes the place of the one it was made from (a power cut leaves one or the other, whole)
static bool onDisk48(const std::wstring& f) { HANDLE h = CreateFileW(f.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr); if (h == INVALID_HANDLE_VALUE) return false; const bool ok = FlushFileBuffers(h) != FALSE; return CloseHandle(h) && ok; }
static std::wstring stitch48(const std::vector<std::wstring>& befores, const std::wstring& after) {
    if (g_ffmpeg48.empty() || GetFileAttributesW(g_ffmpeg48.c_str()) == INVALID_FILE_ATTRIBUTES) return L"";
    wchar_t tp[MAX_PATH]{}; if (!GetTempPathW(MAX_PATH, tp)) return L"";
    const std::wstring list = std::wstring(tp) + L"Clipper48_" + uniqueSaveId() + L".txt";
    const std::wstring out = joinPath(workDir48(dirOf48(after)), L".clipper-" + uniqueSaveId() + L".stitch48.mkv");   // (never a file beside the clip)
    auto q = [](const std::wstring& f) {
        std::string u = utf8(f), r = "file '";
        for (char ch : u) { if (ch == '\'') r += "'\\''"; else r += ch; }
        return r + "'\n";
    };
    { FILE* f = _wfopen(list.c_str(), L"wb"); if (!f) return L""; std::string t; for (auto& b : befores) t += q(b); t += q(after); fwrite(t.data(), 1, t.size(), f); fclose(f); }
    PtrJoin ptr; { auto all = befores; all.push_back(after); ptr.read(all); }   // (the pointer's data: FFmpeg leaves it out)
    const std::wstring cmd = L"\"" + g_ffmpeg48 + L"\" -hide_banner -loglevel error -nostdin -y -f concat -safe 0 -i \"" + list + L"\" -i \"" + after +
        L"\" -map 0:v -map 0:a? -map_metadata 1 -c copy -f matroska \"" + out + L"\"";
    const bool ok = runHidden48(cmd, 180000);
    DeleteFileW(list.c_str());
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!ok || !GetFileAttributesExW(out.c_str(), GetFileExInfoStandard, &fa) || (fa.nFileSizeLow | fa.nFileSizeHigh) == 0) { DeleteFileW(out.c_str()); return L""; }
    ptrAttach(out.c_str(), ptr.make(out.c_str(), 0, true));
    if (!onDisk48(out) || !MoveFileExW(out.c_str(), after.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH)) { DeleteFileW(out.c_str()); return L""; }
    return after;
}
// 1.48: where a clip is made before it's put in its folder - a hidden ".clipper-tmp" folder on the same drive (moving it
// into place is then a rename: never a half-copied file beside your clips), or Windows' temporary folder if that fails
static std::wstring workDir48(const std::wstring& dir) {
    const std::wstring d = joinPath(dir, L".clipper-tmp");
    if (ensureDir(d)) {
        SetFileAttributesW(d.c_str(), FILE_ATTRIBUTE_HIDDEN);
        static std::mutex m; static std::set<std::wstring> swept;   // (once per folder: what a crash or power cut left behind)
        bool first; { std::lock_guard<std::mutex> l(m); first = swept.insert(d).second; }
        if (first) {
            WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(joinPath(d, L".clipper-*").c_str(), &fd);
            FILETIME now; GetSystemTimeAsFileTime(&now);
            const uint64_t n = ((uint64_t)now.dwHighDateTime << 32) | now.dwLowDateTime;
            if (h != INVALID_HANDLE_VALUE) { do {
                const uint64_t w = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && n - w > 30ull * 60 * 10000000 && wcsncmp(fd.cFileName, L".clipper-main-", 14)) DeleteFileW(joinPath(d, fd.cFileName).c_str());
            } while (FindNextFileW(h, &fd)); FindClose(h); }
        }
        return d;
    }
    wchar_t tp[MAX_PATH]{}; GetTempPathW(MAX_PATH, tp); return tp;
}
static std::wstring dirOf48(const std::wstring& p) { const size_t k = p.find_last_of(L"\\/"); return k == std::wstring::npos ? std::wstring(L".") : p.substr(0, k); }
// 1.48: the overlays drawn into a clip before it's put in its folder: the app (which has them) is asked and answers when
// done ("burned <token> 1|0"). False: not drawn (no app, it failed, or Clipper is closing).
static std::mutex g_burnM; static std::condition_variable g_burnCv; static std::map<std::wstring, int> g_burnRes; static std::atomic<bool> g_appGone{false};
static std::atomic<bool> g_layersOn{false};                           // the app has overlay layers switched on (op layerson)
static bool burnOverlays48(const std::wstring& file, int64_t first, int64_t last);   // (below: it talks to the app)
// ---- 1.48: clips at the game's own settings. What a clip is made at: the game in front when it's saved (its fps, bitrate,
// quality). The buffer runs at the highest of them; a clip for a game set lower is encoded down to its settings.
struct Target48 { int fps = 60, mbps = 50, cq = 24, rc = 0; bool avc = false, y444 = false; UINT vendor = 0; };
static std::wstring targetKey48(const Target48& t) { return fmt(L"%d/%d/%d/%d/%d", t.fps, t.mbps, t.cq, t.rc, t.avc ? 1 : 0); }
static Target48 clipTarget48() {
    Target48 t; t.fps = g_profileFps ? g_profileFps : g_set.fps; t.mbps = g_profileMbps ? g_profileMbps : g_set.mbps;
    t.cq = g_profileCQ ? g_profileCQ : g_set.cq; t.rc = g_set.rc; t.avc = g_rec.avc; t.y444 = g_rec.fmt444; t.vendor = g_rec.gpuVendor;
    return t;
}
// does a clip captured at capFps / capMbps / capCq need encoding for t? (only ever down: never re-encoded to more)
static bool needsEncode48(const Target48& t, int capFps, int capMbps, int capCq) {
    return t.fps < capFps - 1 || t.mbps < capMbps || (t.rc == 0 && t.cq > capCq);
}
// encode48: in (one clip, or the parts of one, in order) -> dst at t's frame rate, bitrate and quality: the GPU's encoder
// (NVENC / AMF / Quick Sync, as the recorder), the CPU's if that fails. Audio tracks and the clip's details are copied as
// they are. The result replaces dst only once it's complete; false: dst untouched (the clip stays as captured).
// 1.48: the frames stay on the GPU from the decoder to the encoder (NVIDIA: CUDA, AMD: D3D11 + AMF, Intel: Quick Sync) -
// only the frame rate changes in between, which needs no pixels. A 360 fps part is then decoded at the GPU decoder's full speed
// instead of being copied to the CPU frame by frame. Then the same with the frames in memory, then the CPU's encoder: the first
// that works. skip: seconds dropped from the start (the joined parts can be longer than the clip).
static bool encode48(const std::vector<std::wstring>& in, const std::wstring& dst, const Target48& t, DWORD ms, double skip = 0) {
    if (in.empty() || g_ffmpeg48.empty() || GetFileAttributesW(g_ffmpeg48.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    wchar_t tp[MAX_PATH]{}; if (!GetTempPathW(MAX_PATH, tp)) return false;
    const std::wstring list = std::wstring(tp) + L"Clipper48_" + uniqueSaveId() + L".txt";
    const std::wstring out = joinPath(workDir48(dirOf48(dst)), L".clipper-" + uniqueSaveId() + L".enc48.mkv");   // (never a file beside the clip)
    auto q = [](const std::wstring& f) { std::string u = utf8(f), r = "file '"; for (char ch : u) { if (ch == '\'') r += "'\\''"; else r += ch; } return r + "'\n"; };
    { FILE* f = _wfopen(list.c_str(), L"wb"); if (!f) return false; std::string s; for (auto& p : in) s += q(p); fwrite(s.data(), 1, s.size(), f); fclose(f); }
    const std::wstring M = std::to_wstring(std::max(1, t.mbps)) + L"M", M2 = std::to_wstring(std::max(1, t.mbps) * 2) + L"M", Q = std::to_wstring(t.cq);
    const bool cbr = t.rc == 1;
    const std::wstring codec = t.avc ? L"h264" : L"hevc";
    const std::wstring nv = codec + L"_nvenc -preset p2" + (cbr ? L" -rc cbr -b:v " + M + L" -maxrate " + M : L" -rc vbr -cq " + Q + L" -b:v 0 -maxrate " + M) + L" -bufsize " + M2;
    const std::wstring amf = codec + L"_amf -quality speed" + (cbr ? L" -rc cbr -b:v " + M : L" -rc cqp -qp_i " + Q + L" -qp_p " + Q);
    const std::wstring qsv = codec + L"_qsv -preset veryfast" + (cbr ? L" -b:v " + M + L" -maxrate " + M : L" -global_quality " + Q);
    const std::wstring pix = t.y444 ? L" -pix_fmt yuv444p" : L" -pix_fmt yuv420p";
    struct Way { std::wstring in, enc; };
    std::vector<Way> ways;
    switch (gmf::vendorOf(t.vendor)) {
    case gmf::V_NVIDIA: ways.push_back({L"-hwaccel cuda -hwaccel_output_format cuda", nv}); ways.push_back({L"-hwaccel auto", nv + pix}); break;
    case gmf::V_AMD: ways.push_back({L"-hwaccel d3d11va -hwaccel_output_format d3d11", amf}); ways.push_back({L"-hwaccel auto", amf + L" -pix_fmt yuv420p"}); break;
    case gmf::V_INTEL: ways.push_back({L"-hwaccel qsv -hwaccel_output_format qsv", qsv}); ways.push_back({L"-hwaccel auto", qsv + L" -pix_fmt nv12"}); break;
    default: break;
    }
    ways.push_back({L"-threads 4", std::wstring(t.avc ? L"libx264 -preset veryfast" : L"libx265 -preset veryfast") + (cbr ? L" -b:v " + M + L" -maxrate " + M + L" -bufsize " + M2 : L" -crf " + Q) + pix});
    const std::wstring ss = skip > 0.05 ? fmt(L" -ss %.3f", skip) : std::wstring();
    PtrJoin ptr; ptr.read(in);                                          // (the pointer's data: FFmpeg leaves it out)
    bool ok = false;
    for (auto& w : ways) {
        const std::wstring cmd = L"\"" + g_ffmpeg48 + L"\" -hide_banner -loglevel error -nostdin -y " + w.in + L" -f concat -safe 0 -i \"" + list + L"\" -i \"" + in.back() +
            L"\" -map 0:v:0 -map 0:a? -map_metadata 1" + ss + L" -vf fps=" + std::to_wstring(t.fps) + L" -c:v " + w.enc + L" -g " + std::to_wstring(t.fps * 2) +
            L" -c:a copy -f matroska \"" + out + L"\"";
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (runHidden48(cmd, ms) && GetFileAttributesExW(out.c_str(), GetFileExInfoStandard, &fa) && (fa.nFileSizeLow | fa.nFileSizeHigh)) { ok = true; break; }
        DeleteFileW(out.c_str());
    }
    DeleteFileW(list.c_str());
    if (ok) ptrAttach(out.c_str(), ptr.make(out.c_str(), skip, false));
    if (ok && (!onDisk48(out) || !MoveFileExW(out.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH))) { DeleteFileW(out.c_str()); ok = false; }
    return ok;
}
// the background preparation of kept parts: one at a time, below normal priority; a part dropped meanwhile (older than any
// clip can reach) is skipped
struct PrepJob48 { std::weak_ptr<PartFile48> pf; std::shared_ptr<MkvJob> job; std::shared_ptr<DiskRing> rg; std::shared_ptr<RingPin> pin; std::wstring folder; int fps = 0, mbps = 0, cq = 0; };
static std::mutex g_prepM; static std::condition_variable g_prepCv; static std::deque<PrepJob48> g_prepQ;
static void prepPart48(const RescueBuf& r) {
    if (!r.job || r.job->video.empty() || !r.pf) return;
    static bool started = [] {
        std::thread([] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            for (;;) {
                PrepJob48 j;
                { std::unique_lock<std::mutex> l(g_prepM); g_prepCv.wait(l, [] { return !g_prepQ.empty(); }); j = std::move(g_prepQ.front()); g_prepQ.pop_front(); }
                auto pf = j.pf.lock(); if (!pf) continue;
                if (j.rg) { auto rg = j.rg; j.job->load = [rg](uint64_t off, uint32_t n, void* d) { return rg->read(off, n, d); }; }
                const double dur = (double)j.job->video.size() / std::max(1, j.job->fps);
                std::wstring m; const std::wstring raw = publishClip(*j.job, workDir48(j.folder), L".clipper-raw-" + uniqueSaveId(), m, j.pin);
                j.job.reset(); j.rg.reset();
                if (raw.empty()) continue;
                { std::lock_guard<std::mutex> l(pf->m); pf->raw = raw; pf->dur = dur; }
                const Target48 t = clipTarget48();                        // (the game in front now: the one switched to)
                if (!needsEncode48(t, j.fps, j.mbps, j.cq)) continue;
                const std::wstring conv = joinPath(workDir48(j.folder), L".clipper-conv-" + uniqueSaveId() + L".mkv");
                { std::lock_guard<std::mutex> l(pf->m); pf->busyFor = targetKey48(t); }
                const bool ok = encode48({raw}, conv, t, 1800000);
                {
                    std::lock_guard<std::mutex> l(pf->m);
                    if (ok) { pf->conv = conv; pf->cfps = t.fps; pf->cmbps = t.mbps; pf->ccq = t.cq; pf->crc = t.rc; pf->cavc = t.avc; }
                    pf->busyFor.clear();
                }
                pf->cv.notify_all();
            }
        }).detach();
        return true; }();
    (void)started;
    PrepJob48 j; j.pf = r.pf; j.job = std::make_shared<MkvJob>(*r.job); j.rg = r.rg; j.pin = r.pin; j.folder = r.folder; j.fps = r.job->fps; j.mbps = r.mbps; j.cq = r.cq;
    { std::lock_guard<std::mutex> l(g_prepM); g_prepQ.push_back(std::move(j)); }
    g_prepCv.notify_one();
}
static void saveClip(int seconds) {
    if (!seconds) seconds=clipLength();
    if (!g_set.clipping && !g_redo) { status(L"Clipping is off - press \"Start clipping\" first."); captureSignal(5); return; }
    // (1.48: 8 - a save now also encodes to the game's settings and joins restart parts, so it stays busy a few seconds)
    if (g_saving > 32) { status(L"Clip not saved. 32 saves are in progress. Try again when one finishes."); captureSignal(5); return; }
    auto job = std::make_shared<MkvJob>();
    std::shared_ptr<DiskRing> rg;
    auto pin = std::make_shared<RingPin>(g_rec.ring);    // nothing this save reads can be freed until it's done
    static std::shared_ptr<ReplayChain> previous;
    auto now=GetTickCount64();
    auto chain=previous;
    const auto folder=g_clipWant?g_pendingDir:(g_profileDir.empty()?g_set.dir:g_profileDir);
    const auto game=g_clipWant?g_pendingGame:g_profileGame;
    if(!g_extension || !chain || now-chain->start>(ULONGLONG)g_extension*1000 ||
       chain->seconds!=seconds || chain->ring.lock()!=g_rec.ring || chain->dir!=folder || chain->game!=game ||
       chain->mix!=g_mixClips) chain.reset();
    pruneRescues48();
    std::vector<RescueBuf> parts(g_rescues.begin(), g_rescues.end());   // (oldest first) what was kept across restarts
    int64_t first48 = 0, last48 = 0; int partMbps = -1, partCq = -1;
    if (g_rec.snapshot(*job, rg,seconds,chain?chain->anchor:-1)) { first48 = frameTime48(*job,false); last48 = frameTime48(*job,true); }
    else if (!parts.empty()) {
        // nothing new since a restart (just switched games): the newest kept part is the clip's end, the older ones join it
        RescueBuf r = parts.back(); parts.pop_back();
        job = std::make_shared<MkvJob>(*r.job); rg = r.rg; pin = r.pin; first48 = r.first; last48 = r.last; chain.reset(); partMbps = r.mbps; partCq = r.cq;
        trimRescue48(*job, seconds); first48 = last48 - (int64_t)((double)job->video.size() / std::max(1, job->fps) * g_freq);
        if (!g_rec.run) { g_watchIdx = -3; g_watchT = 0; recWatch(); }
    } else {
        // nothing to save yet: the press is remembered and the clip saved by itself as soon as capture delivers (recWatch)
        if (!g_clipWant) {g_clipWant = GetTickCount64();g_pendingSeconds=seconds;g_pendingDir=folder;g_pendingGame=game;}
        if (!g_rec.run) { g_watchIdx = -3; g_watchT = 0; recWatch(); }
        status(L"Nothing buffered yet - the clip will save by itself as soon as capture delivers. " + g_rec.diag());
        return;
    }
    // (the kept parts stay for later clips too - each clip works on its own copy: saving trims and empties it)
    for (auto& p : parts) p.job = std::make_shared<MkvJob>(*p.job);
    const bool extending = chain && job->video.front()->idx == chain->anchor;   // (Save again soon after: the same clip, longer)
    if(!chain || job->video.front()->idx!=chain->anchor){
        previous=chain=std::make_shared<ReplayChain>();
        chain->ring=rg; chain->start=now; chain->seconds=seconds; chain->dir=folder; chain->game=game;
        chain->anchor=job->video.front()->idx; chain->mix=g_mixClips;
    }
    const unsigned ticket=chain->issued++;
    std::wstring dir=folder;
    SYSTEMTIME t; GetLocalTime(&t);
    const bool redo = g_redo; std::wstring base = redo && !g_redoBase.empty() ? g_redoBase : clipBase(game,t);
    std::wstring dropNote = missingFramesNote(*job);
    {   // much shorter than the clip length although capture has run longer: say why (restarts, encoder) in the save message
        const double have = (double)job->video.size() / std::max(1, job->fps), ran = (double)g_rec.dgFrames.load() / std::max(1, job->fps);
        const double want = std::min<double>(seconds, ran);
        if (want > 5 && have < want * 0.7) dropNote += fmt(L" - SHORT: %.0f s of %.0f s. ", have, want) + g_rec.diag() + L" - please send me this line.";
    }
    g_clipWant = 0;
    job->mixAudio = g_mixClips;
    for (auto& p : parts) p.job->mixAudio = g_mixClips;
    g_saving++;
    const int clipFps = job->fps;
    const std::wstring capInfo = captureInfo(), gameTag = gameLineOf(game);
    const Target48 target = clipTarget48(); const int capMbps = partMbps >= 0 ? partMbps : g_rec.s.mbps, capCq = partCq >= 0 ? partCq : g_rec.s.cq;   // (what it was captured at)
    // 1.48: the "Clip saved" popup shows the moment the clip is asked for - making it can take a few seconds (joining the
    // parts from before a game switch, encoding to the game's settings, drawing the overlays in); a failure still says so
    const bool layers = g_layersOn.load() && !g_ovOk.load();          // (drawn into the frames already: nothing to draw in later)
    if (!redo) captureSignal(extending && parts.empty() && !needsEncode48(target, clipFps, capMbps, capCq) && !layers ? 4 : 1);
    g_redo = false;
    auto mark = std::make_shared<SaveMark>(rg, seconds, dir, game, base);
    std::thread([job, rg, dir, base, clipFps, pin, dropNote, capInfo, gameTag, chain,ticket, first48, last48, parts, seconds, target, capMbps, capCq, layers, mark, redo]() mutable {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); if (redo) dropHalves(dir, base);
        if (rg) job->load = [rg](uint64_t off, uint32_t n, void* dst) { return rg->read(off, n, dst); };
        job->comment = clipComment(*job, dropNote, capInfo, gameTag);
        std::wstring msg;
        while(chain->turn.load()!=ticket) Sleep(5); // workers only, never capture
        size_t frames=job->video.size();
        bool extended=false;
        std::wstring dst; int outFps = clipFps; int64_t scene0 = first48;
        // the parts kept across restarts (game switches) that fall in the clip's length, newest first (each from a keyframe)
        // 1.48: by time, not by frame count - a capture that's given fewer frames than its rate (a still screen: Windows
        // sends only changes) has the whole length all the same, and a part from before was joined in for nothing (the slow
        // way, through the hidden work folder). Only parts that reach into the clip's length count at all.
        double have = (double)(last48 - first48) / (double)g_freq;
        const int64_t winStart = last48 - (int64_t)((double)seconds * (double)g_freq);
        std::vector<size_t> use; bool same = !needsEncode48(target, clipFps, capMbps, capCq);
        for (size_t i = parts.size(); i-- > 0 && have < seconds - 0.5 && first48 > winStart + g_freq / 2;) {
            auto& p = parts[i];
            if (p.last <= winStart + g_freq / 4) break;           // (ended before the clip's start: older ones too)
            trimRescue48(*p.job, seconds - have);
            if (p.job->video.empty()) continue;
            { int64_t a = p.job->video.front()->idx, b = a; for (auto& v : p.job->video) b = std::max(b, v->idx + 1); have += (double)(b - a) / std::max(1, p.job->fps); }
            same = same && p.job->fps == clipFps && p.mbps == capMbps && p.cq == capCq;
            use.push_back(i);
        }
        if (use.empty() && same && !layers) {                       // a clip as captured: saved at once (Save again extends it)
            if(frames>chain->frames || !sameClip(*chain)) {
                dst=publishClip(*job,dir,base,msg,pin,chain.get(),&extended);
                if(!dst.empty()){
                    chain->frames=frames;
                    chain->last=clipIdentity(dst,chain->saved)?dst:L"";
                    msg+=dropNote;
                }
            } else msg=L"Already saved through the latest frame.";
            if(!dst.empty() && layers) savedScene48(dst,scene0,last48);
        } else {
            // 1.48: one clip, complete before it appears: made in a hidden folder on the clip's own drive - the parts from before
            // the game switch joined in (as they are when the settings match, otherwise encoded together at this game's settings),
            // the overlays drawn in - then put in the clip's folder. (It used to appear first as only the game part, and be
            // replaced up to a minute later: saved twice, by the look of it, and an overlay that never seemed to come.)
            chain->last.clear(); chain->frames = frames;                // (never extended in place)
            const std::wstring wd = workDir48(dir);
            std::wstring m0; const std::wstring main = publishClip(*job, wd, L".clipper-main-" + uniqueSaveId() + L"~" + base, m0, pin);
            if (main.empty()) msg = m0;
            else {
                // (the clip is safe on disk now. Joining and encoding: three at a time, however many are saved in a row)
                struct Gate { std::mutex m; std::condition_variable cv; int n = 0; }; static Gate gate;
                { std::unique_lock<std::mutex> l(gate.m); gate.cv.wait(l, [] { return gate.n < 3; }); gate.n++; }
                struct Leave { Gate& g; ~Leave() { { std::lock_guard<std::mutex> l(g.m); g.n--; } g.cv.notify_one(); } } leave{gate};
                std::vector<std::wstring> ins, temps; double joinedSec = (double)frames / std::max(1, clipFps);
                for (size_t k = use.size(); k-- > 0;) {                // oldest first
                    auto& p = parts[use[k]];
                    std::wstring f; double dur = 0;
                    if (!same && p.pf) {                                // already prepared in the background: as encoded for this game, or as captured
                        std::unique_lock<std::mutex> l(p.pf->m);
                        // (being encoded for this game right now: finished rather than started again - it's partway already)
                        p.pf->cv.wait_for(l, std::chrono::seconds(120), [&] { return p.pf->busyFor != targetKey48(target); });
                        if (!p.pf->conv.empty() && p.pf->cfps == target.fps && p.pf->cmbps == target.mbps && p.pf->ccq == target.cq && p.pf->crc == target.rc && p.pf->cavc == target.avc) f = p.pf->conv;
                        else if (!p.pf->raw.empty()) f = p.pf->raw;
                        dur = p.pf->dur;                                // (whole parts: the start is cut by encode48's skip)
                    }
                    if (f.empty()) {                                    // not ready yet: written now, from its keyframe in the clip's length
                        if (p.rg) { auto rr = p.rg; p.job->load = [rr](uint64_t off, uint32_t n, void* d) { return rr->read(off, n, d); }; }
                        dur = (double)p.job->video.size() / std::max(1, p.job->fps);
                        std::wstring rm; f = publishClip(*p.job, wd, L".clipper-part-" + uniqueSaveId(), rm, p.pin);   // (clears the job)
                        if (f.empty()) { for (auto& g : temps) DeleteFileW(g.c_str()); ins.clear(); temps.clear(); joinedSec = (double)frames / std::max(1, clipFps); continue; }
                        temps.push_back(f);
                    }
                    ins.push_back(f); joinedSec += dur;
                }
                const double skip = std::max(0.0, joinedSec - seconds);
                joinedSec -= skip;
                std::wstring note;
                bool encoded = false;
                if (!ins.empty()) {
                    auto all = ins; all.push_back(main);
                    bool ok = same ? !stitch48(ins, main).empty() : (encoded = encode48(all, main, target, 1800000, skip));
                    if (!ok && same) ok = encoded = encode48(all, main, target, 1800000, skip);   // (couldn't be joined as they are: encoded together)
                    if (ok) { scene0 = last48 - (int64_t)(joinedSec * g_freq); note += fmt(L"  (joined across %d game switch%s / restart%s)", (int)ins.size(), ins.size() == 1 ? L"" : L"es", ins.size() == 1 ? L"" : L"s"); }
                    else note += L"  (the part from before the game switch couldn't be joined - this clip starts at the switch)";
                    for (auto& f : temps) DeleteFileW(f.c_str());
                }
                if (!same && !encoded) encoded = encode48({main}, main, target, 1800000);
                if (encoded) { outFps = target.fps; note += fmt(L"  (%d fps, this game's settings)", target.fps); }
                else if (!same) note += fmt(L"  (kept at the captured %d fps: encoding it to %d fps failed)", clipFps, target.fps);
                const bool burned = layers && burnOverlays48(main, scene0, last48);
                if (layers && !burned) note += L"  (overlays couldn't be drawn in - they're kept with the clip)";
                dst = placeFile(main, dir, base);
                if (dst.empty() && _wcsicmp(dir.c_str(), g_defaultDir.c_str())) { dst = placeFile(main, g_defaultDir, base); if (!dst.empty()) note += L"  (its folder couldn't be written: saved in the default folder)"; }
                if (dst.empty()) msg = L"Could not move clip. Complete file kept at " + main;
                else {
                    msg = L"Saved: " + dst + dropNote + note;
                    if (layers && !burned) savedScene48(dst, scene0, last48);   // (the layout beside it: drawn in afterwards)
                }
            }
        }
        fwprintf(stderr, L"clip: %ls | parts %d, same %d, layers %d | %ls\n", dst.empty() ? L"(not saved)" : dst.c_str(), (int)use.size(), same ? 1 : 0, layers ? 1 : 0, msg.c_str()); fflush(stderr);
        ClipDone* cd = new ClipDone{msg, dst, outFps,false,extended}; cd->pre = true;
        if (!PostMessageW(g_wnd, WM_CLIPDONE, 0, (LPARAM)cd)) delete cd;
        ++chain->turn;
        g_saving--;
    }).detach();
}


// ---- recording (start / stop, like OBS's Record), alongside the replay buffer. A poll thread copies every new packet out of
// the replay buffer into a spill file next to the final file (so RAM never grows, however long it runs) and keeps only each
// packet's position; Stop writes the same .mkv a clip is (same muxer: video, every audio track, cursor data) from that file.
// So everything that works on a clip works on a recording. The buffer keeps running: clips can be saved while recording.
struct RecSession {
    std::atomic<bool> on{false}, stopReq{false}; std::thread th;
    std::mutex m;                                            // guards the counters the header reads
    std::vector<uint8_t> scratch;
    SYSTEMTIME began{}; ULONGLONG seenAt = 0;                // whose recording it is: the game in front the longest (UI thread)
    std::map<std::wstring, std::pair<ULONGLONG, std::wstring>> seen;   // its name: how long, its folder
    std::wstring dir, base, spill; FILE* wf = nullptr; ULONGLONG lastSync = 0; bool needKey = false; uint64_t fpos = 0;
    struct Pk { uint64_t off; uint32_t size; int32_t step; };   // a frame in the file: where, how large (top bit: a keyframe), how many frames after the one before. (16 bytes: an hour at 360 fps took 120 MB)
    std::deque<Pk> video; int64_t lastIdx = 0; std::vector<MkvAudioTrack> audio;
    std::shared_ptr<VPkt> lastV; std::vector<std::shared_ptr<APkt>> lastA;
    int64_t v0 = -1; bool curOn = false; Recorder::PtrMark ptr; std::vector<std::pair<uint64_t, uint32_t>> ptrAt;   // the pointer's data, in the file as it goes: where
    Target48 tgt; int capMbps = 0, capCq = 0;                // 1.48: the settings of the game in front when it started
    int w = 0, h = 0, fps = 60; std::vector<uint8_t> hvcc; bool avc = false; int64_t startTick = 0; bool gap = false; std::atomic<bool> ioErr{false};
};
static RecSession g_rs;
// a recording's pointer data from the pieces in its file
static std::vector<uint8_t> ptrOf(const MkvJob& j, std::vector<CursorData> ps) { if (j.video.empty()) return {}; int64_t v1 = 0; for (auto& v : j.video) v1 = std::max(v1, v->idx + 1); return ptrWhole(std::move(ps), j.video.front()->idx, v1, j.fps); }
static std::vector<uint8_t> ptrOf(const MkvJob& j, const std::vector<std::vector<uint8_t>>& bs) { std::vector<CursorData> ps; for (auto& b : bs) { CursorData c; if (c.parse(b)) ps.push_back(std::move(c)); } return ptrOf(j, std::move(ps)); }
// Reserved clusters are returned even when the process terminates unexpectedly.
static HANDLE g_headroom=INVALID_HANDLE_VALUE;

static void reserveRecordingSpace(const std::wstring& path){
    g_lowSpace=false;
    g_headroom=CreateFileW((path+L".reserve").c_str(),GENERIC_WRITE|DELETE,0,nullptr,
                     CREATE_NEW,FILE_ATTRIBUTE_HIDDEN|FILE_FLAG_DELETE_ON_CLOSE,nullptr);
    FILE_ALLOCATION_INFO alloc{};alloc.AllocationSize.QuadPart=64ll<<20;
    if(g_headroom!=INVALID_HANDLE_VALUE &&
       !SetFileInformationByHandle(g_headroom,FileAllocationInfo,&alloc,sizeof alloc)){
        CloseHandle(g_headroom);g_headroom=INVALID_HANDLE_VALUE;
    }
    if(g_headroom==INVALID_HANDLE_VALUE) postStatus(L"Storage reserve unavailable. Watching free space.");
}
static bool failedWrite(){return g_rs.ioErr.load();}
static bool recOn() { return g_rs.on.load(); }
static bool encoderShared() { return g_saving > 0; }
static std::wstring recHeader() {
    if (!g_rs.on) return {};
    const int64_t secs = (int64_t)((qpc() - g_rs.startTick) / g_freq);
    uint64_t b; { std::lock_guard<std::mutex> l(g_rs.m); b = g_rs.fpos; }
    return fmt(L"\x25CF  REC %d:%02d:%02d  (%.1f GB)", (int)(secs / 3600), (int)(secs / 60 % 60), (int)(secs % 60), b / 1073741824.0)
           + (g_set.clipping ? L"  \x00B7  clips still save" : L"");
}
// copies what arrived since the last call (true: something is being recorded)
static bool recPoll(RecSession& r) {
    Recorder& g = g_rec; if (r.ioErr) return false;
    RingPin pin(g.ring);                                     // nothing listed below can be freed while it's copied
    std::shared_ptr<DiskRing> rg = g.ring;
    std::vector<std::shared_ptr<VPkt>> nv;
    std::vector<uint8_t> hv;
    {   std::lock_guard<std::mutex> l(g.vm);
        hv = g.hvcc;
        size_t from = 0;
        if (r.v0 < 0) {
            if (hv.empty()) return false;                             // Windows' encoder: its first keyframe isn't out yet                                       // start: the newest keyframe (up to one GOP = 2 s before Record)
            int k = -1; for (size_t i = 0; i < g.vq.size(); i++) if (g.vq[i]->key) k = (int)i;
            if (k < 0) return false;
            from = (size_t)k;
        } else {
            size_t i = g.vq.size(); while (i > 0 && g.vq[i - 1] != r.lastV) i--;
            if (i == 0 && !g.vq.empty()) r.needKey = r.gap = true;   // fell behind the buffer (shouldn't): skip to a keyframe
            from = i;
        }
        nv.assign(g.vq.begin() + (ptrdiff_t)from, g.vq.end());
    }
    if (r.v0 < 0) {
        if (nv.empty()) return false;
        r.v0 = nv.front()->idx; r.w = g.encW; r.h = g.encH; r.fps = g.s.fps; r.hvcc = hv; r.avc = g.avc; r.curOn = g.curOn;
        r.audio.clear(); r.lastA.assign(g.tracks.size(), nullptr);
        for (auto& t : g.tracks) { MkvAudioTrack a; std::lock_guard<std::mutex> l(t->m); a.rate = t->rate; a.ch = t->ch; a.name = utf8(t->name); a.flac = !g.s.audioPcm && a.ch <= 8; r.audio.push_back(std::move(a)); }
    }
    auto& tmp=r.scratch;
    if (!r.fpos) {
        if (!rec_log::begin(r.wf,r.w,r.h,r.fps,r.avc,r.hvcc,r.audio)) { r.ioErr=true; return false; }
        auto pos = _ftelli64(r.wf); if (pos < 0) { r.ioErr=true; return false; }
        std::lock_guard<std::mutex> l(r.m); r.fpos=pos;
    }
    auto put = [&](const void* d, uint32_t n, uint64_t& at, int64_t pts, uint32_t kind) -> bool {
        at = r.fpos + sizeof(rec_log::Packet);
        if (!rec_log::append(r.wf,{pts,n,kind},d)) { r.ioErr=true; return false; }
        std::lock_guard<std::mutex> l(r.m); r.fpos=at+n+sizeof(uint32_t); return true;
    };
    for (auto& v : nv) {
        if (r.ioErr) break;
        r.lastV = v;
        if (r.needKey && !v->key) continue;
        const uint8_t* d = v->d.data(); uint32_t n = (uint32_t)v->d.size();
        if (v->d.empty()) { tmp.resize(v->size); if (!rg || !rg->read(v->off, v->size, tmp.data())) { r.needKey = r.gap = true; continue; } d = tmp.data(); n = v->size; }
        uint64_t at = 0; if (put(d,n,at,v->idx,v->key ? 1 : 0)) { r.video.push_back({at, n | (v->key ? 1u << 31 : 0), (int32_t)(v->idx - r.lastIdx)}); r.lastIdx = v->idx; r.needKey=false; }
    }
    for (size_t k = 0; k < g.tracks.size() && k < r.audio.size(); k++) {
        AudioTrack* t = g.tracks[k].get(); MkvAudioTrack& a = r.audio[k];
        std::vector<std::shared_ptr<APkt>> na;
        {   std::lock_guard<std::mutex> l(t->m);
            size_t from = 0;
            if (!r.lastA[k]) { const int64_t s0 = r.v0 * a.rate / r.fps; while (from < t->q.size() && t->q[from]->start + t->q[from]->frames(a.ch) <= s0) from++; }
            else { size_t i = t->q.size(); while (i > 0 && t->q[i - 1] != r.lastA[k]) i--; if (!i && !t->q.empty()) r.gap=true; from = i; }
            na.assign(t->q.begin() + (ptrdiff_t)from, t->q.end());
        }
        for (auto& c0 : na) {
            if (r.ioErr) break;
            const void* d = c0->d.data(); uint32_t n = (uint32_t)(c0->d.size() * 2);
            if (c0->d.empty()) { tmp.resize(c0->bytes); if (!rg || !rg->read(c0->off, c0->bytes, tmp.data())) { r.gap=true; r.lastA[k] = c0; continue; } d = tmp.data(); n = c0->bytes; }
            auto c = std::make_shared<APkt>(); c->start = c0->start; c->bytes = n;
            if (put(d,n,c->off,c0->start,2+(uint32_t)k)) a.pk.push_back(c);
            r.lastA[k] = c0;
        }
    }
    if (r.curOn && !r.ioErr) {
        std::vector<CursorData> ps; g.ptrTake(r.ptr, r.v0, INT64_MAX, r.stopReq, false, ps);
        for (auto& p : ps) { const std::vector<uint8_t> b = p.serialize(); uint64_t at = 0; if (put(b.data(), (uint32_t)b.size(), at, p.samples.front().frame, rec_log::kPointer)) r.ptrAt.push_back({at, (uint32_t)b.size()}); }
    }
    auto now=GetTickCount64();
    if (fflush(r.wf) || ferror(r.wf) || ((!r.lastSync || now-r.lastSync>=1000) && _commit(_fileno(r.wf)))) {
        r.ioErr=true; return false;
    }
    if (!r.lastSync || now-r.lastSync>=1000) {
        r.lastSync=now;
        ULARGE_INTEGER freeBytes{};
        // Finalization remuxes into a second file; keep enough space for both.
        if(GetDiskFreeSpaceExW(r.dir.c_str(),&freeBytes,nullptr,nullptr) &&
           freeBytes.QuadPart<r.fpos+r.fpos/10+(128ull<<20)) g_lowSpace=true;
    }
    return true;
}
// what's in front now is counted for the recording: called as it starts, before the game in front changes, and as it ends
static void recSeen() {
    if (!g_rs.on) return;
    const ULONGLONG now = GetTickCount64();
    auto& s = g_rs.seen[g_profileGame];
    s.first += now - g_rs.seenAt; s.second = g_profileDir;
    g_rs.seenAt = now;
}
static std::wstring g_recAvoid;                                         // the folder a recording has just been stopped in: its drive is full or failed
static void recStart() {
    if (g_rs.on) return;
    if (!g_set.clipping) { g_set.clipping = true; g_recTurnedOn = true; saveSettings(g_set); startRecorder(false); }   // capture has to run to record (turned off again when it ends: recToggle)
    else if (!g_rec.run) startRecorder(true);
    const bool resumed=g_resuming;
    if (!recordReady(GetTickCount64())) {
        if(!g_recPending) awaitCapture(false);
        status(L"Waiting for a fresh keyframe before recording."); updateClipButton(); return;
    }
    clearRequest();
    if (g_rs.th.joinable()) g_rs.th.join();
    SYSTEMTIME t; GetLocalTime(&t);
    g_rs.dir = ensureDir(g_set.dir) ? g_set.dir : g_defaultDir; ensureDir(g_rs.dir);
    // the save folder's drive is nearly full, failed a moment ago or can't be written: another one with room
    if (!g_recAvoid.empty() || freeOn(g_rs.dir) < (1ull << 30) || !canWriteIn(g_rs.dir)) {
        const std::wstring other = roomyDir(2ull << 30, g_recAvoid.empty() ? g_rs.dir : g_recAvoid);
        if (!other.empty()) g_rs.dir = other;
        else if (!g_recAvoid.empty() || freeOn(g_rs.dir) < (256ull << 20)) {
            updateClipButton(); status(L"Recording cannot start. No drive has room for it: free at least 256 MiB in the recording folder."); captureSignal(6); return;
        }
    }
    g_rs.base = clipBase(g_profileGame, t, true); g_rs.began = t; g_rs.seen.clear(); g_rs.seenAt = GetTickCount64();
    g_rs.spill = joinPath(g_rs.dir, g_rs.base + L"_" + uniqueSaveId() + L".cp28.recording");
    g_rs.wf = newOutput(g_rs.spill);
    if (!g_rs.wf) { updateClipButton(); status(L"Can't record: can't write to " + g_rs.dir); captureSignal(6); return; }
    reserveRecordingSpace(g_rs.spill);
    setvbuf(g_rs.wf,nullptr,_IOFBF,256*1024);
    g_rs.lastSync=0; g_rs.needKey=false;
    g_rs.fpos = 0; g_rs.video.clear(); g_rs.lastIdx = 0; g_rs.audio.clear(); g_rs.lastV = nullptr; g_rs.lastA.clear(); g_rs.v0 = -1; g_rs.ptr = {}; g_rs.ptrAt.clear();
    g_rs.gap = g_rs.ioErr = false; g_rs.stopReq = false;
    g_rs.startTick = qpc(); g_rs.tgt = clipTarget48(); g_rs.capMbps = g_rec.s.mbps; g_rs.capCq = g_rec.s.cq; g_rs.on = true;
    g_rs.th = std::thread([] {                                        // (at normal priority: a game using every core could keep it from copying in time)
        while (!g_rs.stopReq && !g_rs.ioErr) { recPoll(g_rs); for (int i = 0; i < 5 && !g_rs.stopReq; i++) Sleep(50); }
        recPoll(g_rs);                                        // the last packets, up to the moment of Stop
    });
    SetTimer(g_wnd, 10, 1000, nullptr);
    updateClipButton();
    if(!resumed) captureSignal(2);
    status(L"Recording " + (g_profileGame.empty() ? std::wstring(L"the desktop") : g_profileGame) + L" - press Stop recording" + (g_recordKeyOK ? L" or " + hotkeyText(g_set.recordKey) : std::wstring()) + L" to finish. Clips still save as usual.");
}
// stops and saves; the poll thread is joined right here (capture may be stopped right after), the .mkv is written in the background
static std::atomic<bool> g_recoverLater{false};                         // a recording's data is waiting to be finished (no room): tried again now and then
static void recStop(const wchar_t* why, bool endingCapture) {
    if (!g_rs.on) return;
    // Let delayed B-frames reach the ring without ending the shared replay session.
    bool shortTail=false;
    if (!why && g_rec.run && !g_rs.ioErr) {
        const auto target=g_rec.dgSent.load();
        const auto until=GetTickCount64()+250;
        while (g_rec.stored<target && GetTickCount64()<until && !g_rs.ioErr) Sleep(4);
        shortTail=g_rec.stored<target;
    }
    // When capture itself is ending, let NVENC/MF drain before the final poll.
    if (endingCapture) {
        g_rec.run=false;
        if (g_rec.vth.joinable()) g_rec.vth.join();
        for (auto& t:g_rec.tracks) if (t->th.joinable()) t->th.join();
    }
    g_rs.stopReq = true; if (g_rs.th.joinable()) g_rs.th.join();
    if (shortTail || (endingCapture && g_rec.stored < g_rec.dgSent)) g_rs.gap=true;
    if(g_headroom!=INVALID_HANDLE_VALUE){CloseHandle(g_headroom);g_headroom=INVALID_HANDLE_VALUE;}
    recSeen();
    g_rs.on = false; KillTimer(g_wnd, 10);
    if (fflush(g_rs.wf) || ferror(g_rs.wf) || _commit(_fileno(g_rs.wf))) g_rs.ioErr=true;
    if (fclose(g_rs.wf)) g_rs.ioErr=true;
    g_rs.wf=nullptr; std::vector<uint8_t>().swap(g_rs.scratch); g_rs.lastV.reset(); g_rs.lastA.clear();
    auto job = std::make_shared<MkvJob>();
    job->w = g_rs.w; job->h = g_rs.h; job->fps = g_rs.fps; job->hvcc = g_rs.hvcc; job->avc = g_rs.avc; job->audio.swap(g_rs.audio);
    {   auto all = std::make_shared<std::vector<VPkt>>(g_rs.video.size()); job->video.reserve(all->size()); int64_t idx = 0; size_t i = 0;
        for (auto& q : g_rs.video) { VPkt& v = (*all)[i++]; v.idx = idx += q.step; v.key = q.size >> 31; v.size = q.size & 0x7FFFFFFF; v.off = q.off; job->video.emplace_back(all, &v); }
        std::deque<RecSession::Pk>().swap(g_rs.video); }
    std::vector<std::pair<uint64_t, uint32_t>> ptrAt; ptrAt.swap(g_rs.ptrAt); g_rs.ptr = {};
    std::wstring dir = g_rs.dir, base = g_rs.base, gameTag; const std::wstring home = g_rs.dir, spill = g_rs.spill;
    ULONGLONG most = 0;
    for (auto& s : g_rs.seen) if (s.second.first > most) {           // saved with that game's clips, under its name
        most = s.second.first; base = clipBase(s.first, g_rs.began, true); gameTag = gameLineOf(s.first);
        dir = s.second.second.empty() ? g_rs.dir : s.second.second;
    }
    g_rs.seen.clear();
    const bool gap = g_rs.gap, ioErr = g_rs.ioErr;
    updateClipButton();
    if (job->video.empty() && ioErr) { status(L"Drive error. Check recording data at " + spill); captureSignal(6); return; }
    if (job->video.empty()) { DeleteFileW(spill.c_str()); status(L"Recording stopped - nothing was recorded. " + g_rec.diag() + L" - please send me this line."); return; }
    const double secs = (double)(job->video.size()) / std::max(1, job->fps);
    status(fmt(L"Finishing the recording (%d:%02d)%s... clips and everything else keep working.", (int)(secs / 60), (int)secs % 60, why ? (std::wstring(L" - ") + why).c_str() : L""));
    g_saving++;
    const std::wstring capInfo = captureInfo();
    const bool segment=g_resuming && !ioErr && !g_lowSpace;
    const Target48 tgt = g_rs.tgt; const int capFps = g_rec.s.fps, capMbps = g_rs.capMbps, capCq = g_rs.capCq;
    const bool sceneToo = g_layersOn.load() && !g_ovOk.load();       // (the overlays aren't in the frames: kept beside it)
    std::thread([job, ptrAt, dir, base, home, spill, gap, ioErr, capInfo, gameTag, segment, first48=frameTime48(*job,false), last48=frameTime48(*job,true), tgt, capFps, capMbps, capCq, sceneToo]() mutable {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        const std::wstring dropNote = missingFramesNote(*job);
        HANDLE rf = CreateFileW(spill.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        std::wstring msg, dst;
        if (rf == INVALID_HANDLE_VALUE) msg = L"RECORDING FAILED: its data file is gone (" + spill + L").";
        else {
            job->load = [rf](uint64_t off, uint32_t n, void* d) { OVERLAPPED o{}; o.Offset = (DWORD)off; o.OffsetHigh = (DWORD)(off >> 32); DWORD got = 0; return ReadFile(rf, d, n, &got, &o) && got == n; };
            { std::vector<CursorData> ps; for (auto& q : ptrAt) { std::vector<uint8_t> b(q.second); CursorData c; if (job->load(q.first, q.second, b.data()) && c.parse(b)) ps.push_back(std::move(c)); } job->cursorBlob = ptrOf(*job, std::move(ps)); }
            std::wstring part = spill + L".part";
            job->comment=clipComment(*job, dropNote, capInfo, gameTag);
            bool ok = writeClip(*job, part);
            for (int k = 0; k < 3 && !ok; k++) {                       // no room beside it: on another drive
                LARGE_INTEGER sz{}; GetFileSizeEx(rf, &sz);
                const std::wstring other = roomyDir((uint64_t)sz.QuadPart + (256ull << 20), home);
                if (!other.empty()) { part = joinPath(other, L"Clipper28_" + uniqueSaveId() + L"~" + base + L".mkv.part"); ok = writeClip(*job, part); }
                if (!ok) { Sleep(2000); part = spill + L".part"; ok = writeClip(*job, part); }
            }
            job.reset(); CloseHandle(rf);
            if (ok) { dst = placeFile(part, dir, base); if (dst.empty() && _wcsicmp(dir.c_str(), home.c_str())) dst = placeFile(part, home, base); if (dst.empty()) dst = placeFile(part, dirOf48(part), base); }   // (the game's folder can't be written: the save folder)
            if (!dst.empty()) { if (ioErr) MoveFileExW(spill.c_str(), (spill+L".damaged").c_str(), MOVEFILE_WRITE_THROUGH); else DeleteFileW(spill.c_str()); msg = L"Recording saved: " + dst; }
            else { g_recoverLater = true; msg = L"RECORDING NOT FINISHED YET: no room for it. Free some space - Clipper tries again by itself every 2 minutes. Its data is safe in " + spill; }
            if (!dst.empty()) msg += dropNote;
            if (!dst.empty() && gap) msg += L" (capture or audio gap detected, or the encoder did not finish in time)";
            if (!dst.empty() && ioErr) msg += L" (the drive stopped taking data partway - it ends early: disk full?)";
            if (!dst.empty() && needsEncode48(tgt, capFps, capMbps, capCq)) {   // 1.48: at the game's own settings, like clips
                if (encode48({dst}, dst, tgt, 6 * 3600 * 1000)) msg += fmt(L"  (%d fps, this game's settings)", tgt.fps);
                else msg += fmt(L"  (kept at the captured %d fps: encoding it to this game's %d fps failed)", capFps, tgt.fps);
            }
        }
        if(!dst.empty() && sceneToo) savedScene48(dst,first48,last48);
        ClipDone* cd = new ClipDone{msg, dst, 0, true,false,segment};
        if (!dst.empty()) { double f = 0, sc = 0; clipFpsLen(dst, f, sc); cd->fps = (int)std::lround(f); }
        if (!PostMessageW(g_wnd, WM_CLIPDONE, 0, (LPARAM)cd)) delete cd;
        g_saving--;
    }).detach();
}
// Clips that were being written when the PC or Clipper went down ("Clipper28_<id>~<name>.mkv.part"): what's whole of one is kept as
// "<name>_recovered.mkv", the rest goes, and so do half-made copies ("<clip>.mkv.<id>.part": the clip itself was left where it was)
static void sweepHalves(const std::wstring& dir, FILETIME before, const std::wstring& skip) {
    WIN32_FIND_DATAW fd{}; HANDLE h = FindFirstFileW(joinPath(dir, L"*.part").c_str(), &fd); if (h == INVALID_HANDLE_VALUE) return;
    std::vector<std::wstring> names; do if (!(fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) && CompareFileTime(&fd.ftLastWriteTime, &before) < 0) names.push_back(fd.cFileName); while (FindNextFileW(h, &fd)); FindClose(h);
    for (auto& f : names) {
        if (!skip.empty() && f.find(skip) != f.npos) continue; const std::wstring path = joinPath(dir, f), stem = f.substr(0, f.size() - 5);
        unsigned pid = 0, n = 0; unsigned long long tick = 0; int len = 0; const size_t dot = stem.rfind(L'.');
        const bool copy = dot != stem.npos && swscanf(stem.c_str() + dot, L".%u_%llu_%u%n", &pid, &tick, &n, &len) == 3 && dot + len == stem.size(), staged = !f.rfind(L"Clipper28_", 0) && f.find(L'~') != f.npos && stem.size() > 4 && !_wcsicmp(stem.c_str() + stem.size() - 4, L".mkv");
        const wchar_t rec[] = L".cp28.recording"; const size_t rl = wcslen(rec);   // (a recording being finished: made again from its data, which is still there)
        if (copy || (stem.size() > rl && !stem.compare(stem.size() - rl, rl, rec))) { DeleteFileW(path.c_str()); continue; }
        if (!staged) continue;
        HANDLE w = CreateFileW(path.c_str(), GENERIC_READ | DELETE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr); if (w == INVALID_HANDLE_VALUE) continue; CloseHandle(w);   // (another Clipper is writing it)
        double rate = 0, seconds = 0; clipFpsLen(path, rate, seconds); const std::wstring base = stem.substr(stem.find(L'~') + 1, stem.size() - 4 - stem.find(L'~') - 1), out = joinPath(dir, uniqueSaveId() + L".part");
        std::wstring err, dst; std::string info; std::atomic<bool> stop{false};
        if (rate > 0 && seconds >= 1 && losslessTrim(path, out, -1, -1, {}, {}, {}, err, info, &stop, [](double) {}, nullptr)) dst = placeFile(out, dir, base + L"_recovered"); else DeleteFileW(out.c_str());
        if (!dst.empty() || seconds < 1) DeleteFileW(path.c_str());
        if (!dst.empty()) postStatus(L"Recovered what was written of a clip: " + dst);
    }
}
static void recoverRecordings() {   // (after adoptBuffers: a clip that's saved again from the kept buffer isn't also recovered from its half-made files)
    g_recoverLater = false;
    std::vector<std::wstring> dirs{g_set.dir};
    if (_wcsicmp(g_set.dir.c_str(),g_defaultDir.c_str())) dirs.push_back(g_defaultDir);
    wchar_t tp[MAX_PATH]{};
    DWORD len=GetTempPathW(MAX_PATH,tp);
    if (len && len<MAX_PATH) dirs.emplace_back(tp);
    std::vector<std::wstring> more;                                    // the games' own folders, and where other drives were used
    for (DWORD m = GetLogicalDrives(), i = 0; i < 26; i++) if (m >> i & 1) {
        const std::wstring r = std::wstring(1, (wchar_t)(L'A' + i)) + L":\\";
        if (GetDriveTypeW(r.c_str()) == DRIVE_FIXED) more.push_back(r + L"Clipper");
    }
    for (auto& d : g_profileDirs) more.push_back(d);
    for (const auto& root : {g_set.dir, g_defaultDir}) {
        WIN32_FIND_DATAW fd{}; HANDLE h = FindFirstFileW(joinPath(root, L"*").c_str(), &fd); int n = 0;
        if (h == INVALID_HANDLE_VALUE) continue;
        do if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && fd.cFileName[0] != L'.') more.push_back(joinPath(root, fd.cFileName));
        while (++n < 1000 && FindNextFileW(h, &fd));
        FindClose(h);
    }
    const auto scanStart=[] { FILETIME ft; GetSystemTimeAsFileTime(&ft); return ft; }();
    ++g_saving;
    std::thread([dirs,more,scanStart,skip=g_redoBase]() mutable {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        const size_t own = dirs.size();
        for (auto& d : more) if (std::none_of(dirs.begin(), dirs.end(), [&](auto& e) { return !_wcsicmp(e.c_str(), d.c_str()); })) dirs.push_back(d);
        // the name a clip was to have: after the "~" ("Clipper28_12_34~Overwatch 2_2026-....mkv.ready")
        auto named = [](const std::wstring& f, const wchar_t* tail) {
            const size_t a = f.rfind(L'~'), b = f.rfind(tail);
            return a != std::wstring::npos && b != std::wstring::npos && b > a + 1 ? f.substr(a + 1, b - a - 1) + L"_recovered" : std::wstring(L"Recovered_clip");
        };
        auto again = [&](const wchar_t* f) { return !skip.empty() && wcsstr(f, skip.c_str()); };   // (this one is being saved again)
        for (size_t at = 0; at < dirs.size(); at++) {
            const std::wstring dir = dirs[at];
            if (dir.empty()) continue;
            WIN32_FIND_DATAW fd{};
            sweepHalves(dir, scanStart, skip);
            // clips that were whole and only being joined, encoded or given their overlays when Clipper or the PC stopped
            const std::wstring wd = joinPath(dir, L".clipper-tmp");
            for (const wchar_t* like : {L".clipper-main-*.mkv", L"Clipper28_*~.clipper-main-*.mkv.ready"}) {
            HANDLE mains = FindFirstFileW(joinPath(wd, like).c_str(), &fd);
            if (mains != INVALID_HANDLE_VALUE) {
                do {
                    if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) || CompareFileTime(&fd.ftLastWriteTime,&scanStart)>=0 || again(fd.cFileName)) continue;
                    const auto path = joinPath(wd, fd.cFileName);
                    double rate=0,seconds=0; clipFpsLen(path,rate,seconds);
                    if (rate<=0 || seconds<=0) continue;
                    const auto dst = placeFile(path, dir, named(fd.cFileName, L".mkv"));   // (rfind: also before ".ready")
                    if (!dst.empty()) postStatus(L"Recovered clip: " + dst);
                } while (FindNextFileW(mains, &fd));
                FindClose(mains);
            } }
            HANDLE clips=FindFirstFileW(joinPath(dir,L"Clipper28_*.mkv.ready").c_str(),&fd);
            if (clips!=INVALID_HANDLE_VALUE) {
                do {
                    if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) ||
                        CompareFileTime(&fd.ftLastWriteTime,&scanStart)>=0 || again(fd.cFileName)) continue;
                    auto path=joinPath(dir,fd.cFileName);
                    double rate=0,seconds=0;
                    clipFpsLen(path,rate,seconds);
                    if (rate<=0 || seconds<=0) { postStatus(L"Unverified clip retained at "+path); continue; }
                    const auto base=named(fd.cFileName,L".mkv.ready");
                    auto dst=placeFile(path,at<own?dirs.front():dir,base);
                    if (dst.empty()) dst=placeFile(path,g_defaultDir,base);
                    postStatus(dst.empty() ? L"Clip retained at "+path : L"Recovered clip: "+dst);
                } while (FindNextFileW(clips,&fd));
                FindClose(clips);
            }
            HANDLE h=FindFirstFileW(joinPath(dir,L"*.cp28.recording").c_str(),&fd);
            if (h==INVALID_HANDLE_VALUE) continue;
            do {
                if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) || CompareFileTime(&fd.ftLastWriteTime,&scanStart)>=0) continue;
                auto path=joinPath(dir,fd.cFileName);
                FILE* f=_wfsopen(path.c_str(),L"rb",_SH_DENYWR);
                if (!f) continue;
                MkvJob job; bool torn=false; std::vector<std::vector<uint8_t>> ptr;
                auto part=path+L"."+uniqueSaveId()+L".part";
                std::wstring dst;
                if (rec_log::recover(f,job,torn,&ptr) && (job.cursorBlob = ptrOf(job, ptr), writeClip(job,part))) {
                    auto base=std::wstring(fd.cFileName);
                    dst=placeFile(part,dir,base.substr(0,base.size()-wcslen(L".cp28.recording"))+L"_recovered");
                }
                if (dst.empty() && !job.video.empty()) {              // (no room beside it: on another drive)
                    LARGE_INTEGER sz{}; WIN32_FILE_ATTRIBUTE_DATA fa{};
                    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) { sz.LowPart = fa.nFileSizeLow; sz.HighPart = (LONG)fa.nFileSizeHigh; }
                    const auto other = roomyDir((uint64_t)sz.QuadPart + (256ull << 20), dir);
                    if (!other.empty()) {
                        part = joinPath(other, uniqueSaveId() + L".part");
                        auto base = std::wstring(fd.cFileName);
                        if (writeClip(job, part)) dst = placeFile(part, other, base.substr(0, base.size() - wcslen(L".cp28.recording")) + L"_recovered");
                    }
                }
                fclose(f);
                if (!dst.empty()) {
                    if (torn) MoveFileExW(path.c_str(),(path+L".damaged").c_str(),MOVEFILE_WRITE_THROUGH);
                    else DeleteFileW(path.c_str());
                    postStatus((torn ? L"Recovered up to the last complete packet: " : L"Recovered recording: ")+dst);
                } else { g_recoverLater = true; postStatus(L"Recovery failed. Original recording data retained at "+path+L" - tried again every 2 minutes."); }
            } while (FindNextFileW(h,&fd));
            FindClose(h);
        }
        --g_saving;
    }).detach();
}
static void recToggle() {
    g_recAvoid.clear();
    if (g_rs.on) {
        recStop();
        // 1.48: the replay buffer goes back to how it was - Record switched it on (a recording needs capture) and it stayed on
        if (g_recTurnedOn && g_set.clipping) { g_recTurnedOn = false; toggleClipping(); }
    }
    else if (g_recPending) {
        clearRequest(); updateClipButton(); status(L"Recording request cancelled.");
        if (g_recTurnedOn && g_set.clipping) { g_recTurnedOn = false; toggleClipping(); }
    }
    else {
        g_failures=0;
        // 1.48: a recording keeps the encoder it starts with - so it starts with the game's own settings, even if a game
        // was opened a moment ago and capture hasn't switched to them yet; recording begins once capture runs
        auto cfg=effectiveCapture(); auto& cur=g_rec.s;
        if(g_set.clipping && g_rec.run && (cfg.fps!=cur.fps||cfg.mbps!=cur.mbps||cfg.cq!=cur.cq||g_rec.asked444!=g_yuv444.load())){
            startRecorder(false); awaitCapture(false);
            status(L"Switching to this game's recording settings - recording starts in a moment.");
        } else recStart();
    }
}

// ---- frame blending of this session's high-fps clips (Blur app if installed, built-in blender otherwise)
static std::wstring blurConfigPath(int i) {               // 1: blur-config.cfg, 2/3: blur-config-2.cfg / -3.cfg
    return g_ini.substr(0, g_ini.find_last_of(L'\\')) + (i <= 1 ? std::wstring(L"\\blur-config.cfg") : fmt(L"\\blur-config-%d.cfg", i));
}
static const char* kDefaultBlurCfg =
    "- blur\nblur: true\nblur amount: 1\nblur output fps: 60\nblur weighting: gaussian_sym\n\n"
    "- interpolation\ninterpolate: true\ninterpolated fps: 1920\n\n"
    "- rendering\nquality: 0\npreview: false\ndetailed filenames: true\n\n"
    "- timescale\ninput timescale: 1\noutput timescale: 1\nadjust timescaled audio pitch: false\n\n"
    "- filters\nbrightness: 1\nsaturation: 1\ncontrast: 1\n\n"
    "- advanced rendering\ngpu: true\ngpu type (nvidia/amd/intel): nvidia\ndeduplicate: false\n"
    "custom ffmpeg filters: -c:v hevc_nvenc -preset slow -rc cbr -b:v 300M -maxrate 300M -bufsize 300M -c:a copy\n\n"
    "- advanced blur\nblur weighting gaussian std dev: 2\nblur weighting triangle reverse: false\nblur weighting bound: [0,2]\n\n"
    "- advanced interpolation\ninterpolation program (svp/rife/rife-ncnn): svp\ninterpolation speed: faster\ninterpolation tuning: weak\ninterpolation algorithm: 13\n\n"
    "- clipper\ndrag lock: true\nblend as light: false\npixel debug view: false\n";
// Clipper's own Blur configs (3 slots). Config 1 starts as a copy of Blur's global config (%APPDATA%\blur\.blur-config.cfg) if
// there is one, else a default; configs 2 and 3 start as copies of config 1.
// the default config, for this PC's GPU (Blur itself reads "gpu type" and the ffmpeg encoder; Clipper's blender reads the bitrate)
static std::string defaultBlurCfg() {
    std::string c = kDefaultBlurCfg;
    gmf::Hardware h = gmf::detectHardware(); gmf::Vendor v = gmf::V_OTHER;
    for (auto& g : h.gpus) if (g.hasOutput) { v = g.vendor; break; }
    if (v == gmf::V_OTHER && !h.gpus.empty()) v = h.gpus[0].vendor;
    auto sub = [&](const std::string& a, const std::string& b) { size_t k = c.find(a); if (k != std::string::npos) c.replace(k, a.size(), b); };
    if (v == gmf::V_AMD) { sub("gpu type (nvidia/amd/intel): nvidia", "gpu type (nvidia/amd/intel): amd"); sub("-c:v hevc_nvenc -preset slow -rc cbr", "-c:v hevc_amf -quality quality -rc cbr"); }
    else if (v == gmf::V_INTEL) { sub("gpu type (nvidia/amd/intel): nvidia", "gpu type (nvidia/amd/intel): intel"); sub("-c:v hevc_nvenc -preset slow -rc cbr", "-c:v hevc_qsv -preset slow"); }
    return c;
}
static std::wstring ensureBlurConfig(int i) {
    std::wstring p = blurConfigPath(i);
    if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
    SHCreateDirectoryExW(nullptr, p.substr(0, p.find_last_of(L'\\')).c_str(), nullptr);
    if (i > 1 && CopyFileW(ensureBlurConfig(1).c_str(), p.c_str(), TRUE)) return p;
    if (i > 1) { if (FILE* f = _wfopen(p.c_str(), L"wb")) { fputs(defaultBlurCfg().c_str(), f); fclose(f); } return p; }
    wchar_t ad[MAX_PATH];
    if (GetEnvironmentVariableW(L"APPDATA", ad, MAX_PATH)) {
        std::wstring g = std::wstring(ad) + L"\\blur\\.blur-config.cfg";
        if (CopyFileW(g.c_str(), p.c_str(), TRUE)) return p;
    }
    if (FILE* f = _wfopen(p.c_str(), L"wb")) { fputs(defaultBlurCfg().c_str(), f); fclose(f); }
    return p;
}
static void openBlurConfig() {
    std::wstring p = ensureBlurConfig(g_set.blurCfg);
    ShellExecuteW(g_wnd, L"open", L"notepad.exe", (L"\"" + p + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
    status(fmt(L"Editing Blur config %d - same format as the Blur app, so you can paste any Blur config in. Save the file; the next frame blend uses it.", g_set.blurCfg));
}
static std::string readFileA(const std::wstring& p) {
    std::string t; if (FILE* f = _wfopen(p.c_str(), L"rb")) { char b[4096]; size_t r; while ((r = fread(b, 1, sizeof b, f)) > 0) t.append(b, r); fclose(f); } return t;
}
static std::wstring describeBlurConfig(int i) {             // one-line summary shown when switching configs
    BlurSettings b = parseBlurConfig(readFileA(ensureBlurConfig(i)));
    std::wstring d = fmt(L"Config %d: %S fps out", i, bl_fpsText(b.outFps).c_str());
    d += b.blur ? fmt(L", blur amount %g (%S)", b.amount, b.weighting.c_str()) : L", blur off";
    d += b.interpolate ? fmt(L", interpolated %S", b.interpolatedFps.empty() ? "1200" : b.interpolatedFps.c_str()) : L", no interpolation";
    if (b.interpolate && b.preInterpolate) d += fmt(L", pre-interpolated %S", b.preInterpolatedFps.c_str());
    if (b.deduplicate) d += fmt(L", dedup (range %d)", b.dedupRange);
    d += fmt(L", quality %d.", b.quality);
    return d;
}
// puts a file on the clipboard the way Explorer's Copy does: paste it into Discord, a chat or a folder (UI thread)
static bool copyFilesToClipboard(HWND w, const std::vector<std::wstring>& paths) {
    std::wstring list; for (auto& p : paths) if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) { list += p; list.push_back(0); }
    if (list.empty()) return false;
    const std::wstring& path = list;
    const size_t bytes = sizeof(DROPFILES) + (path.size() + 2) * sizeof(wchar_t);
    HGLOBAL hd = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes); if (!hd) return false;
    DROPFILES* df = (DROPFILES*)GlobalLock(hd); df->pFiles = sizeof(DROPFILES); df->fWide = TRUE;
    memcpy((uint8_t*)df + sizeof(DROPFILES), path.c_str(), path.size() * sizeof(wchar_t)); GlobalUnlock(hd);
    HGLOBAL he = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD)); if (he) { *(DWORD*)GlobalLock(he) = DROPEFFECT_COPY; GlobalUnlock(he); }
    static UINT cfEffect = RegisterClipboardFormatW(L"Preferred DropEffect");
    bool ok = false;
    for (int i = 0; i < 10 && !ok; i++) { if (OpenClipboard(w)) ok = true; else Sleep(20); }   // another app may hold it for a moment
    if (!ok) { GlobalFree(hd); if (he) GlobalFree(he); return false; }
    EmptyClipboard();
    ok = SetClipboardData(CF_HDROP, hd) != nullptr; if (!ok) GlobalFree(hd);
    if (he && !SetClipboardData(cfEffect, he)) GlobalFree(he);
    CloseClipboard();
    return ok;
}
static bool copyFileToClipboard(HWND w, const std::wstring& path) { return copyFilesToClipboard(w, {path}); }
// Deleting a file always means the Recycle Bin. FOF_ALLOWUNDO recycles; FOF_WANTNUKEWARNING makes Windows ask instead of
// silently deleting for good when it can't recycle (file bigger than the Recycle Bin allows, network or removable drive without
// one) - say No and the file stays. Runs on the window's thread (the question needs it); the blend worker hands it over.
#define WM_RECYCLE (WM_APP + 14)   // lParam: const std::wstring*; returns 1 if recycled
static bool recycleNow(const std::wstring& path) {
    std::wstring from = path; from.push_back(0); from.push_back(0);   // double-null terminated
    SHFILEOPSTRUCTW op{}; op.hwnd = g_wnd; op.wFunc = FO_DELETE; op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOF_SILENT;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted && GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
}
static bool recycleFile(const std::wstring& path) {
    if (!g_wnd || GetWindowThreadProcessId(g_wnd, nullptr) == GetCurrentThreadId()) return recycleNow(path);
    DWORD_PTR r = 0;                                               // from the worker: on the window's thread (a closed window: kept)
    return SendMessageTimeoutW(g_wnd, WM_RECYCLE, 0, (LPARAM)&path, SMTO_NORMAL, 600000, &r) && r == 1;
}
// ---------------------------------------------------------------- frame blend queue
// Clips waiting / being blended / done, shown in the list. One worker takes the next waiting clip until none is left, so clips
// added while it runs (dropped, added, saved, from the watch folder or the Explorer menu) are blended in the same run. Each clip
// uses the settings as they are when its turn comes (Blur config file and checkboxes).
enum { Q_WAIT = 0, Q_RUN, Q_DONE, Q_FAIL, Q_CANCEL, Q_IDLE };   // Q_WAIT: in the queue; Q_IDLE: in the list, not queued
#include "blurproc.h"
struct QItem {
    int id = 0; std::wstring path; int fps = 0; double tIn = -1, tOut = -1; int state = Q_IDLE; double prog = 0; std::wstring note, out, customName; std::string made;   // made: what the live view's bar shows (LiveMade, blend.h; none: prog)
    int64_t clipTime = 0;                                    // when it was clipped (UTC, 100 ns): the list stays in this order
    bool now = false;                                        // "Blur now" / Explorer menu / watch folder: done right away, without the rest of the queue
    bool delAfter = false;                                   // recycle the original once the result is checked
    bool blur = true;                                        // false: trim / export without blurring
    int preset = -1;                                         // size preset (kSizePresets), -1: the main window's "Output" choice
    std::vector<uint64_t> mute;                              // audio track numbers left out
    std::vector<uint64_t> mono;                              // audio track numbers made mono in the export
    bool copyAfter = false;                                  // copy the result to the clipboard when done
    TrackLevels levels;
    int tries = 0;                                           // times the engine went down while working on it (session.h)
    bool solo = false;                                       // as the config window previewed it: the picked config alone, no configs in a row
};
static std::vector<int> g_lbIds;                            // the clip list's rows -> queue item ids (UI thread)
static std::vector<int> queueSelIds() {                     // ids of every highlighted row, top to bottom
    HWND lb = GetDlgItem(g_wnd, IDC_QUEUE); std::vector<int> v; if (!lb) return v;
    int n = (int)SendMessageW(lb, LB_GETSELCOUNT, 0, 0); if (n <= 0) return v;
    std::vector<int> ix((size_t)n); n = (int)SendMessageW(lb, LB_GETSELITEMS, (WPARAM)n, (LPARAM)ix.data());
    for (int k = 0; k < n; k++) if (ix[(size_t)k] >= 0 && ix[(size_t)k] < (int)g_lbIds.size()) v.push_back(g_lbIds[(size_t)ix[(size_t)k]]);
    return v;
}
struct BlendOpts { double customMb=25; bool nowDate=false, turbo=false; std::wstring chain; int cfgN = 1, smartQuality = 2, camMode = 1, noBlocks = 1; bool fps = false, autoBlur = false, dynBlur = true, dragLock = true, evenTiming = true, hudSharp = true, linLight = false, autoConfig = false, pathDebug = false, av1 = false, delOrig = false, copy = false; int preset = 0; bool k4 = false; int ftype = -1; };
// the Export > File type list: container, and whether the video has to be AV1
struct FileType { const wchar_t* name; int fmt; bool av1; };
static const FileType kFileTypes[] = { {L"MP4", FMT_MP4, false}, {L"MOV", FMT_MOV, false}, {L"MKV", FMT_MKV, false}, {L"WebM (AV1)", FMT_WEBM, true}, {L"AV1 (.mp4)", FMT_MP4, true} };
static const int kNumFileTypes = 5;
static std::wstring g_blurDir;
static std::deque<std::wstring> g_rendered;
static std::mutex g_qMtx;                                   // guards g_queue and g_opts (UI thread + blend worker + preview)
static std::vector<QItem> g_queue; static int g_qNextId = 1; static BlendOpts g_opts; static std::wstring g_lastResult;   // the newest finished output
static std::atomic<bool> g_qAddedWhileRunning{false};
static std::atomic<bool> g_runAll{false};
// Written by the worker in dispatch order, consumed after its thread joins.
// An empty entry means the batch is incomplete. Never splice in old results.
static bool sequenceQueue487=false;
static std::vector<std::wstring> batch487;
static int g_openItemId = 0;                                // the clip open in the editor (kept selected in the list)                   // the worker does the whole queue ("Blend queue"), not only the "now" clips
static std::atomic<int64_t> g_qLastPost{0};
#define WM_QREFRESH (WM_APP + 6)   // the queue changed (worker): redraw the list
#define WM_WATCHADD (WM_APP + 7)   // the watch folder has a new clip (lParam: new std::wstring)
#define WM_COPYFILE (WM_APP + 11)  // put this file on the clipboard (lParam: new std::wstring)
static void openEditor(int itemId);
static void syncOpts() {
    std::lock_guard<std::mutex> l(g_qMtx);
    g_opts.customMb=g_set.customMb; g_opts.nowDate=g_set.nowDate; g_opts.turbo=g_set.turbo; g_opts.chain = g_set.chainOn && g_set.chain.size() > 1 ? g_set.chain : std::wstring();
    g_opts.cfgN = g_set.chainOn && g_set.chain.size() == 1 ? g_set.chain[0] - L'0' : g_set.blurCfg; g_opts.fps = g_set.fpsMode; g_opts.autoBlur = g_set.autoBlur; g_opts.smartQuality = g_set.smartQuality; g_opts.dynBlur = g_set.dynBlur; g_opts.camMode = g_set.camMode; g_opts.noBlocks = g_set.noBlocks; g_opts.dragLock = g_set.dragLock; g_opts.evenTiming = g_set.evenTiming; g_opts.hudSharp = g_set.hudSharp; g_opts.linLight = g_set.linLight; g_opts.autoConfig = g_set.autoConfig;
    g_opts.pathDebug = g_set.pathDebug; g_opts.av1 = g_set.av1; g_opts.delOrig = g_set.deleteOriginals; g_opts.preset = std::max(0, std::min(kNumSizePresets - 1, g_set.outPreset)); g_opts.copy = g_set.copyDone; g_opts.k4 = g_set.export4k; g_opts.ftype = g_set.ftypeOn ? std::max(0, std::min(kNumFileTypes - 1, g_set.ftype)) : -1;
}
static std::wstring baseName(const std::wstring& p) { size_t i = p.find_last_of(L"\\/"); return i == std::wstring::npos ? p : p.substr(i + 1); }
static int queueCount(int state) { std::lock_guard<std::mutex> l(g_qMtx); int n = 0; for (auto& q : g_queue) n += q.state == state; return n; }
static void postQueueRefresh(bool force) {                  // from any thread, at most every 250 ms unless forced
    int64_t now = (int64_t)GetTickCount64();
    if (!force && now - g_qLastPost < 250) return;
    g_qLastPost = now; PostMessageW(g_wnd, WM_QREFRESH, 0, 0);
}
static void updateBlendButton() {
    HWND b = H(IDC_BLEND); if (!b) return;
    int n = 0; { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) n += q.state == Q_WAIT && !q.now; }
    if (g_blendRunning && (g_runAll || !n)) { SetWindowTextW(b, L"Cancel"); EnableWindow(b, TRUE); return; }
    SetWindowTextW(b, n ? fmt(g_blendRunning ? L"Blend the queue too  (%d)" : L"Blend queue  (%d)", n).c_str() : L"Blend queue");
    EnableWindow(b, n > 0);
}
static std::wstring trimText(double a, double b) {
    if (a < 0 && b < 0) return L"";
    return L"  [trim " + fmt(L"%.2f", a < 0 ? 0.0 : a) + L" - " + (b < 0 ? std::wstring(L"end") : fmt(L"%.2f", b)) + L" s]";
}
static void updateOpenButton();
static void edLabels(); static bool edBusyChanged();
static void refreshQueue() {
    HWND lb = H(IDC_QUEUE); if (!lb) return;
    std::vector<std::wstring> lines;
    {   std::lock_guard<std::mutex> l(g_qMtx);
        for (auto& q : g_queue) {
            const int pr = q.preset >= 0 ? q.preset : g_opts.preset;
            std::wstring d = q.state == Q_IDLE ? L"Not queued" : q.state == Q_WAIT ? (q.now ? L"Starting" : L"Queued") : q.state == Q_RUN ? fmt(L"%s %d%%", q.blur ? L"Blurring" : (pr > 0 ? L"Exporting" : L"Trimming"), (int)(q.prog * 100))
                           : q.state == Q_DONE ? L"Done" : q.state == Q_FAIL ? L"Failed" : L"Cancelled";
            d += fmt(L"  \x00B7  %d fps", q.fps);
            if (q.tIn > 0 || q.tOut > 0) d += L"  \x00B7  trim " + fmt(L"%.1f", q.tIn < 0 ? 0.0 : q.tIn) + L"-" + (q.tOut < 0 ? std::wstring(L"end") : fmt(L"%.1f", q.tOut));
            if (!q.mute.empty()) d += fmt(L"  \x00B7  %d muted", (int)q.mute.size());
            if (!q.blur) d += L"  \x00B7  no blur";
            if (pr > 0 && pr < kNumSizePresets) d += L"  \x00B7  " + presetTag(pr);
            if (q.state == Q_DONE && !q.out.empty()) d += L"  \x2192  " + baseName(q.out);
            if (q.state == Q_FAIL && !q.note.empty()) d += L":  " + q.note;
            lines.push_back(fmt(L"%d|%d|", q.state, (int)(q.prog * 1000)) + baseName(q.path) + L"|" + d);
        }
    }
    int n = (int)SendMessageW(lb, LB_GETCOUNT, 0, 0); bool same = n == (int)lines.size();
    for (int i = 0; same && i < n; i++) { int len = (int)SendMessageW(lb, LB_GETTEXTLEN, i, 0); std::wstring b(len + 1, 0); SendMessageW(lb, LB_GETTEXT, i, (LPARAM)&b[0]); b.resize(len); same = b == lines[i]; }
    if (!same) {
        const std::vector<int> keep = queueSelIds(); int sel = -1; const int top = (int)SendMessageW(lb, LB_GETTOPINDEX, 0, 0);
        SendMessageW(lb, WM_SETREDRAW, FALSE, 0); SendMessageW(lb, LB_RESETCONTENT, 0, 0);
        for (auto& l2 : lines) SendMessageW(lb, LB_ADDSTRING, 0, (LPARAM)l2.c_str());
        { std::lock_guard<std::mutex> l(g_qMtx); g_lbIds.clear();                  // highlighted: the open clip, plus whatever else was picked
          for (size_t i = 0; i < g_queue.size(); i++) { g_lbIds.push_back(g_queue[i].id); if (g_queue[i].id == g_openItemId) sel = (int)i; } }
        for (int i = 0; i < (int)g_lbIds.size() && i < (int)lines.size(); i++)
            if (i == sel || std::find(keep.begin(), keep.end(), g_lbIds[(size_t)i]) != keep.end()) SendMessageW(lb, LB_SETSEL, TRUE, i);
        if (sel >= 0 && sel < (int)lines.size()) SendMessageW(lb, LB_SETCARETINDEX, sel, FALSE);
        if (top >= 0 && top < (int)lines.size()) SendMessageW(lb, LB_SETTOPINDEX, top, 0);
        SendMessageW(lb, WM_SETREDRAW, TRUE, 0); InvalidateRect(lb, nullptr, TRUE);
    }
    SetWindowTextW(H(IDC_CLIPSLBL), lines.empty() ? L"Clips" : fmt(L"Clips  (%d)", (int)lines.size()).c_str());
    updateBlendButton();
    EnableWindow(H(IDC_QCLEAR), queueCount(Q_DONE) + queueCount(Q_FAIL) + queueCount(Q_CANCEL) > 0);
    updateOpenButton();
    if (edBusyChanged()) edLabels();                                 // (its job began or is over, all of it: what can be done with the open clip now)
}
// ---- the clip list's file actions: Copy, Show in folder, Open (right-click)
// the files behind the highlighted clips: a done clip's export (while it's there), else the clip itself; both: the clip too
static std::vector<std::wstring> selFiles(bool both = false, int onlyId = 0) {
    std::vector<std::wstring> v; const std::vector<int> ids = onlyId ? std::vector<int>{onlyId} : queueSelIds();
    auto there = [](const std::wstring& f) { return !f.empty() && GetFileAttributesW(f.c_str()) != INVALID_FILE_ATTRIBUTES; };
    std::lock_guard<std::mutex> l(g_qMtx);
    for (int id : ids) for (auto& q : g_queue) if (q.id == id) {
        const bool outOk = q.state == Q_DONE && there(q.out);
        if (outOk) v.push_back(q.out);
        if ((!outOk || both) && there(q.path)) v.push_back(q.path);
    }
    return v;
}
static void updateOpenButton() { SetWindowTextW(H(IDC_OPEN), queueSelIds().empty() ? L"Open folder" : L"Show in folder"); }
// Explorer at the files' folder with them selected (Windows' own "Show in folder")
// Retain the actual selection while the UI asks. Never block the capture message loop.
static std::function<void()> pendingAction;
static std::wstring confirmToken;
static void requestConfirmation(const std::wstring& text,const wchar_t* action,std::function<void()> accept);
static bool filesIdle(const std::vector<std::wstring>& paths) {
    std::lock_guard<std::mutex> lock(g_qMtx);
    for(auto& q:g_queue) if(q.state==Q_RUN) for(auto& p:paths)
        if(!_wcsicmp(q.path.c_str(),p.c_str())) return false;
    return true;
}
// Explorer windows opened or reused for the user: the engine runs hidden behind the app, so Windows wouldn't let Explorer come to
// the front (an Explorer window already open just blinked in the taskbar - "it didn't open"). Its own COM apartment on a thread
// of its own (SHOpenFolderAndSelectItems needs an initialised STA, and can take a moment when Explorer is busy), foreground
// handed on, and explorer.exe /select as the fallback.
static bool showInFolderNow(const std::vector<std::wstring>& files);
static bool launchExplorer(const std::wstring& path, bool select) {
    wchar_t win[MAX_PATH];
    UINT n = GetWindowsDirectoryW(win, MAX_PATH);
    if (!n || n >= MAX_PATH || path.empty() || path.find(L'"') != std::wstring::npos) return false;
    std::wstring exe = std::wstring(win) + L"\\explorer.exe";
    std::wstring cmd = L"\"" + exe + (select ? L"\" /select,\"" : L"\" \"") + path + L"\"";
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, win, &si, &pi)) return false;
    AllowSetForegroundWindow(pi.dwProcessId);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return true;
}
static void showInFolderAsync(const std::vector<std::wstring>& files) {
    AllowSetForegroundWindow(ASFW_ANY);
    std::thread([files]() {
        if (files.size()==1 && launchExplorer(files.front(), true)) return;
        const HRESULT ci = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        AllowSetForegroundWindow(ASFW_ANY);
        if (!showInFolderNow(files) && !files.empty())
            ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select,\"" + files[0] + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        // the shell finishes the job through this thread's apartment (it starts Explorer's window first when none is open):
        // pump its messages a few seconds before letting go, or the first press after starting got lost
        for (DWORD t0 = GetTickCount(); GetTickCount() - t0 < 4000;) { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); } Sleep(15); }
        if (SUCCEEDED(ci)) CoUninitialize();
    }).detach();
}
static void openFolderFront(const std::wstring& dir) {
    AllowSetForegroundWindow(ASFW_ANY);
    std::thread([dir]() {
        if (launchExplorer(dir, false)) return;
        const HRESULT ci = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        AllowSetForegroundWindow(ASFW_ANY);
        if ((INT_PTR)ShellExecuteW(nullptr, L"explore", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL) <= 32)
            ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"\"" + dir + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        if (SUCCEEDED(ci)) CoUninitialize();
    }).detach();
}
static bool showInFolder(const std::vector<std::wstring>& files) { if (files.empty()) return false; showInFolderAsync(files); return true; }
static bool showInFolderNow(const std::vector<std::wstring>& files) {
    if (files.empty()) return false;
    PIDLIST_ABSOLUTE pf = ILCreateFromPathW(files.front().c_str());
    if (!pf) return false;
    if (!ILRemoveLastID(pf)) { ILFree(pf); return false; }
    std::vector<PIDLIST_ABSOLUTE> kids;
    std::vector<PCUITEMID_CHILD> children;
    for (const auto& f : files) {
        auto k = ILCreateFromPathW(f.c_str());
        if (!k) continue;
        if (!ILIsParent(pf, k, TRUE)) { ILFree(k); continue; }
        kids.push_back(k);
        children.push_back(ILFindLastID(k));
    }
    const HRESULT hr = children.empty() ? E_FAIL : SHOpenFolderAndSelectItems(pf, (UINT)children.size(), children.data(), 0);
    for (auto k : kids) ILFree(k); ILFree(pf);
    return SUCCEEDED(hr);
}
static void queueCopy() {
    std::vector<std::wstring> f = selFiles();
    if (f.empty()) { std::lock_guard<std::mutex> l(g_qMtx); if (!g_lastResult.empty()) f.push_back(g_lastResult); }
    if (f.empty()) { status(L"Nothing to copy: select a clip in the list."); return; }
    status(copyFilesToClipboard(g_wnd, f) ? (f.size() == 1 ? L"Copied to the clipboard: " + baseName(f[0]) : fmt(L"Copied %d files to the clipboard", (int)f.size())) + L" - paste it into Discord, a chat or a folder (Ctrl+V)."
                                          : L"Couldn't copy " + baseName(f[0]) + L" (moved or deleted?).");
}
static void queueShow(int onlyId = 0) {
    const std::vector<std::wstring> f = selFiles(true, onlyId);
    if (f.empty()) { status(L"That clip isn't there any more (moved or deleted?)."); return; }
    if (!showInFolder(f)) ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select,\"" + f[0] + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
}
static void openInPlayer(const std::wstring& f) {
    if (f.empty() || GetFileAttributesW(f.c_str()) == INVALID_FILE_ATTRIBUTES) { status(L"That file isn't there any more (moved or deleted?)."); return; }
    if ((INT_PTR)ShellExecuteW(g_wnd, L"open", f.c_str(), nullptr, nullptr, SW_SHOWNORMAL) <= 32) ShellExecuteW(g_wnd, L"openas", f.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}
// clicking empty space under the clips deselects them; right-click: Open file / Show in folder / Copy
static LRESULT CALLBACK QueueListProc(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (m == WM_LBUTTONDOWN || m == WM_RBUTTONDOWN) {
        const LRESULT r = SendMessageW(h, LB_ITEMFROMPOINT, 0, lp); const int n = (int)SendMessageW(h, LB_GETCOUNT, 0, 0);
        if (HIWORD(r) || (int)LOWORD(r) >= n) {                         // below the last clip
            SetFocus(h);
            if (m == WM_LBUTTONDOWN && SendMessageW(h, LB_GETSELCOUNT, 0, 0) > 0) { SendMessageW(h, LB_SETSEL, FALSE, -1); g_openItemId = 0; updateOpenButton(); }
            return 0;
        }
        if (m == WM_RBUTTONDOWN) {                                      // right-click a clip that isn't highlighted: it alone
            const int i = LOWORD(r); SetFocus(h);
            if (SendMessageW(h, LB_GETSEL, i, 0) <= 0) { SendMessageW(h, LB_SETSEL, FALSE, -1); SendMessageW(h, LB_SETSEL, TRUE, i); SendMessageW(GetParent(h), WM_COMMAND, MAKEWPARAM(IDC_QUEUE, LBN_SELCHANGE), (LPARAM)h); }
            SendMessageW(h, LB_SETCARETINDEX, i, FALSE);
            return 0;
        }
    }
    if (m == WM_CONTEXTMENU) {
        const int i = (int)SendMessageW(h, LB_GETCARETINDEX, 0, 0);
        if (i < 0 || i >= (int)g_lbIds.size() || SendMessageW(h, LB_GETSEL, i, 0) <= 0) return 0;
        POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
        if (lp == -1) { RECT rc{}; SendMessageW(h, LB_GETITEMRECT, i, (LPARAM)&rc); pt = {rc.left + 24, rc.bottom}; ClientToScreen(h, &pt); }
        const int id = g_lbIds[(size_t)i]; std::wstring orig, out;
        { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.id == id) { orig = q.path; if (q.state == Q_DONE) out = q.out; } }
        const bool hasOut = !out.empty() && GetFileAttributesW(out.c_str()) != INVALID_FILE_ATTRIBUTES;
        HMENU mn = CreatePopupMenu();
        AppendMenuW(mn, MF_STRING, 1, L"Open file");
        if (hasOut) AppendMenuW(mn, MF_STRING, 2, (L"Open export (" + baseName(out) + L")").c_str());
        AppendMenuW(mn, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(mn, MF_STRING, 3, L"Show in folder");
        AppendMenuW(mn, MF_STRING, 4, L"Copy file");
        SetMenuDefaultItem(mn, 1, FALSE);
        const int cmd = (int)TrackPopupMenu(mn, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, h, nullptr);
        DestroyMenu(mn);
        if (cmd == 1) openInPlayer(orig); else if (cmd == 2) openInPlayer(out); else if (cmd == 3) queueShow(); else if (cmd == 4) queueCopy();
        return 0;
    }
    return DefSubclassProc(h, m, wp, lp);
}
// one entry of the clip list: a coloured state bar, the name, and a grey line with what's happening (and a progress bar)
static void drawQueueItem(const DRAWITEMSTRUCT* di) {
    if (di->itemID == (UINT)-1) return;
    HDC dc = di->hDC; RECT r = di->rcItem;
    int len = (int)SendMessageW(di->hwndItem, LB_GETTEXTLEN, di->itemID, 0); std::wstring t(len + 1, 0); SendMessageW(di->hwndItem, LB_GETTEXT, di->itemID, (LPARAM)&t[0]); t.resize(len);
    int state = 0, prog = 0; size_t p1 = t.find(L'|'), p2 = t.find(L'|', p1 + 1), p3 = t.find(L'|', p2 + 1);
    if (p1 == std::wstring::npos || p2 == std::wstring::npos || p3 == std::wstring::npos) return;
    state = _wtoi(t.c_str()); prog = _wtoi(t.c_str() + p1 + 1);
    std::wstring name = t.substr(p2 + 1, p3 - p2 - 1), det = t.substr(p3 + 1);
    const bool sel = (di->itemState & ODS_SELECTED) != 0;
    FillRect(dc, &r, GetSysColorBrush(sel ? COLOR_HIGHLIGHT : COLOR_WINDOW));
    const COLORREF sc = state == Q_RUN ? RGB(40, 120, 230) : state == Q_DONE ? RGB(40, 170, 90) : state == Q_FAIL ? RGB(215, 60, 50) : state == Q_CANCEL ? RGB(200, 140, 40)
                      : state == Q_WAIT ? RGB(130, 90, 220) : RGB(205, 208, 214);   // queued: purple, not queued: light grey
    RECT bar{r.left + S(4), r.top + S(5), r.left + S(8), r.bottom - S(5)}; HBRUSH bb = CreateSolidBrush(sc); FillRect(dc, &bar, bb);
    SetBkMode(dc, TRANSPARENT);
    RECT tr{r.left + S(16), r.top + S(4), r.right - S(6), r.top + S(21)};
    HGDIOBJ of = SelectObject(dc, g_fontBold); SetTextColor(dc, GetSysColor(sel ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT));
    DrawTextW(dc, name.c_str(), -1, &tr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc, g_font); SetTextColor(dc, sel ? GetSysColor(COLOR_HIGHLIGHTTEXT) : RGB(110, 114, 122));
    RECT dr{r.left + S(16), r.top + S(21), r.right - S(6), r.bottom - S(4)};
    DrawTextW(dc, det.c_str(), -1, &dr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    if (state == Q_RUN) { RECT pb{r.left + S(16), r.bottom - S(3), r.left + S(16) + (int)((r.right - r.left - S(22)) * std::min(1000, prog) / 1000), r.bottom - S(1)}; FillRect(dc, &pb, bb); }
    DeleteObject(bb); SelectObject(dc, of);
    if (!sel) { RECT ln{r.left + S(16), r.bottom - 1, r.right, r.bottom}; FillRect(dc, &ln, GetSysColorBrush(COLOR_3DLIGHT)); }
    if (di->itemState & ODS_FOCUS) DrawFocusRect(dc, &r);
}
// When a clip was recorded: from Clipper's name ("Desktop_2026-11-20_00-47-45...", local time) if it has one, else the file's
// last-write time (kept when files are copied). UTC, 100 ns units.
static int64_t clipTimeOf(const std::wstring& path) {
    std::wstring n = baseName(path); int Y, Mo, D, h, mi, se; size_t q=std::wstring::npos;
    // The game title can contain underscores. Locate the timestamp itself.
    for(size_t p=n.find(L'_');p!=std::wstring::npos;p=n.find(L'_',p+1)){
        if(p+20>n.size())break;
        if(n[p+5]==L'-'&&n[p+8]==L'-'&&n[p+11]==L'_'&&n[p+14]==L'-'&&n[p+17]==L'-'){
            q=p+1;break;
        }
    }
    if (q != std::wstring::npos && swscanf(n.c_str() + q, L"%d-%d-%d_%d-%d-%d", &Y, &Mo, &D, &h, &mi, &se) == 6) {
        SYSTEMTIME lt{}, ut{}; lt.wYear = (WORD)Y; lt.wMonth = (WORD)Mo; lt.wDay = (WORD)D; lt.wHour = (WORD)h; lt.wMinute = (WORD)mi; lt.wSecond = (WORD)se;
        FILETIME ft; if (TzSpecificLocalTimeToSystemTime(nullptr, &lt, &ut) && SystemTimeToFileTime(&ut, &ft)) return ((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    }
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return ((int64_t)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime;
    return 0;
}
// adds a clip to the list (queue: straight into the queue and done right away - Explorer menu, watch folder). 1: added,
// 2: it was already in the list and is now queued, 0: already there (nothing changed)
static int queueAdd(const std::wstring& path, int fps, bool fromWatch, bool queue = false) {
    std::lock_guard<std::mutex> l(g_qMtx);
    for (auto& q : g_queue) if (_wcsicmp(q.path.c_str(), path.c_str()) == 0) {
        if (q.state == Q_RUN || (q.state == Q_WAIT && !queue)) return 0;
        if (queue) { q.state = Q_WAIT; q.now = true; q.prog = 0; q.note.clear(); return 2; }
        if (fromWatch || q.state == Q_IDLE) return 0;
    }
    QItem it; it.id = g_qNextId++; it.path = path; it.fps = fps; it.state = queue ? Q_WAIT : Q_IDLE; it.now = queue; it.clipTime = clipTimeOf(path);
    size_t at = g_queue.size(); while (at > 0 && g_queue[at - 1].clipTime > it.clipTime) at--;   // oldest first: blended / exported in the order they were clipped
    g_queue.insert(g_queue.begin() + at, it);
    if (g_blendRunning) g_qAddedWhileRunning = true;
    return 1;
}
static int selectedItem(QItem* out = nullptr) {             // the list's current clip (the one clicked last, if highlighted; id), 0: none
    HWND lb = H(IDC_QUEUE);
    int i = (int)SendMessageW(lb, LB_GETCARETINDEX, 0, 0);
    if (i < 0 || SendMessageW(lb, LB_GETSEL, i, 0) <= 0) { int f = -1; i = SendMessageW(lb, LB_GETSELITEMS, 1, (LPARAM)&f) == 1 ? f : -1; }
    if (i < 0 || i >= (int)g_lbIds.size()) return 0;
    const int id = g_lbIds[(size_t)i];
    std::lock_guard<std::mutex> l(g_qMtx);
    for (auto& q : g_queue) if (q.id == id) { if (out) *out = q; return id; }
    return 0;
}
// the file "To DaVinci" sends for a clip in the list: its finished export when it's done (green), else the clip itself.
// If that file is gone (the original was recycled after blurring), a blurred / trimmed version next to it is used.
static std::wstring resolveSource(const QItem& q) {
    auto exists = [](const std::wstring& p) { return !p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; };
    if (q.state == Q_DONE && exists(q.out)) return q.out;
    if (q.state != Q_DONE && exists(q.path)) return q.path;
    std::wstring stem = q.path; const size_t sl = stem.find_last_of(L"\\/"), dot = stem.find_last_of(L'.');
    if (dot != std::wstring::npos && (sl == std::wstring::npos || dot > sl)) stem = stem.substr(0, dot);
    const std::wstring dir = sl == std::wstring::npos ? L"" : q.path.substr(0, sl + 1);
    std::wstring best; int bestRank = -1; WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((stem + L" (*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::wstring n = fd.cFileName, l = n; for (auto& c : l) c = (wchar_t)towlower(c);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (l.size() < 5 || (l.compare(l.size() - 4, 4, L".mkv") && l.compare(l.size() - 4, 4, L".mp4"))) continue;
            const int rank = l.find(L"(blur") != std::wstring::npos || l.find(L"(auto") != std::wstring::npos ? 2 : 1;
            if (rank > bestRank || (rank == bestRank && n > baseName(best))) { best = dir + n; bestRank = rank; }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (!best.empty()) return best;
    return exists(q.out) ? q.out : q.path;
}
// the Blur config + checkboxes -> settings for one clip; suffix: "Clip (blur).mkv", "(auto blur, auto config 2)", "(blur, trimmed)"...
static std::wstring blurSuffix(const BlendOpts& o,bool trimmed,bool debug,const wchar_t* extraTag) {
    std::vector<std::wstring> parts;
    if (o.autoBlur) parts.push_back(L"Smart Blur");
    if (o.autoConfig) parts.push_back(L"auto config");
    if (parts.empty()) parts.push_back(L"blur");
    if (debug) parts.push_back(L"pixel debug");
    if (trimmed) parts.push_back(L"trimmed");
    if (extraTag && *extraTag) parts.push_back(extraTag);
    std::wstring tag; for (size_t i = 0; i < parts.size(); i++) tag += (i ? L", " : L"") + parts[i];
    if (o.chain.size() > 1) { tag += L", configs "; for (size_t i = 0; i < o.chain.size(); i++) { if (i) tag += L'-'; tag += o.chain[i]; } return L" (" + tag + L")"; }
    return o.cfgN == 1 ? L" (" + tag + L")" : fmt(L" (%s %d)", tag.c_str(), o.cfgN);
}
static std::vector<int> cfgsOf(const BlendOpts& o) { std::vector<int> v; for (wchar_t d : o.chain) v.push_back(d - L'0'); return v.empty() ? std::vector<int>{o.cfgN} : v; }
static bool makeBlendCfg(const BlendOpts& o, bool trimmed, BlendCfg& c, std::wstring& err, const wchar_t* extraTag = nullptr) {
    std::vector<BlurSettings> set; for (int n : cfgsOf(o)) set.push_back(parseBlurConfig(readFileA(ensureBlurConfig(n))));   // (one, or a few in a row)
    BlurSettings bset = set[0]; for (auto& b : set) { std::vector<double> w; std::string e; if (!blurWeights(b, 3, w, e)) { err = L"Blur settings error: " + std::wstring(e.begin(), e.end()); return false; } }
    // (this line once had "c.autoBlur = ..." trailing inside its comment - Smart Blur silently never reached the blur: every
    //  "auto blur" render ran the plain mode, without the motion work it's for. Never put code after a // on one line.)
    c.blur = bset; c.turbo = o.turbo; if (set.size() > 1) { c.chain.assign(set.begin() + 1, set.end()); for (int n : cfgsOf(o)) c.names.push_back("config " + std::to_string(n)); }
    c.autoBlur = o.autoBlur; c.smartQuality = o.smartQuality;
    c.fps = false;                                                   // the camera model stays on Auto (it decides from the clip: a desktop
                                                                     // recording's mouse is not a camera - forced on, it turned window drags into layered copies)
    // Smart Blur decides these itself, each in its own automatic mode (no switches): the camera model on Auto,
    // "Never show blocks" on Auto, frame timing from the motion (it only acts where it helps), sharp HUD. Without Auto blur:
    // plain Blur-style blending (camera model still on Auto, even timing, blended HUD, one blur amount, detailed motion)
    c.dynamicBlur = o.autoConfig;   // Dynamic config: part of Auto config (it picks each frame's blur amount - a config setting), so Auto blur works with your own config too
    c.camMode = 1; c.noBlocks = o.autoBlur ? 1 : 0; c.dragLock = bset.dragLock; c.evenTiming = !o.autoBlur; c.hudSharp = o.autoBlur || o.autoConfig; c.linLight = bset.linearLight > 0; c.autoConfig = o.autoConfig; c.pathDebug = bset.pathDebug; c.av1 = o.av1;   // (drag lock and the pixel debug view: config keys now, no switches)
    c.suffix = blurSuffix(o,trimmed,c.pathDebug,extraTag);
    return true;
}
static void setItem(int id, int state, const std::wstring& note, const std::wstring& out = L"") {
    std::lock_guard<std::mutex> l(g_qMtx);
    for (auto& q : g_queue) if (q.id == id) { q.state = state; q.note = note; if (!out.empty()) { q.out = out; if (state == Q_DONE) g_lastResult = out; } q.made.clear(); if (state != Q_RUN) q.prog = state == Q_DONE ? 1.0 : q.prog; }
}
// a trimmed blend is complete: it opens, has the original's audio tracks and the trimmed length (within a frame or two)
static bool verifyTrimOutput(const std::wstring& out, const std::wstring& orig, double tIn, double tOut, int expectAudio = -1) {
    MkvReader o, i;
    if (!o.open(out.c_str()) || !i.open(orig.c_str())) return false;
    if (!i.skippedTracks.empty()) return false;                        // the original has a track the blend couldn't copy: keep it
    auto stats = [](MkvReader& r, int& audio, int64_t& v0, int64_t& v1, size_t& n) {
        audio = 0; v0 = INT64_MAX; v1 = INT64_MIN; n = 0; uint64_t vnum = 0;
        for (auto& t : r.tracks) { if (t.type == 2) audio++; else if (t.type == 1 && !vnum) vnum = t.num; }
        for (auto& b : r.blocks) if (b.track == vnum) { n++; v0 = std::min(v0, b.t); v1 = std::max(v1, b.t); }
    };
    int oa, ia; int64_t o0, o1, i0, i1; size_t on, in_;
    stats(o, oa, o0, o1, on); stats(i, ia, i0, i1, in_);
    if (!on || !in_ || oa != (expectAudio >= 0 ? expectAudio : ia)) return false;
    double dur = (i1 - i0) / 1000.0, a = tIn > 0 ? tIn : 0, b = tOut > 0 ? std::min(tOut, dur) : dur;
    return (o1 - o0) / 1000.0 >= (b - a) - 0.1;
}
// an export is complete: it opens, has the length of the range, and its audio (an MP4 has one mixed track if any was kept)
static bool verifyExport(const std::wstring& out, const std::wstring& orig, double tIn, double tOut, const std::vector<uint64_t>& mute, bool mp4) {
    int kept = 0;
    { MkvReader i; if (!i.open(orig.c_str())) return false; for (auto& t : i.tracks) if (t.type == 2 && std::find(mute.begin(), mute.end(), t.num) == mute.end()) kept++; }
    return verifyTrimOutput(out, orig, tIn, tOut, mp4 ? (kept ? 1 : 0) : kept);
}
// the output gets the original's dates (plus the trim start), so sorted by date in Explorer, Discord or an editor the exports
// are in the order they were clipped - however they were queued
static void stampLikeOriginal(const std::wstring& out, const std::wstring& orig, double tIn) {
    WIN32_FILE_ATTRIBUTE_DATA fa{}; if (!GetFileAttributesExW(orig.c_str(), GetFileExInfoStandard, &fa)) return;
    auto add = [&](FILETIME f) { uint64_t v = ((uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime) + (uint64_t)(std::max(0.0, tIn) * 1e7); f.dwHighDateTime = (DWORD)(v >> 32); f.dwLowDateTime = (DWORD)v; return f; };
    FILETIME c = add(fa.ftCreationTime), w = add(fa.ftLastWriteTime);
    HANDLE h = CreateFileW(out.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) { SetFileTime(h, &c, nullptr, &w); CloseHandle(h); }
}
// what the status line calls the settings a clip is blurred with: "Auto config" when that's on (it decides the blur itself),
// else the config number; plus the modes that change the work
static std::wstring blendLabel(const BlendOpts& o) {
    std::wstring l = o.chain.size() > 1 ? L"Configs " + o.chain.substr(0, 1) + [&] { std::wstring t; for (size_t i = 1; i < o.chain.size(); i++) t += std::wstring(L" \u2192 ") + o.chain[i]; return t; }() : o.autoConfig ? L"Auto config" : fmt(L"Config %d", o.cfgN);
    if (o.autoBlur) l += L", Smart Blur";
    // (FPS game is part of Auto blur now)
    return l;
}
// device-named WAVs for one clip, on a low-priority thread (never while just recording unless switched on, and then once per save)
static void trackWavsAsync(std::vector<std::wstring> clips, bool report, bool overwrite = false) {
    std::thread([clips, report, overwrite] { BusyJob busy;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        int files = 0, done = 0; std::wstring err;
        for (auto& c : clips) { std::wstring e; int k = writeTrackWavs(c, e, overwrite); files += k; done++; if (!e.empty()) err = baseName(c) + L": " + e;
            if (report && clips.size() > 1) postStatus(fmt(L"Track WAVs: %d of %d clips...", done, (int)clips.size())); }
        if (report) postStatus(fmt(L"Track WAVs: %d file(s) for %d clip(s) are in the \"Audio tracks\" folder next to the clips - each named \"<clip> (N <device>).wav\", same start and length as the video, with the clip's dates.", files, (int)clips.size())
                               + (err.empty() ? L"" : L" Problem: " + err) + std::wstring());
    }).detach();
}
// "To DaVinci": device-named WAVs for each clip, a list of what to place (%APPDATA%\Clipper\resolve_import.txt), and the
// "Clipper Import" script in Resolve's Workspace > Scripts > Utility menu (the free Resolve only runs scripts from inside it,
// so the last click is there: the script puts the clip at the playhead with one named audio track per device, lined up)
// Track WAVs live in %TEMP%\Clipper\Audio tracks\<clip name>\ - made only by To DaVinci (button / shortcut), never while clipping.
static std::wstring wavTempRoot() { wchar_t t[MAX_PATH] = {}; GetTempPathW(MAX_PATH, t); return std::wstring(t) + L"Clipper\\Audio tracks"; }
static void deleteTree(const std::wstring& d) {                // permanently (they're temp files): files, subfolders, then the folder
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((d + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do { const std::wstring n = fd.cFileName; if (n == L"." || n == L"..") continue;
             const std::wstring p = d + L"\\" + n;
             if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) deleteTree(p); else { SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL); DeleteFileW(p.c_str()); } } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(d.c_str());
}
// WAVs of clips that aren't in the save folder (clips and recordings; also the watch folder and the fallback Videos\Clips)
// any more are deleted - on startup, on To DaVinci / Fix Audio, and whenever an export or blur starts. Clips sent to Resolve
// during this session are kept (a clip from another folder keeps its WAVs until Clipper is started again). If the save folder
// can't be read (drive missing), nothing is touched. g_wavMtx: never while WAVs are being written.
static std::mutex g_wavMtx;
static std::set<std::wstring> g_wavKeep;                 // lowercase clip names sent to Resolve this session (guarded by g_wavMtx)
static std::wstring lowerStem(const std::wstring& p) { std::wstring n = baseName(p); const size_t dot = n.find_last_of(L'.'); if (dot != std::wstring::npos) n = n.substr(0, dot); for (auto& c : n) c = (wchar_t)towlower(c); return n; }
static void wavTempCleanupNow(const std::vector<std::wstring>& dirs, const std::wstring& root) {   // caller holds g_wavMtx
    if (GetFileAttributesW(root.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    std::set<std::wstring> stems = g_wavKeep; bool saveOk = false;
    for (size_t k2 = 0; k2 < dirs.size(); k2++) {
        if (dirs[k2].empty()) continue;
        WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((dirs[k2] + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        if (k2 == 0) saveOk = true;
        do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) stems.insert(lowerStem(fd.cFileName)); } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (!saveOk) return;                                    // can't see the save folder: don't guess
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd); if (h == INVALID_HANDLE_VALUE) return;
    std::vector<std::wstring> gone;
    do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue; std::wstring n = fd.cFileName; if (n == L"." || n == L"..") continue;
         std::wstring l = n; for (auto& c : l) c = (wchar_t)towlower(c);
         if (!stems.count(l)) gone.push_back(root + L"\\" + n); } while (FindNextFileW(h, &fd));
    FindClose(h);
    for (auto& g : gone) deleteTree(g);                    // a WAV Resolve still has open stays (it goes next time)
}
static std::vector<std::wstring> wavCleanupDirs() {
    std::vector<std::wstring> d{normDir(g_set.dir), normDir(g_defaultDir)}; if (!g_set.watchDir.empty()) d.push_back(normDir(g_set.watchDir)); return d;
}
static void wavTempCleanup() {                           // in the background (UI thread caller)
    auto dirs = wavCleanupDirs(); const std::wstring root = wavTempRoot();
    std::thread([dirs, root] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST); std::lock_guard<std::mutex> l(g_wavMtx); wavTempCleanupNow(dirs, root); }).detach();
}
// ---- "Clipper Fix Audio" (a Resolve script, give it a shortcut there): it finds the clip under Resolve's playhead and asks for
// that clip's WAVs - cut to the timeline clip's range, mics synced - by dropping %APPDATA%\Clipper\resolve_fix_request.txt.
// Clipper answers in resolve_fix_<id>.txt. Noticed by a blocking folder watch (no polling, no CPU while nothing happens).
#define WM_RESOLVEFIX (WM_APP + 40)                      // lParam: std::wstring* (the request's text)
static void installFixScript() {
    const wchar_t* ad = _wgetenv(L"APPDATA"); if (!ad) return;
    const std::wstring sd = std::wstring(ad) + L"\\Blackmagic Design\\DaVinci Resolve\\Support\\Fusion\\Scripts\\Utility";
    if (GetFileAttributesW((std::wstring(ad) + L"\\Blackmagic Design\\DaVinci Resolve").c_str()) == INVALID_FILE_ATTRIBUTES) return;   // no Resolve
    SHCreateDirectoryExW(nullptr, sd.c_str(), nullptr);
    if (FILE* g = _wfopen((sd + L"\\Clipper Fix Audio.lua").c_str(), L"wb")) { fwrite(kResolveFixLua, 1, sizeof kResolveFixLua - 1, g); fclose(g); }
}
static void resolveFixWatch() {
    const wchar_t* ad = _wgetenv(L"APPDATA"); if (!ad) return;
    const std::wstring dir = std::wstring(ad) + L"\\Clipper"; SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    std::thread([dir] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        installFixScript();
        HANDLE h = CreateFileW(dir.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (h == INVALID_HANDLE_VALUE) return;
        const std::wstring req = dir + L"\\resolve_fix_request.txt";
        alignas(8) BYTE buf[4096];
        for (;;) {
            for (int tries = 0; tries < 5 && GetFileAttributesW(req.c_str()) != INVALID_FILE_ATTRIBUTES; tries++) {
                std::string txt; if (FILE* f = _wfopen(req.c_str(), L"rb")) { char b[4096]; size_t n; while ((n = fread(b, 1, sizeof b, f)) > 0) txt.append(b, n); fclose(f); }
                if (txt.empty() || !DeleteFileW(req.c_str())) { Sleep(100); continue; }    // still being written
                int k = MultiByteToWideChar(CP_UTF8, 0, txt.data(), (int)txt.size(), nullptr, 0);
                auto* w = new std::wstring((size_t)k, L'\0'); if (k) MultiByteToWideChar(CP_UTF8, 0, txt.data(), (int)txt.size(), &(*w)[0], k);
                if (!PostMessageW(g_wnd, WM_RESOLVEFIX, 0, (LPARAM)w)) delete w;
                break;
            }
            DWORD got = 0;
            if (!ReadDirectoryChangesW(h, buf, sizeof buf, FALSE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE, &got, nullptr, nullptr)) { Sleep(2000); }
        }
    }).detach();
}
// UI thread: FIX|<id>|<clip path>|<from s>|<length s>
static void resolveFixRequest(const std::wstring& txt) {
    std::wstring line = txt.substr(0, txt.find_first_of(L"\r\n"));
    std::vector<std::wstring> f; for (size_t a = 0;;) { size_t b = line.find(L'|', a); f.push_back(line.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a)); if (b == std::wstring::npos) break; a = b + 1; }
    if (f.size() < 5 || f[0] != L"FIX") return;
    const std::wstring id = f[1], clip = f[2]; const double from = _wtof(f[3].c_str()), len = _wtof(f[4].c_str());
    std::vector<std::string> inputs;
    if (g_devs.empty()) g_devs = listAudioDevices();
    for (auto& d : g_devs) if (d.label.rfind(L"[Input] ", 0) == 0) inputs.push_back(utf8(d.label.substr(8)));
    const std::wstring wroot = wavTempRoot();
    const std::wstring dir = std::wstring(_wgetenv(L"APPDATA") ? _wgetenv(L"APPDATA") : L"") + L"\\Clipper";
    status(L"DaVinci asked for the audio of " + baseName(clip) + L" - making its WAVs...");
    const auto cdirs = wavCleanupDirs();
    std::thread([id, clip, from, len, inputs, wroot, dir, cdirs] { BusyJob busy;
        std::lock_guard<std::mutex> wl(g_wavMtx);
        g_wavKeep.insert(lowerStem(clip));
        wavTempCleanupNow(cdirs, wroot);
        std::string out; std::wstring err, si; std::vector<std::pair<std::wstring, std::wstring>> list;
        if (GetFileAttributesW(clip.c_str()) == INVALID_FILE_ATTRIBUTES) err = L"the clip isn't at " + clip + L" any more";
        else writeTrackWavs(clip, err, true, &list, &inputs, &si, wroot, std::max(0.0, from), len);
        for (auto& t : list) out += "TRACK|" + utf8(t.first) + "|" + utf8(t.second) + "\n";
        if (list.empty()) out += "ERR|" + utf8(err.empty() ? std::wstring(L"no audio tracks Clipper can read (only Clipper's own .mkv clips and blurred outputs)") : err) + "\n";
        if (!si.empty()) out += "SYNC|" + utf8(si) + "\n";
        out += "END\n";
        const std::wstring fin = dir + L"\\resolve_fix_" + id + L".txt", tmp = fin + L".tmp";
        if (FILE* g = _wfopen(tmp.c_str(), L"wb")) { fwrite(out.data(), 1, out.size(), g); fclose(g); MoveFileExW(tmp.c_str(), fin.c_str(), MOVEFILE_REPLACE_EXISTING); }
        postStatus(list.empty() ? L"Fix Audio for DaVinci failed: " + err : fmt(L"Fix Audio: %d WAV(s) for %s sent to DaVinci", (int)list.size(), baseName(clip).c_str()) + (si.empty() ? L"." : L" (mics lined up: " + si + L")."));
    }).detach();
}
static void sendToResolve(std::vector<std::wstring> clips) {
    std::vector<std::string> inputs;                        // mic inputs (by device name, as stored in the clips): lined up with each other
    if (g_devs.empty()) g_devs = listAudioDevices();
    for (auto& d : g_devs) if (d.label.rfind(L"[Input] ", 0) == 0) inputs.push_back(utf8(d.label.substr(8)));
    const std::wstring wroot = wavTempRoot(); const auto cdirs = wavCleanupDirs();
    std::thread([clips, inputs, wroot, cdirs] { BusyJob busy;
        std::lock_guard<std::mutex> wl(g_wavMtx);
        for (auto& c : clips) g_wavKeep.insert(lowerStem(c));
        wavTempCleanupNow(cdirs, wroot);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        const wchar_t* ad = _wgetenv(L"APPDATA"); if (!ad) { postStatus(L"To DaVinci: no APPDATA folder."); return; }
        std::string hand; int nt = 0; std::wstring err, synced;
        for (size_t ci = 0; ci < clips.size(); ci++) {
            const std::wstring& c = clips[ci];
            if (clips.size() > 1) postStatus(fmt(L"To DaVinci: preparing clip %d of %d (%s)...", (int)ci + 1, (int)clips.size(), baseName(c).c_str()));
            std::vector<std::pair<std::wstring, std::wstring>> list; std::wstring e, si; writeTrackWavs(c, e, true, &list, &inputs, &si, wroot); if (!e.empty()) err = baseName(c) + L": " + e;
            if (!si.empty() && synced.empty()) synced = si;
            double cf = 0, cs = 0; clipFpsLen(c, cf, cs);              // the real rate and length (Resolve misreads high-fps clips)
            char nb[64]; snprintf(nb, sizeof nb, "|%.4f|%.4f", cf, cs);
            hand += "CLIP|" + utf8(c) + nb + "\n";
            for (auto& t : list) { std::wstring nm = t.second; for (auto& ch : nm) if (ch == L'|' || ch == L'\n' || ch == L'\r') ch = L' '; hand += "TRACK|" + utf8(t.first) + "|" + utf8(nm) + "\n"; nt++; }
        }
        std::wstring dir = std::wstring(ad) + L"\\Clipper"; SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
        FILE* f = _wfopen((dir + L"\\resolve_import.txt").c_str(), L"wb"); if (!f) { postStatus(L"To DaVinci: couldn't write the import list."); return; }
        fwrite(hand.data(), 1, hand.size(), f); fclose(f);
        std::wstring sd = std::wstring(ad) + L"\\Blackmagic Design\\DaVinci Resolve\\Support\\Fusion\\Scripts\\Utility"; SHCreateDirectoryExW(nullptr, sd.c_str(), nullptr);
        std::wstring sp = sd + L"\\Clipper Import.lua"; bool fresh = GetFileAttributesW(sp.c_str()) == INVALID_FILE_ATTRIBUTES;
        FILE* g = _wfopen(sp.c_str(), L"wb"); if (!g) { postStatus(L"To DaVinci: couldn't install the Resolve script (is DaVinci Resolve installed?)."); return; }
        fwrite(kResolveLua, 1, sizeof kResolveLua - 1, g); fclose(g);
        installFixScript();
        postStatus(fmt(L"Ready for DaVinci Resolve: %d clip(s), %d named audio track(s) (WAVs made just now in %%TEMP%%\\Clipper). In Resolve: put the playhead where you want it, then Workspace > Scripts > Utility > Clipper Import.", (int)clips.size(), nt)
                   + (fresh ? L" (First time: if \"Clipper Import\" isn't in that menu yet, restart Resolve once. You can give it a keyboard shortcut in Resolve's Keyboard Customization.)" : L"")
                   + (synced.empty() ? L"" : L" Mics lined up: " + synced + L".")
                   + (err.empty() ? L"" : L" Problem: " + err));
    }).detach();
}
static void completedExport(const std::wstring& path);
#include "overlay48.h"
// The clip being worked on is noted in a small file until it's over. The blur's own process can crash and be started again (blurproc.h),
// but if the engine itself goes - a crash elsewhere, the PC losing power - its next start finds the note: whatever was half made is removed
// (temps) and, when that was just now, the clip is put back and done again (twice at most). Trims and exports the same way.
static std::wstring blurNote() { return g_ini.substr(0, g_ini.find_last_of(L'\\') + 1) + L"blur-active.bin"; }
static std::map<std::wstring, int> g_blurAgain;
static void fields(bp::Ar& a, QItem& q) { a.all(q.path, q.fps, q.tIn, q.tOut, q.customName, q.delAfter, q.blur, q.preset, q.mute, q.mono, q.copyAfter, q.levels); }
struct BlurJournal {
    BlurJournal(QItem q, std::vector<std::wstring> temps) {
        if (g_ini.empty()) return;
        bp::Ar a; int ver = 2, again = g_blurAgain[q.path]; a.all(ver, again, temps); fields(a, q);
        if (FILE* f = _wfopen(blurNote().c_str(), L"wb")) { fwrite(a.b.data(), 1, a.b.size(), f); fclose(f); }
    }
    ~BlurJournal() { if (!g_ini.empty()) DeleteFileW(blurNote().c_str()); }
};
static bool blurRecover(QItem& q) {                                      // true: q is to be blurred again
    const std::wstring p = blurNote(); WIN32_FILE_ATTRIBUTE_DATA fa{}; if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fa)) return false;
    bp::Ar a; a.out = false; if (FILE* f = _wfopen(p.c_str(), L"rb")) { char b[65536]; a.b.assign(b, fread(b, 1, sizeof b, f)); fclose(f); }
    DeleteFileW(p.c_str()); int ver = 0, again = 0; std::vector<std::wstring> temps; a.all(ver, again); if (a.bad || ver < 1 || ver > 2) return false;
    if (ver == 1) { temps.resize(1); a(temps[0]); } else a(temps); if (a.bad) return false;
    auto ends = [](const std::wstring& f, const wchar_t* e) { const size_t n = wcslen(e); return f.size() > n && !f.compare(f.size() - n, n, e); };   // (never anything but what Clipper makes)
    for (auto& f : temps) if (ends(f, L".part") || ends(f, L".blend.mkv") || baseName(f).rfind(L".clipper-base-", 0) == 0) bp::dropPart(f);
    fields(a, q); if (a.bad || again >= 2 || GetFileAttributesW(q.path.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    FILETIME nf; GetSystemTimeAsFileTime(&nf); auto u = [](FILETIME t) { return ((int64_t)t.dwHighDateTime << 32) | t.dwLowDateTime; };
    g_blurAgain[q.path] = again + 1; return u(nf) - u(fa.ftLastWriteTime) < 6LL * 3600 * 10000000;   // (older: only cleaned up)
}
// the clip whose blur the live view's pictures are from (-1: none of the list's): every picture says so, or the last one of the clip
// before stood there as the next clip's until that had one of its own
static std::atomic<int> g_liveItem{-1};
static void engLiveClear();
static void blendWorker() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);   // (the app's window and the recorder come first)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int ok = 0, failed = 0, deleted = 0; bool cancelled = false; std::wstring lastInfo, lastName, fails;
    for (;;) {
        if (g_blendCancel) { cancelled = true; break; }
        QItem it; BlendOpts o; bool queued487=false;
        {   std::lock_guard<std::mutex> l(g_qMtx);
            QItem* nx = nullptr; for (auto& q : g_queue) if (q.state == Q_WAIT && q.now) { nx = &q; break; }
            if (!nx && g_runAll) for (auto& q : g_queue) if (q.state == Q_WAIT) { nx = &q; break; }
            if (!nx) break;
            queued487=!nx->now;
            if(queued487) batch487.emplace_back();
            nx->now = false; nx->state = Q_RUN; nx->prog = 0; nx->note.clear(); it = *nx; o = g_opts; if (it.solo) o.chain.clear();
        }
        engLiveClear(); g_liveItem = it.id; struct LiveEnd { ~LiveEnd() { g_liveItem = -1; } } liveEnd;
        postQueueRefresh(true);
        const std::wstring name = baseName(it.path);
        if (GetFileAttributesW(it.path.c_str()) == INVALID_FILE_ATTRIBUTES) { setItem(it.id, Q_FAIL, L"file not found"); failed++; fails += L"  [" + name + L": file not found]"; postQueueRefresh(true); continue; }
        const auto sceneFile=scene48(it.path);
        const bool layered=!sceneFile.empty() && GetFileAttributesW(sceneFile.c_str())!=INVALID_FILE_ATTRIBUTES;
        double layerStart=std::max(0.,it.tIn);
        // Freeze the layer order and positions for this queue item.
        struct FrozenScene {std::wstring file; ~FrozenScene(){if(!file.empty())DeleteFileW(file.c_str());}} frozen;
        if(layered){
            auto snap=sceneFile+L"."+uniqueSaveId()+L".snapshot";
            if(!CopyFileW(sceneFile.c_str(),snap.c_str(),TRUE)){setItem(it.id,Q_FAIL,L"Cannot read overlay layout");failed++;postQueueRefresh(true);continue;}
            frozen.file=snap;
        }
        const bool trimmed = it.tIn > 0 || it.tOut > 0;
        const int preset = std::max(0, std::min(kNumSizePresets - 1, it.preset >= 0 ? it.preset : o.preset));
        SizePreset sp = kSizePresets[preset]; std::wstring spTag = preset==kCustomPreset ? fmt(L"%dMB",(int)std::lround(o.customMb)) : presetTag(preset); sp.mb = preset==kCustomPreset ? o.customMb : presetMb(preset); sp.tag = spTag.c_str();
        std::wstring err, out; std::string info; const int waitingAfter = queueCount(Q_WAIT);
        const int ft = o.ftype; const bool k4 = o.k4;                   // Export: file type (-1: the usual), 4K
        const int cont = ft >= 0 ? kFileTypes[ft].fmt : -1; const bool needAv1 = ft >= 0 && kFileTypes[ft].av1;
        bool mixedOut = sp.mb > 0;                                      // the audio ends up as one mixed track
        auto stemOf = [](const std::wstring& p2) { size_t sl = p2.find_last_of(L"\\/"), dot = p2.find_last_of(L'.'); return dot != std::wstring::npos && (sl == std::wstring::npos || dot > sl) ? p2.substr(0, dot) : p2; };
        auto setMade = [&](const std::string& v) { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.id == it.id) q.made = v; };
        auto setProg = [&](double p) { { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.id == it.id) q.prog = layered?p*.9:p; } postQueueRefresh(false); };
        const int outputFmt = cont >= 0 ? cont : sp.mb > 0 ? FMT_MP4 : FMT_MKV;
        std::wstring custom;
        std::wstring blurDir;
        if(it.blur) {std::lock_guard<std::mutex> l(g_qMtx);blurDir=g_blurDir;}
        // an earlier render is never written over: "name (blur).mkv", "name (blur) (2).mkv" ... - free with everything that's made on the way to it
        auto claim = [&](const std::wstring& root, const std::wstring& ext) -> std::wstring {
            for (int n=1;n<=9999;n++) {
                auto candidate = root + (n==1 ? L"" : fmt(L" (%d)",n));
                auto available = [&](const std::wstring& suffix) {
                    const auto p=candidate+suffix;
                    return GetFileAttributesW(p.c_str())==INVALID_FILE_ATTRIBUTES && GetLastError()==ERROR_FILE_NOT_FOUND;
                };
                if (available(ext) && available(ext+L".part") && available(ext+L".trim.part") &&
                    (!it.blur || (available(L".mkv") && available(L".mkv.part") && available(L".blend.mkv") && available(L".blend.mkv.part") && available(L" (partial)"+ext)))) {
                    std::lock_guard<std::mutex> guard(g_qMtx);
                    g_rendered.push_back(candidate+ext);
                    if(it.blur) {
                        g_rendered.push_back(candidate+L".blend.mkv");
                        g_rendered.push_back(candidate+L" (partial)"+ext);
                    }
                    while(g_rendered.size()>512) g_rendered.pop_front();
                    return candidate;
                }
                if (candidate.size()>=MAX_PATH-16) break;
            }
            return L"";
        };
        const wchar_t* const kNoName = L"Choose a shorter or different output filename";
        if (layered || it.blur || !it.customName.empty()) {
            if(!blurDir.empty() && !ensureDir(blurDir)){
                setItem(it.id,Q_FAIL,L"Cannot access blur folder: "+blurDir);
                failed++;postQueueRefresh(true);continue;
            }
            auto leaf = it.customName;
            if(layered && leaf.empty()) leaf=stemOf(baseName(it.path))+(it.blur?L" (blurred, overlays)":L" (overlays)");
            if(leaf.empty()){
                std::wstring extra = it.mute.empty() ? L"" : L"muted";
                if(sp.mb>0) extra+=(extra.empty()?L"":L", ")+std::wstring(sp.tag);
                if(k4) extra+=(extra.empty()?L"":L", ")+std::wstring(L"4K");
                leaf=stemOf(baseName(it.path))+blurSuffix(o,trimmed,
                    parseBlurConfig(readFileA(ensureBlurConfig(cfgsOf(o)[0]))).pathDebug,extra.c_str());
            }
            const std::wstring ext = fmtExt(outputFmt);
            if (leaf.size()>ext.size() && !_wcsicmp(leaf.c_str()+leaf.size()-ext.size(),ext.c_str())) leaf.resize(leaf.size()-ext.size());
            const auto root = blurDir.empty()?it.path.substr(0,it.path.find_last_of(L"\\/")+1)+leaf:joinPath(blurDir,leaf);
            custom = claim(root, ext);
            if (custom.empty()) {setItem(it.id,Q_FAIL,kNoName);failed++;postQueueRefresh(true);continue;}
        }
        const auto final48=custom+fmtExt(outputFmt);
        if(layered)custom=custom.substr(0,custom.find_last_of(L"\\/")+1)+L".clipper-base-"+uniqueSaveId();
        const DWORD publishFlags = MOVEFILE_WRITE_THROUGH;
        if (it.blur) {
            BlendCfg c; c.customBase=custom;
            std::wstring extra = it.mute.empty() ? L"" : L"muted"; if (sp.mb > 0) extra += (extra.empty() ? L"" : L", ") + std::wstring(sp.tag); if (k4) extra += (extra.empty() ? L"" : L", ") + std::wstring(L"4K");
            if (!makeBlendCfg(o, trimmed, c, err, extra.c_str())) { setItem(it.id, Q_FAIL, err); failed++; fails += L"  [" + name + L": " + err + L"]"; postQueueRefresh(true); continue; }
            c.tIn = it.tIn; c.tOut = it.tOut; c.mute = it.mute; c.mono = it.mono; c.levels=it.levels;
            if (needAv1) c.av1 = true;                                  // WebM / AV1 file type: blend straight to AV1
            const std::wstring cl = blendLabel(o);
            postStatus(fmt(L"%s: %s (%d fps)...", cl.c_str(), name.c_str(), it.fps));
            const bool conv = sp.mb > 0 || k4 || (cont >= 0 && cont != FMT_MKV);   // a second step after the blend
            const double share = conv ? 0.8 : 1.0;                      // blending is ~80% of the work, the export the rest
            if (conv && !custom.empty()) c.customBase += L".blend";
            const std::wstring stem = c.customBase.empty() ? stemOf(it.path) + c.suffix : c.customBase; std::vector<std::wstring> temps{stem + L".mkv.part"};
            if (conv) { temps.push_back((custom.empty() ? stem : custom) + fmtExt(outputFmt) + L".part"); if (!custom.empty()) temps.push_back(stem + L".mkv"); }
            if (layered) { temps.push_back(custom + L".mkv"); temps.push_back(custom + fmtExt(outputFmt)); }
            BlurJournal journal(it, temps);
            out = blendClip(it.path, c, g_blendCancel, [&](double p, double speed) {
                setMade(speed < 0 ? "" : g_liveMade.get()); setProg(speed < 0 ? 0 : p * share);
                if (speed < 0) { postStatus(fmt(L"%s  -  analyzing the clip %d%%  -  %s (%d fps)  -  %d more waiting", cl.c_str(), (int)(p * 100), name.c_str(), it.fps, waitingAfter)); return; }
                std::wstring spd = speed > 0 ? fmt(L"  -  %.2fx real time", speed) : L"";
                postStatus(fmt(L"%s  -  %d%%%s  -  %s (%d fps -> %S)  -  %d more waiting", cl.c_str(), (int)(p * 100), spd.c_str(), name.c_str(), it.fps, bl_fpsText(c.chain.empty() ? c.blur.outFps : c.chain.back().outFps).c_str(), waitingAfter));
            }, err, &info);
            if (!out.empty() && conv) {                                 // blurred .mkv -> the size limit / 4K / file type, then the .mkv goes
                const int fmtD = cont >= 0 ? cont : sp.mb > 0 ? FMT_MP4 : FMT_MKV;
                const std::wstring dst = (custom.empty()?stemOf(out):custom) + fmtExt(fmtD), part = dst + L".part";
                std::wstring e2; std::string i2; auto pr = [&](double p) { setMade("0-" + std::to_string((int)(p * 1000))); setProg(share + (1 - share) * p); }; bool ok2; setMade("0-0");   // (the export has the bar to itself)
                { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.id == it.id) q.note = L"Blur done - exporting"; } postQueueRefresh(false);   // (the live view says so)
                if (sp.mb > 0) {
                    postStatus(fmt(L"Exporting %s for %s...", name.c_str(), sp.name));
                    ok2 = exportForSize(out, part, -1, -1, {}, {}, {}, sp.mb, &g_blendCancel, pr, e2, i2, fmtD, needAv1 ? 2 : 0, k4);
                } else if (k4 || (needAv1 && fileVideoCodec(out) != 2)) {
                    postStatus(fmt(L"Exporting %s%s...", name.c_str(), k4 ? L" in 4K" : L" as AV1")); const int sc = fileVideoCodec(out);
                    ok2 = exportQuality(out, part, -1, -1, {}, {}, {}, fmtD, needAv1 ? 2 : sc >= 0 ? sc : 1, k4, &g_blendCancel, pr, e2, i2); mixedOut = true;
                } else {
                    postStatus(fmt(L"Saving %s as %s...", name.c_str(), kFileTypes[ft].name));
                    ok2 = remuxFile(out, part, fmtD, &g_blendCancel, pr, e2, i2); mixedOut = true;
                }
                if (ok2) { if (MoveFileExW(part.c_str(), dst.c_str(), publishFlags)) { if (_wcsicmp(out.c_str(), dst.c_str())) DeleteFileW(out.c_str()); out = dst; info += (info.find(REPORT_CUT) != std::string::npos ? "\nExported: " : "; exported: ") + i2; }
                           else { err = L"Export rename failed. Kept " + part + L" and " + out; out.clear(); } }
                else { err = e2 == L"cancelled" ? e2 : L"blurred, but the export after it failed: " + e2 + L" (the blurred .mkv is kept)"; if (e2 == L"cancelled") DeleteFileW(out.c_str()); out.clear(); }
            }
        } else {                                                        // no blur: a lossless trim, or an H.264 export to a size
            std::vector<std::wstring> parts; if (trimmed) parts.push_back(L"trimmed"); if (!it.mute.empty()) parts.push_back(L"muted"); if (!it.mono.empty()) parts.push_back(L"mono"); if (it.levels.size()) parts.push_back(L"volume"); if (!it.levels.late.empty()) parts.push_back(L"mics lined up"); if (sp.mb > 0) parts.push_back(sp.tag); if (k4) parts.push_back(L"4K");
            const bool edits = trimmed || !it.mute.empty() || !it.mono.empty() || !it.levels.empty();
            std::wstring tag; for (size_t i = 0; i < parts.size(); i++) tag += (i ? L", " : L"") + parts[i];
            const std::wstring base = stemOf(it.path);
            const int srcCodec = fileVideoCodec(it.path);
            const int fmtD = cont >= 0 ? cont : sp.mb > 0 ? FMT_MP4 : FMT_MKV;
            const bool reenc = sp.mb > 0 || k4 || (needAv1 && srcCodec != 2);
            if (custom.empty()) {
                const std::wstring root = base + (tag.empty() ? (reenc ? L" (export)" : L"") : L" (" + tag + L")");
                custom = _wcsicmp((root + fmtExt(fmtD)).c_str(), it.path.c_str()) ? claim(root, fmtExt(fmtD)) : root;   // (the clip itself: nothing to do, below)
                if (custom.empty()) {setItem(it.id,Q_FAIL,kNoName);failed++;postQueueRefresh(true);continue;}
            }
            const std::wstring o2 = custom + fmtExt(fmtD), part = o2 + L".part";
            std::vector<std::wstring> temps{part, o2 + L".trim.part"}; if (layered) temps.push_back(o2);
            BlurJournal journal(it, temps);
            auto finishPart = [&](bool okp) { if (okp) { if (MoveFileExW(part.c_str(), o2.c_str(), publishFlags)) out = o2; else { err = L"Could not rename output. Finished file retained at " + part; } } else DeleteFileW(part.c_str()); };
            if (layered && parts.empty() && cont<0) {
                if(CopyFileW(it.path.c_str(),part.c_str(),TRUE)) finishPart(true);
                else err=L"Cannot stage overlay export";
            } else if ((parts.empty() && cont < 0) || (!_wcsicmp(o2.c_str(), it.path.c_str()) && !reenc)) err = L"nothing to do (no trim or audio changes, original quality, same file type)";
            else if (sp.mb > 0) {
                postStatus(fmt(L"Exporting %s for %s...", name.c_str(), sp.name));
                finishPart(exportForSize(it.path, part, it.tIn, it.tOut, it.mute, it.mono, it.levels, sp.mb, &g_blendCancel, setProg, err, info, fmtD, needAv1 ? 2 : 0, k4));
            } else if (reenc) {                                         // 4K, or AV1 that the clip doesn't have: re-encoded at the clip's quality
                postStatus(fmt(L"Exporting %s%s...", name.c_str(), k4 ? L" in 4K" : L" as AV1")); mixedOut = true;
                finishPart(exportQuality(it.path, part, it.tIn, it.tOut, it.mute, it.mono, it.levels, fmtD, needAv1 ? 2 : srcCodec >= 0 ? srcCodec : 1, k4, &g_blendCancel, setProg, err, info));
            } else if (fmtD == FMT_MKV) {
                postStatus(fmt(L"Trimming %s (no re-encode)...", name.c_str()));
                finishPart(losslessTrim(it.path, part, it.tIn, it.tOut, it.mute, it.mono, it.levels, err, info, &g_blendCancel, setProg,&layerStart));
            } else {                                                    // another container, video copied (trimmed first if needed)
                postStatus(fmt(L"Saving %s as %s...", name.c_str(), kFileTypes[ft].name)); mixedOut = true;
                std::wstring src = it.path, tmpTrim; bool okp = true; std::string i1;
                if (edits) { tmpTrim = o2 + L".trim.part"; okp = losslessTrim(it.path, tmpTrim, it.tIn, it.tOut, it.mute, it.mono, it.levels, err, i1, &g_blendCancel, [&](double p) { setProg(p * 0.5); },&layerStart); src = tmpTrim; }
                if (okp) { okp = remuxFile(src, part, fmtD, &g_blendCancel, [&](double p) { setProg(edits ? 0.5 + p * 0.5 : p); }, err, info); if (okp && !i1.empty()) info += "; " + i1; }
                if (!tmpTrim.empty()) DeleteFileW(tmpTrim.c_str());
                finishPart(okp);
            }
        }
        if(layered && !out.empty()){
            postStatus(L"Rendering overlays after video processing...");
            {std::lock_guard<std::mutex> l(g_qMtx);for(auto& q:g_queue)if(q.id==it.id){q.note=L"Adding overlays";q.made.clear();}}
            postQueueRefresh(false);
            if(g_blendCancel || !compose48(frozen.file,out,layerStart,sp.mb)){
                err=g_blendCancel?L"cancelled":L"Overlay rendering failed. Base retained at "+out;
                out.clear();
            }else if(g_blendCancel){err=L"cancelled";out.clear();}
            else if(!MoveFileExW(out.c_str(),final48.c_str(),MOVEFILE_WRITE_THROUGH)){
                err=L"Cannot publish layered export. Finished video retained at "+out;out.clear();
            }else out=final48;
        }
        std::wstring winfo(info.begin(), info.end());
        if (!out.empty()) {
            ok++; lastInfo = shortReport(winfo); lastName = name;
            {   const bool blurred = winfo.find(L"" REPORT_CUT) != std::wstring::npos;   // kept in the file (Explorer: Comments)
                const auto whose = gameOfClip(it.path); const std::wstring gl = gameLine(whose.first, whose.second); setGameOf(out, whose);   // (and what's made from this one)
                const std::wstring cm = (blurred ? L"Blurred" : L"Exported") + std::wstring(L" with Clipper " CLIPPER_VERSION) + (blurred ? L"\n" : L": " + name + L"\n") + (gl.empty() ? L"" : gl + L"\n") + winfo + (blurred ? L"\nClip: " + name + L"\nApp: Clipper " CLIPPER_VERSION : L"");
                const std::wstring ext = out.size() > 5 ? out.substr(out.find_last_of(L'.')) : L"";
                if (!_wcsicmp(ext.c_str(), L".mkv") || !_wcsicmp(ext.c_str(), L".webm")) mkv_add_comment(out.c_str(), cm);
                else if (!_wcsicmp(ext.c_str(), L".mp4") || !_wcsicmp(ext.c_str(), L".mov")) mp4_add_comment(out.c_str(), cm); }
            if (!o.nowDate) stampLikeOriginal(out, it.path, it.tIn);
            else {   // dated now, set outright (Windows can hand a re-made file the old one's creation date: "tunnelling")
                FILETIME now; GetSystemTimeAsFileTime(&now);
                HANDLE h = CreateFileW(out.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (h != INVALID_HANDLE_VALUE) { SetFileTime(h, &now, nullptr, &now); CloseHandle(h); }
            }                   // before the original can go to the Recycle Bin
            std::wstring note = shortReport(winfo);
            const bool kept = g_blendStopEarly.load();                 // "Keep progress": a shorter file, named so
            if (kept) {
                const size_t dot = out.find_last_of(L'.');
                const std::wstring pn = (dot == std::wstring::npos ? out : out.substr(0, dot)) + L" (partial)" + (dot == std::wstring::npos ? L"" : out.substr(dot));
                if (MoveFileExW(out.c_str(), pn.c_str(), publishFlags)) out = pn;
                note = L"stopped early, kept as it was (" + note + L")";
            }
            if ((it.delAfter || o.delOrig) && !kept && _wcsicmp(out.c_str(),it.path.c_str())) {
                if ((!trimmed && it.blur && it.mute.empty() && !mixedOut ? verifyBlendOutput(out, it.path) : verifyExport(out, it.path, it.tIn, it.tOut, it.mute, mixedOut)) && recycleFile(it.path)) { deleted++; note += L"; original moved to the Recycle Bin"; }
                else note += L"; original kept (couldn't verify the new copy)";
            }
            setItem(it.id, Q_DONE, note, out);
            if (!kept && !out.empty()) { if(queued487) batch487.back()=out; completedExport(out); }
            if (it.copyAfter || o.copy) { std::wstring* p2 = new std::wstring(out); if (!PostMessageW(g_wnd, WM_COPYFILE, 0, (LPARAM)p2)) delete p2; }
            if (kept) { cancelled = true; postQueueRefresh(true); break; }   // (the rest of the queue waits, as with Cancel)
        } else if (err == L"cancelled") { setItem(it.id, Q_CANCEL, L"cancelled"); cancelled = true; postQueueRefresh(true); break; }
        else { setItem(it.id, Q_FAIL, err); failed++; fails += L"  [" + name + L": " + err + L"]"; }
        postQueueRefresh(true);
    }
    std::wstring msg = cancelled ? fmt(L"Frame blend cancelled (%d done).", ok)
                                 : fmt(L"Frame blend done: %d clip%s blended%s%s.", ok, ok == 1 ? L"" : L"s", failed ? fmt(L", %d failed", failed).c_str() : L"",
                                       deleted ? fmt(L", %d original%s moved to the Recycle Bin", deleted, deleted == 1 ? L"" : L"s").c_str() : L"");
    if (!lastInfo.empty()) msg += L"  Last (" + lastName + L"): " + lastInfo;
    msg += fails;
    CoUninitialize();
    std::wstring* m = new std::wstring(msg);
    if (!PostMessageW(g_wnd, WM_BLENDDONE, cancelled ? 1 : 0, (LPARAM)m)) delete m;
}
static bool workToDo(bool all) { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.state == Q_WAIT && (all || q.now)) return true; return false; }
static void startWorker(bool all = false) {                 // UI thread. all: the whole queue, else only the "now" clips
    if (all) g_runAll = true;
    if (g_blendRunning || !workToDo(g_runAll)) { updateBlendButton(); return; }
    if (g_blendThread.joinable()) g_blendThread.join();
    syncOpts();
    g_blendRunning = true; g_blendCancel = false; g_blendStopEarly = false; g_qAddedWhileRunning = false; g_runAll = all;
    setGpuPriority(false);                                       // blending must not starve the desktop (see setGpuPriority)
    g_blendThread = std::thread(blendWorker);
    wavTempCleanup();                                         // WAVs of clips no longer in the save folder: gone
    refreshQueue();
}
#include "queue487.h"
static void startBlend() {                                  // the Frame blend / Cancel button
    if (g_blendRunning && !g_runAll && workToDo(true)) { g_runAll = true; updateBlendButton(); status(L"The queue is blended after the clip in progress."); return; }
    if (g_blendRunning) { g_blendCancel = true; g_blendStopEarly = false; status(L"Cancelling frame blend (the clip being blended stops within a frame; waiting clips stay in the list)..."); return; }
    if (!workToDo(true)) { status(L"Nothing queued yet: open a clip, set its trim, and press \"Add to queue\" (or Q). Do that for each clip, then press Blur queue."); updateBlendButton(); return; }
    startWorker(true);
}

// Video files (or folders of them) to add: checked on a background thread (a large or unusual file can't freeze the window),
// results come back as WM_PROBEDONE. autoStart: blend right away (Explorer menu, watch folder).
struct ProbeResult { std::vector<std::pair<std::wstring, int>> ok; std::wstring skipped; int checked = 0; bool autoStart = false, fromWatch = false, openEditor = false; };
static std::atomic<int> g_probing{0};
static bool isVideoExt(const std::wstring& path) {
    size_t dot = path.find_last_of(L'.'); if (dot == std::wstring::npos) return false;
    std::wstring ext = path.substr(dot); for (auto& c : ext) c = (wchar_t)towlower(c);
    return ext == L".mkv" || ext == L".mp4" || ext == L".mov" || ext == L".m4v";
}
static void probeFile(const std::wstring& path, ProbeResult& r) {
    auto name = baseName(path);
    auto skip = [&](const std::wstring& why) { if (r.skipped.size() < 600) r.skipped += (r.skipped.empty() ? L"" : L"; ") + name + L" (" + why + L")"; };
    r.checked++;
    if (!isVideoExt(path)) { skip(L"not a video file - .mkv, .mp4, .mov and .m4v can be blended"); return; }
    try {
        MkvReader rd;
        if (!rd.open(path.c_str())) {
            for (auto& t : rd.skippedTracks) if (t.type == 1) { skip(L"video codec not supported: " + std::wstring(t.codec.begin(), t.codec.end()) + L" (" + kCodecsText + L")"); return; }
            skip(L"couldn't read it"); return;
        }
        const MkvTrackInfo* vt = nullptr;
        for (auto& t : rd.tracks) if (t.type == 1) { vt = &t; break; }
        if (!vt) {
            for (auto& t : rd.skippedTracks) if (t.type == 1) { skip(L"video codec not supported: " + std::wstring(t.codec.begin(), t.codec.end()) + L" (" + kCodecsText + L")"); return; }
            skip(L"no video"); return;
        }
        if (vidCodec(*vt) < 0) { skip(L"video codec not supported: " + std::wstring(vt->codec.begin(), vt->codec.end()) + L" (" + kCodecsText + L")"); return; }
        double fpsD = vt->defDur ? 1e9 / (double)vt->defDur : 0;
        if (fpsD <= 0) {                                                   // variable frame rate: from the timestamps
            int64_t a = INT64_MAX, z = INT64_MIN; size_t n = 0;
            for (auto& b : rd.blocks) if (b.track == vt->num) { a = std::min(a, b.t); z = std::max(z, b.t); n++; }
            fpsD = z > a && n > 1 ? (n - 1) * 1000.0 / (z - a) : 0;
        }
        if (fpsD < 1) { skip(L"couldn't tell the frame rate"); return; }
        r.ok.push_back({path, (int)(fpsD + 0.5)});
    } catch (...) { skip(L"couldn't read it"); }
}
static void addPaths(const std::vector<std::wstring>& in, bool autoStart, bool fromWatch, bool openAfter = false) {
    if (g_clipOnly) { if (!fromWatch) status(L"Clipping only is on. Turn it off in Settings to import videos."); return; }                              // Clipping only: nothing is blurred on its own
    std::vector<std::wstring> paths;
    for (auto& p : in) {
        DWORD at = GetFileAttributesW(p.c_str());
        if (at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY)) {           // a folder: its video files
            WIN32_FIND_DATAW fd; HANDLE fh = FindFirstFileW((p + L"\\*").c_str(), &fd);
            if (fh != INVALID_HANDLE_VALUE) {
                do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && isVideoExt(fd.cFileName)) paths.push_back(p + L"\\" + fd.cFileName); } while (FindNextFileW(fh, &fd));
                FindClose(fh);
            }
        } else paths.push_back(p);
    }
    if (paths.empty()) { if (!fromWatch) status(L"Nothing to add: .mkv, .mp4, .mov or .m4v video files (or a folder of them) can be blended."); return; }
    if (!fromWatch) status(fmt(L"Checking %d file(s)...", (int)paths.size()));
    g_probing++;
    std::thread([paths, autoStart, fromWatch, openAfter] {
        ProbeResult* r = new ProbeResult(); r->autoStart = autoStart; r->fromWatch = fromWatch; r->openEditor = openAfter;
        for (auto& p : paths) probeFile(p, *r);
        if (!PostMessageW(g_wnd, WM_PROBEDONE, 0, (LPARAM)r)) delete r;
    }).detach();
}
static void onDropFiles(HDROP hd) {
    std::vector<std::wstring> paths;
    UINT n = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < n; i++) {
        UINT len = DragQueryFileW(hd, i, nullptr, 0);
        std::wstring p(len + 1, L'\0'); DragQueryFileW(hd, i, &p[0], len + 1); p.resize(len); paths.push_back(p);
    }
    DragFinish(hd);
    addPaths(paths, false, false);
}
static bool edIsOpen();
static void onProbeDone(ProbeResult* r) {
    g_probing--;
    if (g_clipOnly) { delete r; return; }
    int added = 0; std::wstring skipped = r->skipped;
    std::stable_sort(r->ok.begin(), r->ok.end(), [](const std::pair<std::wstring, int>& a, const std::pair<std::wstring, int>& b) { return clipTimeOf(a.first) < clipTimeOf(b.first); });
    for (auto& e : r->ok) {
        int a2 = queueAdd(e.first, e.second, r->fromWatch, r->autoStart);
        if (!a2) { if (!r->fromWatch && !r->openEditor) skipped += (skipped.empty() ? L"" : L"; ") + baseName(e.first) + L" (already in the list)"; continue; }
        added++;
    }
    refreshQueue();
    if (r->fromWatch) { if (added) status(fmt(L"Watch folder: new clip %s added%s.", baseName(r->ok[0].first).c_str(), g_blendRunning ? L" (blends after the current one)" : L", blending")); }
    else {
        std::wstring msg = r->autoStart ? fmt(L"Added %d clip(s), blurring now.", added) : fmt(L"Added %d clip(s). Click one to open it, set its trim and press Add to queue.", added);
        if (!skipped.empty()) msg += L" Skipped: " + skipped + L".";
        status(msg);
    }
    if (r->autoStart && added) startWorker();                         // Explorer menu / watch folder: right away
    if (!r->ok.empty() && (r->openEditor || (!r->fromWatch && !r->autoStart && !edIsOpen()))) {   // into the editor (nothing open yet: the first one added)
        int id = 0; { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (_wcsicmp(q.path.c_str(), r->ok[0].first.c_str()) == 0 && q.state != Q_RUN) id = q.id; }
        if (id) openEditor(id);
    }
    delete r;
}
static void addFilesDialog(bool openAfter = false) {
    std::vector<wchar_t> buf(65536, 0);
    OPENFILENAMEW of{}; of.lStructSize = sizeof of; of.hwndOwner = g_wnd;
    of.lpstrFilter = L"Video clips (*.mkv;*.mp4;*.mov;*.m4v)\0*.mkv;*.mp4;*.mov;*.m4v\0All files\0*.*\0";
    of.lpstrFile = buf.data(); of.nMaxFile = (DWORD)buf.size(); of.lpstrTitle = L"Add clips to frame blend";
    of.Flags = OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&of)) return;
    std::vector<std::wstring> paths; std::wstring first = buf.data(); const wchar_t* p = buf.data() + first.size() + 1;
    if (!*p) paths.push_back(first);                                  // one file: the full path
    else for (; *p; p += wcslen(p) + 1) paths.push_back(joinPath(first, p));   // several: folder, then names
    addPaths(paths, false, false, openAfter);
}

// ---- Explorer right-click menu: "Frame blend with Clipper" on video files (current user only, no admin). Runs
// "Clipper.exe --blend <file>"; a running Clipper gets the file (WM_COPYDATA) and blends it right away.
static const wchar_t* const kVidExts[] = {L".mkv", L".mp4", L".mov", L".m4v"};
static std::wstring verbKey(const wchar_t* ext) { return std::wstring(L"Software\\Classes\\SystemFileAssociations\\") + ext + L"\\shell\\ClipperBlend"; }
static bool explorerMenuOn() {
    HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, (verbKey(L".mkv") + L"\\command").c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    RegCloseKey(k); return true;
}
// (the app's own file: the engine's has its version in the name and goes with the next update, which left the menu pointing nowhere)
static std::wstring menuExe() { wchar_t p[2048] = L""; if (g_engine && GetEnvironmentVariableW(L"CLIPPER_APP", p, 2048) && p[0]) return p; GetModuleFileNameW(nullptr, p, 2048); return p; }
static bool explorerMenuSet(bool on) {
    const std::wstring exe = menuExe();
    bool ok = true;
    for (auto ext : kVidExts) {
        std::wstring base = verbKey(ext);
        if (!on) { LSTATUS r = RegDeleteTreeW(HKEY_CURRENT_USER, base.c_str()); ok = ok && (r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND); continue; }
        auto setStr = [&](const std::wstring& key, const wchar_t* name, const std::wstring& val) {
            HKEY k; if (RegCreateKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
            bool r = RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)val.c_str(), (DWORD)((val.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS; RegCloseKey(k); return r;
        };
        ok = setStr(base, nullptr, L"Frame blend with Clipper") && ok;
        ok = setStr(base, L"Icon", L"\"" + exe + L"\",0") && ok;
        ok = setStr(base + L"\\command", nullptr, L"\"" + exe + L"\" --blend \"%1\"") && ok;
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ok;
}
// at start: a menu that points at another file (an older version's engine, a Clipper.exe that was moved) is put right
static void explorerMenuFix() {
    HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, (verbKey(L".mkv") + L"\\command").c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    wchar_t v[2300] = L""; DWORD n = sizeof v - 2, type = 0; const bool ok = RegQueryValueExW(k, nullptr, nullptr, &type, (BYTE*)v, &n) == ERROR_SUCCESS && type == REG_SZ; RegCloseKey(k);
    if (!ok || _wcsicmp(v, (L"\"" + menuExe() + L"\" --blend \"%1\"").c_str())) explorerMenuSet(true);
}
static void updateExplorerButton() { SetWindowTextW(H(IDC_EXPLORER), explorerMenuOn() ? L"Remove Explorer menu" : L"Add Explorer menu"); }
static void sendPathsTo(HWND w, const std::vector<std::wstring>& paths) {   // a second Clipper hands its files to the running one
    std::wstring all; for (auto& p : paths) { all += p; all += L'\n'; }
    COPYDATASTRUCT cd{}; cd.dwData = 0xC11B; cd.cbData = (DWORD)((all.size() + 1) * sizeof(wchar_t)); cd.lpData = (void*)all.c_str();
    SendMessageTimeoutW(w, WM_COPYDATA, 0, (LPARAM)&cd, SMTO_ABORTIFHUNG, 5000, nullptr);
}

// ---- watch folder: new video files that show up in it (finished: size unchanged for 2 s and no one writing) are added and
// blended. Blended outputs (" (blur", " (auto" in the name) and files already there when watching starts are left alone.
static std::atomic<bool> g_watchStop{true}; static std::thread g_watchTh;
static bool isBlendOutput(const std::wstring& name) { std::wstring l = name; for (auto& c : l) c = (wchar_t)towlower(c); return l.find(L" (smart blur")!=std::wstring::npos || l.find(L" (blur") != std::wstring::npos || l.find(L" (auto") != std::wstring::npos; }
static void watchStop() { g_watchStop = true; if (g_watchTh.joinable()) g_watchTh.join(); }
static void watchStart() {
    watchStop();
    if (g_clipOnly || !g_set.watchOn || g_set.watchDir.empty()) return;
    std::wstring dir = g_set.watchDir; while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
    g_watchStop = false;
    g_watchTh = std::thread([dir] {
        struct Seen { uint64_t size = 0; int stable = 0; bool done = false; };
        std::map<std::wstring, Seen> seen;
        auto list = [&](std::vector<std::pair<std::wstring, uint64_t>>& out) {
            out.clear(); WIN32_FIND_DATAW fd; HANDLE fh = FindFirstFileW((dir + L"\\*").c_str(), &fd);
            if (fh == INVALID_HANDLE_VALUE) return;
            do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && isVideoExt(fd.cFileName) && wcsncmp(fd.cFileName,L".clipper-",9) && !isBlendOutput(fd.cFileName) && !wcsstr(fd.cFileName,L"_recovered") && wcsncmp(fd.cFileName,L"Recovered_clip",14))
                     out.push_back({dir + L"\\" + fd.cFileName, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow}); } while (FindNextFileW(fh, &fd));
            FindClose(fh);
        };
        std::vector<std::pair<std::wstring, uint64_t>> cur; list(cur);
        for (auto& f : cur) seen[f.first].done = true;                   // already there: not new
        while (!g_watchStop) {
            for (int i = 0; i < 10 && !g_watchStop; i++) Sleep(100);
            if (g_watchStop) break;
            list(cur);
            for (auto& f : cur) {
                Seen& s = seen[f.first]; if (s.done) continue;
                if (f.second > 0 && f.second == s.size) s.stable++; else { s.stable = 0; s.size = f.second; }
                if (s.stable < 2) continue;
                HANDLE h = CreateFileW(f.first.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);   // fails while someone writes it
                if (h == INVALID_HANDLE_VALUE) continue;
                CloseHandle(h); s.done = true;
                {std::lock_guard<std::mutex> l(g_qMtx);
                 if(std::any_of(g_rendered.begin(),g_rendered.end(),[&](auto& out){return !_wcsicmp(out.c_str(),f.first.c_str());}))continue;}
                std::wstring* p = new std::wstring(f.first);
                if (!PostMessageW(g_wnd, WM_WATCHADD, 0, (LPARAM)p)) delete p;
            }
        }
    });
}

// a hover tip for control c (text: a literal, it must outlive the control)
static void tipFor(HWND tip, HWND owner, HWND c, const wchar_t* text) {
    if (!tip || !c) return;
    TOOLINFOW ti{}; ti.cbSize = sizeof ti; ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS; ti.hwnd = owner; ti.uId = (UINT_PTR)c; ti.lpszText = (LPWSTR)text;
    SendMessageW(tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
}
// ---------------------------------------------------------------- clip editor (embedded): trim, preview, blur, delete original
// Opens in place of the settings when a clip is loaded (double-click it in the list, or "Trim / preview"). Loads like Avidemux:
// every keyframe first (the whole clip scrubs within a moment), then the detail - always where the slider is first. Mark the
// part to keep, preview the blur on it next to the original, then blend just that part - and, if wanted, delete the longer
// original once the blended part is checked.
#define WM_ED_THUMBS (WM_APP + 8)    // lParam: EdThumbs*
#define WM_ED_PROGRESS (WM_APP + 9)  // wParam: 1 preview, lParam: percent
#define WM_ED_PREVIEW (WM_APP + 10)  // lParam: EdPrev*
#define WM_ED_WAVE (WM_APP + 12)     // lParam: EdWave*
struct EdThumbs { int gen = 0; std::vector<std::pair<int, SmallFrame>> pics; int done = 0, total = 0; bool end = false; std::wstring err; double dur = 0, R = 0; int fps = 0; };
struct EdPrev { int gen = 0; std::unique_ptr<PreviewSink> pv; std::wstring err; };
struct EdTrack { uint64_t num = 0; std::wstring name; bool decodable = false; std::vector<float> env; };
struct EdWave { int gen = 0; bool list = false; std::vector<EdTrack> tracks; int index = -1; std::vector<float> env; bool end = false; };
static const int kEnvPerSec = 100;   // waveform resolution: peak per 10 ms
struct EdState {
    TrackLevels levels;
    bool active = false; int itemId = 0, gen = 0; std::wstring path; int fps = 0;
    double dur = 0, R = 30; std::vector<SmallFrame> thumbs; int nLoaded = 0, gopsDone = 0, gopsTotal = 0; bool loading = false;
    int pos = 0; double tIn = -1, tOut = -1;
    std::atomic<double> focusT{0.0}; std::atomic<bool> cancelScan{false}, cancelPrev{false}; std::thread scanTh, prevTh;
    bool rendering = false; int prevPct = 0; std::unique_ptr<PreviewSink> pv;
    int play = 0; bool quarter = false; int64_t playStartMs = 0; double playStartAt = 0; int pvFrame = 0;   // play: 0 off, 1 the clip, 2 the preview
    std::wstring msg; std::vector<uint32_t> px;
    std::vector<EdTrack> tracks; std::vector<uint64_t> mute, mono; bool waveLoading = false; std::thread waveTh; std::atomic<bool> cancelWave{false};
};
static EdState g_ed;
static bool edIsOpen() { return g_ed.active; }
static bool edMuted(uint64_t n) { return std::find(g_ed.mute.begin(), g_ed.mute.end(), n) != g_ed.mute.end(); }
static bool edMono(uint64_t n) { return std::find(g_ed.mono.begin(), g_ed.mono.end(), n) != g_ed.mono.end(); }
static double edPosT() { return g_ed.pos / g_ed.R; }
static void drawSmall(HDC dc, const RECT& r, const SmallFrame& f, std::vector<uint32_t>& px) {
    if (f.w <= 0 || f.h <= 0) return;
    px.resize((size_t)f.w * f.h);
    for (int y = 0; y < f.h; y++) { const uint8_t* yr = &f.y[(size_t)y * f.w]; const uint8_t* cr = &f.uv[(size_t)(y / 2) * f.w]; uint32_t* o = &px[(size_t)y * f.w];
        for (int x = 0; x < f.w; x++) {                               // BT.709, limited range
            float Y = 1.164f * (yr[x] - 16), U = cr[x & ~1] - 128.f, V = cr[(x & ~1) + 1] - 128.f;
            int R = (int)(Y + 1.793f * V), G = (int)(Y - 0.213f * U - 0.533f * V), B = (int)(Y + 2.112f * U);
            R = R < 0 ? 0 : R > 255 ? 255 : R; G = G < 0 ? 0 : G > 255 ? 255 : G; B = B < 0 ? 0 : B > 255 ? 255 : B;
            o[x] = (uint32_t)(B | (G << 8) | (R << 16));
        } }
    int rw = r.right - r.left, rh = r.bottom - r.top, dw = rw, dh = (int)((double)rw * f.h / f.w);
    if (dh > rh) { dh = rh; dw = (int)((double)rh * f.w / f.h); }
    BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = f.w; bi.bmiHeader.biHeight = -f.h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    SetStretchBltMode(dc, HALFTONE); SetBrushOrgEx(dc, 0, 0, nullptr);
    StretchDIBits(dc, r.left + (rw - dw) / 2, r.top + (rh - dh) / 2, dw, dh, 0, 0, f.w, f.h, px.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
}
// the loaded picture nearest to slot i (pictures arrive in any order while loading)
static const SmallFrame* edThumbNear(int i) {
    int n = (int)g_ed.thumbs.size(); if (!n) return nullptr; i = std::max(0, std::min(n - 1, i));
    for (int d = 0; d < n; d++) { if (i - d >= 0 && g_ed.thumbs[(size_t)(i - d)].w) return &g_ed.thumbs[(size_t)(i - d)]; if (i + d < n && g_ed.thumbs[(size_t)(i + d)].w) return &g_ed.thumbs[(size_t)(i + d)]; }
    return nullptr;
}
static int edPvIndexAt(double t) {
    if (!g_ed.pv || g_ed.pv->blurred.empty()) return -1;
    int k = (int)std::floor((t - g_ed.pv->t0) * g_ed.pv->outFps + 1e-6);
    return k >= 0 && k < (int)g_ed.pv->blurred.size() ? k : -1;
}
// panes: own windows, painted whole into a memory bitmap and copied in one go (no flicker)
static LRESULT CALLBACK PaneProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg != WM_PAINT) return DefWindowProcW(hw, msg, wp, lp);
    PAINTSTRUCT ps; HDC wdc = BeginPaint(hw, &ps); RECT rc; GetClientRect(hw, &rc);
    HDC dc = CreateCompatibleDC(wdc); HBITMAP bm = CreateCompatibleBitmap(wdc, rc.right, rc.bottom); HGDIOBJ ob = SelectObject(dc, bm);
    FillRect(dc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
    const int i = (int)GetWindowLongPtrW(hw, GWLP_USERDATA);
    const SmallFrame* f = nullptr; std::wstring cap, hint;
    const int k = g_ed.play == 2 ? g_ed.pvFrame : edPvIndexAt(edPosT());
    if (!g_ed.active) {
        cap = i == 0 ? L"Original" : L"Blurred preview";
        hint = i == 0 ? L"Drop a video anywhere on this window,\nor pick a clip in the list on the left." : L"The blur preview shows here\n(Preview blur, or P).";
    } else if (i == 0) {
        cap = L"Original";
        if (g_ed.play == 2 && k >= 0) f = &g_ed.pv->orig[(size_t)k];
        else f = edThumbNear(g_ed.pos);
        if (!f) hint = L"Loading...";
    } else {
        cap = L"Blurred preview";
        if (k >= 0) f = &g_ed.pv->blurred[(size_t)k];
        else if (g_ed.rendering) hint = fmt(L"Rendering the preview... %d%%", g_ed.prevPct);
        else if (g_ed.pv && !g_ed.pv->blurred.empty()) hint = fmt(L"The preview covers %.2f - %.2f s.\nPress Preview blur (P) to render this spot.", g_ed.pv->t0, g_ed.pv->t0 + g_ed.pv->blurred.size() / g_ed.pv->outFps);
        else hint = L"Press Preview blur (P) to render 2.5 s of blur\naround this spot with your current settings.";
    }
    if (f) drawSmall(dc, rc, *f, g_ed.px);
    SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(255, 255, 255)); HGDIOBJ of = SelectObject(dc, g_font);
    RECT cr = rc; cr.left += S(6); cr.top += S(4); DrawTextW(dc, cap.c_str(), -1, &cr, DT_LEFT | DT_TOP | DT_SINGLELINE);
    if (!hint.empty()) {
        RECT m = rc; m.left += S(16); m.right -= S(16); int th = DrawTextW(dc, hint.c_str(), -1, &m, DT_CENTER | DT_WORDBREAK | DT_CALCRECT);
        RECT hr = rc; hr.left += S(16); hr.right -= S(16); hr.top += (rc.bottom - th) / 2; DrawTextW(dc, hint.c_str(), -1, &hr, DT_CENTER | DT_WORDBREAK);
    }
    SelectObject(dc, of);
    BitBlt(wdc, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, ob); DeleteObject(bm); DeleteDC(dc); EndPaint(hw, &ps);
    return 0;
}
// the waveform under the timeline: lined up with the slider's travel, so a peak is exactly where the slider goes. Click or
// drag on it to seek. Bright: the tracks that will be exported, dim: muted ones. The part outside the trim is darkened.
static void edWaveSpan(HWND wave, int& x0, int& x1) {
    HWND sl = H(IDE_SLIDER); RECT ch{}, th{}; SendMessageW(sl, TBM_GETCHANNELRECT, 0, (LPARAM)&ch); SendMessageW(sl, TBM_GETTHUMBRECT, 0, (LPARAM)&th);
    POINT a{ch.left + (th.right - th.left) / 2, 0}, b{ch.right - (th.right - th.left) / 2, 0};
    MapWindowPoints(sl, wave, &a, 1); MapWindowPoints(sl, wave, &b, 1);
    x0 = (int)a.x; x1 = std::max((int)a.x + 1, (int)b.x);
}
static void edSetPos(int p, bool fromSlider);
static void edStop();
static LRESULT CALLBACK WaveProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    const int n = (int)g_ed.thumbs.size();
    auto seek = [&](int x) { if (n < 1) return; int x0, x1; edWaveSpan(hw, x0, x1); edStop(); edSetPos((int)std::lround((double)(x - x0) / (x1 - x0) * (n - 1)), false); };
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_LBUTTONDOWN: SetCapture(hw); seek((short)LOWORD(lp)); return 0;
    case WM_MOUSEMOVE: if (GetCapture() == hw) seek((short)LOWORD(lp)); return 0;
    case WM_LBUTTONUP: case WM_CAPTURECHANGED: if (msg == WM_LBUTTONUP) ReleaseCapture(); return 0;
    case WM_PAINT: break;
    default: return DefWindowProcW(hw, msg, wp, lp);
    }
    PAINTSTRUCT ps; HDC wdc = BeginPaint(hw, &ps); RECT rc; GetClientRect(hw, &rc);
    HDC dc = CreateCompatibleDC(wdc); HBITMAP bm = CreateCompatibleBitmap(wdc, rc.right, rc.bottom); HGDIOBJ ob = SelectObject(dc, bm);
    HBRUSH bg = CreateSolidBrush(RGB(24, 26, 30)); FillRect(dc, &rc, bg); DeleteObject(bg);
    int x0, x1; edWaveSpan(hw, x0, x1);
    const double dur = std::max(1e-3, g_ed.dur); const int H2 = rc.bottom, mid = H2 / 2;
    auto xOf = [&](double t) { return x0 + (int)std::lround(t / dur * (x1 - x0)); };
    bool any = false; for (auto& t : g_ed.tracks) if (!t.env.empty()) any = true;
    if (n > 0 && (g_ed.tIn >= 0 || g_ed.tOut >= 0)) {                // outside the trim: darker
        HBRUSH dk = CreateSolidBrush(RGB(10, 10, 12));
        RECT l{rc.left, 0, xOf(g_ed.tIn < 0 ? 0 : g_ed.tIn), H2}, r{xOf(g_ed.tOut < 0 ? dur : g_ed.tOut), 0, rc.right, H2};
        FillRect(dc, &l, dk); FillRect(dc, &r, dk); DeleteObject(dk);
    }
    if (any) {
        HPEN on = CreatePen(PS_SOLID, 1, RGB(90, 200, 140)), off = CreatePen(PS_SOLID, 1, RGB(70, 74, 82));
        for (int x = std::max(0, x0); x <= std::min((int)rc.right - 1, x1); x++) {
            double ta = (double)(x - x0) / (x1 - x0) * dur, tb = (double)(x + 1 - x0) / (x1 - x0) * dur;
            int ba = (int)(ta * kEnvPerSec), bb = std::max(ba + 1, (int)(tb * kEnvPerSec));
            float kept = 0, all = 0;
            for (auto& t : g_ed.tracks) { const bool m = edMuted(t.num);
                for (int k = ba; k < bb && k < (int)t.env.size(); k++) { all = std::max(all, t.env[(size_t)k]); if (!m) kept = std::max(kept, t.env[(size_t)k]); } }
            auto bar = [&](float v, HPEN pen) { if (v <= 0) return; float d = std::sqrt(v); int h = std::max(1, (int)(d * (mid - 2))); SelectObject(dc, pen); MoveToEx(dc, x, mid - h, nullptr); LineTo(dc, x, mid + h + 1); };
            bar(all, off); bar(kept, on);
        }
        DeleteObject(on); DeleteObject(off);
    }
    SetBkMode(dc, TRANSPARENT); HGDIOBJ of = SelectObject(dc, g_font);
    if (!any) {
        std::wstring t = g_ed.waveLoading ? L"Loading the waveform..." : g_ed.tracks.empty() ? L"No audio in this clip" : L"No waveform: only for FLAC / PCM audio (Clipper's own clips)";
        if (n > 0 || g_ed.waveLoading) { SetTextColor(dc, RGB(150, 150, 160)); DrawTextW(dc, t.c_str(), -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE); }
    }
    if (n > 0) {                                                      // playhead
        int px = x0 + (int)std::lround((double)g_ed.pos / std::max(1, n - 1) * (x1 - x0));
        HPEN ph = CreatePen(PS_SOLID, std::max(1, S(2) / 2), RGB(255, 255, 255)); SelectObject(dc, ph); MoveToEx(dc, px, 0, nullptr); LineTo(dc, px, H2); SelectObject(dc, GetStockObject(BLACK_PEN)); DeleteObject(ph);
    }
    SelectObject(dc, of);
    BitBlt(wdc, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, ob); DeleteObject(bm); DeleteDC(dc); EndPaint(hw, &ps);
    return 0;
}
static void engEdPublish();
static void edRepaint() { InvalidateRect(H(IDE_PANE0), nullptr, FALSE); InvalidateRect(H(IDE_PANE1), nullptr, FALSE); InvalidateRect(H(IDE_WAVE), nullptr, FALSE); engEdPublish(); }
// the keep boxes: one per audio track (name from the clip), ticked = in the export
// the open clip's audio tracks as a check list - every track, however many (it scrolls); ticked = in the export
static bool g_trkFilling = false;                                   // filling the list: its check changes aren't clicks
static int g_trkSel = 0;                                            // the selected row (the Mono box is for it)
// the Mono box shows the selected track's setting (only for tracks it can do: stereo FLAC up to 16-bit, or PCM)
static void edMonoBox() {
    HWND b = H(IDE_TRKMONO); if (!b) return;
    const bool on = g_ed.active && g_trkSel >= 0 && g_trkSel < (int)g_ed.tracks.size();
    bool can = on && g_ed.tracks[(size_t)g_trkSel].decodable;
    bool running = false; { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.id == g_ed.itemId && q.state == Q_RUN) running = true; }
    EnableWindow(b, can && !running);
    SendMessageW(b, BM_SETCHECK, on && edMono(g_ed.tracks[(size_t)g_trkSel].num) ? BST_CHECKED : BST_UNCHECKED, 0);
    SetWindowTextW(b, on ? fmt(L"Track %d in mono (both ears)", g_trkSel + 1).c_str() : L"Mono (both ears)");
}
static bool edApply(bool requeue);
static void edLabels();
static void edToggleMono() {
    if (!g_ed.active || g_trkSel < 0 || g_trkSel >= (int)g_ed.tracks.size()) return;
    const uint64_t n = g_ed.tracks[(size_t)g_trkSel].num; const bool on = SendMessageW(H(IDE_TRKMONO), BM_GETCHECK, 0, 0) == BST_CHECKED;
    const std::vector<uint64_t> before = g_ed.mono;
    g_ed.mono.erase(std::remove(g_ed.mono.begin(), g_ed.mono.end(), n), g_ed.mono.end());
    if (on) g_ed.mono.push_back(n);
    if (!edApply(false)) g_ed.mono = before;
    else g_ed.msg = fmt(L"Track %d %s in the export.", g_trkSel + 1, on ? L"will be mono (the same sound in both ears)" : L"stays as recorded");
    edTrackBoxes(); edLabels();
}
static void edTrackBoxes() {
    HWND lv = H(IDE_TRKLIST); if (!lv) return;
    g_trkFilling = true;
    SendMessageW(lv, WM_SETREDRAW, FALSE, 0); ListView_DeleteAllItems(lv);
    if (g_ed.active)
        for (size_t i = 0; i < g_ed.tracks.size(); i++) {
            const EdTrack& t = g_ed.tracks[i];
            std::wstring txt = fmt(L"%d: ", (int)i + 1) + (t.name.empty() ? L"Track " + std::to_wstring(i + 1) : t.name) + (edMono(t.num) ? L"  (mono)" : L"");
            LVITEMW it{}; it.mask = LVIF_TEXT; it.iItem = (int)i; it.pszText = (LPWSTR)txt.c_str(); ListView_InsertItem(lv, &it);
            ListView_SetCheckState(lv, (int)i, !edMuted(t.num));
        }
    ListView_SetColumnWidth(lv, 0, LVSCW_AUTOSIZE_USEHEADER);
    if (g_ed.active && !g_ed.tracks.empty()) { int sel = std::max(0, std::min((int)g_ed.tracks.size() - 1, g_trkSel)); ListView_SetItemState(lv, sel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED); }
    SendMessageW(lv, WM_SETREDRAW, TRUE, 0); InvalidateRect(lv, nullptr, TRUE);
    g_trkFilling = false;
    edMonoBox();
    SetWindowTextW(H(IDE_TRKLBL), !g_ed.active ? L"Open a clip to pick which of its audio tracks go in the export."
                                : g_ed.tracks.empty() ? (g_ed.waveLoading ? L"Reading the audio tracks..." : L"This clip has no audio.")
                                : L"Set a track to 0% to leave it out of the export.");
}
static std::wstring g_edShownMsg; static bool g_edBusy = false;
static bool edBusyChanged() { if (!g_ed.active) return false; bool b = false; std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.id == g_ed.itemId && (q.state == Q_RUN || (q.state == Q_WAIT && q.now))) b = true; return b != g_edBusy; }
static void edLabels() {
    auto mmss = [](double s2) { int m = (int)(s2 / 60); return fmt(L"%d:%05.2f", m, s2 - m * 60); };
    bool running = false; { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.id == g_ed.itemId && (q.state == Q_RUN || (q.state == Q_WAIT && q.now))) running = true; }
    g_edBusy = running;
    const bool have = g_ed.active && !g_ed.thumbs.empty();
    std::wstring tl;
    if (!g_ed.active) tl = L"No clip open";
    else {
        tl = mmss(edPosT()) + L" / " + mmss(g_ed.dur) + L"     ";
        if (g_ed.tIn < 0 && g_ed.tOut < 0) tl += L"Whole clip";
        else { double a = g_ed.tIn < 0 ? 0 : g_ed.tIn, b = g_ed.tOut < 0 ? g_ed.dur : g_ed.tOut; tl += L"Trim " + mmss(a) + L" - " + mmss(b) + fmt(L"  (%.2f s)", b - a); }
        tl += L"     " + baseName(g_ed.path) + fmt(L"  %d fps", g_ed.fps);
        if (g_ed.loading) tl += g_ed.gopsTotal ? fmt(L"     loading %d%%", g_ed.gopsDone * 100 / g_ed.gopsTotal) : std::wstring(L"     loading...");
        if (running) tl += L"     (being exported - editing is locked)";
    }
    SetWindowTextW(H(IDE_TIME), tl.c_str());
    if (g_ed.active && !g_ed.msg.empty() && g_ed.msg != g_edShownMsg) { g_edShownMsg = g_ed.msg; status(g_ed.msg); }
    SetWindowTextW(H(IDE_PLAY), g_ed.play ? L"Pause (Space)" : L"Play (Space)");
    for (int id : {IDE_IN, IDE_OUT, IDE_CLEAR, IDE_BLUR, IDE_TRIMONLY, IDE_QUEUE, IDE_TRKLIST}) EnableWindow(H(id), have && !running);
    { bool queued = false; std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.id == g_ed.itemId && q.state == Q_WAIT && !q.now) queued = true;
      SetWindowTextW(H(IDE_QUEUE), queued ? L"Remove from queue (A)" : L"Add to queue (A)"); }
    for (int id : {IDE_SLIDER, IDE_PREV, IDE_NEXT, IDE_PLAY, IDE_QUARTER}) EnableWindow(H(id), have);
    EnableWindow(H(IDE_PREVIEW), have && !g_ed.rendering);
    InvalidateRect(H(IDE_WAVE), nullptr, FALSE);
    HWND sl = H(IDE_SLIDER);
    if (have && (g_ed.tIn >= 0 || g_ed.tOut >= 0)) { int a = (int)std::lround((g_ed.tIn < 0 ? 0 : g_ed.tIn) * g_ed.R), b = (int)std::lround((g_ed.tOut < 0 ? g_ed.dur : g_ed.tOut) * g_ed.R);
                                                    SendMessageW(sl, TBM_SETSEL, TRUE, MAKELPARAM(a, std::max(a, b))); }
    else SendMessageW(sl, TBM_CLEARSEL, TRUE, 0);
}
static void edSetPos(int p, bool fromSlider) {
    if (g_ed.thumbs.empty()) return;
    g_ed.pos = std::max(0, std::min((int)g_ed.thumbs.size() - 1, p)); g_ed.focusT = edPosT();
    if (!fromSlider) SendMessageW(H(IDE_SLIDER), TBM_SETPOS, TRUE, g_ed.pos);
    edLabels(); edRepaint();
}
static double g_edSpeed = 1;                                          // the app's playback speed (op speed)
static double edRate() { return g_ed.quarter ? 0.25 : g_edSpeed; }
static void edStop() { if (g_ed.play) { g_ed.play = 0; KillTimer(g_wnd, 8); edLabels(); edRepaint(); } }
static bool g_pvSolo = false;                                         // the app's config window previews (op pvsolo): only pane 1 is played / published
static void edPlay() {                                               // the preview if it covers the slider, else the clip itself
    if (g_ed.play) { edStop(); return; }
    if (g_ed.thumbs.empty()) return;
    int k = edPvIndexAt(edPosT());
    if (g_pvSolo && k < 0 && g_ed.pv && !g_ed.pv->blurred.empty()) {    // the config window's preview: Space plays it, never the clip behind
        edSetPos((int)std::lround(g_ed.pv->t0 * g_ed.R), false); k = 0;
    }
    g_ed.play = k >= 0 ? 2 : 1; g_ed.pvFrame = std::max(0, k);
    g_ed.playStartMs = (int64_t)GetTickCount64(); g_ed.playStartAt = g_ed.play == 2 ? g_ed.pvFrame : g_ed.pos;
    if (g_ed.play == 1 && g_ed.pos >= (int)g_ed.thumbs.size() - 1) { g_ed.playStartAt = 0; edSetPos(0, false); }
    SetTimer(g_wnd, 8, 8, nullptr); edLabels();
}
static void edTick() {                                               // playback: frame from the elapsed time (steady speed, whatever the timer does)
    if (!g_ed.play) return;
    double el = ((int64_t)GetTickCount64() - g_ed.playStartMs) / 1000.0 * edRate();
    if (g_ed.play == 2) {
        int n = (int)g_ed.pv->blurred.size(); int f = ((int)std::floor(g_ed.playStartAt + el * g_ed.pv->outFps)) % std::max(1, n);
        if (f != g_ed.pvFrame) { g_ed.pvFrame = f; double t = g_ed.pv->t0 + f / g_ed.pv->outFps; g_ed.pos = std::max(0, std::min((int)g_ed.thumbs.size() - 1, (int)std::lround(t * g_ed.R)));
                                 SendMessageW(H(IDE_SLIDER), TBM_SETPOS, TRUE, g_ed.pos); edRepaint(); }
    } else {
        int p = (int)std::floor(g_ed.playStartAt + el * g_ed.R);
        if (p >= (int)g_ed.thumbs.size()) { edSetPos((int)g_ed.thumbs.size() - 1, false); edStop(); return; }
        if (p != g_ed.pos) { g_ed.pos = p; g_ed.focusT = edPosT() + 1.0; SendMessageW(H(IDE_SLIDER), TBM_SETPOS, TRUE, p); edRepaint(); static int64_t lastL = 0; int64_t now = (int64_t)GetTickCount64(); if (now - lastL > 100) { lastL = now; edLabels(); } }
    }
}
// the trim onto the clip in the list (a finished clip goes back to waiting, to be blended trimmed)
static bool edApply(bool requeue) {
    bool running = false, requeued = false;
    {   std::lock_guard<std::mutex> l(g_qMtx);
        for (auto& q : g_queue) if (q.id == g_ed.itemId) {
            if (q.state == Q_RUN) { running = true; break; }
            q.tIn = g_ed.tIn; q.tOut = g_ed.tOut; q.mute = g_ed.mute; q.mono = g_ed.mono; q.levels=g_ed.levels;
            if (requeue && q.state != Q_WAIT) { q.state = Q_WAIT; q.prog = 0; q.note.clear(); requeued = true; }
        }
    }
    if (running) { g_ed.msg = L"This clip is being blended right now - wait for it, or press Cancel, to change it."; edLabels(); return false; }
    refreshQueue();
    if (requeued) g_ed.msg = L"The clip is waiting in the list again with this trim.";
    edLabels(); return true;
}
static void edCloseThreads() {
    g_ed.cancelScan = true; g_ed.cancelPrev = true; g_ed.cancelWave = true;
    if (g_ed.scanTh.joinable()) g_ed.scanTh.join();
    if (g_ed.prevTh.joinable()) g_ed.prevTh.join();
    if (g_ed.waveTh.joinable()) g_ed.waveTh.join();
    { MSG m; while (PeekMessageW(&m, g_wnd, WM_ED_WAVE, WM_ED_WAVE, PM_REMOVE)) delete (EdWave*)m.lParam; }
    MSG m; while (PeekMessageW(&m, g_wnd, WM_ED_THUMBS, WM_ED_PREVIEW, PM_REMOVE)) { if (m.message == WM_ED_THUMBS) delete (EdThumbs*)m.lParam; else if (m.message == WM_ED_PREVIEW) delete (EdPrev*)m.lParam; }
}
static void libRelease();
static void libScan();
static void edTrackBoxes();
// the page under the header: 0 clips (the list, the editor, blur and export settings), 1 the clip library, 2 recording settings
static void unpark();
static void setPage(int p) {
    if (g_page == 1 && p != 1) libRelease();
    g_page = p;
    for (HWND h : g_clipCtls) ShowWindow(h, p == 0 ? SW_SHOW : SW_HIDE);
    for (HWND h : g_libCtls) ShowWindow(h, p == 1 ? SW_SHOW : SW_HIDE);
    for (HWND h : g_recCtls) ShowWindow(h, p == 2 ? SW_SHOW : SW_HIDE);
    const int tabs[3] = {IDC_TAB_CLIPS, IDC_TAB_LIB, IDC_TAB_REC};
    for (int i = 0; i < 3; i++) SendMessageW(H(tabs[i]), BM_SETCHECK, i == p ? BST_CHECKED : BST_UNCHECKED, 0);
    if (p == 1) { g_parkLib = false; libScan(); }
    if (p == 0 && g_parkItem && !g_ed.active) unpark();
    SetFocus(p == 0 ? H(IDC_QUEUE) : p == 1 ? H(IDL_LIST) : H(IDC_MON));
    RedrawWindow(g_wnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);   // no leftovers of the last page
}
static void edLabels();
static void edRepaint();
// unloads the open clip (the list entry stays): frees the pictures, preview and waveform
static void closeEditor(bool keepSel = false) {
    if (!g_ed.active) return;
    edStop(); edCloseThreads();
    g_ed.thumbs.clear(); g_ed.thumbs.shrink_to_fit(); g_ed.pv.reset(); g_ed.rendering = false; g_ed.loading = false;
    g_ed.tracks.clear(); g_ed.tracks.shrink_to_fit(); g_ed.waveLoading = false; g_ed.px.clear(); g_ed.px.shrink_to_fit();
    g_ed.active = false; g_ed.itemId = 0; g_openItemId = 0;
    if (!keepSel) SendMessageW(H(IDC_QUEUE), LB_SETSEL, FALSE, -1);
    SendMessageW(H(IDE_SLIDER), TBM_SETRANGEMAX, TRUE, 0); SendMessageW(H(IDE_SLIDER), TBM_SETPOS, TRUE, 0);
    edTrackBoxes(); edLabels(); edRepaint();
}
static void openEditor(int itemId) {
    QItem it; bool found = false;
    { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.id == itemId) { it = q; found = true; } }
    if (!found) { status(L"Select a clip in the list first."); return; }
    if (g_ed.active) { edStop(); edCloseThreads(); }
    if (g_page != 0) setPage(0);
    g_ed.active = true; g_ed.itemId = itemId; g_openItemId = itemId; g_ed.path = it.path; g_ed.fps = it.fps; g_ed.tIn = it.tIn; g_ed.tOut = it.tOut; g_ed.gen++;
    g_ed.thumbs.clear(); g_ed.nLoaded = 0; g_ed.gopsDone = g_ed.gopsTotal = 0; g_ed.loading = true; g_ed.pos = 0; g_ed.dur = 0;
    g_ed.pv.reset(); g_ed.rendering = false; g_ed.play = 0; g_ed.focusT = it.tIn > 0 ? it.tIn : 0.0;
    g_ed.cancelScan = false; g_ed.cancelPrev = false; g_ed.cancelWave = false;
    g_ed.tracks.clear(); g_ed.mute = it.mute; g_ed.mono = it.mono; g_ed.levels=it.levels; g_ed.waveLoading = true;
    g_ed.msg = L"Opened " + baseName(it.path) + L".  Keys: Left/Right step (Shift 1 s, Ctrl 10 s), Home/End, Space play, I start, O end, P preview blur.";
    SendMessageW(H(IDE_SLIDER), TBM_SETRANGEMIN, FALSE, 0); SendMessageW(H(IDE_SLIDER), TBM_SETRANGEMAX, TRUE, 0); SendMessageW(H(IDE_SLIDER), TBM_SETPOS, TRUE, 0);
    { std::lock_guard<std::mutex> l(g_qMtx); for (size_t i = 0; i < g_queue.size(); i++) if (g_queue[i].id == itemId) {
        HWND lb = H(IDC_QUEUE);                              // already among the highlighted (Ctrl / Shift click): keep the others
        if (SendMessageW(lb, LB_GETSEL, i, 0) <= 0) { PostMessageW(lb, LB_SETSEL, FALSE, -1); PostMessageW(lb, LB_SETSEL, TRUE, (LPARAM)i); }
        PostMessageW(lb, LB_SETCARETINDEX, i, FALSE); } }
    g_edShownMsg.clear(); edTrackBoxes(); edLabels(); edRepaint();
    const int gen = g_ed.gen; const std::wstring path = it.path;
    g_ed.waveTh = std::thread([gen, path] {                          // audio tracks and their waveforms (only while the editor is open)
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        auto post = [](EdWave* r) { if (!PostMessageW(g_wnd, WM_ED_WAVE, 0, (LPARAM)r)) delete r; };
        MkvReader rd; if (!rd.open(path.c_str())) { EdWave* r = new EdWave(); r->gen = gen; r->end = true; post(r); return; }
        int64_t t0 = INT64_MAX; uint64_t vnum = 0; for (auto& t : rd.tracks) if (t.type == 1) { vnum = t.num; break; }
        for (auto& b : rd.blocks) if (b.track == vnum) t0 = std::min(t0, b.t);
        if (t0 == INT64_MAX) t0 = 0;
        std::vector<const MkvTrackInfo*> at;
        { EdWave* r = new EdWave(); r->gen = gen; r->list = true;
          for (auto& t : rd.tracks) if (t.type == 2) {
              EdTrack e; e.num = t.num; e.decodable = MonoBlock{}.init(t,false,100);
              int n = MultiByteToWideChar(CP_UTF8, 0, t.name.c_str(), (int)t.name.size(), nullptr, 0); e.name.resize((size_t)n);
              if (n) MultiByteToWideChar(CP_UTF8, 0, t.name.c_str(), (int)t.name.size(), &e.name[0], n);
              r->tracks.push_back(e); at.push_back(&t); }
          post(r); }
        for (size_t i = 0; i < at.size() && !g_ed.cancelWave; i++) {
            if (!audioDecodable(*at[i])) continue;
            EdWave* r = new EdWave(); r->gen = gen; r->index = (int)i;
            if (trackEnvelope(rd, *at[i], t0, kEnvPerSec, r->env, &g_ed.cancelWave)) post(r); else delete r;
        }
        EdWave* r = new EdWave(); r->gen = gen; r->end = true; post(r);
    });
    g_ed.scanTh = std::thread([gen, path] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        ClipScanner sc; sc.cancel = &g_ed.cancelScan;
        auto post = [](EdThumbs* r) { if (!PostMessageW(g_wnd, WM_ED_THUMBS, 0, (LPARAM)r)) delete r; };
        if (!sc.open(path)) { EdThumbs* r = new EdThumbs(); r->gen = gen; r->end = true; r->err = sc.err; post(r); return; }
        // Reserve at most 96 MiB of timeline pixels, including the scanner's extra slots.
        // The app shows full-size pictures of its own: nobody sees the small ones, and making them decoded the whole clip every
        // time one was opened (up to 96 MB of them). There the timeline just has a place for every frame.
        if (g_engine) {
            EdThumbs* r = new EdThumbs(); r->gen = gen; r->dur = sc.dur; r->fps = (int)std::lround(sc.fps); r->end = true;
            r->R = std::min(std::max(1.0, sc.fps), std::max(0.5, 200000.0 / std::max(0.1, sc.dur))); post(r); return;
        }
        const double R = std::min({30.0, std::max(1.0, sc.fps), std::max(0.5, 1000.0 / std::max(0.1, sc.dur))});
        const double slots=std::ceil(sc.dur*R)+2;
        int thumbWidth=std::min(416,sc.W)&~1;
        for(;thumbWidth>=16;thumbWidth-=2) {
            const auto height=std::llround((double)sc.H*thumbWidth/sc.W)&~1LL;
            if(height>=16 && slots*thumbWidth*height*1.5 <= (96u<<20))break;
        }
        if(thumbWidth<16){
            EdThumbs* r=new EdThumbs();r->gen=gen;r->end=true;
            r->err=L"Clip dimensions or length exceed the timeline memory limit.";post(r);return;
        }
        { EdThumbs* r = new EdThumbs(); r->gen = gen; r->dur = sc.dur; r->R = R; r->fps = (int)std::lround(sc.fps); post(r); }   // size first: the slider is usable right away
        bool ok = sc.scanFocused(R, thumbWidth, [] { return g_ed.focusT.load(); }, [&](std::vector<std::pair<int, SmallFrame>>&& pics, int done, int total) {
            EdThumbs* r = new EdThumbs(); r->gen = gen; r->pics = std::move(pics); r->done = done; r->total = total; post(r); });
        EdThumbs* r = new EdThumbs(); r->gen = gen; r->end = true; if (!ok && sc.err != L"cancelled") r->err = sc.err; post(r);
    });
}
static void edOnThumbs(EdThumbs* r) {
    if (!g_ed.active || r->gen != g_ed.gen) { delete r; return; }
    if (r->R > 0) {                                                  // the clip's size: slots for its pictures
        g_ed.R = r->R; g_ed.dur = r->dur; g_ed.fps = r->fps ? r->fps : g_ed.fps;
        int n = std::max(1, (int)std::ceil(g_ed.dur * g_ed.R - 1e-9));   // slot i: the picture at i / R s
        g_ed.thumbs.assign((size_t)n, SmallFrame());
        HWND sl = H(IDE_SLIDER); SendMessageW(sl, TBM_SETRANGEMIN, FALSE, 0); SendMessageW(sl, TBM_SETRANGEMAX, TRUE, n - 1);
        SendMessageW(sl, TBM_SETPAGESIZE, 0, (LPARAM)std::max(1, (int)std::lround(g_ed.R))); SendMessageW(sl, TBM_SETLINESIZE, 0, 1);
        edSetPos((int)std::lround(std::max(0.0, g_ed.tIn) * g_ed.R), false);
    }
    for (auto& pp : r->pics) if (pp.first >= 0 && pp.first < (int)g_ed.thumbs.size()) { g_ed.thumbs[(size_t)pp.first] = std::move(pp.second); g_ed.nLoaded++; }
    if (r->total) { g_ed.gopsDone = r->done; g_ed.gopsTotal = r->total; }
    if (r->end) { g_ed.loading = false; if (!r->err.empty()) g_ed.msg = L"Couldn't load the clip: " + r->err; }
    edLabels(); if (!r->pics.empty() || r->end) edRepaint();
    delete r;
}
static bool g_pvAlone = false; static double g_pvA = -1, g_pvB = -1;                          // the last preview's range (Export preview blurs exactly this)
static void edPreview(double len = 2.5, bool solo = false) {
    if (g_ed.thumbs.empty() || g_ed.rendering) return;
    if (g_ed.prevTh.joinable()) g_ed.prevTh.join();
    edStop();
    g_ed.pv.reset();
    len = std::max(0.5, std::min(30.0, len));
    double c = edPosT(), a = std::max(0.0, c - len / 2), b = std::min(g_ed.dur, a + len); a = std::max(0.0, b - len);
    g_pvA = a; g_pvB = b; g_pvAlone = solo;
    syncOpts(); BlendOpts o; { std::lock_guard<std::mutex> l(g_qMtx); o = g_opts; } if (solo) o.chain.clear();
    g_ed.rendering = true; g_ed.prevPct = 0; g_ed.cancelPrev = false; edLabels(); edRepaint();
    const int gen = g_ed.gen; const std::wstring path = g_ed.path;
    g_ed.prevTh = std::thread([o, a, b, gen, path] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        EdPrev* r = new EdPrev(); r->gen = gen; r->pv.reset(new PreviewSink()); r->pv->maxW = 640;
        BlendCfg c; std::wstring err;
        if (makeBlendCfg(o, true, c, err)) {
            c.tIn = a; c.tOut = b; c.preview = r->pv.get(); int last = -1;
            auto pr = [&](double p, double sp) { int pct = (int)(p * 100); if (sp < 0) pct /= 4; if (pct != last) { last = pct; PostMessageW(g_wnd, WM_ED_PROGRESS, 1, pct); } };
            if (!previewClip(path, c, g_ed.cancelPrev, pr, err)) r->err = err;
        } else r->err = err;
        if (!PostMessageW(g_wnd, WM_ED_PREVIEW, 0, (LPARAM)r)) delete r;
    });
}
static void edOnPreview(EdPrev* r) {
    if (!g_ed.active || r->gen != g_ed.gen) { delete r; return; }
    g_ed.rendering = false;
    if (!r->err.empty()) g_ed.msg = r->err == L"cancelled" ? L"Preview cancelled." : L"Preview failed: " + r->err;
    else {
        g_ed.pv = std::move(r->pv); g_ed.msg = L"Preview: " + std::wstring(g_ed.pv->info.begin(), g_ed.pv->info.end());
        edSetPos((int)std::lround(g_ed.pv->t0 * g_ed.R), false); edPlay();
    }
    edLabels(); edRepaint(); delete r;
}
static void edOnWave(EdWave* r) {
    if (!g_ed.active || r->gen != g_ed.gen) { delete r; return; }
    if (r->list) { g_ed.tracks = std::move(r->tracks); edTrackBoxes(); }
    if (r->index >= 0 && r->index < (int)g_ed.tracks.size()) g_ed.tracks[(size_t)r->index].env = std::move(r->env);
    if (r->end) { g_ed.waveLoading = false; edTrackBoxes(); }
    InvalidateRect(H(IDE_WAVE), nullptr, FALSE); delete r;
}
static void edToggleTrack(int i, bool keep) {
    if (i < 0 || i >= (int)g_ed.tracks.size()) return;
    const uint64_t n = g_ed.tracks[(size_t)i].num;
    if (keep == !edMuted(n)) return;
    const std::vector<uint64_t> before = g_ed.mute;
    g_ed.mute.erase(std::remove(g_ed.mute.begin(), g_ed.mute.end(), n), g_ed.mute.end());
    if (!keep) g_ed.mute.push_back(n);
    if (!edApply(false)) { g_ed.mute = before; edTrackBoxes(); return; }   // being blended: undo the click
    int kept = 0; for (auto& t : g_ed.tracks) kept += !edMuted(t.num);
    g_ed.msg = fmt(L"Track %d %s: the export has %d of %d audio track%s.", i + 1, keep ? L"kept" : L"muted", kept, (int)g_ed.tracks.size(), g_ed.tracks.size() == 1 ? L"" : L"s");
    edLabels();
}
// "Blur & export" / "Trim only": queue this clip with the trim, kept tracks and size, and start
static void edExport(bool blur, bool solo = false) {
    if (g_ed.thumbs.empty()) return;
    const int preset = std::max(0, std::min(kNumSizePresets - 1, g_set.outPreset));
    const bool del = g_set.deleteOriginals, copy = g_set.copyDone;
    const bool trimmed = g_ed.tIn > 0 || g_ed.tOut > 0;
    const bool hasScene=GetFileAttributesW(scene48(g_ed.path).c_str())!=INVALID_FILE_ATTRIBUTES;
    if (!hasScene && !blur && !trimmed && g_ed.mute.empty() && g_ed.mono.empty() && g_ed.levels.empty() && preset == 0 && !g_set.export4k && !g_set.ftypeOn) { g_ed.msg = L"Nothing to do: mark a start / end, adjust track volume, pick a Discord size, 4K or a file type first."; edLabels(); return; }
    {   std::lock_guard<std::mutex> l(g_qMtx);
        for (auto& qi : g_queue) if (qi.id == g_ed.itemId) {
            if (qi.state == Q_RUN || (qi.state == Q_WAIT && qi.now)) return;   // (one press, one job)
            qi.tIn = g_ed.tIn; qi.tOut = g_ed.tOut; qi.mute = g_ed.mute; qi.mono = g_ed.mono; qi.levels=g_ed.levels; qi.blur = blur; qi.preset = preset; qi.delAfter = del; qi.copyAfter = copy; qi.solo = solo;
            qi.state = Q_WAIT; qi.now = true; qi.prog = 0; qi.note.clear();
        }
    }
    syncOpts();
    startWorker(false); refreshQueue();
    std::wstring m = blur ? L"Blurring" : (hasScene || preset || g_set.export4k || g_set.ftypeOn ? L"Exporting" : L"Trimming (no re-encode, takes a moment)");
    m += trimmed ? L" this part" : L" the clip";
    if (preset) m += L" for " + (preset == kCustomPreset ? presetTag(preset) : std::wstring(kSizePresets[preset].name));
    if (g_set.export4k) m += L" in 4K";
    if (g_set.ftypeOn) m += L" as " + std::wstring(kFileTypes[std::max(0, std::min(kNumFileTypes - 1, g_set.ftype))].name);
    m += L" - its card shows how far it is";
    if (del) m += L"; the original goes to the Recycle Bin once the result is checked";
    if (copy) m += L"; it's copied to the clipboard when done";
    g_ed.msg = m + L"."; edLabels();
}
// Export preview: the last preview's range, blurred and exported like Blur & export (the clip's own trim is put back after)
static void edExportPreview() {
    if (!g_ed.active || g_pvB <= g_pvA) { g_ed.msg = L"Preview a part first, then export it."; edLabels(); return; }
    const double i0 = g_ed.tIn, o0 = g_ed.tOut;
    g_ed.tIn = g_pvA; g_ed.tOut = g_pvB;
    edExport(true, g_pvAlone);
    g_ed.tIn = i0; g_ed.tOut = o0; edLabels();
}
// "Add to queue" (A): the open clip goes into the queue with its trim and tracks, and the next clip that isn't queued yet opens -
// go through your clips one by one, then press Blend queue. On a queued clip: takes it back out.
static void edQueue() {
    if (!g_ed.active) return;
    int state = -1; std::wstring name = baseName(g_ed.path);
    {   std::lock_guard<std::mutex> l(g_qMtx);
        for (auto& qi : g_queue) if (qi.id == g_ed.itemId) {
            if (qi.state == Q_RUN) return;
            qi.tIn = g_ed.tIn; qi.tOut = g_ed.tOut; qi.mute = g_ed.mute; qi.mono = g_ed.mono; qi.levels=g_ed.levels;
            if (qi.state == Q_WAIT && !qi.now) qi.state = Q_IDLE;                                  // take it out
            else { qi.state = Q_WAIT; qi.now = false; qi.solo = false; qi.blur = true; qi.preset = -1; qi.delAfter = false; qi.copyAfter = false; qi.prog = 0; qi.note.clear(); }
            state = qi.state;
        }
    }
    if (state < 0) return;
    refreshQueue();
    if (state == Q_IDLE) { g_ed.msg = name + L" taken out of the queue (its trim stays)."; edLabels(); return; }
    int queued = 0, next = 0; bool after = false;
    {   std::lock_guard<std::mutex> l(g_qMtx);
        for (auto& qi : g_queue) { queued += qi.state == Q_WAIT && !qi.now; if (qi.id == g_ed.itemId) after = true; else if (after && !next && qi.state == Q_IDLE) next = qi.id; }
        if (!next) for (auto& qi : g_queue) if (qi.state == Q_IDLE && qi.id != g_ed.itemId) { next = qi.id; break; }
    }
    const std::wstring part = g_ed.tIn > 0 || g_ed.tOut > 0 ? fmt(L" (%.2f - %.2f s)", g_ed.tIn < 0 ? 0 : g_ed.tIn, g_ed.tOut < 0 ? g_ed.dur : g_ed.tOut) : std::wstring(L" (whole clip)");
    std::wstring m = L"Queued " + name + part + fmt(L" - %d in the queue.", queued);
    if (next) { openEditor(next); m += L" Opened the next clip: " + baseName(g_ed.path) + L". Press Blur queue when you're done."; }
    else m += L" That was the last one - press Blur queue to blur them all.";
    g_ed.msg = m; g_edShownMsg.clear(); edLabels();
}
// the "To DaVinci" shortcut: a key message only reaches this thread when a Clipper window has the keyboard focus, and it's also
// checked that Clipper is the foreground window - no global hotkey, no keyboard hook, nothing seen while a game or Resolve is in front
static void libCommand(int id);
static bool resolveKey(const MSG& m) {
    const WORD k = g_set.resolveKey;
    if (!LOBYTE(k) || (m.message != WM_KEYDOWN && m.message != WM_SYSKEYDOWN) || m.wParam != LOBYTE(k) || (m.lParam & (1 << 30))) return false;
    if (GetForegroundWindow() != g_wnd) return false;
    { wchar_t cls[32] = {}; HWND f = GetFocus(); if (f) GetClassNameW(f, cls, 32);
      if (!_wcsicmp(cls, HOTKEY_CLASSW)) return false;                                  // setting a shortcut
      if ((!_wcsicmp(cls, L"Edit") || !_wcsicmp(cls, L"ComboBox")) && !(HIBYTE(k) & (HOTKEYF_CONTROL | HOTKEYF_ALT))) return false; }   // typing
    BYTE mods = 0;
    if (GetKeyState(VK_SHIFT) < 0) mods |= HOTKEYF_SHIFT;
    if (GetKeyState(VK_CONTROL) < 0) mods |= HOTKEYF_CONTROL;
    if (GetKeyState(VK_MENU) < 0) mods |= HOTKEYF_ALT;
    if ((mods & (HOTKEYF_SHIFT | HOTKEYF_CONTROL | HOTKEYF_ALT)) != (HIBYTE(k) & (HOTKEYF_SHIFT | HOTKEYF_CONTROL | HOTKEYF_ALT))) return false;
    if (g_page == 1) libCommand(IDL_RESOLVE);
    else { if (g_page != 0) setPage(0); SendMessageW(g_wnd, WM_COMMAND, MAKEWPARAM(IDC_RESOLVE, BN_CLICKED), (LPARAM)H(IDC_RESOLVE)); }
    return true;
}
// keys while the editor is open (before the dialog navigation sees them); true: handled
static bool edKey(const MSG& m) {
    if (!g_ed.active || g_page != 0 || m.message != WM_KEYDOWN) return false;
    if (GetForegroundWindow() != g_wnd) return false;
    { wchar_t cls[32] = {}; HWND f = GetFocus(); if (f) GetClassNameW(f, cls, 32);           // typing in a box / picking in a list: not for the editor
      if (!_wcsicmp(cls, L"Edit") || !_wcsicmp(cls, L"ComboBox") || !_wcsicmp(cls, HOTKEY_CLASSW) || (f && f == H(IDE_TRKLIST) && (m.wParam == VK_SPACE || m.wParam == VK_UP || m.wParam == VK_DOWN))) return false; }
    bool shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
    int step = shift ? (int)std::lround(g_ed.R) : (ctrl ? (int)std::lround(g_ed.R * 10) : 1);
    switch (m.wParam) {
    case VK_LEFT: edStop(); edSetPos(g_ed.pos - step, false); return true;
    case VK_RIGHT: edStop(); edSetPos(g_ed.pos + step, false); return true;
    case VK_HOME: edStop(); edSetPos(0, false); return true;
    case VK_END: edStop(); edSetPos((int)g_ed.thumbs.size() - 1, false); return true;
    case VK_SPACE: edPlay(); return true;
    case 'I': case VK_OEM_4: SendMessageW(g_wnd, WM_COMMAND, IDE_IN, 0); return true;    // I or [
    case 'O': case VK_OEM_6: SendMessageW(g_wnd, WM_COMMAND, IDE_OUT, 0); return true;   // O or ]
    case 'P': edPreview(); return true;
    case 'Q': edQueue(); return true;
    }
    return false;
}
// returns true if it handled the command
static bool edCommand(int id) {
    switch (id) {
    case IDE_PREV: edStop(); edSetPos(g_ed.pos - 1, false); return true;
    case IDE_NEXT: edStop(); edSetPos(g_ed.pos + 1, false); return true;
    case IDE_PLAY: edPlay(); return true;
    case IDE_IN: { if (g_ed.thumbs.empty()) return true; double p = edPosT(); g_ed.tIn = p <= 0.0001 ? -1 : p;
                   if (g_ed.tOut >= 0 && g_ed.tOut <= p + 0.05) g_ed.tOut = -1; edApply(false); g_ed.msg = fmt(L"Start set at %.2f s.", p); edLabels(); return true; }
    case IDE_OUT: { if (g_ed.thumbs.empty()) return true; double p = edPosT() + 1.0 / g_ed.R, a = g_ed.tIn < 0 ? 0 : g_ed.tIn;
                    if (p <= a + 0.05) { g_ed.msg = L"The end has to be after the start."; edLabels(); return true; }
                    g_ed.tOut = p >= g_ed.dur - 0.0001 ? -1 : p; edApply(false); g_ed.msg = fmt(L"End set at %.2f s.", p); edLabels(); return true; }
    case IDE_CLEAR: g_ed.tIn = g_ed.tOut = -1; edApply(false); g_ed.msg = L"Trim cleared: the whole clip is blended."; edLabels(); return true;
    case IDE_PREVIEW: edPreview(); return true;
    case IDE_QUARTER: g_ed.quarter = SendMessageW(H(IDE_QUARTER), BM_GETCHECK, 0, 0) == BST_CHECKED;
                      if (g_ed.play) { int mode = g_ed.play; edStop(); (void)mode; edPlay(); } return true;
    case IDE_BLUR: edExport(true); return true;
    case IDE_TRIMONLY: edExport(false); return true;
    case IDE_QUEUE: edQueue(); return true;
    case IDE_TRKMONO: edToggleMono(); return true;
    case IDE_COPY: g_set.copyDone = SendMessageW(H(IDE_COPY), BM_GETCHECK, 0, 0) == BST_CHECKED; saveSettings(g_set); syncOpts();
        status(g_set.copyDone ? L"Each finished export is put on the clipboard: switch to Discord (or a chat or folder) and press Ctrl+V." : L"Finished exports aren't copied to the clipboard."); return true;
    case IDE_K4: g_set.export4k = SendMessageW(H(IDE_K4), BM_GETCHECK, 0, 0) == BST_CHECKED; saveSettings(g_set); syncOpts();
        status(g_set.export4k ? L"Exports are scaled up to 4K (3840x2160, the framing unchanged) at about the clip's own bitrate - looks the same, but YouTube gives 4K uploads its better encode and a much higher bitrate." : L"Exports keep the clip's size."); return true;
    case IDE_FTON: g_set.ftypeOn = SendMessageW(H(IDE_FTON), BM_GETCHECK, 0, 0) == BST_CHECKED; saveSettings(g_set); syncOpts(); EnableWindow(H(IDE_FTYPE), g_set.ftypeOn);
        status(g_set.ftypeOn ? L"Exports are saved as " + std::wstring(kFileTypes[std::max(0, std::min(kNumFileTypes - 1, g_set.ftype))].name) + L" (a Discord size keeps its size limit)." : L"Exports use the usual file type: .mkv, or .mp4 for a Discord size."); return true;
    case IDE_FTYPE: { int i = (int)SendMessageW(H(IDE_FTYPE), CB_GETCURSEL, 0, 0);
        if (i >= 0 && i < kNumFileTypes && i != g_set.ftype) { g_set.ftype = i; saveSettings(g_set); syncOpts(); if (g_set.ftypeOn) status(L"Exports are saved as " + std::wstring(kFileTypes[i].name) + L"."); }
        return true; }
    }
    return false;
}

// ---------------------------------------------------------------- clip library
// Every clip in the save folder (and the watch folder), newest first, with a picture of each. Thumbnails are decoded on the
// GPU's video decoder (one keyframe per clip) only while this view is open; everything is freed when it closes.
#define WM_LIB_THUMB (WM_APP + 13)   // lParam: LibThumb*
#define WM_LIB_FOUND (WM_APP + 15)   // the folders have been looked through (libFound)
static const int kLibMax = 400;      // the newest this many clips get a picture
struct LibItem { std::wstring path; uint64_t size = 0; FILETIME mt{}; double dur = -1, fps = 0; int img = 0; };
struct LibThumb { int gen = 0; int index = -1; SmallFrame f; double dur = 0, fps = 0; bool ok = false; };
struct LibState {
    bool active = false; int gen = 0; std::vector<LibItem> all; HIMAGELIST il = nullptr; int tw = 160, th = 90;
    std::thread worker; std::atomic<bool> cancel{false}; std::vector<uint32_t> px;
};
static LibState g_lib;
static std::wstring libLabel(const LibItem& it) {
    std::wstring n = baseName(it.path); size_t dot = n.find_last_of(L'.'); if (dot != std::wstring::npos) n = n.substr(0, dot);
    std::wstring d;
    if (it.dur >= 0) { int m = (int)(it.dur / 60); d = fmt(L"%d:%02d", m, (int)(it.dur - m * 60)); if (it.fps > 0) d += fmt(L", %d fps", (int)std::lround(it.fps)); d += L", "; }
    d += it.size >= 1000000000ull ? fmt(L"%.1f GB", it.size / 1e9) : fmt(L"%.0f MB", std::max(0.1, it.size / 1e6));
    return n + L"  (" + d + L")";
}
static std::atomic<int> g_libRun{0};                               // the thumbnail worker that may still run (older ones stop by themselves)
static void libStopThread() {
    // never waits: leaving the library (or spam-clicking through the pages) must not stall on a thumbnail being decoded - the old
    // worker sees it's no longer current and stops after that one picture, and its pictures are dropped (gen check)
    g_libRun++; g_lib.cancel = true; if (g_lib.worker.joinable()) g_lib.worker.detach();
    MSG m; while (PeekMessageW(&m, g_wnd, WM_LIB_THUMB, WM_LIB_THUMB, PM_REMOVE)) delete (LibThumb*)m.lParam;
}
static std::wstring g_libFolder;
 static void libFill() {                                              // the list view from g_lib.all and the search text
    HWND lv = H(IDL_LIST);
    wchar_t q[256]; GetWindowTextW(H(IDL_SEARCH), q, 256); std::wstring ql = q; for (auto& c : ql) c = (wchar_t)towlower(c);
    SendMessageW(lv, WM_SETREDRAW, FALSE, 0); ListView_DeleteAllItems(lv);
    int n = 0;
    for (size_t i = 0; i < g_lib.all.size(); i++) {
        if (!g_libFolder.empty()) {
            const auto& p=g_lib.all[i].path;
            auto dir=normDir(p.substr(0,p.find_last_of(L"\\/")));
            if(_wcsicmp(dir.c_str(),g_libFolder.c_str()))continue;
        }
        std::wstring nm = baseName(g_lib.all[i].path); for (auto& c : nm) c = (wchar_t)towlower(c);
        if (!ql.empty() && nm.find(ql) == std::wstring::npos) continue;
        std::wstring lbl = libLabel(g_lib.all[i]);
        LVITEMW it{}; it.mask = LVIF_TEXT | LVIF_IMAGE | LVIF_PARAM; it.iItem = n++; it.pszText = (LPWSTR)lbl.c_str(); it.iImage = g_lib.all[i].img; it.lParam = (LPARAM)i;
        ListView_InsertItem(lv, &it);
    }
    SendMessageW(lv, WM_SETREDRAW, TRUE, 0); InvalidateRect(lv, nullptr, TRUE);
    SetWindowTextW(H(IDL_INFO), (fmt(L"%d clip%s", n, n == 1 ? L"" : L"s") + (ql.empty() ? L"" : L" matching") + L".  Double-click to open in the editor (trim, mute tracks, Discord export). Ctrl+C copies, Delete recycles.").c_str());
}
// a name with Clipper's date in it: 2026-11-20_00-47-45
static bool clipperNamed(const wchar_t* s) {
    static const wchar_t* pat = L"0000-00-00_00-00-00";
    const size_t n = wcslen(s);
    for (size_t i = 0; i + 19 <= n; i++) {
        size_t j = 0;
        for (; j < 19; j++) if (pat[j] == L'0' ? !(s[i + j] >= L'0' && s[i + j] <= L'9') : s[i + j] != pat[j]) break;
        if (j == 19) return true;
    }
    return false;
}
static std::vector<int> g_requested;
static std::map<int,bool> g_delivered;
static void libRequest(std::vector<int> indices);
// the folders' clips, newest first
static std::vector<LibItem> libFind(std::vector<std::wstring> dirs, size_t roots) {
    std::vector<LibItem> all; std::map<std::wstring,bool> scanned;
    // the save folder's own subfolders too: clips saved for a game that has no profile (any more) still show. Only files
    // named by Clipper count there - it may hold anything.
    const size_t listed = dirs.size();
    for (size_t k = 0; k < roots; k++) {
        WIN32_FIND_DATAW fd; HANDLE fh = FindFirstFileExW((dirs[k] + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchLimitToDirectories, nullptr, 0);
        if (fh == INVALID_HANDLE_VALUE) continue;
        int n = 0; const std::wstring root = dirs[k];
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (fd.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) || fd.cFileName[0] == L'.') continue;
            dirs.push_back(root + L"\\" + fd.cFileName);
        } while (++n < 400 && FindNextFileW(fh, &fd));
        FindClose(fh);
    }
    for (size_t k = 0; k < dirs.size(); k++) {
        const std::wstring& d = dirs[k];
        auto key=normDir(d);
        for(auto& c:key)c=(wchar_t)towlower(c);
        if(key.empty() || !scanned.emplace(key,true).second)continue;
        WIN32_FIND_DATAW fd; HANDLE fh = FindFirstFileW((d + L"\\*").c_str(), &fd); if (fh == INVALID_HANDLE_VALUE) continue;
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !isVideoExt(fd.cFileName) || !wcsncmp(fd.cFileName,L".clipper-",9)) continue;
            if (k >= listed && !clipperNamed(fd.cFileName)) continue;
            LibItem it; it.path = d + L"\\" + fd.cFileName; it.size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow; it.mt = fd.ftLastWriteTime; all.push_back(it);
        } while (FindNextFileW(fh, &fd));
        FindClose(fh);
    }
    std::sort(all.begin(), all.end(), [](const LibItem& a, const LibItem& b) { return CompareFileTime(&a.mt, &b.mt) > 0; });
    return all;
}
// Looked for on a thread of its own: a folder on a network drive that's away takes up to a minute to say so. As a rule it's done at once and
// shown at once (a quarter of a second is waited for it); what takes longer is shown when it's there, the list before it stays until then.
struct LibLook { std::vector<LibItem> all; bool done = false; std::mutex m; std::condition_variable cv; };
static std::shared_ptr<LibLook> g_libLook;
static void libFound();
static void libScan() {
    g_lib.active = true;
    std::vector<std::wstring> dirs{g_set.dir};
    if (!g_set.watchDir.empty() && _wcsicmp(normDir(g_set.watchDir).c_str(), normDir(g_set.dir).c_str()) != 0) dirs.push_back(g_set.watchDir);
    const size_t roots = dirs.size();
    dirs.insert(dirs.end(),g_profileDirs.begin(),g_profileDirs.end());
    if(!g_profileDir.empty()) dirs.push_back(g_profileDir);
    if(!g_blurDir.empty()) dirs.push_back(g_blurDir);
    auto look = g_libLook = std::make_shared<LibLook>();
    try {
        std::thread([look, dirs, roots] {
            std::vector<LibItem> v; try { v = libFind(dirs, roots); } catch (const std::exception&) {}
            { std::lock_guard<std::mutex> l(look->m); look->all = std::move(v); look->done = true; } look->cv.notify_all(); PostMessageW(g_wnd, WM_LIB_FOUND, 0, 0);
        }).detach();
    } catch (const std::exception&) { look->all = libFind(dirs, roots); look->done = true; }
    { std::unique_lock<std::mutex> l(look->m); look->cv.wait_for(l, std::chrono::milliseconds(250), [&] { return look->done; }); }
    libFound();
}
static void libFound() {                                             // -> g_lib.all, and the thumbnails are started
    auto look = g_libLook; if (!look || !g_lib.active) return; { std::lock_guard<std::mutex> l(look->m); if (!look->done) return; }
    g_libLook.reset(); g_requested.clear(); g_delivered.clear(); libStopThread(); g_lib.gen++;
    {   // a clip that was here before keeps its length and fps (its picture stays too: the window has it and says so)
        auto key = [](const LibItem& i) { return std::make_tuple(i.size, i.mt.dwHighDateTime, i.mt.dwLowDateTime); };
        std::map<std::tuple<uint64_t, DWORD, DWORD>, std::pair<double, double>> known;
        for (auto& i : g_lib.all) if (i.dur >= 0) known[key(i)] = {i.dur, i.fps};
        for (auto& i : look->all) { auto k = known.find(key(i)); if (k != known.end()) { i.dur = k->second.first; i.fps = k->second.second; } }
    }
    g_lib.all = std::move(look->all);
    if (g_lib.il) {
        ListView_SetImageList(H(IDL_LIST), nullptr, LVSIL_NORMAL);
        ImageList_Destroy(g_lib.il); g_lib.il = nullptr;
    }
    g_lib.tw = S(160); g_lib.th = S(90);
    g_lib.il = ImageList_Create(g_lib.tw, g_lib.th, ILC_COLOR24, 16, 16);
    {   HDC sdc = GetDC(g_wnd); HDC dc = CreateCompatibleDC(sdc); HBITMAP bm = CreateCompatibleBitmap(sdc, g_lib.tw, g_lib.th); HGDIOBJ ob = SelectObject(dc, bm);
        RECT r{0, 0, g_lib.tw, g_lib.th}; HBRUSH b = CreateSolidBrush(RGB(30, 32, 36)); FillRect(dc, &r, b); DeleteObject(b);
        SelectObject(dc, ob); ImageList_Add(g_lib.il, bm, nullptr); DeleteObject(bm); DeleteDC(dc); ReleaseDC(g_wnd, sdc); }   // 0: still loading
    ListView_SetImageList(H(IDL_LIST), g_lib.il, LVSIL_NORMAL);
    ListView_SetIconSpacing(H(IDL_LIST), g_lib.tw + S(24), g_lib.th + S(44));
    libFill();
    if(g_engine) return;
    std::vector<int> all;
    for(int i=0;i<(int)g_lib.all.size() && i<kLibMax;i++) all.push_back(i);
    libRequest(std::move(all));
}
// Replace outstanding viewport demand, never accumulating work on fast scroll.
static void libRequest(std::vector<int> indices) {
    if(indices==g_requested) return;
    g_requested=indices;
    libStopThread();
    if(indices.empty()){g_delivered.clear();return;}
    std::vector<std::pair<int,std::wstring>> paths;
    for(int i:indices) if(!g_delivered.count(i)) paths.emplace_back(i,g_lib.all[i].path);
    for(auto it=g_delivered.begin();it!=g_delivered.end();) {
        if(std::find(indices.begin(),indices.end(),it->first)==indices.end()) it=g_delivered.erase(it);
        else ++it;
    }
    if(paths.empty())return;
    int gen=g_lib.gen, tw=g_engine?std::min(g_lib.tw,320):g_lib.tw,run=++g_libRun;
    g_lib.worker=std::thread([paths=std::move(paths),gen,tw,run] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        static std::mutex decode;
        std::unique_lock<std::mutex> lock(decode);
        if(g_libRun.load()!=run)return;
        FrameGrabber g;
        for(auto& p:paths){
            if(g_libRun.load()!=run)break;
            auto r=new LibThumb(); r->gen=gen; r->index=p.first;
            r->ok=g.grab(p.second,0.33,tw,r->f,r->dur,r->fps);
            if(g_libRun.load()!=run || !PostMessageW(g_wnd,WM_LIB_THUMB,0,(LPARAM)r)) delete r;
        }
    });
}
static void engLibThumb(int index, const SmallFrame& f, double dur);
// The pictures of the clips in the list (Clips and Home show them): one frame of each, asked for by number and sent under minus that number.
// A newer request ends the one before it
static std::atomic<int> g_shotRun{0};
static void clipShots(std::vector<std::pair<int, std::wstring>> want) {
    const int run = ++g_shotRun; if (want.empty()) return;
    try {
        std::thread([want = std::move(want), run] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            static std::mutex decode; std::lock_guard<std::mutex> l(decode);
            FrameGrabber g;
            for (auto& w : want) {
                if (g_shotRun.load() != run) return;
                SmallFrame f; double dur = 0, fps = 0;
                if (g.grab(w.second, 0.33, 320, f, dur, fps) && g_shotRun.load() == run) engLibThumb(-w.first, f, dur);
            }
        }).detach();
    } catch (const std::exception&) {}
}
static void libOnThumb(LibThumb* r) {
    if (!g_lib.active || r->gen != g_lib.gen || r->index < 0 || r->index >= (int)g_lib.all.size()) { delete r; return; }
    LibItem& it = g_lib.all[(size_t)r->index];
    if (r->ok) {
        engLibThumb(r->index, r->f, r->dur);
        it.dur = r->dur; it.fps = r->fps;
        if(g_engine){g_delivered[r->index]=true; delete r;return;}
        HDC sdc = GetDC(g_wnd); HDC dc = CreateCompatibleDC(sdc); HBITMAP bm = CreateCompatibleBitmap(sdc, g_lib.tw, g_lib.th); HGDIOBJ ob = SelectObject(dc, bm);
        RECT rc{0, 0, g_lib.tw, g_lib.th}; FillRect(dc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH)); drawSmall(dc, rc, r->f, g_lib.px);
        SelectObject(dc, ob); int k = ImageList_Add(g_lib.il, bm, nullptr); DeleteObject(bm); DeleteDC(dc); ReleaseDC(g_wnd, sdc);
        if (k > 0) it.img = k;
    }
    HWND lv = H(IDL_LIST); LVFINDINFOW fi{}; fi.flags = LVFI_PARAM; fi.lParam = (LPARAM)r->index;
    int row = ListView_FindItem(lv, -1, &fi);
    if (row >= 0) { std::wstring lbl = libLabel(it); LVITEMW li{}; li.mask = LVIF_TEXT | LVIF_IMAGE; li.iItem = row; li.pszText = (LPWSTR)lbl.c_str(); li.iImage = it.img; ListView_SetItem(lv, &li); }
    delete r;
}
static std::vector<std::wstring> libSelected() {
    std::vector<std::wstring> out; HWND lv = H(IDL_LIST);
    for (int i = ListView_GetNextItem(lv, -1, LVNI_SELECTED); i >= 0; i = ListView_GetNextItem(lv, i, LVNI_SELECTED)) {
        LVITEMW li{}; li.mask = LVIF_PARAM; li.iItem = i; if (ListView_GetItem(lv, &li) && li.lParam >= 0 && li.lParam < (LPARAM)g_lib.all.size()) out.push_back(g_lib.all[(size_t)li.lParam].path);
    }
    return out;
}
// leaving the library (or parking while you game): stop the pictures and free everything
static void libRelease() {
    libStopThread(); g_libLook.reset(); g_lib.active = false; g_lib.gen++;
    ListView_DeleteAllItems(H(IDL_LIST)); ListView_SetImageList(H(IDL_LIST), nullptr, LVSIL_NORMAL);
    if (g_lib.il) { ImageList_Destroy(g_lib.il); g_lib.il = nullptr; }
    g_lib.all.clear(); g_lib.all.shrink_to_fit(); g_lib.px.clear(); g_lib.px.shrink_to_fit();
}
static void libCommand(int id) {
    std::vector<std::wstring> sel = libSelected();
    auto need = [&]() { if (sel.empty()) { status(L"Select a clip first."); return false; } return true; };
    switch (id) {
    case IDL_REFRESH: libScan(); break;
    case IDL_CLEARWAVS: {                                            // every "Audio tracks" folder Clipper knows about -> Recycle Bin
        std::vector<std::wstring> dirs{normDir(g_set.dir)}; if (!g_set.watchDir.empty()) dirs.push_back(normDir(g_set.watchDir));
        auto dirOf = [](const std::wstring& p) { size_t sl = p.find_last_of(L"\\/"); return sl == std::wstring::npos ? std::wstring() : normDir(p.substr(0, sl)); };
        { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) { dirs.push_back(dirOf(q.path)); if (!q.out.empty()) dirs.push_back(dirOf(q.out)); } }
        std::vector<std::wstring> files, subs; uint64_t bytes = 0;
        for (auto& d : dirs) {
            if (d.empty()) continue;
            const std::wstring sub = d + L"\\Audio tracks";
            bool seen = false; for (auto& x : subs) if (!_wcsicmp(x.c_str(), sub.c_str())) seen = true; if (seen) continue;
            subs.push_back(sub);
            WIN32_FIND_DATAW fd; HANDLE fh = FindFirstFileW((sub + L"\\*.wav").c_str(), &fd); if (fh == INVALID_HANDLE_VALUE) continue;
            do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) { files.push_back(sub + L"\\" + fd.cFileName); bytes += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow; } } while (FindNextFileW(fh, &fd));
            FindClose(fh);
        }
        // the To DaVinci ones in %TEMP%\Clipper\Audio tracks (deleted for good: they're temp files)
        const std::wstring troot = wavTempRoot(); int tn = 0; uint64_t tb = 0; std::vector<std::wstring> tdirs;
        { std::function<void(const std::wstring&)> scan = [&](const std::wstring& d) { WIN32_FIND_DATAW fd; HANDLE fh = FindFirstFileW((d + L"\\*").c_str(), &fd); if (fh == INVALID_HANDLE_VALUE) return;
              do { std::wstring n = fd.cFileName; if (n == L"." || n == L"..") continue;
                   if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (d == troot) tdirs.push_back(d + L"\\" + n); scan(d + L"\\" + n); }
                   else { tn++; tb += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow; } } while (FindNextFileW(fh, &fd));
              FindClose(fh); };
          scan(troot); }
        if (files.empty() && !tn) { status(L"No track WAVs to clear."); break; }
        std::wstring q = tn ? fmt(L"Delete the %d WAV file%s (%.1f MB) To DaVinci made in %%TEMP%%\\Clipper?", tn, tn == 1 ? L"" : L"s", tb / 1048576.0) : std::wstring();
        if (!files.empty()) q += (q.empty() ? L"" : L"\n\nAlso m") + std::wstring(q.empty() ? L"M" : L"") + fmt(L"ove %d older WAV file%s (%.1f MB) from \"Audio tracks\" folders next to clips to the Recycle Bin?", (int)files.size(), files.size() == 1 ? L"" : L"s", bytes / 1048576.0);
        q += L"\n\nYour clips aren't touched. To DaVinci makes the WAVs again when needed (a Resolve project that uses them will show them as offline until you send the clip again).";
        requestConfirmation(q,L"Clear WAVs",[tdirs,troot,files,subs,tn]{
        for (auto& d : tdirs) deleteTree(d);
        int tleft = 0; { std::function<void(const std::wstring&)> cnt = [&](const std::wstring& d) { WIN32_FIND_DATAW fd; HANDLE fh = FindFirstFileW((d + L"\\*").c_str(), &fd); if (fh == INVALID_HANDLE_VALUE) return;
              do { std::wstring n = fd.cFileName; if (n == L"." || n == L"..") continue; if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) cnt(d + L"\\" + n); else tleft++; } while (FindNextFileW(fh, &fd)); FindClose(fh); };
          cnt(troot); }
        if (files.empty()) { status(!tleft ? fmt(L"Deleted %d WAV file%s.", tn, tn == 1 ? L"" : L"s") : fmt(L"Deleted %d of %d WAVs (%d are open in DaVinci Resolve - close that project and press it again).", tn - tleft, tn, tleft)); return; }
        std::wstring from; for (auto& f2 : files) { from += f2; from.push_back(0); } from.push_back(0);
        SHFILEOPSTRUCTW op{}; op.hwnd = g_wnd; op.wFunc = FO_DELETE; op.pFrom = from.c_str(); op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOF_SILENT;
        const bool ok = SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
        for (auto& x : subs) RemoveDirectoryW(x.c_str());              // only goes if it's empty now
        int left = 0; for (auto& f2 : files) if (GetFileAttributesW(f2.c_str()) != INVALID_FILE_ATTRIBUTES) left++;
        status((tn ? fmt(L"Deleted %d of %d temp WAVs. ", tn - tleft, tn) : std::wstring())
               + (ok && !left ? fmt(L"Moved %d older WAV file%s to the Recycle Bin.", (int)files.size(), files.size() == 1 ? L"" : L"s")
                              : fmt(L"Moved %d of %d older WAVs to the Recycle Bin.", (int)files.size() - left, (int)files.size()))
               + (left || tleft ? L" Some are open in DaVinci Resolve - close that project and press it again." : L""));
        }); break;
    }
    case IDL_OPEN: if (need()) { if (g_clipOnly) openInPlayer(sel[0]); else addPaths({sel[0]}, false, false, true); } break;   // (Clipping only: no editor - it plays)   // into the clip list and the editor (the Clips page)
    case IDL_ADD: if (need()) addPaths(sel, false, false); break;
    case IDL_COPY: if (need()) status(copyFilesToClipboard(g_wnd, sel) ? fmt(L"Copied %d file%s to the clipboard - paste into Discord, a chat or a folder (Ctrl+V).", (int)sel.size(), sel.size() == 1 ? L"" : L"s") : std::wstring(L"Couldn't copy to the clipboard.")); break;
    case IDL_SHOW: if (need()) showInFolderAsync({sel[0]}); break;
    case IDL_RESOLVE: if (need()) { std::stable_sort(sel.begin(), sel.end(), [](const std::wstring& a, const std::wstring& b) { return clipTimeOf(a) < clipTimeOf(b); });   // in clipping order
        status(L"Preparing for DaVinci Resolve..."); sendToResolve(sel); } break;
    case IDL_WAVS: if (need()) { status(L"Writing track WAVs..."); trackWavsAsync(sel, true, true); } break;   // remade (fixes ones from before the click fix)
    case IDL_DELETE: {
        if (!need()) break;
        bool busy = false; { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.state == Q_RUN) for (auto& p : sel) if (!_wcsicmp(p.c_str(), q.path.c_str())) busy = true; }
        if (busy) { status(L"One of these clips is being blended right now - cancel that first."); break; }
        std::wstring q = sel.size() == 1 ? L"Move " + baseName(sel[0]) + L" to the Recycle Bin?" : fmt(L"Move these %d clips to the Recycle Bin?", (int)sel.size());
        requestConfirmation(q,L"Recycle",[sel]{if(!filesIdle(sel)){status(L"A selected clip is now busy.");return;}
        int n = 0; for (auto& p : sel) n += recycleFile(p);
        status(fmt(L"Moved %d clip%s to the Recycle Bin.", n, n == 1 ? L"" : L"s")); libScan(); }); break;
    }
    case IDL_DELNOW: {                                                 // the library's right-click menu: delete for good (asks first)
        if (!need()) break;
        bool busy = false; { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.state == Q_RUN) for (auto& p : sel) if (!_wcsicmp(p.c_str(), q.path.c_str())) busy = true; }
        if (busy) { status(L"One of these clips is being blended right now - cancel that first."); break; }
        std::wstring q = sel.size() == 1 ? L"Delete " + baseName(sel[0]) + L" permanently? It won't go to the Recycle Bin and can't be undone." : fmt(L"Delete these %d clips permanently? They won't go to the Recycle Bin and it can't be undone.", (int)sel.size());
        requestConfirmation(q,L"Delete permanently",[sel]{if(!filesIdle(sel)){status(L"A selected clip is now busy.");return;}
        int n = 0; for (auto& p : sel) { SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL); n += DeleteFileW(p.c_str()) ? 1 : 0; }
        status(fmt(L"Deleted %d clip%s permanently.", n, n == 1 ? L"" : L"s")); libScan(); }); break;
    }
    }
}

// While you play, nothing of the editor or library stays in memory: two minutes after Clipper loses the focus (or when it's
// minimized) the open clip's pictures, preview and waveform and the library's thumbnails are freed; they come back when you return.
static void park() {
    if (g_ed.rendering) { SetTimer(g_wnd, 9, 120000, nullptr); return; }   // a preview is rendering: let it finish
    if (g_ed.active) { g_parkItem = g_ed.itemId; closeEditor(true); }   // (it stays picked in the list: the buttons under it came and went with every trip to a game)
    if (g_lib.active) { libRelease(); g_parkLib = true; }
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}
static void unpark() {
    if (g_parkItem && !g_ed.active && g_page == 0) {
        int id = g_parkItem; g_parkItem = 0; bool there = false;
        { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.id == id) there = true; }
        if (there) openEditor(id);
    }
    if (g_parkLib && g_page == 1) { g_parkLib = false; libScan(); }
}

#include "editor43.h"
#include "session.h"
#include "engine_ipc.h"
static void savedScene48(const std::wstring& path,int64_t first,int64_t last) {
    if(g_engine) engWrite("{\"savedScene\":"+jS(path)+",\"first\":"+std::to_string(first)+",\"last\":"+std::to_string(last)+"}");
}
static void engWriteOvReady48(bool ok) { if (g_engine) engWrite(std::string("{\"ovReady\":") + (ok ? "true" : "false") + "}"); }
static bool burnOverlays48(const std::wstring& file, int64_t first, int64_t last) {
    if (!g_engine || g_appGone) return false;
    const std::wstring tok = uniqueSaveId();
    { std::lock_guard<std::mutex> l(g_burnM); g_burnRes[tok] = 0; }
    engWrite("{\"savedScene\":" + jS(file) + ",\"first\":" + std::to_string(first) + ",\"last\":" + std::to_string(last) + ",\"burn\":" + jS(tok) + "}");
    std::unique_lock<std::mutex> l(g_burnM);
    g_burnCv.wait_for(l, std::chrono::minutes(30), [&] { return g_burnRes[tok] != 0 || g_appGone; });
    const int r = g_burnRes[tok]; g_burnRes.erase(tok);
    return r == 1;
}
static void captureSignal(int kind){
    if(g_engine)engWrite("{\"captureEvent\":"+std::to_string(kind)+"}");
}
static void requestConfirmation(const std::wstring& text,const wchar_t* action,std::function<void()> accept){
    if(!g_engine)return;
    // A lost reply must not lock every later Library action. A retry
    // supersedes the old selection and receives a new, single-use token.
    static unsigned long long serial=0;
    confirmToken=g_engToken+L"-"+std::to_wstring(++serial);
    pendingAction=std::move(accept);
    engWrite("{\"confirm\":"+jS(confirmToken)+",\"message\":"+jS(text)+",\"action\":"+jS(action)+"}");
}
static void completedExport(const std::wstring& path) {
    if (g_engine) engWrite("{\"completedExport\":" + jS(path) + "}");
}
static LRESULT CALLBACK WndProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_HWINFO: updateHwInfo(); return 0;
    case WM_RESOLVEFIX: { std::unique_ptr<std::wstring> w((std::wstring*)lp); resolveFixRequest(*w); return 0; }
    case WM_HOTKEY: if (wp>=100 && wp-100<g_extraKeys.size()) saveClip(g_extraKeys[wp-100].second); else if (wp == 1) saveClip(); else if (wp == 2) recToggle(); return 0;
    case WM_ENGINE_CMD: { std::string* c = (std::string*)lp; engCommand(*c); delete c; return 0; }
    case WM_ED_SHARP: engOnSharp((EdSharp*)lp); return 0;
    case WM_WINDOWPOSCHANGING:                                         // engine mode: never shown (another Clipper start asked: the app comes forward)
        if (g_engine) { WINDOWPOS* p = (WINDOWPOS*)lp; if (p->flags & SWP_SHOWWINDOW) { p->flags &= ~SWP_SHOWWINDOW; engWrite("{\"front\":1}"); } }
        break;
    case WM_WINDOWPOSCHANGED:                                          // engine mode: if anything ever made the hidden window visible or
        if (g_engine && IsWindowVisible(hw)) ShowWindow(hw, SW_HIDE);  // minimized it (its "Clipper" title bar left on the desktop): hidden again
        break;
    case WM_TIMER:
        if(wp==63){
            if(!g_recPending || recOn() || !g_set.clipping){clearRequest();return 0;}
            ULONGLONG now=GetTickCount64();
            // a recording that was running waits as long as it takes (the PC locked, a full-screen prompt, a driver update); one just
            // asked for waits a minute
            if(now-g_requestAt>=(g_resuming?4u*3600000u:60000u)){
                clearRequest();updateClipButton();captureSignal(6);
                status(L"Recording stopped. Capture did not come back. "+g_rec.diag());
            }else if(recordReady(now) && (!g_resuming || (g_rec.stored>1 && now-g_requestAt>=300))) recStart();
            return 0;
        }
        if (wp == 62) {
            if(!recOn() && !g_recPending){KillTimer(hw,62); applyCaptureProfile();}
            return 0;
        }
        if (wp == 64) { applyPage(); return 0; }
        if (wp == 61) { engTick(); return 0; }                        // engine mode: state to the app
        if (wp == 8) { edTick(); return 0; }                          // editor playback
        if (wp == 10) {
            if (recOn() && (g_rs.ioErr || g_lowSpace)) {               // the drive is full or failed: finished there, carried on on another one
                g_recAvoid = g_rs.dir;
                recStop(g_rs.ioErr ? L"storage error" : L"low storage, preserving space for finalization");
                if (!roomyDir(2ull << 30, g_recAvoid).empty()) { recStart(); if (recOn()) status(L"That drive is full or stopped responding - the recording carries on in " + g_rs.dir); }
            }
            updateClipButton(); return 0; }              // the recording's clock in the header
        if (wp == 9) { KillTimer(hw, 9); park(); return 0; }         // 2 minutes in another app
        if (wp == 3) { KillTimer(hw, 3); startRecorder(true); return 0; }
        if (wp == 65) { KillTimer(hw, 65); if (g_clipWant && !g_rescues.empty()) saveClip(g_pendingSeconds); g_redo = false; g_redoBase.clear(); return 0; }   // the clip that was being saved when the engine went down
        if (wp == 11) { recWatch(); return 0; }   // retry after a GPU/display problem
        if (wp == 4) {
            if (IsWindowVisible(hw) && !IsIconic(hw)) {
                refreshTracks();
                std::wstring t = L"Clipper";
                int lf = g_rec.liveFps;
                if (g_rec.run && lf >= 0) {
                    t += fmt(L"   -   screen delivering %d new fps (recording %d)", lf, g_rec.s.fps);
                    if (lf < g_rec.s.fps * 3 / 4 && lf >= 50 && lf <= 62 && g_rec.refreshHz > 70) t += L"   <- Windows is pacing the desktop at 60 Hz";
                    { const int lp = g_rec.dgLoop.load(); if (lp > 0 && lp < g_rec.s.fps * 9 / 10) t += fmt(L"   <- Clipper's capture only ran %d times/s (it was held up)", lp); }
                    { const int mg = g_rec.mergedPerS.load(); if (mg > 0) t += fmt(L"   (%d/s more updates came too close together to keep apart)", mg); }
                }
                wchar_t cur[256]; GetWindowTextW(hw, cur, 256);
                if (t != cur) SetWindowTextW(hw, t.c_str());
            }
            return 0;
        }
        if (wp == 1) KillTimer(hw, 1);
        if (wp == 2 && g_recoverLater && !g_saving && !recOn()) recoverRecordings();
        SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1); // hand unused pages back to Windows
        return 0;
    case WM_QUERYENDSESSION:                                           // Windows is shutting down or signing out: the recording is finished now
        if (recOn()) recStop(L"Windows is shutting down");
        return TRUE;
    case WM_ENDSESSION:                                                // (what isn't done in the time Windows gives is finished at the next start)
        if (wp) for (int i = 0; i < 45 && g_saving > 0; i++) Sleep(100);
        return 0;
    case WM_POWERBROADCAST:
        if (wp == PBT_APMSUSPEND && recOn()) { awaitCapture(true); recStop(L"the PC is going to sleep"); }   // (else it went on as one frozen picture for as long as the PC slept)
        else if ((wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) && g_set.clipping && GetTickCount64() - g_lastRestartT > 5000) {
            g_restarts++; g_lastRestart = L"the PC woke up"; g_lastRestartT = GetTickCount64();
            if (g_recPending && g_resuming) g_requestAt = GetTickCount64();
            g_forceRestart = true; startRecorder(true);
        }
        return TRUE;
    case WM_RESTART: {
        std::wstring* p = (std::wstring*)lp;
        if(wp!=g_rec.generation || !g_rec.run){delete p;return 0;}
        status(*p);
        g_restarts++; g_lastRestart = *p; g_lastRestartT = GetTickCount64(); delete p;
        g_forceRestart = true; startRecorder(true);
        return 0;
    }
    case WM_RECYCLE: return recycleNow(*(const std::wstring*)lp) ? 1 : 0;
    case WM_STATUS: { std::wstring* p = (std::wstring*)lp; status(*p); delete p; return 0; }
    case WM_BLENDDONE: {
        std::wstring* p = (std::wstring*)lp; status(*p); delete p;
        g_blendRunning = false; if (g_blendThread.joinable()) g_blendThread.join();
        setGpuPriority(true);
        refreshQueue(); SetTimer(hw, 1, 2000, nullptr);   // trim memory afterwards
        if (wp == 0 && g_qAddedWhileRunning && workToDo(g_runAll)) startWorker(g_runAll);   // added just as the worker finished
        else {
            g_runAll = false;
            auto batch=std::move(batch487);
            batch487.clear();
            if(sequenceQueue487 && !wp && !g_blendCancel && batch.size()>1) startSequence487(std::move(batch));
        }
        return 0;
    }
    case WM_QREFRESH: refreshQueue(); return 0;
    case WM_WATCHADD: { std::wstring* p = (std::wstring*)lp; addPaths({*p}, true, true); delete p; return 0; }
    case WM_COPYFILE: { std::wstring* p = (std::wstring*)lp;
        status(copyFileToClipboard(hw, *p) ? L"Copied to the clipboard: " + baseName(*p) + L" - paste it into Discord, a chat or a folder (Ctrl+V)." : L"Couldn't copy " + baseName(*p) + L" to the clipboard.");
        delete p; return 0; }
    case WM_COPYDATA: {                                               // files from "Frame blend with Clipper" (another Clipper started by Explorer)
        const COPYDATASTRUCT* cd = (const COPYDATASTRUCT*)lp;
        if (!cd || cd->dwData != 0xC11B || !cd->lpData || cd->cbData < sizeof(wchar_t)) return FALSE;
        std::wstring all((const wchar_t*)cd->lpData, cd->cbData / sizeof(wchar_t)); std::vector<std::wstring> paths; std::wstring cur;
        for (wchar_t ch : all) { if (ch == L'\n' || ch == 0) { if (!cur.empty()) paths.push_back(cur); cur.clear(); } else cur += ch; }
        if (!cur.empty()) paths.push_back(cur);
        if (IsIconic(hw)) ShowWindow(hw, SW_RESTORE);
        addPaths(paths, true, false);
        return TRUE;
    }
    case WM_CLIPDONE: {
        ClipDone* p = (ClipDone*)lp;
        status(p->msg);
        if (!p->path.empty() && !p->segment && !p->pre && !(p->recording && (recOn() || g_recPending))) captureSignal(p->recording?3:(p->extended?4:1));
        // 1.48: a clip or recording that couldn't be saved says so on screen too (it was only in the status line)
        else if (p->path.empty() && !p->segment && p->msg.rfind(L"Already", 0) != 0) captureSignal(p->recording ? 6 : 5);
        if (!g_clipOnly && !p->path.empty()) { queueAdd(p->path, p->fps, false); refreshQueue(); }   // every saved clip shows in the Clips list (trim, export, blur, To DaVinci)
        SetTimer(hw, 1, 2000, nullptr);
        delete p; return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) >= IDE_PANE0 && LOWORD(wp) < IDE_LAST && edCommand(LOWORD(wp))) return 0;   // the clip editor
        if (LOWORD(wp) >= IDL_TITLE && LOWORD(wp) <= IDL_DELNOW) {                                    // the clip library
            if (LOWORD(wp) == IDL_SEARCH) { if (HIWORD(wp) == EN_CHANGE && g_lib.active) libFill(); return 0; }
            libCommand(LOWORD(wp)); return 0;
        }
        if (g_lib.active && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) { if (LOWORD(wp) == IDCANCEL) setPage(0); else if (GetFocus() == H(IDL_LIST)) libCommand(IDL_OPEN); return 0; }   // Enter / Esc
        switch (LOWORD(wp)) {
        case IDC_APPLY: applyAndStart(); break;
        case IDC_CLIP: saveClip(); break;
        case IDC_CLIPONOFF: toggleClipping(); break;
        case IDC_RECORD: recToggle(); break;
        case IDC_BLEND: startBlend(); break;
        case IDC_BLENDKEEP:                                            // "Keep progress": the clip being blurred ends where it is and is saved
            if (g_blendRunning && !g_blendCancel) { g_blendStopEarly = true; status(L"Stopping here and keeping what's done - the file is finished in a moment..."); }
            break;
        case IDC_BLURCFG: openBlurConfig(); break;
        case IDC_CFGSEL:
            if (HIWORD(wp) == CBN_SELCHANGE) {
                g_set.blurCfg = std::min(3, std::max(1, (int)SendMessageW(H(IDC_CFGSEL), CB_GETCURSEL, 0, 0) + 1));
                saveSettings(g_set); syncOpts(); status(describeBlurConfig(g_set.blurCfg));
            }
            break;
        case IDC_NOWDATE: g_set.nowDate = SendMessageW(H(IDC_NOWDATE), BM_GETCHECK, 0, 0) == BST_CHECKED; saveSettings(g_set); break;
        case IDC_DELORIG: g_set.deleteOriginals = SendMessageW(H(IDC_DELORIG), BM_GETCHECK, 0, 0) == BST_CHECKED; saveSettings(g_set); syncOpts();
            status(g_set.deleteOriginals ? L"Delete original after export: on. Once an export is checked (opens, full length, kept audio), its original is moved to the Recycle Bin, so you can always restore it." : L"Delete original after export: off. Originals are kept.");
            break;
        case IDC_HQ:
        case IDC_AUTO:
        case IDC_AUTOCFG:
            g_set.fpsMode = SendMessageW(H(IDC_HQ), BM_GETCHECK, 0, 0) == BST_CHECKED;
            g_set.autoBlur = SendMessageW(H(IDC_AUTO), BM_GETCHECK, 0, 0) == BST_CHECKED;
            g_set.autoConfig = SendMessageW(H(IDC_AUTOCFG), BM_GETCHECK, 0, 0) == BST_CHECKED; saveSettings(g_set); syncOpts();
            if (LOWORD(wp) == IDC_AUTOCFG) status(g_set.autoConfig ? L"Auto config on: each clip is analyzed first (frame rate, size, how fast things move, repeated frames, UI), and the blur amount, interpolated fps and deduplication are set from that, plus Dynamic config (each output frame gets just the blur its motion needs - never a gap). Output fps, weighting, HUD and encoder stay as your Blur config says. The settings used are shown when it's done. Output: \"... (auto config).mkv\"."
                                                           : L"Auto config off: blur amount and interpolated fps from your Blur config.");
            else if (LOWORD(wp) == IDC_AUTO) status(g_set.autoBlur ? L"Smart Blur on: best quality, everything automatic - per-pixel motion, camera turns from the picture and the recorded mouse, no blocks in fast moments, motion-based frame timing, sharp HUD. Slower. Output: \"... (Smart Blur).mkv\"."
                                                       : L"Smart Blur off: normal blending speed.");
            else status(g_set.fpsMode ? L"FPS game on: first-person camera turns are modelled (the edges move faster than the middle), at every frame rate, using the recorded mouse too."
                                      : L"FPS game off: camera model only for 60 fps-ish clips.");
            break;
        case IDC_SBQUAL:
            if (HIWORD(wp) == CBN_SELCHANGE) {
                const int q = (int)SendMessageW(H(IDC_SBQUAL), CB_GETCURSEL, 0, 0); if (q < 0 || q > 2 || q == g_set.smartQuality) break;
                g_set.smartQuality = q; saveSettings(g_set); syncOpts();
                status(q == 0 ? L"Smart Blur Quality: Fast - the quickest, smooth and a little softer." : q == 1 ? L"Smart Blur Quality: Middle - halfway between Fast and Perfect." : L"Smart Blur Quality: Perfect - the sharpest and cleanest blur.");
            }
            break;
        case IDC_CHAIN:
            g_set.chainOn = SendMessageW(H(IDC_CHAIN), BM_GETCHECK, 0, 0) == BST_CHECKED; saveSettings(g_set); syncOpts();
            status(g_set.chainOn ? L"Config chain on: each config blurs what the one before made, and the last one's settings make the file." : L"Config chain off: one config.");
            break;
        case IDC_CHAINLIST:
            if (HIWORD(wp) == EN_KILLFOCUS) {
                wchar_t b[16]; GetWindowTextW(H(IDC_CHAINLIST), b, 16); const std::wstring v = chainOf(b); if (v != b) SetWindowTextW(H(IDC_CHAINLIST), v.c_str());
                if (v != g_set.chain) { g_set.chain = v; saveSettings(g_set); syncOpts(); }
            }
            break;
        case IDC_TURBO:
            g_set.turbo = SendMessageW(H(IDC_TURBO), BM_GETCHECK, 0, 0) == BST_CHECKED; saveSettings(g_set); syncOpts();
            status(g_set.turbo ? L"Turbo on: blurs use as much of the PC as they safely can. The quality stays the same." : L"Turbo off.");
            break;
        case IDC_AV1:
            g_set.av1 = SendMessageW(H(IDC_AV1), BM_GETCHECK, 0, 0) == BST_CHECKED; saveSettings(g_set); syncOpts();
            status(g_set.av1 ? L"AV1 output on: blended clips are encoded as AV1 (smaller files at the same quality) on NVIDIA RTX 40-series and newer GPUs. Other GPUs use HEVC, and the summary says so."
                             : L"AV1 output off: blended clips are HEVC (plays everywhere).");
            break;
        case IDC_NOBLOCKS:
            if (HIWORD(wp) == CBN_SELCHANGE) { const int i = (int)SendMessageW(H(IDC_NOBLOCKS), CB_GETCURSEL, 0, 0); g_set.noBlocks = i == 0 ? 1 : i == 1 ? 2 : 0; saveSettings(g_set); syncOpts(); }
            break;
        case IDC_CAMAUTO:
            if (HIWORD(wp) == CBN_SELCHANGE) { const int i = (int)SendMessageW(H(IDC_CAMAUTO), CB_GETCURSEL, 0, 0); g_set.camMode = i == 0 ? 0 : i == 1 ? 2 : 1; saveSettings(g_set); syncOpts(); }
            break;
        case IDC_DRAGLOCK: case IDC_EVENTIME: case IDC_HUDSHARP: case IDC_LINLIGHT:
            g_set.dragLock = SendMessageW(H(IDC_DRAGLOCK), BM_GETCHECK, 0, 0) == BST_CHECKED;
            g_set.evenTiming = SendMessageW(H(IDC_EVENTIME), BM_GETCHECK, 0, 0) == BST_CHECKED;
            g_set.hudSharp = SendMessageW(H(IDC_HUDSHARP), BM_GETCHECK, 0, 0) == BST_CHECKED;
            g_set.linLight = SendMessageW(H(IDC_LINLIGHT), BM_GETCHECK, 0, 0) == BST_CHECKED;
            saveSettings(g_set); syncOpts();
            break;
        case IDC_DYNBLUR:
            g_set.dynBlur = SendMessageW(H(IDC_DYNBLUR), BM_GETCHECK, 0, 0) == BST_CHECKED; saveSettings(g_set); syncOpts();
            status(g_set.dynBlur ? L"Dynamic config on: each output frame gets just the blur its motion needs - fast motion the full frame time (never a gap at any output fps or speed), slow motion stays sharp." : L"Dynamic blur off: every frame gets the config's blur amount.");
            break;
        case IDC_PATHDBG:
            g_set.pathDebug = SendMessageW(H(IDC_PATHDBG), BM_GETCHECK, 0, 0) == BST_CHECKED; saveSettings(g_set); syncOpts();
            status(g_set.pathDebug ? L"Pixel debug view on: blended clips show how each pixel was drawn - grey: normal motion, green: camera turn drawn exactly, yellow: low-confidence fallback, orange: still mix (sudden change), red: two motions (edges of moving things), blue: dragged object, magenta: HUD kept sharp. Output: \"... (blur, pixel debug).mkv\"."
                                   : L"Pixel debug view off: normal output.");
            break;
        case IDC_WATCH:
            g_set.watchOn = SendMessageW(H(IDC_WATCH), BM_GETCHECK, 0, 0) == BST_CHECKED;
            { wchar_t b[MAX_PATH * 2]; GetWindowTextW(H(IDC_WATCHDIR), b, MAX_PATH * 2); g_set.watchDir = b; }
            saveSettings(g_set); watchStart();
            status(g_set.watchOn ? (g_set.watchDir.empty() ? std::wstring(L"Choose a folder to watch first.") : L"Watching " + g_set.watchDir + L": new video files that appear there are added and blended automatically (files already there are left alone).")
                                 : std::wstring(L"Watch folder off."));
            break;
        case IDC_WATCHDIR:
            if (HIWORD(wp) == EN_KILLFOCUS) {
                wchar_t b[MAX_PATH * 2]; GetWindowTextW(H(IDC_WATCHDIR), b, MAX_PATH * 2);
                if (g_set.watchDir != b) { g_set.watchDir = b; saveSettings(g_set); if (g_set.watchOn) { watchStart(); status(L"Now watching " + g_set.watchDir + L"."); } }
            }
            break;
        case IDC_WATCHBR: {
            BROWSEINFOW bi{}; bi.hwndOwner = hw; bi.lpszTitle = L"Folder to watch for new clips"; bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
            PIDLIST_ABSOLUTE id = SHBrowseForFolderW(&bi);
            if (id) { wchar_t p2[MAX_PATH]; if (SHGetPathFromIDListW(id, p2)) { SetWindowTextW(H(IDC_WATCHDIR), p2); g_set.watchDir = p2; saveSettings(g_set); if (g_set.watchOn) { watchStart(); status(L"Now watching " + g_set.watchDir + L"."); } } CoTaskMemFree(id); }
            break;
        }
        case IDC_ADDFILES: addFilesDialog(); break;
        case IDC_TAB_CLIPS: setPage(0); break;
        case IDC_TAB_LIB: setPage(1); break;
        case IDC_TAB_REC: setPage(2); break;
        case IDC_RESKEY:
            if (HIWORD(wp) == EN_CHANGE) {
                g_set.resolveKey = (WORD)SendMessageW(H(IDC_RESKEY), HKM_GETHOTKEY, 0, 0); saveSettings(g_set);
                status(LOBYTE(g_set.resolveKey) ? L"To DaVinci key: " + hotkeyText(g_set.resolveKey) + L" (only while Clipper is the active window)." : std::wstring(L"To DaVinci key cleared."));
            }
            break;
        case IDC_RESOLVE: {
            std::vector<int> ids = queueSelIds(); if (ids.empty()) { int one = selectedItem(); if (one) ids.push_back(one); }
            if (ids.empty()) { status(L"Pick a clip in the list first (Ctrl / Shift click for several)."); break; }
            std::vector<std::pair<int64_t, std::wstring>> pick;               // done (green) clips send their blurred / exported file
            { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (std::find(ids.begin(), ids.end(), q.id) != ids.end()) pick.push_back({q.clipTime, resolveSource(q)}); }
            std::stable_sort(pick.begin(), pick.end(), [](const auto& a, const auto& b) { return a.first < b.first; });   // in recording order
            std::vector<std::wstring> paths; for (auto& p2 : pick) paths.push_back(p2.second);
            status(paths.size() == 1 ? L"Preparing " + baseName(paths[0]) + L" for DaVinci Resolve..." : fmt(L"Preparing %d clips for DaVinci Resolve...", (int)paths.size()));
            sendToResolve(paths);
            break;
        }
        case IDC_COPYRES: queueCopy(); break;
        case IDC_OUTPRESET:
            if (HIWORD(wp) == CBN_SELCHANGE) {
                g_set.outPreset = std::max(0, (int)SendMessageW(H(IDC_OUTPRESET), CB_GETCURSEL, 0, 0)); saveSettings(g_set); syncOpts();
                status(g_set.outPreset ? L"Output: " + std::wstring(kSizePresets[g_set.outPreset].name) + L" - blended clips are then exported as MP4 (H.264 + AAC) sized to fit, ready to upload. The blurred .mkv is replaced by the .mp4."
                                       : std::wstring(L"Output: original quality (.mkv, HEVC / AV1 as set)."));
            }
            break;
        case IDC_QREMOVE: {
            QItem it; int id = selectedItem(&it);
            std::vector<int> ids = queueSelIds(); if (ids.empty() && id) ids.push_back(id);
            if (ids.empty()) { status(L"Select a clip in the list first."); break; }
            int running = 0; { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.state == Q_RUN && std::find(ids.begin(), ids.end(), q.id) != ids.end()) running = q.id; }
            if (running) { ids.erase(std::remove(ids.begin(), ids.end(), running), ids.end()); if (ids.empty()) { status(L"That clip is being blended right now - press \"Cancel blending\" first."); break; } }
            const bool wasOpen = g_ed.active && std::find(ids.begin(), ids.end(), g_ed.itemId) != ids.end();
            if (wasOpen) closeEditor();
            int next = 0, n = 0;
            { std::lock_guard<std::mutex> l(g_qMtx);
              auto gone = [&](int qid) { return std::find(ids.begin(), ids.end(), qid) != ids.end(); };
              int last = -1; for (size_t i = 0; i < g_queue.size(); i++) if (gone(g_queue[i].id)) last = (int)i;
              for (size_t i = (size_t)(last + 1); i < g_queue.size() && !next; i++) if (!gone(g_queue[i].id)) next = g_queue[i].id;   // the clip after the removed ones
              for (int i = last; i >= 0 && !next; i--) if (!gone(g_queue[(size_t)i].id)) next = g_queue[(size_t)i].id;               // else the one before
              for (size_t i = g_queue.size(); i-- > 0;) if (gone(g_queue[i].id)) { g_queue.erase(g_queue.begin() + i); n++; } }
            SendMessageW(H(IDC_QUEUE), LB_SETSEL, FALSE, -1);
            refreshQueue();
            if (next && (wasOpen || !g_ed.active)) openEditor(next);            // the next clip is open right away, not just highlighted
            status(n == 1 && ids[0] == id ? L"Removed " + baseName(it.path) + L" from the list (the file itself is untouched)." : fmt(L"Removed %d clips from the list (the files themselves are untouched).", n)
                   + (running ? L" The one being blended stays." : L""));
            break;
        }
        case IDC_QCLEAR: {
            int n = 0;
            { std::lock_guard<std::mutex> l(g_qMtx); for (size_t i = g_queue.size(); i-- > 0;) if (g_queue[i].state == Q_DONE || g_queue[i].state == Q_FAIL || g_queue[i].state == Q_CANCEL) {
                  g_queue.erase(g_queue.begin() + i); n++; } }
            bool openGone = g_ed.active, any = false; int first = 0;
            { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q2 : g_queue) { if (q2.id == g_ed.itemId) openGone = false; if (!any) { any = true; first = q2.id; } } }
            if (openGone) closeEditor();                                  // it was cleared: nothing of it stays on screen
            refreshQueue();
            if (openGone && first) openEditor(first);
            status(fmt(L"Cleared %d finished clip(s) from the list.", n));
            break;
        }
        case IDC_EXPLORER: {
            bool on = !explorerMenuOn();
            if (explorerMenuSet(on)) status(on ? L"Added \"Frame blend with Clipper\" to the right-click menu of .mkv, .mp4, .mov and .m4v files (Windows 11: under \"Show more options\"). It adds the clip here and blends it right away."
                                               : L"Removed \"Frame blend with Clipper\" from the right-click menu.");
            else status(L"Couldn't change the Explorer menu (registry access denied).");
            updateExplorerButton();
            break;
        }
        case IDC_QUEUE:
            if (HIWORD(wp) == LBN_SELCHANGE || HIWORD(wp) == LBN_DBLCLK) {        // picking a clip opens it in the editor
                updateOpenButton();
                QItem it; if (selectedItem(&it)) {
                    if (!g_ed.active || g_ed.itemId != it.id) openEditor(it.id); else g_openItemId = it.id;
                    std::wstring m = it.path + fmt(L"  (%d fps)", it.fps) + trimText(it.tIn, it.tOut);
                    if (!it.note.empty()) m += L"\r\n" + it.note;
                    if (it.state == Q_DONE && !it.out.empty()) m += L"\r\nOutput: " + it.out;
                    status(m);
                }
            }
            break;
        case IDC_OPEN:
            if (!queueSelIds().empty()) { queueShow(); break; }        // a clip highlighted: Show in folder
            if (!ensureDir(g_set.dir)) status(L"Save folder isn't available right now (drive unplugged?): " + g_set.dir);
            else openFolderFront(g_set.dir);
            break;
        case IDC_BROWSE: {
            BROWSEINFOW bi{}; bi.hwndOwner = hw; bi.lpszTitle = L"Clip save folder"; bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
            PIDLIST_ABSOLUTE id = SHBrowseForFolderW(&bi);
            if (id) { wchar_t p[MAX_PATH]; if (SHGetPathFromIDListW(id, p)) SetWindowTextW(H(IDC_DIR), p); CoTaskMemFree(id); }
            break;
        }
        case IDC_TRKWAV:
            g_set.trackWavs = SendMessageW(H(IDC_TRKWAV), BM_GETCHECK, 0, 0) == BST_CHECKED; saveSettings(g_set);
            status(g_set.trackWavs ? L"New clips and .mkv exports also get one WAV per audio track, named after the device, in an \"Audio tracks\" folder next to them. For old clips: Library page, select them, Track WAVs." : L"No track WAVs for new clips.");
            break;
        case IDC_TRACKS:
            if (HIWORD(wp) == LBN_SELCHANGE) { int i = (int)SendMessageW(H(IDC_TRACKS), LB_GETCURSEL, 0, 0);
                EnableWindow(H(IDC_TRKMONO), i >= 0 && i < (int)g_trackSpecs.size());
                SendMessageW(H(IDC_TRKMONO), BM_SETCHECK, i >= 0 && i < (int)g_trackMono.size() && g_trackMono[i] ? BST_CHECKED : BST_UNCHECKED, 0); }
            break;
        case IDC_TRKMONO: {
            int i = (int)SendMessageW(H(IDC_TRACKS), LB_GETCURSEL, 0, 0);
            if (i < 0 || i >= (int)g_trackSpecs.size()) { SendMessageW(H(IDC_TRKMONO), BM_SETCHECK, BST_UNCHECKED, 0); status(L"Pick a track in the list first."); break; }
            g_trackMono.resize(g_trackSpecs.size(), 0); g_trackMono[i] = SendMessageW(H(IDC_TRKMONO), BM_GETCHECK, 0, 0) == BST_CHECKED;
            refreshTracks(); SendMessageW(H(IDC_TRACKS), LB_SETCURSEL, i, 0);
            status(fmt(L"Track %d is recorded %s.", i + 1, g_trackMono[i] ? L"in mono (same sound in both ears)" : L"in stereo"));
            break;
        }
        case IDC_ADD: {
            int i = (int)SendMessageW(H(IDC_DEVS), CB_GETCURSEL, 0, 0);
            if (i >= 0 && i < (int)g_devs.size()) { g_trackSpecs.push_back(g_devs[i].spec); g_trackMono.resize(g_trackSpecs.size() - 1, 0); g_trackMono.push_back(0); refreshTracks(); status(L"Track added."); }
            break;
        }
        case IDC_REM: {
            int i = (int)SendMessageW(H(IDC_TRACKS), LB_GETCURSEL, 0, 0);
            if (i >= 0 && i < (int)g_trackSpecs.size()) { g_trackSpecs.erase(g_trackSpecs.begin() + i); g_trackMono.resize(g_trackSpecs.size() + 1, 0); g_trackMono.erase(g_trackMono.begin() + i); refreshTracks(); status(L"Track removed."); }
            break;
        }
        }
        return 0;
    case WM_DESTROY: closeEditor(); libRelease(); watchStop(); PostQuitMessage(0); return 0;
    case WM_ED_THUMBS: edOnThumbs((EdThumbs*)lp); return 0;
    case WM_ED_PREVIEW: edOnPreview((EdPrev*)lp); return 0;
    case WM_ED_WAVE: edOnWave((EdWave*)lp); return 0;
    case WM_LIB_THUMB: libOnThumb((LibThumb*)lp); return 0;
    case WM_LIB_FOUND: libFound(); return 0;
    case WM_MEASUREITEM: if (wp == IDC_QUEUE) { ((MEASUREITEMSTRUCT*)lp)->itemHeight = S(40); return TRUE; } break;
    case WM_DRAWITEM: if (wp == IDC_QUEUE) { drawQueueItem((const DRAWITEMSTRUCT*)lp); return TRUE; } break;
    case WM_ACTIVATEAPP:                                               // in another app for 2 minutes: free the editor and library
        if (wp) { KillTimer(hw, 9); unpark(); } else SetTimer(hw, 9, 120000, nullptr);
        break;
    case WM_SIZE: if (wp == SIZE_MINIMIZED) park(); break;
    case WM_NOTIFY: {
        const NMHDR* nh = (const NMHDR*)lp;
        if (nh->idFrom == IDE_TRKLIST && nh->code == LVN_ITEMCHANGED && !g_trkFilling) {     // a track ticked / unticked
            const NMLISTVIEW* nl = (const NMLISTVIEW*)lp;
            if ((nl->uChanged & LVIF_STATE) && ((nl->uNewState ^ nl->uOldState) & LVIS_STATEIMAGEMASK) && nl->iItem >= 0)
                edToggleTrack(nl->iItem, ListView_GetCheckState(nh->hwndFrom, nl->iItem) != 0);
            if ((nl->uChanged & LVIF_STATE) && (nl->uNewState & LVIS_SELECTED) && !(nl->uOldState & LVIS_SELECTED) && nl->iItem >= 0) { g_trkSel = nl->iItem; edMonoBox(); }
            break;
        }
        if (nh->idFrom == IDL_LIST && g_lib.active) {
            if (nh->code == NM_DBLCLK) { if (((const NMITEMACTIVATE*)lp)->iItem >= 0) libCommand(IDL_OPEN); }
            else if (nh->code == LVN_KEYDOWN) {
                WORD k = ((const NMLVKEYDOWN*)lp)->wVKey;
                if (k == VK_DELETE) libCommand(IDL_DELETE);
                else if (k == 'C' && GetKeyState(VK_CONTROL) < 0) libCommand(IDL_COPY);
                else if (k == 'A' && GetKeyState(VK_CONTROL) < 0) { ListView_SetItemState(H(IDL_LIST), -1, LVIS_SELECTED, LVIS_SELECTED); }
                else if (k == VK_F5) libScan();
            } else if (nh->code == LVN_ITEMCHANGED && (((const NMLISTVIEW*)lp)->uChanged & LVIF_STATE)) {
                std::vector<std::wstring> sel = libSelected();
                if (sel.size() == 1) status(sel[0]); else if (sel.size() > 1) status(fmt(L"%d clips selected.", (int)sel.size()));
            }
        }
        break;
    }
    case WM_ED_PROGRESS: if (g_ed.active && wp == 1) { g_ed.prevPct = (int)lp; InvalidateRect(H(IDE_PANE1), nullptr, FALSE); } return 0;
    case WM_HSCROLL: if (g_ed.active && (HWND)lp == H(IDE_SLIDER)) { edStop(); edSetPos((int)SendMessageW((HWND)lp, TBM_GETPOS, 0, 0), true); } return 0;
    case WM_DPICHANGED: applyDpi(HIWORD(wp), (const RECT*)lp); return 0;   // moved to a monitor with different scaling
    case WM_DROPFILES: onDropFiles((HDROP)wp); return 0;
    case WM_PROBEDONE: onProbeDone((ProbeResult*)lp); return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

static void tip(HWND c, const wchar_t* text) {
    if (c && text) g_tipText[GetDlgCtrlID(c)] = text;
    tipFor(g_tip, g_wnd, c, text);
    wchar_t cls[32]; GetClassNameW(c, cls, 32);
    if (!_wcsicmp(cls, L"ComboBox")) { HWND e = FindWindowExW(c, nullptr, L"Edit", nullptr); if (e) tipFor(g_tip, g_wnd, e, text); }   // editable combo: its edit box too
}
static HWND boldCtl(HWND h) { SendMessageW(h, WM_SETFONT, (WPARAM)g_fontBold, TRUE); g_boldCtls.push_back(h); return h; }
// A group box only draws its frame and title, never its inside - so after switching pages, whatever was there before (the
// library's thumbnails) stayed visible through it. This one paints its inside with the window colour first; WS_CLIPSIBLINGS
// keeps that off the controls sitting in it - which only works with the box BEHIND them in the z-order (a new child goes
// in front, so the box is moved to the back). In front, its fill covered them until each one happened to repaint (blank options
// that showed up one by one on hover).
static LRESULT CALLBACK GroupProc(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (m == WM_ERASEBKGND) { RECT r; GetClientRect(h, &r); FillRect((HDC)wp, &r, GetSysColorBrush(COLOR_BTNFACE)); return 1; }
    if (m == WM_NCDESTROY) RemoveWindowSubclass(h, GroupProc, 1);
    return DefSubclassProc(h, m, wp, lp);
}
static HWND group(const wchar_t* title, int x, int y, int w, int h) {
    HWND g = boldCtl(ctl(L"BUTTON", title, BS_GROUPBOX | WS_CLIPSIBLINGS, x, y, w, h, -1));
    SetWindowSubclass(g, GroupProc, 1, 0);
    SetWindowPos(g, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);   // behind its contents: its fill never covers them
    return g;
}
// The window: a header with the three pages and the recorder (always there), the page, and the status line (always there).
//   Clips:     the clip list on the left; on the right the editor (preview, timeline, waveform, trim) and under it, side by side,
//              Blur / Audio / Export - everything for one clip in one place, and "Blur all waiting" for the whole list.
//   Library:   every saved clip with a picture.
//   Recording: capture and audio devices (set once).
static void buildUI() {
    const DWORD L = SS_LEFT | SS_CENTERIMAGE, E = WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, B = WS_TABSTOP | BS_PUSHBUTTON, C = WS_TABSTOP | BS_AUTOCHECKBOX;
    g_tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, g_wnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(g_tip, TTM_SETMAXTIPWIDTH, 0, S(380)); SendMessageW(g_tip, TTM_SETDELAYTIME, TTDT_AUTOPOP, 30000); SendMessageW(g_tip, TTM_SETDELAYTIME, TTDT_INITIAL, 400);
    SendMessageW(g_tip, WM_SETFONT, (WPARAM)g_font, TRUE);
    const int R = kClientW - 12;                                     // right edge

    // ================= header (every page)
    g_ctlGroup = nullptr;
    const DWORD TAB = WS_TABSTOP | BS_AUTORADIOBUTTON | BS_PUSHLIKE;
    tip(boldCtl(ctl(L"BUTTON", L"Clips", TAB | WS_GROUP, 12, 9, 104, 30, IDC_TAB_CLIPS)), L"Your clips: trim, preview the blur, pick audio tracks, blur and export - all on one page.");
    tip(boldCtl(ctl(L"BUTTON", L"Library", TAB, 120, 9, 104, 30, IDC_TAB_LIB)), L"Every clip in your save folder (and the watch folder) with a picture of each.");
    tip(boldCtl(ctl(L"BUTTON", L"Recording", TAB, 228, 9, 104, 30, IDC_TAB_REC)), L"What Clipper records: screen, fps, quality, clip length, hotkey, save folder and audio devices.");
    ctl(L"STATIC", L"", L | SS_RIGHT, 344, 9, R - 344 - 262 - 124, 30, IDC_RECSTATE);
    tip(ctl(L"BUTTON", L"", B, R - 254 - 124, 9, 118, 30, IDC_RECORD), L"Records everything from now until you press it again (like OBS's Record), while the replay buffer keeps working - you can still save clips during a recording. The recording is a normal Clipper clip (\"Recording_<date>.mkv\" in your save folder: same quality, audio tracks, cursor data), so blur, trim, Discord export, track WAVs and To DaVinci all work on it. It starts at the last keyframe (up to 2 s before you press). Hotkey: Recording page, Record key. While recording it needs about twice the recording's size free on the save drive until it's finished.");
    tip(ctl(L"BUTTON", L"Save clip now", B, R - 254, 9, 122, 30, IDC_CLIP), L"Saves the replay buffer (the last \"Clip length\" seconds) as a clip - same as the hotkey. It shows up in the clip list.");
    tip(ctl(L"BUTTON", L"", B, R - 126, 9, 126, 30, IDC_CLIPONOFF), L"Turns recording off completely (no capture, no GPU encoder, no buffer) or back on. Turn it back on to save clips. Remembered between launches.");
    ctl(L"STATIC", L"", SS_ETCHEDHORZ, 0, 48, kClientW, 2, -1);

    // ================= Clips page
    g_ctlGroup = &g_clipCtls;
    // ---- the list
    boldCtl(ctl(L"STATIC", L"Clips", L, 12, 58, 268, 22, IDC_CLIPSLBL));
    HWND q = ctl(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | WS_TABSTOP | LBS_NOINTEGRALHEIGHT | LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_EXTENDEDSEL, 12, 82, 268, 384, IDC_QUEUE);
    SendMessageW(q, LB_SETITEMHEIGHT, 0, S(40)); SetWindowSubclass(q, QueueListProc, 2, 0);
    tip(q, L"Clips you're working on: click one to open it in the editor on the right, set its trim, press Add to queue. Every saved clip, dropped files and clips from the library land here. The bar: light grey not queued, purple queued, blue working, green done, red failed.");
    tip(ctl(L"BUTTON", L"Add clips...", B, 12, 472, 88, 28, IDC_ADDFILES), L"Pick video files (.mkv, .mp4, .mov, .m4v; H.264, HEVC or AV1). You can also drop files or folders anywhere on this window.");
    tip(ctl(L"BUTTON", L"Remove", B, 104, 472, 84, 28, IDC_QREMOVE), L"Takes the selected clip off the list (the file itself is untouched).");
    tip(ctl(L"BUTTON", L"Clear done", B, 192, 472, 88, 28, IDC_QCLEAR), L"Takes all done, failed and cancelled clips off the list (files untouched).");
    tip(boldCtl(ctl(L"BUTTON", L"", B, 12, 506, 268, 34, IDC_BLEND)), L"Blurs every queued clip (purple), one after another, each with its own trim and audio levels, using the Blur and Export settings on the right. Clips queued while it runs are done in the same run. While running: cancels (the clip in progress stops, the rest stay queued).");
    tip(ctl(L"BUTTON", L"Copy file", B, 12, 546, 84, 28, IDC_COPYRES), L"Copies the highlighted clips to the clipboard - a done (green) clip's blurred / exported file, any other clip (a raw recording too) as it is. Nothing highlighted: the newest finished file. Paste into Discord, a chat or a folder with Ctrl+V.");
    tip(ctl(L"BUTTON", L"Open folder", B, 100, 546, 84, 28, IDC_OPEN), L"Nothing highlighted: opens the save folder. A clip highlighted (Show in folder): opens its folder in Explorer with the file selected - for a done clip both the original and the export. Click the empty space under the clips to deselect. Right-click a clip: Open file (in your default player), Show in folder, Copy file.");
    tip(ctl(L"BUTTON", L"To DaVinci", B, 188, 546, 92, 28, IDC_RESOLVE), L"Sends the highlighted clips (Ctrl / Shift click for several; a done, green clip sends its blurred / exported file, not the original) to DaVinci Resolve, one after another in the order they were recorded, on a timeline at the clip's frame rate. Mic inputs are lined up with each other (a delayed, processed mic is moved back to match the earliest one). Shortcut: Recording page, To DaVinci key. It makes a WAV per audio track named after its device, and installs a small script in Resolve. Then in Resolve: put the playhead where you want it and choose Workspace > Scripts > Utility > Clipper Import - the clip lands there with every device on its own named audio track, lined up.");
    // ---- the editor
    const int X = 292, W = R - X, PW = (W - 8) / 2, PH = PW * 9 / 16;   // two 16:9 panes
    HWND p0 = ctl(L"ClipperPane", L"", 0, X, 58, PW, PH, IDE_PANE0); SetWindowLongPtrW(p0, GWLP_USERDATA, 0);
    HWND p1 = ctl(L"ClipperPane", L"", 0, X + PW + 8, 58, PW, PH, IDE_PANE1); SetWindowLongPtrW(p1, GWLP_USERDATA, 1);
    tip(p0, L"The clip at the slider's position (while a preview plays: the original frame at each moment of it).");
    tip(p1, L"The blur preview, rendered with the Blur settings below - exactly what the export will look like there. Press Preview blur (P).");
    int y = 58 + PH + 6;
    tip(ctl(TRACKBAR_CLASSW, L"", WS_TABSTOP | TBS_HORZ | TBS_NOTICKS | TBS_ENABLESELRANGE, X, y, W, 26, IDE_SLIDER),
        L"Position in the clip. Drag to scrub (it shows up right away - the detail around the slider loads first). Arrow keys: one step, Shift+arrows: 1 s, Ctrl+arrows: 10 s, Home/End. The shaded part is what will be exported.");
    y += 26;
    tip(ctl(L"ClipperWave", L"", 0, X, y, W, 34, IDE_WAVE), L"The audio, lined up with the slider: find the shot, the callout or the kill by its sound. Click or drag here to jump there. Green: the tracks that will be in the export, grey: muted tracks. Darkened: outside the trim.");
    y += 36;
    ctl(L"STATIC", L"", L, X, y, W, 20, IDE_TIME);
    y += 22;
    tip(ctl(L"BUTTON", L"<", B, X, y, 32, 28, IDE_PREV), L"One step back (Left arrow). A step is 1/30 s for clips up to 33 s, longer for long clips.");
    tip(ctl(L"BUTTON", L">", B, X + 36, y, 32, 28, IDE_NEXT), L"One step forward (Right arrow).");
    tip(ctl(L"BUTTON", L"Play (Space)", B, X + 72, y, 100, 28, IDE_PLAY), L"Plays the clip from the slider at real speed (Space). Over a rendered preview it plays the preview next to the original instead, looping.");
    tip(ctl(L"BUTTON", L"1/4 speed", C, X + 180, y + 3, 84, 22, IDE_QUARTER), L"Plays at a quarter of real speed, to check fast moments frame by frame.");
    tip(ctl(L"BUTTON", L"Set start (I)", B, X + 280, y, 100, 28, IDE_IN), L"The export starts here (I or [). Saved on the clip right away. The original file is never changed by trimming.");
    tip(ctl(L"BUTTON", L"Set end (O)", B, X + 384, y, 100, 28, IDE_OUT), L"The export ends here, including the picture shown (O or ]). Saved on the clip right away.");
    tip(ctl(L"BUTTON", L"Clear trim", B, X + 488, y, 84, 28, IDE_CLEAR), L"Removes the start and end: the whole clip is exported.");
    tip(ctl(L"BUTTON", L"Preview blur (P)", B, R - 128, y, 128, 28, IDE_PREVIEW), L"Renders 2.5 s of the blur around the slider with the Blur settings below (P) - into memory, nothing is written - and plays it next to the original. Change a setting and press it again to compare.");
    y += 36;
    // ---- Blur | Audio | Export, side by side under the editor
    const int GY = y, GH = 576 - GY, GW1 = 236, GW2 = 216, GW3 = W - GW1 - GW2 - 16;
    const int bx = X, ax = X + GW1 + 8, ex = ax + GW2 + 8;
    group(L"Blur", bx, GY, GW1, GH);
    HWND cs = ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, bx + 12, GY + 22, 96, 200, IDC_CFGSEL);
    for (auto s2 : {L"Config 1", L"Config 2", L"Config 3"}) SendMessageW(cs, CB_ADDSTRING, 0, (LPARAM)s2);
    tip(cs, L"Which of your 3 Blur configs is used (blur amount, output fps, weighting, interpolation, encoder quality...). Keep different setups in each, e.g. one per game.");
    tip(ctl(L"BUTTON", L"Edit config...", B, bx + 114, GY + 20, 110, 26, IDC_BLURCFG), L"Opens the selected Blur config file (Blur's own format) in Notepad. Save it, then press Preview blur (P) to see the change.");
    int cy = GY + 54;
    tip(ctl(L"BUTTON", L"Auto config", C, bx + 12, cy, 212, 22, IDC_AUTOCFG), L"Analyzes each clip first (how fast things move, repeated frames, UI, mouse data) and sets the blur amount, interpolated fps and deduplication from that, plus Dynamic config (each frame just the blur its motion needs, never a gap). Output fps, weighting, HUD and encoder stay as your config says."); cy += 24;
    tip(ctl(L"BUTTON", L"Smart Blur (best quality, slow)", C, bx + 12, cy, 212, 22, IDC_AUTO), L"Best quality, slower. Everything automatic: per-pixel motion, the camera model wherever the picture or your mouse shows a turn, never showing blocks in fast moments, frame timing from the motion, a sharp HUD, more candidate motions at every edge, twice the samples and sharp detail."); cy += 24;
    tip(ctl(L"BUTTON", L"Dynamic config", C, bx + 12, cy, 212, 22, IDC_DYNBLUR), L"Each output frame gets just the blur its motion needs: fast motion the full frame time, so there's never a gap between frames at any output fps or speed; slow motion stays sharp."); cy += 24;
    tip(ctl(L"BUTTON", L"FPS game (camera turns)", C, bx + 12, cy, 212, 22, IDC_HQ), L"First-person games: models camera turns (the edges move faster than the middle) at every frame rate, and uses the recorded mouse movement. Off: the model still runs on its own for clips at 100 fps or below."); cy += 24;
    tip(ctl(L"BUTTON", L"AV1 (smaller files)", C, bx + 12, cy, 212, 22, IDC_AV1), L"Encodes full-quality exports as AV1 instead of HEVC: noticeably smaller at the same quality. Needs an NVIDIA RTX 40-series or newer (other GPUs use HEVC). Discord sizes are always H.264 MP4."); cy += 24;
    // the Clipper switches (the app shows them on a second page under Blur; here off-screen, the app draws its own)
    {   HWND sq = ctl(L"COMBOBOX", L"Smart Blur Quality", CBS_DROPDOWNLIST | WS_TABSTOP, -2000, 0, 96, 200, IDC_SBQUAL);
        for (auto s2 : {L"Fast", L"Middle", L"Perfect"}) SendMessageW(sq, CB_ADDSTRING, 0, (LPARAM)s2);
        tip(sq, L"How much work Smart Blur puts into each frame. Fast: the quickest, smooth and a little softer. Middle: in between. Perfect: the sharpest and cleanest. The blur's strength stays the same."); }
    tip(ctl(L"BUTTON", L"Config chain", C, -2000, 0, 212, 22, IDC_CHAIN), L"Runs 2 or 3 configs in a row on each clip: every config blurs the frames the one before made. The last config's quality and encoder settings make the file.");
    ctl(L"EDIT", L"", 0, -2000, 0, 60, 22, IDC_CHAINLIST);
    tip(ctl(L"BUTTON", L"Turbo", C, -2000, 0, 212, 22, IDC_TURBO), L"Blurs as fast as this PC can: the load goes up until nothing more is gained, and always leaves room for Windows, your game and recording. Same settings and same quality.");
    {   HWND nb = ctl(L"COMBOBOX", L"Never show blocks", CBS_DROPDOWNLIST | WS_TABSTOP, -2000, 0, 96, 200, IDC_NOBLOCKS);
        for (auto s2 : {L"Auto", L"On", L"Off"}) SendMessageW(nb, CB_ADDSTRING, 0, (LPARAM)s2);
        tip(nb, L"Blocks can only appear where the motion jumps from one block to the next. On: the motion is smoothed so it never jumps - no blocks at all, edges of fast-moving things a little softer. Auto: only in fast moments of each clip (the faster the motion against what the motion search follows, the more), so slow parts keep every edge. Off: always the detailed motion."); }
    {   HWND cm = ctl(L"COMBOBOX", L"Camera model", CBS_DROPDOWNLIST | WS_TABSTOP, -2000, 0, 96, 200, IDC_CAMAUTO);
        for (auto s2 : {L"Off", L"On", L"Auto"}) SendMessageW(cm, CB_ADDSTRING, 0, (LPARAM)s2);
        tip(cm, L"Whole-picture motion (a turning camera) drawn exactly. Auto: where the clip shows one (and clips at 100 fps or below). On: everywhere. Off: the motion search alone."); }
    tip(ctl(L"BUTTON", L"Drag lock", C, -2000, 0, 212, 22, IDC_DRAGLOCK), L"A dragged window moves as one piece.");
    tip(ctl(L"BUTTON", L"Even frame timing", C, -2000, 0, 212, 22, IDC_EVENTIME), L"On: frames evenly spaced. Off: frames placed at their real times, from the motion (for captures with uneven frame pacing).");
    tip(ctl(L"BUTTON", L"Sharp HUD", C, -2000, 0, 212, 22, IDC_HUDSHARP), L"On-screen text and HUD taken from the nearest real frame instead of blended.");
    tip(ctl(L"BUTTON", L"Blend as light", C, -2000, 0, 212, 22, IDC_LINLIGHT), L"Blend in linear light: brighter highlights in the blur.");
    tip(ctl(L"BUTTON", L"Pixel debug view", C, bx + 12, cy, 212, 22, IDC_PATHDBG), L"For finding where an artifact comes from: the blur is tinted by how each pixel was drawn. Grey normal motion, green camera turn, yellow fallback, orange still mix (sudden change), red two motions, blue dragged object, magenta HUD. Try it with Preview blur.");
    group(L"Audio", ax, GY, GW2, GH); g_trkY = GY + 22;
    HWND tl = ctl(WC_LISTVIEWW, L"", WS_BORDER | WS_TABSTOP | LVS_REPORT | LVS_NOCOLUMNHEADER | LVS_SINGLESEL | LVS_SHOWSELALWAYS, ax + 12, GY + 24, GW2 - 24, GH - 100, IDE_TRKLIST);
    ListView_SetExtendedListViewStyle(tl, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP);
    { LVCOLUMNW c{}; c.mask = LVCF_WIDTH; c.cx = S(GW2 - 30); ListView_InsertColumn(tl, 0, &c); }
    tip(tl, L"The open clip's audio tracks (all of them - it scrolls if there are many). Set a track to 0% to leave it out. Works for every export: blurred or not, trimmed or not, any size. Saved on the clip.");
    tip(ctl(L"BUTTON", L"Mono (both ears)", C, ax + 12, GY + GH - 72, GW2 - 24, 22, IDE_TRKMONO), L"Makes the track selected above mono in the export: both ears get the same sound. For a mic that was recorded on one side only it keeps the full level. Only the export changes - the clip stays as it is. Works blurred or not, trimmed or not, any size. (To record a device in mono from now on: Recording page.)");
    ctl(L"STATIC", L"", SS_LEFT, ax + 12, GY + GH - 46, GW2 - 24, 36, IDE_TRKLBL);
    group(L"Export", ex, GY, GW3, GH);
    ctl(L"STATIC", L"Size:", L, ex + 12, GY + 20, 36, 26, -1);
    HWND op = ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, ex + 50, GY + 22, GW3 - 62, 200, IDC_OUTPRESET);
    for (int i = 0; i < kNumSizePresets; i++) SendMessageW(op, CB_ADDSTRING, 0, (LPARAM)kSizePresets[i].name);
    tip(op, L"Original quality: a full-quality .mkv (HEVC or AV1). Discord: an MP4 (H.264 + AAC, plays in Discord's player) that fits the upload limit - free 10 MB, Nitro Basic 50 MB, a boosted server 100 MB, Nitro 500 MB. The bitrate comes from the length; the picture is only made smaller as much as needed to stay clean, fps capped at 60, the kept tracks mixed into one. Used for every export.");
    tip(ctl(L"BUTTON", L"File type:", C, ex + 12, GY + 50, 80, 22, IDE_FTON), L"Saves exports as the file type picked here instead of the usual .mkv (or .mp4 for a Discord size). With a Discord size the size limit still holds, only the file type changes. Works blurred or not.\r\nMP4 / MOV: the video copied as it is (no re-encode) and the tracks mixed into one AAC track. MKV: everything kept. WebM (AV1) and AV1 (.mp4): AV1 video - blurs are made in AV1 directly, other clips re-encoded at their own quality (needs an RTX 40-series or newer). WebM's audio is uncompressed PCM (Windows has no Opus encoder): plays in Chrome, Discord, VLC and YouTube.");
    HWND ft = ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, ex + 96, GY + 49, GW3 - 108, 200, IDE_FTYPE);
    for (int i = 0; i < kNumFileTypes; i++) SendMessageW(ft, CB_ADDSTRING, 0, (LPARAM)kFileTypes[i].name);
    tip(ft, L"The file type for exports (tick File type to use it).");
    tip(ctl(L"BUTTON", L"Export at 4K", C, ex + 12, GY + 74, 104, 22, IDE_K4), L"For YouTube: scales the export up to 4K (fits 3840x2160, framing unchanged) at about the clip's own bitrate, so it looks the same as the 1080p one - but YouTube gives 4K uploads its better encode and a much higher bitrate. Re-encodes once. Works blurred or not, with any size and file type.");
    tip(ctl(L"BUTTON", L"Copy when done", C, ex + 124, GY + 74, GW3 - 136, 22, IDE_COPY), L"When an export finishes, the file is put on the clipboard - switch to Discord (or a chat or folder) and press Ctrl+V.");
    tip(ctl(L"EDIT", L"25", ES_NUMBER, -2000, 0, 60, 22, IDC_CUSTOMMB), L"The Custom size: exports are made to fit under this many MB (MP4, H.264 + AAC), the same way as the Discord sizes.");
    tip(ctl(L"BUTTON", L"Keep progress", 0, -2000, 0, 100, 22, IDC_BLENDKEEP), L"Stops the blur here and keeps what's done: the file is finished as it is (\"... (partial)\"), ready to watch. With Turbo that\u2019s what\u2019s in one piece from the start. Waiting clips stay in the list.");
    tip(ctl(L"BUTTON", L"Date exports now", C, -2000, 0, 212, 22, IDC_NOWDATE), L"On: an export is dated when it was made (newest exports sort first). Off: it keeps the original clip's dates (plus the trim start), so exports sort in the order they were recorded.");
    tip(ctl(L"BUTTON", L"Delete original after export", C, ex + 12, GY + 96, GW3 - 24, 22, IDC_DELORIG), L"After an export is checked (it opens, has the full length and the kept audio), the original is moved to the Recycle Bin - never deleted for good. If Windows can't recycle it (too big for the Recycle Bin, or a drive without one) it asks before anything is deleted, and you can say no.");
    tip(boldCtl(ctl(L"BUTTON", L"Add to queue (A)", B, ex + 12, GH + GY - 68, GW3 - 24, 28, IDE_QUEUE)), L"Puts the open clip in the queue with its trim and audio levels, and opens the next clip that isn't queued yet. Go through your clips like that, then press Blur queue, which comes up over Blur now, to blur them all in one go. On a queued clip it takes it back out.");
    tip(ctl(L"BUTTON", L"Blur now", B, ex + 12, GH + GY - 38, 96, 28, IDE_BLUR), L"Blur only this clip using its trim and track volumes. Where it goes: Recording, under Folders.");
    tip(ctl(L"BUTTON", L"Export without blur", B, ex + 112, GH + GY - 38, GW3 - 124, 28, IDE_TRIMONLY), L"Export this clip with its trim and volume settings. Original quality copies video from the previous keyframe. A size target re-encodes from the exact frame.");

    // ================= Library page
    g_ctlGroup = &g_libCtls;
    ctl(L"STATIC", L"Search:", L, 12, 58, 52, 26, IDL_TITLE);
    tip(ctl(L"EDIT", L"", E, 66, 60, 320, 22, IDL_SEARCH), L"Shows only clips whose file name contains this text.");
    tip(ctl(L"BUTTON", L"Clear all WAVs...", B, R - 110 - 8 - 130, 58, 130, 28, IDL_CLEARWAVS), L"Deletes the WAVs To DaVinci made (%TEMP%\\Clipper\\Audio tracks), and moves older ones from \"Audio tracks\" folders next to clips (earlier versions put them there) to the Recycle Bin. Asks first. Clips aren't touched; To DaVinci makes them again when needed. WAVs of clips that are no longer in your save folder are also deleted by themselves whenever Clipper starts.");
    tip(ctl(L"BUTTON", L"Refresh (F5)", B, R - 110, 58, 110, 28, IDL_REFRESH), L"Reads the folders again (new clips, deleted ones).");
    tip(ctl(WC_LISTVIEWW, L"", WS_BORDER | WS_TABSTOP | LVS_ICON | LVS_SHOWSELALWAYS | LVS_AUTOARRANGE, 12, 92, R - 12, 440, IDL_LIST, WS_EX_CLIENTEDGE),
        L"Your clips (save folder and watch folder), newest first. Double-click or Enter: open on the Clips page. Ctrl+C: copy to the clipboard. Delete: Recycle Bin. Ctrl+A: select all.");
    ListView_SetExtendedListViewStyle(H(IDL_LIST), LVS_EX_DOUBLEBUFFER);
    tip(boldCtl(ctl(L"BUTTON", L"Open", B, 12, 542, 110, 32, IDL_OPEN)), L"Opens the selected video in your player in Clipping only, or in the editor otherwise.");
    tip(ctl(L"BUTTON", L"Add to clip list", B, 128, 542, 120, 32, IDL_ADD), L"Adds the selected clips to the clip list on the Clips page, ready to trim and queue.");
    tip(ctl(L"BUTTON", L"Copy to clipboard", B, 254, 542, 130, 32, IDL_COPY), L"Puts the selected clips on the clipboard as files: paste into Discord, a chat or a folder (Ctrl+V).");
    tip(ctl(L"BUTTON", L"Show in folder", B, 390, 542, 110, 32, IDL_SHOW), L"Opens Explorer with the selected clip highlighted.");
    tip(ctl(L"BUTTON", L"Delete...", B, 506, 542, 90, 32, IDL_DELETE), L"Moves the selected clips to the Recycle Bin (asks first).");
    tip(ctl(L"BUTTON", L"To DaVinci", B, 602, 542, 100, 32, IDL_RESOLVE), L"Sends the selected clips to DaVinci Resolve (in order): device-named WAVs and a small script in Resolve. Then in Resolve: Workspace > Scripts > Utility > Clipper Import puts them at the playhead, one after another, each device on its own named audio track.");
    ctl(L"STATIC", L"", SS_LEFT, 710, 542, R - 710, 34, IDL_INFO);

    // ================= Recording page
    g_ctlGroup = &g_recCtls;
    const int c1 = 12, c1w = 500, c2 = 524, c2w = R - 524;
    group(L"Capture", c1, 56, c1w, 312);
    int ry = 80; const int lx = c1 + 14, fx = c1 + 120, f2l = c1 + 270, f2x = c1 + 350;
    ctl(L"STATIC", L"Monitor", L, lx, ry, 100, 24, -1);
    { HWND mc = ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, fx, ry, f2l - fx - 10, 200, IDC_MON); SendMessageW(mc, CB_SETDROPPEDWIDTH, (WPARAM)(c1w - 134) * g_dpi, 0); }
    tip(H(IDC_MON), L"The screen that's recorded into the replay buffer. The GPU it's plugged into records it: NVENC on NVIDIA, that GPU's own hardware encoder on AMD / Intel.");
    ctl(L"STATIC", L"Codec", L, f2l, ry, 76, 24, -1);
    { HWND cc = ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, f2x, ry, c1 + c1w - 14 - f2x, 200, IDC_CODEC);
      for (auto s2 : {L"HEVC", L"H.264"}) SendMessageW(cc, CB_ADDSTRING, 0, (LPARAM)s2);
      tip(cc, L"HEVC: smaller files at the same quality. H.264: easier on the encoder - older AMD / Intel GPUs (e.g. RX 5000, RX 6000 laptops) keep up with high fps at big resolutions better, so fewer frames are lost. Raise the bitrate ~30% for the same look. Every feature works with both."); }
    ry += 32;
    ctl(L"STATIC", L"Resolution", L, lx, ry, 100, 24, -1);
    HWND rr = ctl(L"COMBOBOX", L"", CBS_DROPDOWN | WS_TABSTOP | WS_VSCROLL, fx, ry, 130, 200, IDC_RES);
    for (auto s2 : {L"Native", L"3840x2160", L"2560x1440", L"1920x1080", L"1600x900", L"1280x720"}) SendMessageW(rr, CB_ADDSTRING, 0, (LPARAM)s2);
    tip(rr, L"Size the recording is scaled to on the GPU (\"Native\": the monitor's own size). Pick one or type WIDTHxHEIGHT.");
    ctl(L"STATIC", L"FPS", L, f2l, ry, 76, 24, -1);
    tip(ctl(L"EDIT", L"", E | ES_NUMBER, f2x, ry + 1, c1 + c1w - 14 - f2x, 22, IDC_FPS), L"Frames per second recorded. High rates (120-1000) give frame blending real frames to work with: smoother blur, fewer guesses."); ry += 32;
    ctl(L"STATIC", L"Bitrate (Mbps)", L, lx, ry, 100, 24, -1);
    tip(ctl(L"EDIT", L"", E | ES_NUMBER, fx, ry + 1, 130, 22, IDC_BR), L"Recording bitrate in megabits per second: the cap in Quality mode, the fixed rate in CBR mode.");
    ctl(L"STATIC", L"Preset", L, f2l, ry, 76, 24, -1);
    HWND pp = ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, f2x, ry, c1 + c1w - 14 - f2x, 200, IDC_PRESET);
    for (auto s2 : {L"P1 (fastest)", L"P2", L"P3", L"P4", L"P5", L"P6", L"P7 (quality)"}) SendMessageW(pp, CB_ADDSTRING, 0, (LPARAM)s2);
    tip(pp, L"Encoder speed/quality preset: P1 is the lightest on the GPU (best while gaming), P7 squeezes the most quality out of the bitrate. On AMD / Intel it sets the encoder's speed vs quality the same way."); ry += 32;
    ctl(L"STATIC", L"Rate control", L, lx, ry, 100, 24, -1);
    HWND rcb = ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, fx, ry, 130, 200, IDC_RC);
    for (auto s2 : {L"Quality (small files)", L"CBR (fixed size)"}) SendMessageW(rcb, CB_ADDSTRING, 0, (LPARAM)s2);
    tip(rcb, L"Quality: constant quality (CQ), the bitrate is only a cap - small files when little moves. CBR: always the set bitrate.");
    ctl(L"STATIC", L"Quality (CQ)", L, f2l, ry, 76, 24, -1);
    tip(ctl(L"EDIT", L"", E | ES_NUMBER, f2x, ry + 1, c1 + c1w - 14 - f2x, 22, IDC_CQ), L"Constant-quality level for Quality mode: lower = better and bigger (18-24 is visually clean)."); ry += 32;
    ctl(L"STATIC", L"Clip length (s)", L, lx, ry, 100, 24, -1);
    tip(ctl(L"EDIT", L"", E | ES_NUMBER, fx, ry + 1, 130, 22, IDC_LEN), L"How many seconds the replay buffer keeps: a saved clip holds the last this-many seconds.");
    ctl(L"STATIC", L"Hotkey", L, f2l, ry, 76, 24, -1);
    HWND hk = ctl(HOTKEY_CLASSW, L"", WS_BORDER | WS_TABSTOP, f2x, ry + 1, c1 + c1w - 14 - f2x, 22, IDC_HK); SendMessageW(hk, HKM_SETRULES, 0, 0);
    tip(hk, L"Keyboard shortcut that saves a clip, also while a game has the focus. Click here and press the keys you want."); ry += 32;
    ctl(L"STATIC", L"Save folder", L, lx, ry, 100, 24, -1);
    tip(ctl(L"EDIT", L"", E, fx, ry + 1, c1w - 134 - 40, 22, IDC_DIR), L"Where saved clips go.");
    tip(ctl(L"BUTTON", L"...", B, c1 + c1w - 14 - 34, ry, 34, 24, IDC_BROWSE), L"Choose the save folder."); ry += 32;
    tip(ctl(L"BUTTON", L"Show mouse cursor", C, fx, ry, 150, 22, IDC_CURSOR), L"Draws the mouse pointer into the recording. Its exact position is stored with every clip either way, so blending can redraw it with true motion blur.");
    tip(ctl(L"BUTTON", L"Temp-file buffer", C, f2l, ry, 200, 22, IDC_DISK), L"Keeps the replay buffer in a temporary file (Windows caches it in RAM, it can reach the drive) instead of locked memory. For long buffers at high bitrates on PCs with little RAM."); ry += 30;
    ctl(L"STATIC", L"To DaVinci key", L, lx, ry, 100, 24, -1);
    { HWND rk = ctl(HOTKEY_CLASSW, L"", WS_BORDER | WS_TABSTOP, fx, ry + 1, 130, 22, IDC_RESKEY); SendMessageW(rk, HKM_SETRULES, 0, 0);
      tip(rk, L"Shortcut for the \"To DaVinci\" button (Clips or Library page). It only works while the Clipper window is in front - it's not a global hotkey, so games and other apps never trigger it. Only while Clipper is the active window. Click here and press the keys; Backspace clears it. Saved right away."); }
    ctl(L"STATIC", L"Record key", L, f2l, ry, 76, 24, -1);
    { HWND rk2 = ctl(HOTKEY_CLASSW, L"", WS_BORDER | WS_TABSTOP, f2x, ry + 1, c1 + c1w - 14 - f2x, 22, IDC_RECKEY); SendMessageW(rk2, HKM_SETRULES, 0, 0);
      tip(rk2, L"Starts / stops a recording (the Record button at the top), also while a game has the focus - like the clip hotkey. Click here and press the keys; Backspace clears it. Takes effect with Apply."); }
    ry += 32;
    ctl(L"STATIC", L"Capture method", L, lx, ry, 100, 24, -1);
    { HWND cm = ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, fx, ry, c1 + c1w - 14 - fx, 200, IDC_CAPMETHOD);
      for (auto s2 : {L"Desktop Duplication (DXGI)", L"Windows Graphics Capture (keeps every update)"}) SendMessageW(cm, CB_ADDSTRING, 0, (LPARAM)s2);
      tip(cm, L"How the screen is captured (the same two methods OBS offers). Desktop Duplication hands over only the newest image: an update that comes while Clipper is busy with the previous one is lost. Windows Graphics Capture queues every update with the time Windows made it, so none are lost even when Clipper is a moment late - pick it for recording at your monitor's full refresh rate. The pointer is then found in the image itself (as with custom cursors). Windows 10 may show a yellow border around the screen while it records; Windows 11 doesn't. Takes effect with Apply."); }
    group(L"Automation", c1, 374, c1w, 158);
    tip(ctl(L"BUTTON", L"Auto-blur new clips in this folder:", C, lx, 392, 300, 22, IDC_WATCH), L"Watches the folder below: every new video file that appears there (once it's finished writing) is added and blurred automatically with the Clips page's settings. Files already there and finished exports are left alone.");
    tip(ctl(L"EDIT", L"", E, lx, 416, c1w - 28 - 40, 22, IDC_WATCHDIR), L"The folder watched for new clips (by default your save folder, so every saved clip is blurred automatically).");
    ctl(L"STATIC", L"They're blurred with the settings on the Clips page (Blur and Export).", SS_LEFT, lx, 441, c1w - 28, 18, -1);
    tip(ctl(L"BUTTON", L"...", B, c1 + c1w - 14 - 34, 415, 34, 24, IDC_WATCHBR), L"Choose the folder to watch.");
    ctl(L"STATIC", L"", SS_ETCHEDHORZ, lx, 462, c1w - 28, 2, -1);
    tip(ctl(L"BUTTON", L"", B, lx, 468, 190, 28, IDC_EXPLORER), L"Adds (or removes) \"Frame blend with Clipper\" in the right-click menu of video files in Explorer (Windows 11: under \"Show more options\"). Only for your Windows account, no admin rights needed.");
    ctl(L"STATIC", L"Right-click a video in Explorer to send it to Clipper and blur it right away.", SS_LEFT, lx + 202, 466, c1w - 230, 32, -1);
    tip(ctl(L"STATIC", L"Checking this PC's parts...", SS_LEFT | SS_NOTIFY, lx, 500, c1w - 28, 30, IDC_HWINFO), L"Checked every time Clipper opens. NVIDIA: recording with NVENC, blur on the GPU (CUDA). AMD: recording with the Radeon's own hardware encoder (through Windows), blur on the GPU through the AMD driver's HIP runtime (RDNA1 / RX 5000 and newer; older Radeons and Intel blur on the CPU, every thread). The screen is recorded by the GPU it's plugged into.");
    group(L"Audio tracks (each is its own track in the clip)", c2, 56, c2w, 476);
    ctl(L"STATIC", L"Format", L, c2 + 14, 80, 60, 24, -1);
    HWND af = ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, c2 + 80, 80, c2w - 94, 200, IDC_AFMT);
    for (auto s2 : {L"FLAC (lossless, smaller)", L"PCM (lossless, plays anywhere)"}) SendMessageW(af, CB_ADDSTRING, 0, (LPARAM)s2);
    tip(af, L"How audio is stored in clips: FLAC is lossless and about half the size, PCM is lossless and plays in every editor.");
    tip(ctl(L"BUTTON", L"Record the selected track as mono (same sound in both ears)", C, c2 + 14, 462, c2w - 28, 22, IDC_TRKMONO), L"Pick a track above, then tick this to record it in mono: both ears get the same sound. For a mic that only comes in on one side (like input 1 of an audio interface) it keeps the full level. It's baked into the clip, so blurs and exports get it too. Takes effect with Apply.");
    tip(ctl(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | WS_HSCROLL | WS_TABSTOP | LBS_NOINTEGRALHEIGHT | LBS_NOTIFY, c2 + 14, 114, c2w - 28, 342, IDC_TRACKS), L"The audio devices recorded, each as its own track (game/desktop sound, microphone...). Shows what each device really delivers.");
    tip(ctl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, c2 + 14, 492, c2w - 28 - 148, 300, IDC_DEVS), L"Audio devices you can add as a track: outputs record what plays through them, inputs record the microphone.");
    tip(ctl(L"BUTTON", L"Add", B, c2 + c2w - 14 - 140, 491, 68, 26, IDC_ADD), L"Adds the device on the left as a new audio track (after Apply).");
    tip(ctl(L"BUTTON", L"Remove", B, c2 + c2w - 14 - 68, 491, 68, 26, IDC_REM), L"Removes the track selected above (after Apply).");
    tip(boldCtl(ctl(L"BUTTON", L"Apply", B, 12, 542, 150, 32, IDC_APPLY)), L"Saves the recording settings on this page and restarts recording with them (the replay buffer starts empty).");
    ctl(L"STATIC", L"Changes on this page take effect when you press Apply.", L, 172, 542, 500, 32, -1);

    // ================= status line (every page)
    g_ctlGroup = nullptr;
    tip(ctl(L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, 12, 584, R - 12, 48, IDC_STATUS, WS_EX_CLIENTEDGE), L"What Clipper is doing, and the full results of each export (settings used, what was detected). Text can be selected and copied.");
    for (HWND h2 : g_libCtls) ShowWindow(h2, SW_HIDE);
    for (HWND h2 : g_recCtls) ShowWindow(h2, SW_HIDE);
    SendMessageW(H(IDC_TAB_CLIPS), BM_SETCHECK, BST_CHECKED, 0);
}

// ------------------------------------------------------------------ raw mouse movement (also while a game has the focus)
// Games read the mouse as raw counts and hide/lock the pointer, so the cursor position says nothing about turning. Raw input
// with RIDEV_INPUTSINK delivers the same counts to this (background) window: read-only, the standard Windows API, the game is
// untouched. The running totals are stored per captured frame with the cursor data; frame blending uses them for camera turns.
static LRESULT CALLBACK rawWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_INPUT) {
        RAWINPUT ri; UINT sz = sizeof ri;
        if (GetRawInputData((HRAWINPUT)l, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) != (UINT)-1 && ri.header.dwType == RIM_TYPEMOUSE &&
            !(ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) && (ri.data.mouse.lLastX || ri.data.mouse.lLastY)) {
            g_rawX += ri.data.mouse.lLastX; g_rawY += ri.data.mouse.lLastY; g_rawSeen = true;
        }
        if (ri.header.dwType == RIM_TYPEMOUSE && g_rawOn.load(std::memory_order_relaxed)) {   // the pointer, at the mouse's own rate
            POINT p; if (GetCursorPos(&p)) {
                const int64_t t = qpc(); std::lock_guard<std::mutex> lk(g_ptrM);
                const int32_t rx = (int32_t)g_rawX.load(), ry = (int32_t)g_rawY.load();
                if (g_ptrLog.empty() || g_ptrLog.back().x != p.x || g_ptrLog.back().y != p.y || g_ptrLog.back().rx != rx || g_ptrLog.back().ry != ry) {
                    g_ptrLog.push_back({t, (int)p.x, (int)p.y, rx, ry});
                    // 1.48: as far back as a clip reaches (it kept a million reports - ~32 MB - whatever the clip length)
                    const int64_t keep = (int64_t)(std::max(g_ptrKeepSec.load(std::memory_order_relaxed), 60) + 30) * g_freq;
                    while (!g_ptrLog.empty() && (g_ptrLog.size() > 1000000 || t - g_ptrLog.front().t > keep)) g_ptrLog.pop_front();
                }
            }
        }
    }
    if (m == WM_APP + 7) {                                             // rawMouse(): mouse reports on / off
        RAWINPUTDEVICE rid{}; rid.usUsagePage = 0x01; rid.usUsage = 0x02;
        rid.dwFlags = g_rawOn ? RIDEV_INPUTSINK : RIDEV_REMOVE; rid.hwndTarget = g_rawOn ? h : nullptr;
        RegisterRawInputDevices(&rid, 1, sizeof rid);
        if (!g_rawOn) { std::lock_guard<std::mutex> lk(g_ptrM); std::deque<PtrRep>().swap(g_ptrLog); }
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
// 1.48: raw mouse reports (the pointer's path in clips) only while capture runs - they woke Clipper up to 1000 times a
// second and filled a log of up to ~32 MB even with the buffer off
static void rawMouse(bool on) {
    if (on) g_ptrKeepSec = std::max(clipLength(), g_profileMaxLen);
    if (g_rawOn.exchange(on) == on) return;
    if (HWND h = g_rawWnd.load()) PostMessageW(h, WM_APP + 7, 0, 0);
}
static void startRawMouse() {
    std::thread([] {
        WNDCLASSW wc{}; wc.lpfnWndProc = rawWndProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"ClipperRawMouse";
        RegisterClassW(&wc);
        HWND h = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
        if (!h) return;
        g_rawWnd = h; PostMessageW(h, WM_APP + 7, 0, 0);               // (registered now if capture already runs)
        MSG msg; while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }).detach();
}

// how long the engine's own start took, for engine.log: ms from when Windows made the process
static std::string g_startLine; static bool g_startSaid = false;
static void startMark(const char* what) {
    if (g_startSaid) return; FILETIME c, e, k, u, n; if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return; GetSystemTimeAsFileTime(&n);
    auto q = [](FILETIME f) { return (long long)((uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime); }; char b[96]; snprintf(b, sizeof b, "%s%s %lld", g_startLine.empty() ? "" : ", ", what, (q(n) - q(c)) / 10000); g_startLine += b;
}
int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, LPWSTR, int show) {
    // the NVIDIA driver's compiled-kernel cache: big enough to keep Clipper's blur (it's rebuilt only when Clipper changes)
    { wchar_t v[32]; if (!GetEnvironmentVariableW(L"CUDA_CACHE_MAXSIZE", v, 32)) SetEnvironmentVariableW(L"CUDA_CACHE_MAXSIZE", L"4294967296"); }
    { int argc = 0; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc); const bool w = argv && argc == 3 && !wcscmp(argv[1], L"--blur-worker"); const std::wstring job = w ? argv[2] : L"";
      const bool prep = argv && argc == 2 && !wcscmp(argv[1], L"--gpu-prepare");   // the blur's kernels compiled by an AMD or Intel driver, and kept (hwCheckAsync)
      if (argv) LocalFree(argv); if (w) return bp::workerMain(job);
      if (prep) { ClRt& R = clRt(); if (R.ok) { R.cacheDir = clCacheDir(); ClRt::Module m; R.makeModule(&m); } return 0; } }   // one blur, in its own process (blurproc.h)
    g_blendExec = bp::run; bp::g_capturing = [] { return g_rec.run.load() || recOn(); };
    g_blendNote = [](const std::wstring& m) { postStatus(m); };
    std::vector<std::wstring> startPaths;                           // "Clipper.exe --blend <files>" (Explorer menu)
    { int argc = 0; LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc); bool bl = false;
      for (int i = 1; argv && i < argc; i++) {
          if (!_wcsicmp(argv[i], L"--engine") && i + 1 < argc) { g_engine = true; g_engToken = argv[++i]; continue; }
          if (!_wcsicmp(argv[i], L"--blur-dir") && i+1<argc) {g_blurDir=argv[++i];continue;}
          if (!_wcsicmp(argv[i], L"--mix-clips")) { g_mixClips = true; continue; }
          if (!_wcsicmp(argv[i], L"--clip-only")) { g_clipOnly = true; continue; }
          if (!_wcsicmp(argv[i], L"--blend")) bl = true; else if (bl) startPaths.push_back(argv[i]); }
      if (argv) LocalFree(argv); }
    if (g_engine) { SetUnhandledExceptionFilter(engCrash); std::set_terminate(engAbort); }
    HANDLE mtx = CreateMutexW(nullptr, TRUE, L"Clipper_single_instance");
    if (GetLastError() == ERROR_ALREADY_EXISTS && g_engine) return 3;   // engine mode: the classic Clipper window is open
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND o = nullptr; for (int i = 0; i < 50 && !(o = FindWindowW(L"ClipperWnd", nullptr)); i++) Sleep(100);   // it may be starting up too
        if (o) { if (!startPaths.empty()) sendPathsTo(o, startPaths); ShowWindow(o, SW_RESTORE); SetForegroundWindow(o); }
        return 0;
    }
    startMark("main"); CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq = f.QuadPart;
    startRawMouse();
    // Keep frame pacing exact while minimized (no EcoQoS / timer coalescing on Windows 11)
    PROCESS_POWER_THROTTLING_STATE pt{}; pt.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    pt.ControlMask = 0x1 /*EXECUTION_SPEED*/ | 0x4 /*IGNORE_TIMER_RESOLUTION*/; pt.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &pt, sizeof pt);
    INITCOMMONCONTROLSEX ic{sizeof ic, ICC_HOTKEY_CLASS | ICC_STANDARD_CLASSES | ICC_BAR_CLASSES | ICC_LISTVIEW_CLASSES}; InitCommonControlsEx(&ic);   // bar classes: trackbar, tooltips
    // Interrupted staging files may be the only surviving copies.
    CP<IMMDeviceEnumerator> devEnum; DevNotify* notify = new DevNotify();
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&devEnum)))
        devEnum->RegisterEndpointNotificationCallback(notify);

    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring exeIni = exe; exeIni = exeIni.substr(0, exeIni.find_last_of(L'\\')) + L"\\clipper.ini";
    PWSTR ad = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &ad))) {
        std::wstring d = std::wstring(ad) + L"\\Clipper"; CoTaskMemFree(ad);
        SHCreateDirectoryExW(nullptr, d.c_str(), nullptr);
        g_ini = d + L"\\clipper.ini";
        if (GetFileAttributesW(g_ini.c_str()) == INVALID_FILE_ATTRIBUTES) CopyFileW(exeIni.c_str(), g_ini.c_str(), TRUE); // migrate old settings
    } else g_ini = exeIni;
    startMark("devices"); loadSettings(g_set);
    { wchar_t by[16]; if (!GetPrivateProfileStringW(L"clipper", L"saved_by", L"", by, 16, g_ini.c_str()) && GetFileAttributesW(g_ini.c_str()) != INVALID_FILE_ATTRIBUTES) saveSettings(g_set); }
    for (int i = 1; i <= 3; i++) ensureBlurConfig(i);   // standalone: Blur-format settings always exist in %APPDATA%\\Clipper

    UINT sysDpi = windowDpi(nullptr); g_dpi = sysDpi / 96.0; g_font = makeFont(sysDpi); g_fontBold = makeBold(g_font);

    WNDCLASSW wc{}; wc.lpfnWndProc = WndProc; wc.hInstance = hi; wc.lpszClassName = L"ClipperWnd";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW); wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(1));
    RegisterClassW(&wc);
    { WNDCLASSW pc{}; pc.lpfnWndProc = PaneProc; pc.hInstance = hi; pc.lpszClassName = L"ClipperPane"; pc.hCursor = LoadCursor(nullptr, IDC_ARROW); RegisterClassW(&pc);
      pc.lpfnWndProc = WaveProc; pc.lpszClassName = L"ClipperWave"; RegisterClassW(&pc); }   // editor video panes, waveform
    DWORD ws = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT rc{0, 0, S(kClientW), S(kClientH)}; AdjustWindowRect(&rc, ws, FALSE);
    g_wnd = CreateWindowW(L"ClipperWnd", L"Clipper", ws, CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, hi, nullptr);
    startMark("settings"); buildUI(); startMark("controls");
    { UINT d = windowDpi(g_wnd); if (d != sysDpi) applyDpi(d, nullptr); }   // opened on a monitor with other scaling
    DragAcceptFiles(g_wnd, TRUE);                                              // drop clips on the window to frame blend them
    ChangeWindowMessageFilterEx(g_wnd, WM_DROPFILES, MSGFLT_ALLOW, nullptr);   // still works if Clipper runs as admin
    ChangeWindowMessageFilterEx(g_wnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(g_wnd, 0x0049 /* WM_COPYGLOBALDATA */, MSGFLT_ALLOW, nullptr);
    fillControls(); startMark("filled");
    syncOpts(); refreshQueue(); updateClipButton(); updateExplorerButton(); edTrackBoxes(); edLabels();
    if (!g_engine) ShowWindow(g_wnd, show);
    startMark("lists");
    if (g_engine) {                                                     // the app's window has its settings before the capture and its encoder are up
        engStart(); engSection(0, "ctl", engControls()); engSection(4, "misc", engMisc()); startMark("answered");
    }
    applyAndStart(true); startMark("capture asked for");
    if (auto f = (HPOWERNOTIFY(WINAPI*)(HANDLE, DWORD))(void*)GetProcAddress(GetModuleHandleW(L"user32.dll"), "RegisterSuspendResumeNotification")) f(g_wnd, 0);   // (modern standby tells only those who ask)
    adoptBuffers(); recoverRecordings();
    { QItem q; const bool again = blurRecover(q) && !g_clipOnly; sessionLoad(again ? &q : nullptr); }
    watchStart(); explorerMenuFix();
    hwCheckAsync();                                                    // GPU / CPU: shown on the Recording page
    wavTempCleanup();                                                  // WAVs of clips no longer in the save folder: gone
    resolveFixWatch();                                                 // "Clipper Fix Audio" requests from Resolve
    if (!startPaths.empty()) addPaths(startPaths, true, false);      // opened from the Explorer menu: blend right away

    startMark("ready"); g_startSaid = true; if (g_engine) { fprintf(stderr, "start (ms): %s\n", g_startLine.c_str()); fflush(stderr); }
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (g_engine) engHeard(m);
        if (resolveKey(m)) continue;                                   // the "To DaVinci" shortcut (Clipper in front only)
        if (edKey(m)) continue;                                        // editor shortcuts
        if (!IsDialogMessageW(g_wnd, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    watchStop();
    engQuitWatch48();
    g_view48.stop();                                                   // (however it closes: done within seconds)
    g_blendCancel = true; if (g_blendThread.joinable()) g_blendThread.join();   // stops within a frame, removes the partial file
    if (recOn()) recStop(L"Clipper was closed",true);                     // saved below (g_saving) before Clipper exits
    g_meterMon.stop();
    g_rec.stop();
    for (int i = 0; i < 72000 && g_saving > 0; i++) Sleep(50);  // let in-flight saves finish (even to a slow drive; a long recording: up to an hour)
    if (devEnum) devEnum->UnregisterEndpointNotificationCallback(notify);
    notify->Release();
    CloseHandle(mtx);
    return 0;
}
