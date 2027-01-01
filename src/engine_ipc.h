// Clipper's engine mode (Clipper.exe --engine <token>): everything Clipper does - recording, the replay buffer, hotkeys, the
// queue, blending, exports, the editor and the library - runs exactly as in the classic window, but the window stays hidden
// and a separate app draws the interface. That app talks to the engine through:
//   stdin   one command per line, tab separated, UTF-8 (\t \n \\ escaped)
//   stdout  one JSON object per line: only the parts of the state that changed
//   shared memory "Local\ClipperEngine-<token>": the latest editor frames and the live blend output (seqlock slots)
// The engine is the only source of truth: a command runs the same code a click in the classic window runs.
#pragma once
#include <string>
#include <map>
#include <set>

#define WM_ENGINE_CMD (WM_APP + 60)
static std::wstring g_engToken;
static std::mutex g_engOutMtx;
static std::map<int, std::wstring> g_tipText;                    // tooltip per control id (sent once)

// ---- output
static void engWrite(const std::string& s) {
    std::lock_guard<std::mutex> l(g_engOutMtx);
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE); if (!h || h == INVALID_HANDLE_VALUE) return;
    std::string line = s; line += '\n'; DWORD w = 0;
    if (!WriteFile(h, line.data(), (DWORD)line.size(), &w, nullptr)) {   // the app is gone: so is the engine
        if (g_wnd) PostMessageW(g_wnd, WM_CLOSE, 0, 0);
    }
}
static void jEsc(std::string& o, const std::wstring& w) {
    o += '"';
    const std::string u = utf8(w);
    for (unsigned char c : u) {
        switch (c) {
        case '"': o += "\\\""; break; case '\\': o += "\\\\"; break; case '\n': o += "\\n"; break; case '\r': break; case '\t': o += "\\t"; break;
        default: if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; } else o += (char)c;
        }
    }
    o += '"';
}
static std::string jS(const std::wstring& w) { std::string o; jEsc(o, w); return o; }
static std::string jD(double v) { char b[40]; if (!std::isfinite(v)) return "0"; snprintf(b, sizeof b, "%.4f", v); std::string s = b; while (s.size() > 1 && s.back() == '0') s.pop_back(); if (!s.empty() && s.back() == '.') s.pop_back(); return s; }

// ---- shared memory frames: slot 0 the clip, 1 the blur preview, 2 the live blend output, 3 the second place Turbo is at
#pragma pack(push, 1)
struct EngSlot { volatile LONG seq; volatile LONG taken; int32_t w, h, pitch, fmt; int64_t t; uint32_t cap; int32_t item; uint8_t pad[24]; };   // 64 bytes, then NV12 pixels. item: the clip it's of (its id in the list; 0: none's, -1: not one to show)
static_assert(sizeof(EngSlot) == 64, "shared with the app");
#pragma pack(pop)
static const size_t kEngSlotBytes[3] = {4u << 20, 4u << 20, 24u << 20};   // 24 MB: up to 4096 x 4096 NV12
static uint8_t* g_engShm = nullptr;
static EngSlot* engSlot(int i) { if (!g_engShm) return nullptr; size_t o = 0; for (int k = 0; k < i; k++) o += kEngSlotBytes[k]; return (EngSlot*)(g_engShm + o); }
static void engShmOpen() {
    size_t total = 0; for (size_t b : kEngSlotBytes) total += b;
    HANDLE m = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_RESERVE, 0, (DWORD)total, (L"Local\\ClipperEngine-" + g_engToken).c_str());
    if (!m) return;
    g_engShm = (uint8_t*)MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, total);
    if (!g_engShm) return;
    for (int i = 0; i < 3; i++) {                                   // headers committed now; pixels only when a frame needs them
        EngSlot* s = engSlot(i); VirtualAlloc(s, 4096, MEM_COMMIT, PAGE_READWRITE); s->cap = (uint32_t)(kEngSlotBytes[i] - sizeof(EngSlot)); s->taken = 0;
    }
}
// NV12 (y rows of w bytes at pitch, then uv rows) into a slot; readers retry while seq is odd or changed under them
static void engPublish(int i, const uint8_t* y, const uint8_t* uv, int pitch, int w, int h, int64_t t, int item) {
    EngSlot* s = engSlot(i); if (!s || w <= 0 || h <= 0) return;
    const size_t need = (size_t)w * h * 3 / 2; if (need > s->cap) return;
    uint8_t* px = (uint8_t*)(s + 1);
    VirtualAlloc(s, sizeof(EngSlot) + need, MEM_COMMIT, PAGE_READWRITE);
    InterlockedIncrement(&s->seq);                                  // odd: being written
    for (int r = 0; r < h; r++) memcpy(px + (size_t)r * w, y + (size_t)r * pitch, (size_t)w);
    uint8_t* puv = px + (size_t)w * h;
    for (int r = 0; r < h / 2; r++) memcpy(puv + (size_t)r * w, uv + (size_t)r * pitch, (size_t)w);
    s->w = w; s->h = h; s->pitch = w; s->fmt = 0; s->t = t; s->item = item;
    MemoryBarrier();
    InterlockedIncrement(&s->seq);                                  // even: complete
}
// The screen view's pictures (finished pixels, at the view's size) have a memory of their own: the last eight, each with the time
// its frame was captured. The app shows them by those times, one per refresh of its monitor.
#pragma pack(push, 4)
struct ViewBuf { volatile LONG seq, n; int32_t w, h; int64_t t, done; int32_t pad[8]; };   // seq odd: being written; n: which picture (1, 2, 3...); done: when it was ready
// locked: pictures are being taken for the app's refreshes. at / every (written by the app): when a frame must be captured to be ready
// just as the monitor needs it, and the time from one refresh to the next
struct ViewShm { volatile LONG n, locked; volatile int64_t at, every; int32_t pad[10]; ViewBuf b[8]; };
#pragma pack(pop)
static_assert(sizeof(ViewBuf) == 64 && sizeof(ViewShm) == 576, "shared with the app");
static const size_t kViewHead = 4096, kViewBuf = 3840u * 2160 * 4;
static ViewShm* g_viewShm = nullptr;
// The frame to take for the next refresh the app shows: 1 this one, 0 not yet, -1 the app's refreshes don't say (another rate,
// no preview on its surface): evenly spaced ones then (PvGate).
static int viewDue(int64_t t, int64_t& last, int64_t period, int64_t frame) {
    if (!g_viewShm) return -1;
    const int64_t at = g_viewShm->at, every = g_viewShm->every;
    const int64_t steps = every > 0 ? (period + every / 2) / every : 0;
    const bool can = steps > 0 && period * 2 >= frame * 3 && std::llabs(steps * every - period) * 33 < period && std::llabs(t - at) < g_freq / 2;
    if (g_viewShm->locked != (LONG)can) InterlockedExchange(&g_viewShm->locked, can);
    if (!can) { last = 0; return -1; }
    if (!last || t - last > g_freq / 2) { last = t; return 1; }
    const int64_t want = last + steps * every, off = want - at;       // (the refresh nearest to one step after the last)
    const int64_t due = at + (off >= 0 ? (off + every / 2) / every : -((-off + every / 2) / every)) * every;
    if (t + frame <= due) return 0;                                    // (the last one before it: the next would come too late)
    last = t - due < steps * every / 2 ? due : t;
    return 1;
}
static void engViewOpen() {
    const size_t total = kViewHead + 8 * kViewBuf;                    // (reserved; memory is used only for pictures as big as they are)
    HANDLE m = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_RESERVE, 0, (DWORD)total, (L"Local\\ClipperView-" + g_engToken).c_str());
    void* p = m ? MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, total) : nullptr;
    if (p && VirtualAlloc(p, kViewHead, MEM_COMMIT, PAGE_READWRITE)) g_viewShm = (ViewShm*)p;
}
static void engPublishView(const uint8_t* src, int pitch, int w, int h, int64_t t) {
    static std::mutex mu; std::lock_guard<std::mutex> l(mu);          // (the recorder's sender and the view's own capture take over from each other)
    const size_t need = (size_t)w * h * 4; if (!g_viewShm || w <= 0 || h <= 0 || need > kViewBuf) return;
    // enough of them for the time the app holds pictures back to show them evenly, no more memory than that
    const int keep = std::clamp(4 + g_pvMhz.load(std::memory_order_relaxed) / 30000, 5, 8);
    const LONG n = g_viewShm->n + 1; const int i = (int)(n % keep); ViewBuf& b = g_viewShm->b[i];
    uint8_t* px = (uint8_t*)g_viewShm + kViewHead + (size_t)i * kViewBuf;
    if (!VirtualAlloc(px, need, MEM_COMMIT, PAGE_READWRITE)) return;
    InterlockedIncrement(&b.seq);
    for (int r = 0; r < h; r++) memcpy(px + (size_t)r * w * 4, src + (size_t)r * pitch, (size_t)w * 4);
    b.n = n; b.w = w; b.h = h; b.t = t; b.done = qpc();
    InterlockedIncrement(&b.seq);
    InterlockedExchange(&g_viewShm->n, n);
}
// at: the moment of the clip it shows, in seconds (-1: not known). The app keeps whichever picture is nearer to where the playhead is
static void engPublishSmall(int i, const SmallFrame* f, int item = 0, double at = -1) {
    EngSlot* s = engSlot(i); if (!s) return;
    if (!f || f->w <= 0) { InterlockedIncrement(&s->seq); s->w = s->h = 0; MemoryBarrier(); InterlockedIncrement(&s->seq); return; }
    engPublish(i, f->y.data(), f->uv.data(), f->w, f->w, f->h, at < 0 ? 0 : (int64_t)std::llround(at * 1e6) + 1, item);
}

static void engLiveClear() { if (g_engine && !g_capView) engPublishSmall(2, nullptr); }   // a blur begins: nothing of the last one

// ---- state snapshots (sent when they change)
static std::string g_engLast[7];
static bool engSection(int k, const char* name, const std::string& body) {
    if (body == g_engLast[k]) return false;
    g_engLast[k] = body;
    engWrite(std::string("{\"") + name + "\":" + body + "}"); return true;
}
static std::wstring winText(HWND h) { int n = GetWindowTextLengthW(h); std::wstring s((size_t)std::max(0, n), L'\0'); if (n > 0) GetWindowTextW(h, &s[0], n + 1); return s; }
static bool styleVisible(HWND h) { for (HWND p = h; p && p != g_wnd; p = GetParent(p)) if (!(GetWindowLongW(p, GWL_STYLE) & WS_VISIBLE)) return false; return true; }
static std::string engControls() {
    std::string o = "[";
    bool first = true;
    for (HWND c = GetWindow(g_wnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        const int id = GetDlgCtrlID(c); if (id <= 0 || id == IDC_QUEUE || id == IDL_LIST || id == IDE_PANE0 || id == IDE_PANE1 || id == IDE_WAVE) continue;
        wchar_t cls[40] = {}; GetClassNameW(c, cls, 40);
        const LONG st = GetWindowLongW(c, GWL_STYLE);
        std::string e = "{\"i\":" + std::to_string(id);
        if (!_wcsicmp(cls, L"Button")) {
            const int bt = st & BS_TYPEMASK;
            if (bt == BS_GROUPBOX) continue;
            const bool chk = bt == BS_CHECKBOX || bt == BS_AUTOCHECKBOX || bt == BS_RADIOBUTTON || bt == BS_AUTORADIOBUTTON || bt == BS_3STATE || bt == BS_AUTO3STATE || (st & BS_PUSHLIKE);
            e += ",\"c\":\"" + std::string(chk ? "k" : "b") + "\",\"t\":" + jS(winText(c));
            if (chk) e += ",\"k\":" + std::to_string((int)SendMessageW(c, BM_GETCHECK, 0, 0));
        } else if (!_wcsicmp(cls, L"Edit")) {
            e += ",\"c\":\"e\",\"t\":" + jS(winText(c)) + ",\"n\":" + std::to_string((st & ES_NUMBER) ? 1 : 0);
        } else if (!_wcsicmp(cls, L"ComboBox")) {
            const int n = (int)SendMessageW(c, CB_GETCOUNT, 0, 0), sel = (int)SendMessageW(c, CB_GETCURSEL, 0, 0);
            e += ",\"c\":\"c\",\"s\":" + std::to_string(sel) + ",\"o\":[";
            for (int k = 0; k < n; k++) { int L = (int)SendMessageW(c, CB_GETLBTEXTLEN, k, 0); std::wstring t((size_t)std::max(0, L), L'\0'); if (L > 0) SendMessageW(c, CB_GETLBTEXT, k, (LPARAM)&t[0]); if (k) e += ','; e += jS(t); }
            e += "],\"ed\":" + std::to_string((st & 3) == CBS_DROPDOWN ? 1 : 0);
            if ((st & 3) == CBS_DROPDOWN) e += ",\"t\":" + jS(winText(c));
        } else if (!_wcsicmp(cls, L"ListBox")) {
            const int n = (int)SendMessageW(c, LB_GETCOUNT, 0, 0), sel = (int)SendMessageW(c, LB_GETCURSEL, 0, 0);
            e += ",\"c\":\"l\",\"s\":" + std::to_string(sel) + ",\"o\":[";
            for (int k = 0; k < n; k++) { int L = (int)SendMessageW(c, LB_GETTEXTLEN, k, 0); std::wstring t((size_t)std::max(0, L), L'\0'); if (L > 0) SendMessageW(c, LB_GETTEXT, k, (LPARAM)&t[0]); if (k) e += ','; e += jS(t); }
            e += "]";
        } else if (!_wcsicmp(cls, L"Static")) {
            e += ",\"c\":\"s\",\"t\":" + jS(winText(c));
        } else if (!_wcsicmp(cls, TRACKBAR_CLASSW)) {
            e += ",\"c\":\"r\",\"p\":" + std::to_string((int)SendMessageW(c, TBM_GETPOS, 0, 0)) + ",\"mx\":" + std::to_string((int)SendMessageW(c, TBM_GETRANGEMAX, 0, 0));
        } else if (!_wcsicmp(cls, HOTKEY_CLASSW)) {
            e += ",\"c\":\"h\",\"p\":" + std::to_string((int)SendMessageW(c, HKM_GETHOTKEY, 0, 0));
        } else if (!_wcsicmp(cls, WC_LISTVIEWW) && id == IDE_TRKLIST) {
            continue;                                                // tracks: in the editor section
        } else continue;
        e += ",\"e\":" + std::to_string(IsWindowEnabled(c) ? 1 : 0) + ",\"v\":" + std::to_string(styleVisible(c) ? 1 : 0) + "}";
        if (!first) o += ','; first = false; o += e;
    }
    return o + "]";
}
static std::string engQueue() {
    std::vector<int> sel = queueSelIds();
    std::string o = "{\"sel\":[";
    for (size_t i = 0; i < sel.size(); i++) { if (i) o += ','; o += std::to_string(sel[i]); }
    o += "],\"items\":[";
    std::lock_guard<std::mutex> l(g_qMtx);
    bool first = true;
    for (int id : g_lbIds) for (auto& q : g_queue) if (q.id == id) {
        if (!first) o += ','; first = false;
        o += "{\"id\":" + std::to_string(q.id) + ",\"p\":" + jS(q.path) + ",\"o\":" + jS(q.out) + ",\"s\":" + std::to_string(q.state) + ",\"g\":" + jD(q.prog) +
             ",\"n\":" + jS(q.note) + ",\"a\":" + jD(q.tIn) + ",\"b\":" + jD(q.tOut) + ",\"bl\":" + std::to_string(q.blur ? 1 : 0) + ",\"f\":" + std::to_string(q.fps) + (q.state == Q_RUN && !q.made.empty() ? ",\"mk\":\"" + q.made + "\"" : std::string()) + "}";
    }
    return o + "]}";
}
static std::wstring engPaneHint(int i) {                             // the same words the classic panes show
    const int k = g_ed.play == 2 ? g_ed.pvFrame : edPvIndexAt(edPosT());
    if (!g_ed.active) return i == 0 ? L"Drop a video anywhere on this window, or pick a clip above." : L"";
    if (i == 0) return g_ed.dur > 0 ? L"" : g_ed.loading ? L"Loading..." : L"This clip can't be opened.";
    if (k >= 0) return L"";
    if (g_ed.rendering) return fmt(L"Rendering the preview... %d%%", g_ed.prevPct);
    if (g_ed.pv && !g_ed.pv->blurred.empty()) return fmt(L"The preview covers %.2f - %.2f s. Press Preview blur (P) to render this spot.", g_ed.pv->t0, g_ed.pv->t0 + g_ed.pv->blurred.size() / g_ed.pv->outFps);
    return L"Press Preview blur (P) to render 2.5 s of blur around this spot with your current settings.";
}
static int g_engWaveSent = -1;
static std::string engEditor() {
    std::string o = "{\"a\":" + std::to_string(g_ed.active ? 1 : 0);
    if (g_ed.active) {
        BlendOpts opt; std::wstring custom;
        { std::lock_guard<std::mutex> l(g_qMtx); opt=g_opts;
          for(auto& q:g_queue) if(q.id==g_ed.itemId){custom=q.customName;break;} }
        auto stem=baseName(g_ed.path); stem=stem.substr(0,stem.find_last_of(L'.'));
        std::wstring extra=g_ed.mute.empty()?L"":L"muted";
        if(presetMb(opt.preset)>0) extra+=(extra.empty()?L"":L", ")+presetTag(opt.preset);
        if(opt.k4) extra+=(extra.empty()?L"":L", ")+std::wstring(L"4K");
        const int format=opt.ftype>=0?kFileTypes[opt.ftype].fmt:presetMb(opt.preset)>0?FMT_MP4:FMT_MKV;
        const auto suggested=stem+blurSuffix(opt,g_ed.tIn>0||g_ed.tOut>0,opt.pathDebug,extra.c_str())+fmtExt(format);
        o += ",\"customName\":"+jS(custom)+",\"suggested\":"+jS(suggested);
        o += ",\"id\":" + std::to_string(g_ed.itemId) + ",\"p\":" + jS(g_ed.path) + ",\"d\":" + jD(g_ed.dur) + ",\"r\":" + jD(g_ed.R) + ",\"fps\":" + std::to_string(g_ed.fps) +
             ",\"pos\":" + std::to_string(g_ed.pos) + ",\"n\":" + std::to_string((int)g_ed.thumbs.size()) + ",\"in\":" + jD(g_ed.tIn) + ",\"out\":" + jD(g_ed.tOut) +
             ",\"pl\":" + std::to_string(g_ed.play) + ",\"q\":" + std::to_string(g_ed.quarter ? 1 : 0) + ",\"rn\":" + std::to_string(g_ed.rendering ? 1 : 0) + ",\"pp\":" + std::to_string(g_ed.prevPct) +
             ",\"ld\":" + std::to_string(g_ed.loading ? 1 : 0) + ",\"gd\":" + std::to_string(g_ed.gopsDone) + ",\"gt\":" + std::to_string(g_ed.gopsTotal) + ",\"wl\":" + std::to_string(g_ed.waveLoading ? 1 : 0) +
             ",\"ts\":" + std::to_string(g_trkSel);
        if (g_ed.pv && !g_ed.pv->blurred.empty()) o += ",\"pv0\":" + jD(g_ed.pv->t0) + ",\"pv1\":" + jD(g_ed.pv->t0 + g_ed.pv->blurred.size() / g_ed.pv->outFps);
        o += ",\"tr\":[";
        for (size_t i = 0; i < g_ed.tracks.size(); i++) {
            const EdTrack& t = g_ed.tracks[i]; if (i) o += ',';
            o += "{\"n\":" + std::to_string(t.num) + ",\"nm\":" + jS(t.name) + ",\"gain\":" + std::to_string(trackLevel(g_ed.levels,t.num)) + ",\"m\":" + std::to_string(edMuted(t.num) ? 1 : 0) + ",\"mo\":" + std::to_string(edMono(t.num) ? 1 : 0) + ",\"la\":" + std::to_string(g_ed.levels.late.count(t.num) ? g_ed.levels.late[t.num] : 0) + ",\"dc\":" + std::to_string(t.decodable ? 1 : 0) + "}";
        }
        o += "]";
    }
    o += ",\"msg\":" + jS(g_ed.msg) + ",\"h0\":" + jS(engPaneHint(0)) + ",\"h1\":" + jS(engPaneHint(1)) + "}";
    return o;
}
static std::string engLibrary() {
    std::string o = "{\"a\":" + std::to_string(g_lib.active ? 1 : 0) + ",\"gen\":" + std::to_string(g_lib.gen) + ",\"items\":[";
    HWND lv = H(IDL_LIST); const int n = lv ? ListView_GetItemCount(lv) : 0;
    for (int r = 0; r < n; r++) {                                   // in the list's order (search applied)
        LVITEMW li{}; li.mask = LVIF_PARAM | LVIF_STATE; li.stateMask = LVIS_SELECTED; li.iItem = r;
        if (!ListView_GetItem(lv, &li) || li.lParam < 0 || li.lParam >= (LPARAM)g_lib.all.size()) continue;
        const LibItem& it = g_lib.all[(size_t)li.lParam];
        ULARGE_INTEGER u; u.LowPart = it.mt.dwLowDateTime; u.HighPart = it.mt.dwHighDateTime;
        const int64_t unix = (int64_t)(u.QuadPart / 10000000ULL) - 11644473600LL;
        if (r) o += ',';
        o += "{\"x\":" + std::to_string((int)li.lParam) + ",\"p\":" + jS(it.path) + ",\"z\":" + std::to_string(it.size) + ",\"m\":" + std::to_string(unix) +
             ",\"d\":" + jD(it.dur) + ",\"f\":" + jD(it.fps) + ",\"s\":" + std::to_string((li.state & LVIS_SELECTED) ? 1 : 0) + "}";
    }
    return o + "]}";
}
static std::string engMisc() {
    return "{\"rec\":" + std::to_string(recOn() ? 1 : 0) + ",\"pending\":" + std::to_string(g_recPending ? 1 : 0) + ",\"clip\":" + std::to_string(g_set.clipping ? 1 : 0) + ",\"starting\":" + std::to_string(g_set.clipping && !g_rec.run ? 1 : 0) + ",\"page\":" + std::to_string(g_page) +
           ",\"status\":" + jS(winText(H(IDC_STATUS))) + ",\"live\":" + std::to_string(g_liveTap.intervalMs.load()) + ",\"gcap\":" + std::to_string(g_gsActive.load()) + ",\"noblur\":" + std::to_string(noBlurGpu() ? 1 : 0) + "}";
}
static void engTips() {
    std::string o = "{";
    bool first = true;
    for (auto& kv : g_tipText) { if (!first) o += ','; first = false; o += "\"" + std::to_string(kv.first) + "\":" + jS(kv.second); }
    engWrite("{\"tips\":" + o + "}}");
}
static void engWave() {                                               // the waveform: once per clip, when it has loaded
    if (!g_ed.active || g_ed.waveLoading) return;
    const int key = g_ed.gen * 64 + (int)g_ed.tracks.size();
    if (key == g_engWaveSent) return;
    g_engWaveSent = key;
    std::string o = "{\"wave\":{\"id\":" + std::to_string(g_ed.itemId) + ",\"per\":" + std::to_string(kEnvPerSec) + ",\"tr\":[";
    for (size_t i = 0; i < g_ed.tracks.size(); i++) {
        if (i) o += ','; o += "[";
        const auto& env = g_ed.tracks[i].env;
        for (size_t k = 0; k < env.size(); k++) { if (k) o += ','; char b[12]; snprintf(b, sizeof b, "%.3g", env[k]); o += b; }
        o += "]";
    }
    engWrite(o + "]}}");
}
static void engSharpTick();
// clips in the list whose file is gone (recycled from the library, deleted in Explorer) come off the list - checked once a second, on a
// thread of its own: asking about a file on a network drive that's away takes up to a minute, and everything here waited for it
static std::mutex g_goneM; static std::vector<std::pair<int, std::wstring>> g_goneAsk; static std::vector<int> g_goneIds; static std::atomic<bool> g_goneBusy{false};
static void pruneMissing() {
    std::vector<int> gone; { std::lock_guard<std::mutex> l(g_goneM); gone.swap(g_goneIds); }
    if (!g_goneBusy) {
        std::vector<std::pair<int, std::wstring>> v;
        { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.state != Q_RUN && !(q.state == Q_DONE && q.delAfter)) v.push_back({q.id, q.path}); }
        if (!v.empty()) { g_goneBusy = true; std::thread([v = std::move(v)] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST); std::vector<int> out;
            for (auto& e : v) if (GetFileAttributesW(e.second.c_str()) == INVALID_FILE_ATTRIBUTES) { const DWORD er = GetLastError(); if (er == ERROR_FILE_NOT_FOUND || er == ERROR_PATH_NOT_FOUND) out.push_back(e.first); }
            { std::lock_guard<std::mutex> l(g_goneM); g_goneIds.insert(g_goneIds.end(), out.begin(), out.end()); } g_goneBusy = false; if (!out.empty() && g_wnd) PostMessageW(g_wnd, WM_NULL, 0, 0); }).detach(); }
    }
    if (gone.empty()) return;
    if (g_ed.active && std::find(gone.begin(), gone.end(), g_ed.itemId) != gone.end()) closeEditor();
    { std::lock_guard<std::mutex> l(g_qMtx);
      for (size_t i = g_queue.size(); i-- > 0;) if (g_queue[i].state != Q_RUN && std::find(gone.begin(), gone.end(), g_queue[i].id) != gone.end()) g_queue.erase(g_queue.begin() + (ptrdiff_t)i); }
    refreshQueue();
    status(fmt(L"Took %d clip%s off the list - the file is gone (deleted or moved).", (int)gone.size(), gone.size() == 1 ? L"" : L"s"));
}
static bool g_meters=false, g_ramShown=false;                          // the app is showing: level meters; the buffer's memory in use
// Meters for tracks that aren't being captured yet (just added, reordered or not applied, or the buffer is off): their devices are
// listened to directly while the app shows meters, so a microphone's level is there before Apply. Nothing is kept, and the devices
// are let go as soon as the page closes or the recorder takes over.
struct MeterMon {
    std::mutex m; std::vector<std::wstring> want; std::map<std::wstring,int> lvl; std::thread th; std::atomic<bool> live{false};
    void set(std::vector<std::wstring> w) {
        { std::lock_guard<std::mutex> l(m); want=std::move(w); if(want.empty()) lvl.clear(); if(want.empty()||live) return; live=true; }
        if(th.joinable()) th.join();
        th=std::thread([this]{ loop(); });
    }
    int level(const std::wstring& s) { std::lock_guard<std::mutex> l(m); auto it=lvl.find(s); return it==lvl.end()?0:it->second; }
    void stop() { set({}); if(th.joinable()) th.join(); }
    void loop() {
        CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        {
            struct Dev { CP<IAudioClient> ac; CP<IAudioCaptureClient> cc; int fmt=AC_F32,ch=2,bits=32; ULONGLONG retry=0; unsigned gen=0; };
            std::map<std::wstring,Dev> devs; CP<IMMDeviceEnumerator> en;
            CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,__uuidof(IMMDeviceEnumerator),(void**)&en);
            for(;;){
                std::vector<std::wstring> w;
                { std::lock_guard<std::mutex> l(m); if(want.empty()||!en){ live=false; break; } w=want; }
                for(auto it=devs.begin();it!=devs.end();) if(std::find(w.begin(),w.end(),it->first)==w.end()) it=devs.erase(it); else ++it;
                for(auto& spec:w){
                    Dev& d=devs[spec];
                    const int flow=spec==L"out:default"?0:spec==L"in:default"?1:-1;
                    if(flow>=0&&d.cc&&d.gen!=g_defGen[flow].load()){ d.cc.reset(); d.ac.reset(); d.retry=0; }   // Windows' default changed
                    if(!d.cc&&GetTickCount64()>=d.retry){
                        d.retry=GetTickCount64()+1000; if(flow>=0) d.gen=g_defGen[flow].load();
                        bool loop=false; std::wstring name; CP<IMMDevice> dev; dev.p=openAudioDevice(en,spec,loop,name); WAVEFORMATEX* wf=nullptr;
                        if(dev&&SUCCEEDED(dev->Activate(__uuidof(IAudioClient),CLSCTX_ALL,nullptr,(void**)&d.ac))&&SUCCEEDED(d.ac->GetMixFormat(&wf))&&
                           SUCCEEDED(d.ac->Initialize(AUDCLNT_SHAREMODE_SHARED,loop?AUDCLNT_STREAMFLAGS_LOOPBACK:0,2000000,0,wf,nullptr))){
                            const bool f=wf->wFormatTag==WAVE_FORMAT_IEEE_FLOAT||(wf->wFormatTag==WAVE_FORMAT_EXTENSIBLE&&((WAVEFORMATEXTENSIBLE*)wf)->SubFormat.Data1==3);
                            d.bits=wf->wBitsPerSample; d.ch=std::max<int>(1,wf->nChannels); d.fmt=f?AC_F32:d.bits==16?AC_S16:d.bits==24?AC_S24:AC_S32;
                            if(FAILED(d.ac->GetService(__uuidof(IAudioCaptureClient),(void**)&d.cc))||FAILED(d.ac->Start())) d.cc.reset();
                        }
                        if(wf) CoTaskMemFree(wf);
                        if(!d.cc) d.ac.reset();
                    }
                    double peak=0; UINT32 pk=0; HRESULT hr=S_OK;
                    if(d.cc) while(SUCCEEDED(hr=d.cc->GetNextPacketSize(&pk))&&pk){
                        BYTE* b; UINT32 fr; DWORD fl; if(FAILED(hr=d.cc->GetBuffer(&b,&fr,&fl,nullptr,nullptr))) break;
                        if(!(fl&AUDCLNT_BUFFERFLAGS_SILENT)) peak=std::max(peak,meterPeak(b,(size_t)fr*d.ch,d.fmt));
                        d.cc->ReleaseBuffer(fr);
                    }
                    if(FAILED(hr)){ d.cc.reset(); d.ac.reset(); }
                    std::lock_guard<std::mutex> l(m); int& v=lvl[spec]; v=std::max(v*9/16,(int)std::min(300.0,peak*100));   // (before the track's own volume; up to 3x of it)
                }
                Sleep(80);                                                    // (the app is told every 80 ms: a reading for each)
            }
        }
        CoUninitialize();
    }
};
static MeterMon g_meterMon;
// The app hears from the engine every 33 ms while something's going on (a save, a blur, the editor playing, or
// anything the engine was told or found out in the last 1.5 s), every 80 ms while it only captures or shows levels, and
// every 250 ms when nothing does. Building the state means reading every control back from its window, so that's only done
// when one was changed (engSaw) or a message could have done it (engHeard), or now and then to be sure.
static bool g_appAway = false;                                         // the app's window isn't showing (op away): once a second is plenty
static ULONGLONG g_engHot = 0; static UINT g_engEvery = 33; static bool g_engDirty = true, g_engBusy = true;
static bool g_engCtl = true, g_engLib = true;                          // of all that, the controls and the library's list: hundreds of questions, thousands with a big library
// What's sent to the window's controls, by any thread: the messages that change what engControls and engLibrary tell
static LRESULT CALLBACK engSaw(int c, WPARAM w, LPARAM l) {
    if (c >= 0) switch (((const CWPRETSTRUCT*)l)->message) {
        case WM_SETTEXT: case WM_ENABLE: case WM_SHOWWINDOW: case WM_WINDOWPOSCHANGED: case WM_STYLECHANGED: case BM_SETCHECK:
        case CB_ADDSTRING: case CB_INSERTSTRING: case CB_DELETESTRING: case CB_RESETCONTENT: case CB_SETCURSEL:
        case LB_ADDSTRING: case LB_INSERTSTRING: case LB_DELETESTRING: case LB_RESETCONTENT: case LB_SETCURSEL: case LB_SETSEL:
        case TBM_SETPOS: case TBM_SETRANGE: case TBM_SETRANGEMAX: case HKM_SETHOTKEY: g_engCtl = true; break;
        case LVM_SETITEMSTATE: case LVM_INSERTITEMW: case LVM_DELETEITEM: case LVM_DELETEALLITEMS: case LVM_SORTITEMS: g_engLib = true; break;
    }
    return CallNextHookEx(nullptr, c, w, l);
}
static void engHeard(const MSG& m) {                                 // the message loop: something other than the tick itself ran
    if (m.message == WM_TIMER && m.wParam == 61 || m.message == WM_ENGINE_CMD && m.wParam) return;   // (the tick; "are you there?")
    g_engDirty = true;
    if (m.message == WM_TIMER || !g_wnd) return;                       // (the clockwork: sent with the next tick)
    g_engCtl = g_engLib = true;
    g_engHot = GetTickCount64();
    if (g_engEvery > 33 && !g_appAway) { g_engEvery = 1; SetTimer(g_wnd, 61, 1, nullptr); }
}
static void engPace() {
    bool hot = GetTickCount64() - g_engHot < 1500 || g_recPending || g_ed.play || g_saving > 0;
    if (!hot) { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.state == Q_RUN || q.state == Q_WAIT) { hot = true; break; } }
    g_engBusy = hot;
    const UINT every = g_appAway ? (hot ? 250 : 1000) : hot ? 33 : g_set.clipping || recOn() || g_meters || g_ramShown ? 80 : 250;
    if (every != g_engEvery) { g_engEvery = every; SetTimer(g_wnd, 61, every, nullptr); }
}
// the recorder's track for row i of the track list (the list can be ahead of it until Apply); null: not being captured
static AudioTrack* recTrackFor(size_t i) {
    if(!g_rec.run) return nullptr;
    size_t nth=0; for(size_t k=0;k<i;k++) if(g_trackSpecs[k]==g_trackSpecs[i]) nth++;   // (the same device listed twice)
    for(auto& t:g_rec.tracks) if(t->spec==g_trackSpecs[i]&&nth--==0) return t.get();
    return nullptr;
}
static void engTick() {                                              // on the engine's UI thread (engPace: how often)
    if (!g_engine) return;
    engPace();
    viewTick48(g_capView.load() && !g_rec.run.load(), g_set.monitor);   // the screen view while the recorder isn't capturing
    const ULONGLONG now = GetTickCount64();
    { static ULONGLONG at = 0; if (now >= at) { at = now + (g_engBusy ? 1000 : 5000); pruneMissing(); } }
    static ULONGLONG meterAt;
    if(now>=meterAt){
        meterAt=now+70;                                                 // (a hair under the tick's 80)
        {   // the tracks as the app lists them: each one's level from the recorder where it's being captured, else from MeterMon
            std::vector<std::wstring> want;
            if(g_meters) for(size_t i=0;i<g_trackSpecs.size();i++) if(!recTrackFor(i)) want.push_back(g_trackSpecs[i]);
            g_meterMon.set(want);
        }
        if(g_meters||g_ramShown) {
        auto ring=g_rec.ring;
        int64_t ram=ring?(ring->inRam()?(int64_t)ring->ramBytes():-1):0;
        if(!ring && g_rec.run){
            {std::lock_guard<std::mutex> lock(g_rec.vm);for(auto& v:g_rec.vq)ram+=v->d.capacity();}
            for(auto& t:g_rec.tracks){std::lock_guard<std::mutex> lock(t->m);for(auto& p:t->q)ram+=2*p->d.capacity();}
        }
        engSection(6,"ramBytes",std::to_string(ram));
        }
        if(g_meters) {
        std::string levels="[";
        for(size_t i=0;i<g_trackSpecs.size();i++){
            if(levels.size()>1) levels+=',';
            AudioTrack* t=recTrackFor(i);
            levels+=std::to_string(t?t->level.load():std::min(100,g_meterMon.level(g_trackSpecs[i])*(i<g_audioGains.size()?g_audioGains[i]:100)/100));
        }
        engSection(5,"levels",levels+"]");
        }
        static std::wstring lastDir;
        static int lastFPS=-1;
        if(lastDir!=g_set.dir||lastFPS!=g_set.fps){
            lastDir=g_set.dir; lastFPS=g_set.fps;
            engWrite("{\"baseDir\":"+jS(lastDir)+",\"baseFPS\":"+std::to_string(lastFPS)+"}");
        }
    }
    static ULONGLONG sureAt = 0;                                       // (a control set straight from another thread: seen within a second)
    if (g_engDirty || g_engBusy || now >= sureAt) {
    static ULONGLONG allAt = 0; if (now >= allAt) { allAt = now + 10000; g_engCtl = g_engLib = true; }
    g_engDirty = false; sureAt = now + 1000;
    if (g_engCtl) { g_engCtl = false; engSection(0, "ctl", engControls()); }
    if (engSection(1, "q", engQueue()) | engSection(2, "ed", engEditor())) sessionSave();
    if ((g_page == 1 || g_lib.active) && g_engLib) { g_engLib = false; engSection(3, "lib", engLibrary()); }
    engWave();
    engSharpTick();
    }
    engSection(4, "misc", engMisc());
}
// ---- the clip in the app's view, always at full sharpness (up to 1920 px wide; the editor's 416 px pictures are
// for the classic window only): wherever the playhead goes, the frame there is decoded on a thread of its own - a
// step forward carries on from the last frame, a jump shows its keyframe at once and then the exact frame - and the
// last 16 are kept, so going back and forth is instant. Playing, that thread is the player: it decodes ahead and
// puts each frame up when it's due, at the clip's own frame rate (late ones dropped, never the decoder waiting on
// the screen). The clip's file is let go as soon as it's closed.
#define WM_ED_SHARP (WM_APP + 62)
static void engEdPublish();
struct EdSharp { int gen = 0, pos = 0; std::shared_ptr<SmallFrame> f; bool prov = false; double at = -1; };   // at: the moment it shows (the keyframe on the way: its own)
// a look at any clip, for the app's own viewer while its timeline is dragged (op peek): the same worker, its pictures marked kPeekItem
static const int kPeekGen = -7, kPeekItem = -7;
static struct { bool on = false; int serial = 0, from = 0; double t = 0, shown = -1; std::wstring path; } g_peek;
static struct {
    std::mutex m; std::condition_variable cv; bool started = false, job = false;
    int gen = -1, pos = -1, mode = 0, item = 0; double t = 0, speed = 1; std::wstring path; std::atomic<bool> cancel{false};
} g_sharp;
static bool g_edExt = false;                                          // the app plays the open clip itself (op edext): nothing is decoded for it here
// Set while a clip plays and until the exact frame it was paused on is in: the pictures from before (the last one shown standing
// still, the keyframe a jump starts from) flashed up for a moment on every pause.
static bool g_sharpHold = false; static int g_sharpHoldPos = -1;
static std::deque<EdSharp> g_sharpCache;                              // newest last (UI thread)
static EdSharp g_sharpLast;                                           // what's showing (any position)
static int g_sharpAskGen = -1, g_sharpAskPos = -1; static bool g_sharpOpen = false; static std::atomic<bool> g_sharpPlaying{false};
static void engSharpWorker() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    std::unique_ptr<ClipScanner> sc; std::wstring open;
    for (;;) {
        int gen, pos, mode, item; double t, speed; std::wstring path;
        { std::unique_lock<std::mutex> l(g_sharp.m);
          if (!g_sharp.cv.wait_for(l, std::chrono::seconds(4), [] { return g_sharp.job; })) { l.unlock(); sc.reset(); open.clear(); continue; }   // idle: let the file go
          g_sharp.job = false; g_sharp.cancel = false;
          gen = g_sharp.gen; pos = g_sharp.pos; t = g_sharp.t; path = g_sharp.path; mode = g_sharp.mode; item = g_sharp.item; speed = g_sharp.speed; }
        if (path.empty()) { sc.reset(); open.clear(); continue; }       // the clip was closed: its file is free
        if (!sc || open != path) { sc.reset(new ClipScanner()); open = path; if (!sc->open(path)) { sc.reset(); open.clear(); continue; } sc->cancel = &g_sharp.cancel; }
        if (mode == 1) {                                                // play
            bool ok = false;
            try { ok = sc->playAt(t, speed, 1920, &g_sharp.cancel, [item](long long, SmallFrame& f) { engPublishSmall(0, &f, item); }); } catch (...) { ok = false; }
            g_sharpPlaying = false;
            if (!ok && !g_sharp.cancel) { sc.reset(); open.clear(); }
            continue;
        }
        bool some = false;                                              // one's been shown for this spot already
        const auto early = [&](SmallFrame&& f, double at) {
            EdSharp* r = new EdSharp(); r->gen = gen; r->pos = pos; r->f = std::make_shared<SmallFrame>(std::move(f)); r->prov = some = true; r->at = at;
            if (!PostMessageW(g_wnd, WM_ED_SHARP, 0, (LPARAM)r)) delete r;
        };
        // dragged back over what has been decoded: that picture at once, the exact one when the pointer rests
        { SmallFrame f; const double at = sc->passedAt(t, f);
          if (at >= 0) { early(std::move(f), at); std::unique_lock<std::mutex> l(g_sharp.m); if (g_sharp.cv.wait_for(l, std::chrono::milliseconds(40), [] { return g_sharp.job; })) continue; } }
        sc->sharpProv = [&](SmallFrame&& f) { early(std::move(f), sc->sharpProvAt); };   // a jump: its keyframe, at once
        // dragged on meanwhile: this one's only finished if it's on the way there (a spot that has shown nothing yet always is, so a fast drag never shows nothing at all)
        const double to = sc->keyAfter(t); const bool on = sc->goesOn(t);
        sc->moved = [&some, t, to, on] { std::lock_guard<std::mutex> l(g_sharp.m); return (some || on) && g_sharp.job && !(g_sharp.t >= t && g_sharp.t < to); };
        EdSharp* r = new EdSharp(); r->gen = gen; r->pos = pos; r->at = t; r->f = std::make_shared<SmallFrame>();
        bool ok = false;
        try { ok = sc->sharpAt(t, 1920, *r->f); } catch (...) { ok = false; }
        sc->sharpProv = nullptr; sc->moved = nullptr;
        if (!ok || r->f->w <= 0 || !PostMessageW(g_wnd, WM_ED_SHARP, 0, (LPARAM)r)) delete r;
        if (!ok && !sc->left && !g_sharp.cancel) { sc.reset(); open.clear(); }      // a fresh decoder next time
    }
}
static const EdSharp* engSharpFor(int pos) {                          // a kept sharp frame for pos
    for (auto it = g_sharpCache.rbegin(); it != g_sharpCache.rend(); ++it) if (it->gen == g_ed.gen && it->pos == pos) return &*it;
    return nullptr;
}
static void engSharpAsk(const std::wstring& path, int gen, int pos, double t, int mode = 0, double speed = 1) {
    { std::lock_guard<std::mutex> l(g_sharp.m);
      if (mode == 1 || g_sharp.mode == 1 || path != g_sharp.path) g_sharp.cancel = true;   // play, stop or another clip: drop what's under way (dragged along: see moved)
      g_sharp.gen = gen; g_sharp.pos = pos; g_sharp.t = t; g_sharp.path = path; g_sharp.mode = mode; g_sharp.item = g_ed.itemId; g_sharp.speed = speed; g_sharp.job = true;
      if (!g_sharp.started) { g_sharp.started = true; std::thread(engSharpWorker).detach(); } }
    g_sharp.cv.notify_one();
}
static void engSharpTick() {
    if (!g_ed.active) {
        if (g_sharpOpen) { g_sharpOpen = false; g_sharpCache.clear(); g_sharpLast = EdSharp(); g_sharpAskGen = g_sharpAskPos = -1; g_sharpPlaying = false; g_sharpHold = false; engSharpAsk(L"", -1, -1, 0); }
        return;
    }
    { static int gen = -1; if (gen != g_ed.gen) { gen = g_ed.gen; g_sharpHold = false; } }
    if (g_ed.play == 2) { g_sharpHold = true; g_sharpHoldPos = -1; g_sharpAskGen = -1; }   // (the preview plays its own pictures)
    if (g_ed.dur <= 0 || g_ed.play == 2) return;
    if (!g_sharpCache.empty() && g_sharpCache.back().gen != g_ed.gen) { g_sharpCache.clear(); }
    if (g_sharpLast.gen != g_ed.gen && g_sharpLast.f) { g_sharpLast = EdSharp(); engPublishSmall(0, nullptr); }   // another clip: nothing of the last one
    if (g_edExt && !g_ed.play) {                                        // the app has it: the file and the kept frames go
        if (g_sharpOpen) { g_sharpOpen = false; g_sharpCache.clear(); g_sharpLast = EdSharp(); g_sharpAskGen = g_sharpAskPos = -1; g_sharpPlaying = false; g_sharpHold = false; engSharpAsk(L"", -1, -1, 0); }
        return;
    }
    g_sharpOpen = true;
    if (g_ed.play == 1) {                                               // playing: the player has it
        if (!g_sharpPlaying) { g_sharpPlaying = true; g_sharpHold = true; g_sharpHoldPos = -1; g_sharpAskGen = -1; engSharpAsk(g_ed.path, g_ed.gen, g_ed.pos, edPosT(), 1, edRate()); }
        return;
    }
    if (g_sharpPlaying) { g_sharpPlaying = false; g_sharpAskGen = -1; { std::lock_guard<std::mutex> l(g_sharp.m); g_sharp.cancel = true; } }
    if (g_sharpAskGen == g_ed.gen && g_sharpAskPos == g_ed.pos) return;
    if (g_sharpHold) { if (g_sharpHoldPos < 0) g_sharpHoldPos = g_ed.pos; else if (g_sharpHoldPos != g_ed.pos) g_sharpHold = false; }   // (moved since: jumps show at once again)
    g_sharpAskGen = g_ed.gen; g_sharpAskPos = g_ed.pos;
    if (engSharpFor(g_ed.pos)) { engEdPublish(); return; }   // already kept
    engSharpAsk(g_ed.path, g_ed.gen, g_ed.pos, edPosT());
}
static void engPeek(const std::wstring& path, double t) {
    if (path.empty()) {                                                // done: the file is let go, the open clip's own picture again
        if (!g_peek.on) return; g_peek = {false, g_peek.serial, g_peek.serial + 1, 0, -1, L""}; g_sharpAskGen = g_sharpAskPos = -1; engSharpAsk(L"", -1, -1, 0); if (g_ed.active) engEdPublish(); return; }
    if (!g_peek.on || g_peek.path != path) { g_peek.on = true; g_peek.path = path; g_peek.from = g_peek.serial + 1; g_peek.shown = -1; }
    g_peek.t = t; engSharpAsk(path, kPeekGen, ++g_peek.serial, t);
}
// micsync <clip>: which of its mics hear the same voice as another one, only later (micLags in export.h), for the Sync buttons. On a thread of
// its own that gives way to everything; another clip asked about meanwhile ends it
static std::atomic<int> g_micGen{0};
static void engMicSync(const std::wstring& path) {
    if (g_devs.empty()) g_devs = listAudioDevices();
    std::set<std::string> in, outs; for (auto& d : g_devs) { if (d.label.rfind(L"[Input] ", 0) == 0) in.insert(utf8(d.label.substr(8))); else if (d.label.rfind(L"[Output] ", 0) == 0) outs.insert(utf8(d.label.substr(9))); }
    const int gen = ++g_micGen;
    std::thread([path, gen, in = std::move(in), outs = std::move(outs)] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        std::string body = "[";
        try {
            MkvReader rd; if (!rd.open(path.c_str())) return;
            std::vector<uint64_t> mics; size_t sure = 0, n = 0;
            for (auto& t : rd.tracks) if (t.type == 2) { n++; std::string l = t.name; for (auto& c : l) if (c >= 'A' && c <= 'Z') c += 32;
                const auto has = [&](const char* w) { return l.find(w) != std::string::npos; };
                const bool mic = in.count(t.name) || (!outs.count(t.name) && (has("mic") || has("headset") || has("voice")) && !has("microsoft"));
                if (!mic && (outs.count(t.name) || has("speaker") || has("headphone") || has("desktop") || has("game") || has("music") || has("system") || has("output"))) continue;   // (the PC's own sound)
                mics.push_back(t.num); sure += mic; }
            std::map<uint64_t, int> late; if (n > 1 && mics.size() > 1 && sure) late = micLags(rd, mics, [gen] { return g_micGen != gen; });
            if (g_micGen != gen) return;
            for (auto& t : rd.tracks) if (t.type == 2) body += (body.size() > 1 ? "," : "") + std::to_string(late.count(t.num) ? late[t.num] : 0);
        } catch (...) { return; }
        engWrite("{\"mics\":{\"p\":" + jS(path) + ",\"l\":" + body + "]}}");
    }).detach();
}
static void engOnSharp(EdSharp* r) {
    if (r->gen == kPeekGen) {                                          // (never a step back to one further off than what's showing: that flickered)
        if (g_peek.on && r->pos >= g_peek.from && (g_peek.shown < 0 || std::fabs(r->at - g_peek.t) <= std::fabs(g_peek.shown - g_peek.t) + 1e-4)) { g_peek.shown = r->at; engPublishSmall(0, r->f.get(), kPeekItem, r->at); }
        delete r; return; }
    if (r->prov && g_sharpHold) { delete r; return; }
    if (r->gen == g_ed.gen && g_ed.active && !g_sharpPlaying && !g_edExt) {
        if (!r->prov && r->pos == g_ed.pos) g_sharpHold = false;
        if (!r->prov) { size_t bytes=r->f->y.size()+r->f->uv.size();
            for(auto& e:g_sharpCache) bytes+=e.f->y.capacity()+e.f->uv.capacity();
            while(!g_sharpCache.empty() && (bytes>(16u<<20)||g_sharpCache.size()>=16)){
                auto& old=*g_sharpCache.front().f;
                bytes-=old.y.capacity()+old.uv.capacity();
                g_sharpCache.pop_front();
            }
            if(bytes<=(16u<<20)) g_sharpCache.push_back(*r); }
        // what's showing gives way only to a picture nearer to the playhead: a late one of where it was, or the keyframe on the way to where it
        // is, put the picture back for a moment - dragging along, it flickered between here and there
        const double now = edPosT(); const bool nearer = !g_sharpLast.f || g_sharpLast.gen != g_ed.gen || std::fabs(r->at - now) <= std::fabs(g_sharpLast.at - now) + 1e-4;
        if (nearer) { g_sharpLast = std::move(*r); engEdPublish(); }
    }
    delete r;
}
// the editor's two pictures (called whenever the classic window would repaint its panes)
static void engEdPublish() {
    if (!g_engine) return;
    if (g_pvSolo) {                                                    // the config window previews: only its picture (pane 1) is made
        const int k = g_ed.play == 2 ? g_ed.pvFrame : edPvIndexAt(edPosT());
        engPublishSmall(1, g_ed.active && k >= 0 ? &g_ed.pv->blurred[(size_t)k] : nullptr, g_ed.itemId);
        return;
    }
    const int k = g_ed.play == 2 ? g_ed.pvFrame : edPvIndexAt(edPosT());
    const SmallFrame* f0 = nullptr; const SmallFrame* f1 = nullptr; double at = -1; bool keep = g_edExt || g_peek.on;   // keep: what's showing stays
    if (g_ed.active) {
        if (g_ed.play == 2 && k >= 0) f0 = &g_ed.pv->orig[(size_t)k];
        else if (g_sharpPlaying) f0 = nullptr;                           // the player puts its own frames up
        else if (const EdSharp* sf = engSharpFor(g_ed.pos)) { g_sharpLast = *sf; f0 = g_sharpLast.f.get(); at = sf->at; }   // (kept as what's showing)
        else if (g_sharpHold) keep = true;
        else if (g_sharpLast.gen == g_ed.gen && g_sharpLast.f) { f0 = g_sharpLast.f.get(); at = g_sharpLast.at; }   // the nearest sharp one until the exact one is in
        else f0 = nullptr;
        if (k >= 0) f1 = &g_ed.pv->blurred[(size_t)k];
    }
    if (!(g_sharpPlaying && g_ed.play != 2) && !(keep && !f0)) engPublishSmall(0, f0, g_ed.itemId, at);
    engPublishSmall(1, f1, g_ed.itemId);
}
// a library thumbnail, as NV12 in a line of its own (base64)
static void engLibThumb(int index, const SmallFrame& f, double dur) {
    if (!g_engine || f.w <= 0) return;
    static const char* b64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::vector<uint8_t> raw(f.y); raw.insert(raw.end(), f.uv.begin(), f.uv.end());
    std::string o = "{\"thumb\":{\"x\":" + std::to_string(index) + ",\"w\":" + std::to_string(f.w) + ",\"h\":" + std::to_string(f.h) + ",\"len\":" + jD(dur) + ",\"d\":\"";
    o.reserve(o.size() + raw.size() * 4 / 3 + 8);
    size_t i = 0;
    for (; i + 2 < raw.size(); i += 3) { uint32_t v = (raw[i] << 16) | (raw[i + 1] << 8) | raw[i + 2]; o += b64[v >> 18]; o += b64[(v >> 12) & 63]; o += b64[(v >> 6) & 63]; o += b64[v & 63]; }
    if (i < raw.size()) { uint32_t v = raw[i] << 16; if (i + 1 < raw.size()) v |= raw[i + 1] << 8; o += b64[v >> 18]; o += b64[(v >> 12) & 63]; o += i + 1 < raw.size() ? b64[(v >> 6) & 63] : '='; o += '='; }
    engWrite(o + "\"}}");
}

// ---- input
static std::vector<std::wstring> engSplit(const std::string& line) {
    std::vector<std::wstring> out; std::string cur;
    for (size_t i = 0; i < line.size(); i++) {
        char c = line[i];
        if (c == '\\' && i + 1 < line.size()) { char n = line[++i]; cur += n == 't' ? '\t' : n == 'n' ? '\n' : n; continue; }
        if (c == '\t') { out.push_back(utf8to16(cur)); cur.clear(); continue; }
        if (c != '\r') cur += c;
    }
    out.push_back(utf8to16(cur));
    return out;
}
static void engReader() {
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    std::string buf; char tmp[8192]; DWORD n = 0;
    while (h && h != INVALID_HANDLE_VALUE && ReadFile(h, tmp, sizeof tmp, &n, nullptr) && n > 0) {
        buf.append(tmp, n);
        size_t p;
        while ((p = buf.find('\n')) != std::string::npos) { auto* c = new std::string(buf.substr(0, p)); PostMessageW(g_wnd, WM_ENGINE_CMD, *c == "ping", (LPARAM)c); buf.erase(0, p + 1); }
    }
    PostMessageW(g_wnd, WM_CLOSE, 0, 0);                            // the app closed its end: quit (recordings are saved first)
}
static void engNotify(int id, int code) { SendMessageW(g_wnd, WM_COMMAND, MAKEWPARAM(id, code), (LPARAM)H(id)); }
static void engSet(int id, const std::wstring& v) {
    HWND c = H(id); if (!c) return;
    wchar_t cls[40] = {}; GetClassNameW(c, cls, 40);
    if (!_wcsicmp(cls, L"Button")) { SendMessageW(c, BM_SETCHECK, _wtoi(v.c_str()) ? BST_CHECKED : BST_UNCHECKED, 0); engNotify(id, BN_CLICKED); }
    else if (!_wcsicmp(cls, L"Edit")) { SetWindowTextW(c, v.c_str()); engNotify(id, EN_CHANGE); engNotify(id, EN_KILLFOCUS); }
    else if (!_wcsicmp(cls, L"ComboBox")) {
        const LONG st = GetWindowLongW(c, GWL_STYLE);
        if ((st & 3) == CBS_DROPDOWN && !v.empty() && v[0] == L'=') { SetWindowTextW(c, v.c_str() + 1); engNotify(id, CBN_EDITCHANGE); engNotify(id, CBN_KILLFOCUS); }
        else { SendMessageW(c, CB_SETCURSEL, _wtoi(v.c_str()), 0); engNotify(id, CBN_SELCHANGE); engNotify(id, CBN_CLOSEUP); }
    }
    else if (!_wcsicmp(cls, L"ListBox")) { SendMessageW(c, LB_SETCURSEL, _wtoi(v.c_str()), 0); engNotify(id, LBN_SELCHANGE); }
    else if (!_wcsicmp(cls, TRACKBAR_CLASSW)) { SendMessageW(c, TBM_SETPOS, TRUE, _wtoi(v.c_str())); SendMessageW(g_wnd, WM_HSCROLL, MAKEWPARAM(TB_ENDTRACK, 0), (LPARAM)c); }
    else if (!_wcsicmp(cls, HOTKEY_CLASSW)) { SendMessageW(c, HKM_SETHOTKEY, (WPARAM)_wtoi(v.c_str()), 0); engNotify(id, EN_CHANGE); }
}
// an id on the Recording page whose value is a recording setting: in use as soon as it's changed
static bool recSetting(int id) {
    for (int k : {IDC_MON, IDC_RES, IDC_FPS, IDC_BR, IDC_PRESET, IDC_LEN, IDC_HK, IDC_RECKEY, IDC_CURSOR, IDC_DISK, IDC_AFMT, IDC_RC, IDC_CODEC, IDC_CAPMETHOD, IDC_CQ, IDC_DIR}) if (k == id) return true;
    return false;
}
// A game's folder is being renamed (the app's gamerename.go): "letgo <folder>" closes a clip of it that's open here, "moved <from> <to> ..."
// says where files went (the clip list and what's been exported go by path), "movedone": the clip opens again, the Library looks again
static int g_letGo = 0;
static bool underDir(const std::wstring& p, const std::wstring& d) { return p.size() > d.size() + 1 && !_wcsnicmp(p.c_str(), d.c_str(), d.size()) && p[d.size()] == L'\\'; }
static void engMoved(const std::vector<std::wstring>& a) {
    std::map<std::wstring, std::wstring> to; auto low = [](std::wstring s) { for (auto& c : s) c = (wchar_t)towlower(c); return s; };
    for (size_t i = 1; i + 1 < a.size(); i += 2) to[low(a[i])] = a[i + 1];
    auto go = [&](std::wstring& p) { auto it = to.find(low(p)); if (it == to.end()) return false; p = it->second; return true; };
    { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) { if (q.state != Q_RUN) go(q.path); go(q.out); } for (auto& r : g_rendered) go(r); }
    refreshQueue();
}
// what needs the engine while the app is in the tray and the buffer is off; nullptr: nothing
static const wchar_t* restBlock() {
    if (g_set.clipping || g_rec.run || recOn() || g_recPending || g_clipWant) return L"capture";
    if (g_saving > 0 || g_probing > 0 || g_busyJobs > 0) return L"a file being made";
    if (g_blendRunning || g_ed.rendering) return L"a blur";
    if (!g_watchStop) return L"the watched folder";
    { std::lock_guard<std::mutex> l(g_burnM); if (!g_burnRes.empty()) return L"overlays"; }
    return nullptr;
}
static void engCommand(const std::string& line) {
    std::vector<std::wstring> a = engSplit(line);
    if (a.empty()) return;
    const std::wstring& op = a[0];
    if (op == L"ping") { keep::beat(); return; }                       // (this thread is alive: see keepbuf.h)
    g_engHot = GetTickCount64();                                      // (an answer comes at once, not at the idle pace)
    if (g_engEvery != 33 && g_wnd) { g_engEvery = 1; SetTimer(g_wnd, 61, 1, nullptr); }
    auto I = [&](size_t k) { return k < a.size() ? _wtoi(a[k].c_str()) : 0; };
    auto D = [&](size_t k) { return k < a.size() ? _wtof(a[k].c_str()) : 0.0; };
    AllowSetForegroundWindow(ASFW_ANY);   // what a command opens (Explorer, a player, a question) may come to the front
    if(op==L"confirm"){
        if(a.size()==3&&pendingAction&&a[1]==confirmToken){
            auto action=std::move(pendingAction); pendingAction=nullptr; confirmToken.clear();
            if(a[2]==L"yes")action();
        }
        return;
    }
    if (op == L"click" && I(1) == IDL_DELNOW) { libCommand(IDL_DELNOW); return; }   // (no control of its own: the library's right-click menu)
    if (op == L"click") { const int id = I(1); HWND c = H(id); if (c && IsWindowEnabled(c)) engNotify(id, BN_CLICKED); if (id == IDC_BROWSE) applySoon(); }
    else if (op == L"set" && a.size() >= 3) {
        engSet(I(1), a[2]); if (recSetting(I(1))) applySoon();
        if (I(1) == IDC_CUSTOMMB) {                                 // the Custom size: kept at once
            wchar_t b[32]; GetWindowTextW(H(IDC_CUSTOMMB), b, 32); const int v = _wtoi(b);
            if (v >= 1) { g_set.customMb = std::min(4000, v); saveSettings(g_set); syncOpts(); }
        }
        if (I(1) == IDC_RES) {                                      // kept in Clipper.ini at once (used from the next start)
            wchar_t rb[64]; GetWindowTextW(H(IDC_RES), rb, 64); int w = 0, h = 0;
            if (swscanf(rb, L"%dx%d", &w, &h) == 2 && w >= 128 && h >= 128 && w <= 8192 && h <= 8192) { g_set.outW = w & ~1; g_set.outH = h & ~1; } else { g_set.outW = g_set.outH = 0; }
            saveSettings(g_set);
        }
    }
    else if (op == L"page") { setPage(I(1)); }
    else if (op == L"filename" && a.size()==3 && a[2].size() && a[2][0]==L'=') {
        const auto leaf=a[2].substr(1);
        if (leaf.size()>200 || leaf.find_first_of(L"\\/:*?\"<>|\r\n\t")!=std::wstring::npos) return;
        std::lock_guard<std::mutex> l(g_qMtx);
        for(auto& q:g_queue) if(q.id==I(1) && q.state!=Q_RUN) q.customName=leaf;
    }
    else if (op == L"qsel") {
        std::set<int> want; for (size_t k = 1; k < a.size(); k++) if (!a[k].empty()) want.insert(_wtoi(a[k].c_str()));
        HWND lb = H(IDC_QUEUE); SendMessageW(lb, LB_SETSEL, FALSE, -1);
        for (size_t r = 0; r < g_lbIds.size(); r++) if (want.count(g_lbIds[r])) SendMessageW(lb, LB_SETSEL, TRUE, (LPARAM)r);
        if (want.empty()) g_openItemId = 0;
        engNotify(IDC_QUEUE, LBN_SELCHANGE);
    }
    else if (op == L"qact") {                                       // open | out | show | copy  (the clip list's right-click menu)
        std::wstring orig, out; const int id = I(1);
        { std::lock_guard<std::mutex> l(g_qMtx); for (auto& q : g_queue) if (q.id == id) { orig = q.path; if (q.state == Q_DONE) out = q.out; } }
        if (a.size() > 2 && a[2] == L"open") openInPlayer(orig);
        else if (a.size() > 2 && a[2] == L"out") openInPlayer(out);
        else if (a.size() > 2 && a[2] == L"show") queueShow(id);
        else if (a.size() > 2 && a[2] == L"copy") queueCopy();
    }
    else if (op == L"seek") { if (g_ed.active) { edStop(); edSetPos((int)std::lround(D(1) * g_ed.R), false); } }
    else if (op == L"step") { if (g_ed.active) { edStop(); edSetPos(g_ed.pos + I(1), false); } }
    else if (op == L"play") { if (g_ed.active) edPlay(); }
    else if (op == L"stop") edStop();
    else if (op == L"edext") { g_edExt = I(1) != 0; if (g_edExt) edStop(); g_sharpAskGen = -1; }   // the app's own player has the open clip (or gives it back)
    else if (op == L"edpos") { if (g_ed.active) { edStop(); edSetPos((int)std::lround(D(1) * g_ed.R), false); } }
    else if (op == L"speed") { const double v = std::clamp(D(1), 0.05, 8.0); if (v != g_edSpeed) { g_edSpeed = v; if (g_ed.play) { const int k = g_ed.pvFrame; const bool pv = g_ed.play == 2; edStop(); edPlay(); if (pv && g_ed.play == 2) { g_ed.pvFrame = k; g_ed.playStartAt = k; } } } }
    else if (op == L"preview") { if (g_ed.active) edPreview(a.size() > 1 && D(1) > 0 ? D(1) : 2.5, a.size() > 2 && a[2] == L"solo"); }
    else if (op == L"pvexport") edExportPreview();
    else if (op == L"mixclips") g_mixClips = I(1) != 0;
    else if (op == L"capview") { const bool on = I(1) != 0; if (on && !g_capView.load()) g_pvReset = true; g_capView = on;
        viewTick48(on && !g_rec.run.load(), g_set.monitor); }              // (at once, not at the next tick)
    else if (op == L"pvreset") g_pvReset = true;                      // 1.48: the app's view stood still while capture ran
    else if (op == L"pvhz") {                                         // the screen view: pictures a second (thousandths), at most how big
        const int mhz = std::clamp(I(1) > 0 ? I(1) : 60000, 1000, 1000000); g_pvMhz = mhz; g_pvHz = (mhz + 999) / 1000;
        const int w = std::clamp(I(2) > 0 ? I(2) : 1280, 64, 16384), h = std::clamp(I(3) > 0 ? I(3) : 16384, 36, 16384);
        if (g_pvMaxW.exchange(w) != w | g_pvMaxH.exchange(h) != h) g_pvReset = true; }   // (another size: a picture made for it at once, on a still screen too)
    else if (op == L"cliponly") {
        bool only = I(1) != 0;
        if (g_clipOnly != only) {
            g_clipOnly = only;
            if (only) edStop();
            watchStart(); updateClipButton(); updateHwInfo();
        }
    }             // Clipping only: no blur, library Open plays
    else if (op == L"cfgreset") {                                   // the config window: config n back to the default (for this PC's GPU)
        const int n = I(1);
        if (n >= 1 && n <= 3) { std::wstring p = ensureBlurConfig(n); if (FILE* f = _wfopen(p.c_str(), L"wb")) { fputs(defaultBlurCfg().c_str(), f); fclose(f); } }
    }
    else if (op == L"pvsolo") { g_pvSolo = I(1) != 0; if (!g_pvSolo) engEdPublish(); }   // the config window's preview open: it alone plays
    else if (op == L"pvcancel") { g_ed.cancelPrev = true; edStop(); }   // the config window shut: no preview finishes and plays after it
    else if(op==L"blurdir"){
        std::lock_guard<std::mutex> guard(g_qMtx);
        g_blurDir=a.size()>1?a[1]:L"";
    }
    else if (op == L"hold") { g_applyHold = I(1) != 0; if (!g_applyHold) applySoon(); }   // Simple setup is open: its choices are used when it closes
    else if (op == L"letgo") { g_shotRun++; if (a.size() > 1 && g_ed.active && underDir(g_ed.path, a[1])) { g_letGo = g_ed.itemId; closeEditor(); } if (g_lib.active) libStopThread(); }
    else if (op == L"moved") engMoved(a);
    else if (op == L"movedone") { if (g_letGo && !g_ed.active && g_page == 0) openEditor(g_letGo); g_letGo = 0; if (g_lib.active) libScan(); }
    else if (op==L"meters"){g_meters=(I(1)&1)!=0;g_ramShown=(I(1)&2)!=0;g_engLast[5].clear();g_engLast[6].clear();}
    else if (op == L"ed43") editor43(a);
    else if (op == L"profile") {
        recSeen();                                                     // (a full recording belongs to the game in front the longest)
        g_profileDir=a.size()>1?a[1]:L"";
        g_profileGame=a.size()>6?a[6]:L"";
        if(!g_profileGame.empty()){ std::lock_guard<std::mutex> l(g_gameM); if(a.size()>7 && !a[7].empty()) g_gameIds[g_profileGame]=a[7]; else g_gameIds.erase(g_profileGame); }
        g_gameFront = !g_profileGame.empty();                          // 1.48: high GPU priority only while a game is in front
        if (g_rec.run) setGpuPriority(!g_blendRunning);
        const int pf=std::clamp(I(2),0,1000),   /* 1.48: a game's own fps up to 1000 (it was cut to 360 here) */pm=std::clamp(I(3),0,1000),pq=std::clamp(I(4),0,51);
        g_profileFps=pf; g_profileMbps=pm; g_profileCQ=pq;
        g_profileLength=std::clamp(I(5),0,1800);
        SetTimer(g_wnd,62,100,nullptr);  // 1.48: at once (100 ms: this and profilemax of one change together) - capture only
                                         // changes when a game opens or closes: the app locks it to the game while it runs
    } else if(op==L"peek"){ engPeek(a.size()>1?a[1]:L"", a.size()>2?_wtof(a[2].c_str()):0);
    } else if(op==L"micsync"){ if(a.size()>1 && !a[1].empty()) engMicSync(a[1]);
    } else if(op==L"gameof"){ for(size_t k=1;k+2<a.size();k+=3) setGameOf(a[k],{a[k+1],a[k+2]});   // (clip, number, name)...
    } else if(op==L"trim"){   // 1.48: the app is minimized - spare frames go, and memory not in use goes back to Windows
        g_sharpCache.clear(); g_sharpCache.shrink_to_fit();
        HeapCompact(GetProcessHeap(), 0);
        SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
    } else if(op==L"profilemax"){ g_profileMaxLen=std::clamp(I(1),0,1800); SetTimer(g_wnd,62,250,nullptr);
    } else if(op==L"ffmpeg"){ g_ffmpeg48=a.size()>1?a[1]:L""; SetEnvironmentVariableW(gmf::kFfmpegEnv,g_ffmpeg48.empty()?nullptr:g_ffmpeg48.c_str());
    } else if(op==L"yuv444"){ if(g_yuv444.exchange(I(1)!=0)!=(I(1)!=0)){ SetTimer(g_wnd,62,250,nullptr); }   // (the buffer restarts in 4:4:4 / 4:2:0)
    } else if(op==L"sequencequeue"){sequenceQueue487=I(1)!=0;
    } else if(op==L"profiledirs"){
        g_profileDirs.assign(a.begin()+1,a.end());
        if(g_lib.active) libScan();
    } else if(op==L"gains"){
        g_audioGains.clear();
        for(size_t k=1;k<a.size();k++) g_audioGains.push_back(std::clamp(I(k),0,300));
        for(size_t k=0;k<g_rec.tracks.size();k++)
            g_rec.tracks[k]->gain=k<g_audioGains.size()?g_audioGains[k]:100;
    } else if(op==L"replaykeys"){
        g_extension=std::clamp(I(1),0,120);
        g_extraKeys.clear();
        for(size_t k=2;k+1<a.size() && g_extraKeys.size()<8;k+=2)
            if(LOBYTE(I(k)) && I(k+1)>0) g_extraKeys.emplace_back((WORD)I(k),std::min(1800,I(k+1)));
        extraKeys(g_set.clipping);
        SetTimer(g_wnd,62,250,nullptr);
    } else if(op==L"viewport" && g_lib.active){                          // viewport, the list it's about, the clips in view ("+": its picture is there)
        if(a.size()<2 || I(1)!=g_lib.gen) return;                         // (of a list that's gone: the new one's on its way)
        std::vector<int> wanted;
        for(size_t k=2;k<a.size() && wanted.size()<256;k++) {
            const int i=I(k);
            if(i<0 || i>=(int)g_lib.all.size()) continue;
            wanted.push_back(i); if(a[k][0]==L'+') g_delivered[i]=true;
        }
        libRequest(std::move(wanted));
    }
    else if (op == L"shots") {                                         // shots, the clips of the list whose pictures are wanted
        std::vector<std::pair<int, std::wstring>> want;
        {   std::lock_guard<std::mutex> l(g_qMtx);
            for (size_t k = 1; k < a.size() && want.size() < 64; k++) for (auto& q : g_queue) if (q.id == I(k)) want.emplace_back(q.id, q.path); }
        clipShots(std::move(want));
    }
    else if (op == L"queue") { if (g_ed.active) edQueue(); }
    else if (op == L"trk") edToggleTrack(I(1), I(2) != 0);
    else if (op == L"mono") {
        if (g_ed.active && I(1) >= 0 && I(1) < (int)g_ed.tracks.size()) { g_trkSel = I(1); SendMessageW(H(IDE_TRKMONO), BM_SETCHECK, I(2) ? BST_CHECKED : BST_UNCHECKED, 0); edToggleMono(); }
    }
    else if(op==L"libfolder"){
        g_libFolder=a.size()>1&&!a[1].empty()?normDir(a[1]):L"";
        if(g_lib.active)libFill();
    }
    else if (op == L"lsel") {
        std::set<int> want; for (size_t k = 1; k < a.size(); k++) if (!a[k].empty()) want.insert(_wtoi(a[k].c_str()));
        HWND lv = H(IDL_LIST); const int n = ListView_GetItemCount(lv);
        for (int r = 0; r < n; r++) { LVITEMW li{}; li.mask = LVIF_PARAM; li.iItem = r; ListView_GetItem(lv, &li); ListView_SetItemState(lv, r, want.count((int)li.lParam) ? LVIS_SELECTED : 0, LVIS_SELECTED); }
    }
    else if (op == L"add") { std::vector<std::wstring> p(a.begin() + 1, a.end()); p.erase(std::remove(p.begin(), p.end(), L""), p.end()); if (!p.empty()) addPaths(p, false, false); }
    else if (op == L"focus") SendMessageW(g_wnd, WM_ACTIVATEAPP, I(1) ? TRUE : FALSE, 0);
    else if (op == L"live") g_liveTap.intervalMs = I(1);
    else if (op == L"tips") engTips();
    else if (op == L"trkmove") {                                    // recording tracks: drag to a new place
        const int i = I(1), j = I(2), n = (int)g_trackSpecs.size();
        if (i >= 0 && i < n && j >= 0 && j < n && i != j) {
            g_trackMono.resize(n, 0);
            auto sp = g_trackSpecs[i]; auto mo = g_trackMono[i];
            g_trackSpecs.erase(g_trackSpecs.begin() + i); g_trackMono.erase(g_trackMono.begin() + i);
            g_trackSpecs.insert(g_trackSpecs.begin() + j, sp); g_trackMono.insert(g_trackMono.begin() + j, mo);
            refreshTracks(); SendMessageW(H(IDC_TRACKS), LB_SETCURSEL, j, 0); applySoon();
            status(fmt(L"Track %d is now track %d.", i + 1, j + 1));
        }
    }
    else if (op == L"trkadd") { SendMessageW(H(IDC_DEVS), CB_SETCURSEL, I(1), 0); engNotify(IDC_ADD, BN_CLICKED); applySoon(); }
    else if (op == L"trkdel") { SendMessageW(H(IDC_TRACKS), LB_SETCURSEL, I(1), 0); engNotify(IDC_REM, BN_CLICKED); applySoon(); }
    else if (op == L"trkmono") {
        SendMessageW(H(IDC_TRACKS), LB_SETCURSEL, I(1), 0);
        SendMessageW(H(IDC_TRKMONO), BM_SETCHECK, I(2) ? BST_CHECKED : BST_UNCHECKED, 0); engNotify(IDC_TRKMONO, BN_CLICKED); applySoon();
    }
    else if (op == L"away") { g_appAway = I(1) != 0; if (!g_appAway) { g_engDirty = true; g_engEvery = 1; SetTimer(g_wnd, 61, 1, nullptr); } }
    else if (op == L"blend") { std::vector<std::wstring> p(a.begin() + 1, a.end()); p.erase(std::remove(p.begin(), p.end(), L""), p.end()); if (!p.empty()) addPaths(p, true, false); }   // (Explorer's menu)
    else if (op == L"rest") {                                         // the app is in the tray with nothing to do: this process goes too, unless something needs it
        const wchar_t* why = restBlock();
        engWrite(std::string("{\"rest\":") + (why ? "0,\"why\":" + jS(why) : std::string("1")) + "}");
        if (!why) { sessionSave(); fwprintf(stderr, L"resting: nothing to do\n"); fflush(stderr); g_meterMon.stop(); DestroyWindow(g_wnd); }
    }
    else if (op == L"quit") { g_meterMon.stop(); { std::lock_guard<std::mutex> l(g_burnM); g_appGone = true; } g_burnCv.notify_all(); engQuitWatch48(); DestroyWindow(g_wnd); }
    else if (op == L"gamesrc") { g_gsPid = (uint32_t)I(2); g_gsMode = std::clamp(I(1), 0, 2); }   // 1.48 Game Capture: 0 off, 1 window, 2 hook
    else if (op == L"burned") { { std::lock_guard<std::mutex> l(g_burnM); if (g_burnRes.count(a.size() > 1 ? a[1] : L"")) g_burnRes[a[1]] = I(2) == 1 ? 1 : 2; } g_burnCv.notify_all(); }
    else if (op == L"layerson") g_layersOn = I(1) != 0;
    else if (op == L"ovmap") { { std::lock_guard<std::mutex> l(g_ovM); g_ovName = a.size() > 1 ? a[1] : L""; } g_ovNameGen.fetch_add(1, std::memory_order_release); }   // 1.48: the app's overlay pictures
}
// the way to a crash: the calls that led there, as module+offset
static void crashWay(CONTEXT c) {
    for (int i = 0; i < 16 && c.Rip; i++) {
        HMODULE m = nullptr; wchar_t mn[MAX_PATH] = L"?"; GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)c.Rip, &m); if (m) GetModuleFileNameW(m, mn, MAX_PATH);
        const wchar_t* base = wcsrchr(mn, L'\\'); base = base ? base + 1 : mn; char b[200]; const int n = snprintf(b, sizeof b, "  %ls+0x%llX\n", base, (unsigned long long)(c.Rip - (uint64_t)m));
        DWORD w = 0; WriteFile(GetStdHandle(STD_ERROR_HANDLE), b, (DWORD)std::max(0, n), &w, nullptr);
        DWORD64 at = 0, frame = 0; void* data = nullptr; if (!m) { MEMORY_BASIC_INFORMATION q{}; if (!VirtualQuery((void*)c.Rsp, &q, sizeof q) || q.State != MEM_COMMIT) break; c.Rip = *(DWORD64*)c.Rsp; c.Rsp += 8; continue; }   // (a call into nowhere: back to its caller)
        if (PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Rip, &at, nullptr)) RtlVirtualUnwind(UNW_FLAG_NHANDLER, at, c.Rip, f, &c, &data, &frame, nullptr); else { c.Rip = *(DWORD64*)c.Rsp; c.Rsp += 8; }
    }
}
// a crash leaves its code, address and module offset in engine.log (stderr), so it can be found
static LONG WINAPI engCrash(EXCEPTION_POINTERS* x) {
    char b[400]; HMODULE m = nullptr; void* at = x->ExceptionRecord->ExceptionAddress; wchar_t mn[MAX_PATH] = L"?";
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)at, &m);
    if (m) GetModuleFileNameW(m, mn, MAX_PATH);
    const wchar_t* base = wcsrchr(mn, L'\\'); base = base ? base + 1 : mn;
    int n = snprintf(b, sizeof b, "ENGINE CRASH: code 0x%08lX at %ls+0x%llX (info %llX %llX)\n", (unsigned long)x->ExceptionRecord->ExceptionCode, base,
                     (unsigned long long)((uint8_t*)at - (uint8_t*)m), (unsigned long long)(x->ExceptionRecord->NumberParameters > 0 ? x->ExceptionRecord->ExceptionInformation[0] : 0),
                     (unsigned long long)(x->ExceptionRecord->NumberParameters > 1 ? x->ExceptionRecord->ExceptionInformation[1] : 0));
    DWORD w = 0; WriteFile(GetStdHandle(STD_ERROR_HANDLE), b, (DWORD)std::max(0, n), &w, nullptr);
    crashWay(*x->ContextRecord);
    TerminateProcess(GetCurrentProcess(), x->ExceptionRecord->ExceptionCode);   // at once (Windows' error report held it for seconds: capture is back that much sooner)
    return EXCEPTION_EXECUTE_HANDLER;
}
// an exception nobody caught (out of memory, mostly): said the same way. (abort() ended the engine with code 3, which the app took for
// "another Clipper is open")
static void engAbort() {
    const char* what = ""; std::string keep; try { if (auto e = std::current_exception()) std::rethrow_exception(e); } catch (const std::exception& e) { keep = e.what(); what = keep.c_str(); } catch (...) { what = "unknown"; }
    char b[300]; const int n = snprintf(b, sizeof b, "ENGINE CRASH: uncaught exception (%.200s)\n", what); DWORD w = 0; WriteFile(GetStdHandle(STD_ERROR_HANDLE), b, (DWORD)std::max(0, n), &w, nullptr);
    CONTEXT c{}; RtlCaptureContext(&c); crashWay(c); TerminateProcess(GetCurrentProcess(), 0xE06D7363);
}
static void engStart() {
    SetWindowsHookExW(WH_CALLWNDPROCRET, engSaw, nullptr, GetCurrentThreadId());
    engShmOpen(); engViewOpen();
    g_liveTap.wanted = [] { EngSlot* s = engSlot(2); return s && s->taken == s->seq; };   // the app took the last one
    g_liveTap.publish = [](const uint8_t* y, int pitch, int w, int h, int64_t k) { if(!g_capView) engPublish(2, y, y + (size_t)pitch * h, pitch, w, h, k, g_liveItem.load()); };
    SetTimer(g_wnd, 61, 33, nullptr);
    std::thread(engReader).detach();
    engWrite("{\"hello\":1}");
    engTips();
}
