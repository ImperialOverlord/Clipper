#pragma once
// A blur runs in a process of its own (this same program, started with --blur-worker). The blur leans on three driver libraries - CUDA,
// NVDEC, NVENC - and when something goes wrong in one of them or on the card (a kernel that touches memory that isn't its own), the driver
// ends whatever process it is in: that must never be the engine, with the replay buffer and a recording. The engine deletes what was half
// done, writes down where it happened (GpuTrace: the kernel, the picture) and does the clip again - never the same way twice, three times
// at most: BlendCfg::careful 1, one kernel at a time; 2, only the plainest kernels, compiled by the driver itself, and Windows' decoder.
// What two blurs in a row needed is what the next ones start with.
//   engine:  bpRun (in place of BlendRun::run)            worker:  bpWorkerMain
//   between: a block of shared memory (BpShm, then the job, the results and the newest picture for the Live page)
// The worker ends with the engine (a job object), so nothing keeps running unseen.
namespace bp {
static bool (*g_work)(BlendRun&, const std::wstring&, const std::wstring&, const BlendCfg&, const std::function<void(double, double)>&) = nullptr;   // (tests without a video decoder: instead of BlendRun::run)
static int g_testFault = 0, g_testFaults = 0; static unsigned g_hangMs = 300000;   // (tests: see blendBeat; the first so many tries)
static const uint32_t kMagic = 0x42503531; static const size_t kBlob = 4u << 20, kPic = 8192u * 8192u * 3 / 2;
struct Shm {
    uint32_t magic; std::atomic<int> cancel, stopEarly, live, state;   // state: 0 working, 1 done, 2 failed (err)
    std::atomic<uint32_t> beat, progSeq, noteSeq, picSeq; std::atomic<int64_t> prog, speed;   // prog, speed: millionths
    std::atomic<int> ease; wchar_t note[512], err[2048], crash[256]; uint32_t jobLen, outLen; struct { int P, W, H; int64_t k; } pic[3]; GpuTrace trace; char made[256];   // picSeq: the newest picture, in place picSeq % 3 (the one before stays whole while it's read)
};
static const size_t kHead = (sizeof(Shm) + 65535) & ~(size_t)65535, kJobAt = kHead, kOutAt = kHead + kBlob, kPicAt = kHead + 2 * kBlob, kAll = kPicAt + 3 * kPic;

// both ways in one list of fields: a field added to BlurSettings / BlendCfg goes in here too (test/blur_process.cpp counts on it)
struct Ar {
    std::string b; size_t at = 0; bool out = true, bad = false;
    void raw(void* p, size_t n) { if (out) b.append((const char*)p, n); else if (at + n <= b.size()) { memcpy(p, b.data() + at, n); at += n; } else bad = true; }
    size_t len(size_t n) { uint64_t v = n; raw(&v, 8); if (!out && (bad || v > b.size())) { bad = true; v = 0; } return (size_t)v; }
    template <class T> void operator()(T& v) { static_assert(std::is_trivially_copyable<T>::value, "needs its own overload"); raw(&v, sizeof v); }
    void operator()(std::string& s) { s.resize(len(s.size())); raw(&s[0], s.size()); }
    void operator()(std::wstring& s) { size_t n = len(s.size()); if (n * 2 > b.size() && !out) { bad = true; n = 0; } s.resize(n); raw(&s[0], n * sizeof(wchar_t)); }
    template <class T> void operator()(std::vector<T>& v) { size_t n = len(v.size()); if (!out) v.assign(n, T()); for (auto& x : v) (*this)(x); }
    void operator()(BlurSettings& s);
    void operator()(std::map<uint64_t, int>& m) { size_t n = len(m.size()); if (out) { for (auto& q : m) { uint64_t k = q.first; int v = q.second; (*this)(k); (*this)(v); } } else { m.clear(); for (size_t i = 0; i < n && !bad; i++) { uint64_t k = 0; int v = 0; (*this)(k); (*this)(v); m[k] = v; } } }
    void operator()(TrackLevels& m) { (*this)(static_cast<std::map<uint64_t, int>&>(m)); (*this)(m.late); }
    template <class T, class... R> void all(T& a, R&... r) { (*this)(a); if constexpr (sizeof...(r) > 0) all(r...); }
};
static void fields(Ar& a, BlurSettings& s) {
    a.all(s.blur, s.amount, s.outFps, s.weighting, s.gamma, s.gStd, s.gMean, s.gB0, s.gB1, s.triangleReverse, s.filters, s.brightness, s.saturation, s.contrast, s.quality,
          s.interpolate, s.interpolatedFps, s.deduplicate, s.advanced, s.dedupRange, s.dedupThreshold, s.advRange, s.advThreshold, s.preInterpolate, s.preInterpolatedFps, s.interpMethod,
          s.overlayDebug, s.camModel, s.dragLock, s.pathDebug, s.gpu, s.retime, s.hudSharp, s.linearLight, s.cbr, s.bitrateMbps, s.maxrateMbps, s.cq, s.preset, s.notes);
}
inline void Ar::operator()(BlurSettings& s) { fields(*this, s); }
static void fields(Ar& a, BlendCfg& c) {
    fields(a, c.blur);
    a.all(c.customBase, c.suffix, c.fps, c.autoBlur, c.dynamicBlur, c.noBlocks, c.camMode, c.dragLock, c.evenTiming, c.hudSharp, c.linLight, c.autoConfig, c.pathDebug, c.av1, c.tIn, c.tOut,
          c.mute, c.levels, c.mono, c.safeDecode, c.careful, c.smartQuality, c.chain, c.names, c.turbo);
}
// what one blur leaves for the next: the clips' motion statistics (Auto config), the GPU check, which build of each big kernel was faster
static void fields(Ar& a, ScanCache& s) {
    std::lock_guard<std::mutex> l(s.m); size_t n = a.len(s.q.size()); if (!a.out) s.q.assign(std::min<size_t>(n, 8), {});
    for (auto& e : s.q) a.all(e.key, e.stats.src, e.stats.W, e.stats.H, e.stats.nFrames, e.stats.pairs, e.stats.cursorSteps);
}
static void check(Ar& a) { a.all(g_gpuCheck.done, g_gpuCheck.liteDone, g_gpuCheck.lite, g_gpuCheck.db, g_gpuCheck.was, g_gpuCheck.plan, g_gpuCheck.hud, g_gpuCheck.split, g_gpuCheck.wide); for (auto& r : g_kernelRace) a.all(r.pick); for (int& n : g_turboBest) a.all(n); }
struct View {
    HANDLE h = nullptr; uint8_t* p = nullptr;
    Shm* s() const { return (Shm*)p; }
    bool open(const std::wstring& name, bool make) {
        h = make ? CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_RESERVE, 0, (DWORD)kAll, name.c_str()) : OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
        if (!h) return false;
        p = (uint8_t*)MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, kAll);
        return p && VirtualAlloc(p, kHead, MEM_COMMIT, PAGE_READWRITE);
    }
    bool put(size_t at, const void* d, size_t n) { if (!VirtualAlloc(p + at, std::max<size_t>(n, 1), MEM_COMMIT, PAGE_READWRITE)) return false; memcpy(p + at, d, n); return true; }
    ~View() { if (p) UnmapViewOfFile(p); if (h) CloseHandle(h); }
};
static void copyW(wchar_t* d, size_t n, const std::wstring& s) { const size_t k = std::min(n - 1, s.size()); memcpy(d, s.data(), k * sizeof(wchar_t)); d[k] = 0; }

// ---- the worker
static View* g_v = nullptr;
static LONG WINAPI died(EXCEPTION_POINTERS* x) {                        // where it happened, then gone at once (no Windows error box)
    HMODULE m = nullptr; void* at = x->ExceptionRecord->ExceptionAddress; wchar_t mn[MAX_PATH] = L"?";
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)at, &m); if (m) GetModuleFileNameW(m, mn, MAX_PATH);
    const wchar_t* base = wcsrchr(mn, L'\\');
    if (g_v) _snwprintf(g_v->s()->crash, 255, L"0x%08lX in %ls+0x%llX", (unsigned long)x->ExceptionRecord->ExceptionCode, base ? base + 1 : mn, (unsigned long long)((uint8_t*)at - (uint8_t*)m));
    TerminateProcess(GetCurrentProcess(), x->ExceptionRecord->ExceptionCode ? x->ExceptionRecord->ExceptionCode : 1); return EXCEPTION_EXECUTE_HANDLER;
}
static int workerMain(const std::wstring& name) {
    View v; if (!v.open(name, false) || v.s()->magic != kMagic) return 2;
    g_v = &v; Shm* s = v.s(); g_gpuTrace = &s->trace; SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX); SetUnhandledExceptionFilter(died);
    PROCESS_POWER_THROTTLING_STATE pt{}; pt.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION; pt.ControlMask = 0x1 | 0x4; SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &pt, sizeof pt);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Ar a; a.out = false; a.b.assign((const char*)v.p + kJobAt, s->jobLen); std::wstring in, part; BlendCfg c; int fault = 0;
    a.all(in, part, fault); fields(a, c); fields(a, g_scanCache); check(a);
    if (a.bad) { copyW(s->err, 2048, L"internal: blur job"); s->state = 2; return 0; }
    int pick[4]; for (int k = 0; k < 4; k++) pick[k] = g_kernelRace[k].pick;
    static std::atomic<bool> cancel{false}, end{false};
    g_blendNote = [s](const std::wstring& m) { copyW(s->note, 512, m); s->noteSeq++; };
    static const HANDLE fresh = OpenEventW(EVENT_MODIFY_STATE, FALSE, (name + L"_pic").c_str()); static std::mutex picM;   // (Turbo's parts take turns)
    g_liveTap.publish = [s, &v](const uint8_t* y, int P, int W, int H, int64_t k) {
        std::lock_guard<std::mutex> l(picM); const size_t n = (size_t)P * H * 3 / 2; const uint32_t q = s->picSeq + 1; if (n > kPic || !v.put(kPicAt + q % 3 * kPic, y, n)) return;
        auto& i = s->pic[q % 3]; i.P = P; i.W = W; i.H = H; i.k = k; s->picSeq = q; if (fresh) SetEvent(fresh); };
    std::thread mirror([s] { while (!end) { if (s->cancel) cancel = true; if (s->stopEarly) g_blendStopEarly = true; g_turboEase = s->ease.load(); g_liveTap.intervalMs = s->live.load(); s->beat = g_blendBeat.load(); Sleep(8); } });
    if (fault) g_blendFault = fault;                                    // (the test's: crash / hang after this many pictures)
    bool ok; std::wstring err; std::string info;
    { BlendRun& r = *new BlendRun(); r.cancel = &cancel; const std::function<void(double, double)> pr = [s](double p, double sp) { snprintf(s->made, sizeof s->made, "%s", g_liveMade.get().c_str()); s->prog = std::llround(p * 1e6); s->speed = std::llround(sp * 1e6); s->progSeq++; };
      ok = g_work ? g_work(r, in, part, c, pr) : r.run(in, part, c, pr); err = r.err; info = r.info; }   // (never deleted: the result is noted first, and the process ends without the drivers' clean-up)
    if (c.careful) for (int k = 0; k < 4; k++) g_kernelRace[k].pick = pick[k];   // (held to the plain builds then: not a result)
    Ar o; o.all(info); fields(o, g_scanCache); check(o);
    if (o.b.size() <= kBlob && v.put(kOutAt, o.b.data(), o.b.size())) s->outLen = (uint32_t)o.b.size();
    copyW(s->err, 2048, err); s->state = ok ? 1 : 2; end = true; mirror.join();
    TerminateProcess(GetCurrentProcess(), 0); return 0;                // (the drivers' own clean-up at exit is one more place to crash, and to hang)
}

// ---- the engine
enum { DONE, FAILED, DIED, NOSTART };
static std::wstring place(const GpuTrace& t) {                          // where it was, for engine.log
    auto w = [](const char* s) { std::wstring o; for (int i = 0; i < 23 && s[i]; i++) o += (wchar_t)(unsigned char)s[i]; return o; };
    std::wstring o = fmt(L", picture %d", t.picture.load()); if (t.stage[0]) o += L", " + w(t.stage); if (t.kernel[0]) o += L", " + w(t.kernel) + fmt(L" (%u)", t.launches.load());
    if (t.error) o += fmt(L", error %d in ", t.error.load()) + w(t.failed); return o;
}
// What the first blur finds out - that this graphics card gives the right picture, which builds of the kernels are faster on it, how many parts of a clip it
// makes best at once - is kept for the next time Clipper starts. It counts for this very program, driver and card; a result that wasn't good isn't kept
static std::wstring knownKey() {
    uint64_t h = 1469598103934665603ull; const auto mix = [&h](const void* p, size_t n) { for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t*)p)[i]) * 1099511628211ull; };
    wchar_t f[MAX_PATH * 2], sys[MAX_PATH]; if (!GetModuleFileNameW(nullptr, f, MAX_PATH * 2) || !GetSystemDirectoryW(sys, MAX_PATH)) return L"";
    FILE* e = _wfopen(f, L"rb"); if (!e) return L""; { std::vector<uint8_t> b(1 << 20); for (size_t n; (n = fread(b.data(), 1, b.size(), e)) > 0;) { h = (h ^ n) * 1099511628211ull; for (size_t i = 0; i + 8 <= n; i += 8) { uint64_t v; memcpy(&v, &b[i], 8); h = (h ^ v) * 1099511628211ull; } } } fclose(e);
    WIN32_FILE_ATTRIBUTE_DATA a{}; if (!GetFileAttributesExW((std::wstring(sys) + L"\\nvcuda.dll").c_str(), GetFileExInfoStandard, &a)) return L""; mix(&a.ftLastWriteTime, sizeof a.ftLastWriteTime); mix(&a.nFileSizeLow, sizeof a.nFileSizeLow);
    DISPLAY_DEVICEW d{}; d.cb = sizeof d; for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &d, 0); i++) mix(d.DeviceID, wcsnlen(d.DeviceID, 128) * sizeof(wchar_t));
    return std::to_wstring(h); }
static std::wstring knownFile() { wchar_t b[MAX_PATH]; const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH); return clCacheDir().empty() || !n || n >= MAX_PATH ? L"" : std::wstring(b) + L"\\Clipper\\gpu\\known.bin"; }   // (the folder is made on the way)
static void knownLoad() {
    static bool once_ = false; if (once_) return; once_ = true; const std::wstring key = knownKey(), f = knownFile(); if (key.empty() || f.empty() || g_gpuCheck.done) return;
    FILE* e = _wfopen(f.c_str(), L"rb"); if (!e) return; std::string b(65536, 0); b.resize(fread(&b[0], 1, b.size(), e)); fclose(e);
    GpuCheck& g = g_gpuCheck; Ar a; a.out = false; a.b = b; std::wstring k; a.all(k); if (a.bad || k != key) return; check(a);
    if (a.bad || g.db < 38 || !g.lite || !g.plan || !g.hud || !g.split || !g.wide) { g.done = g.liteDone = false; g.lite = g.plan = g.hud = g.split = g.wide = true; g.db = g.was = 0; for (auto& r : g_kernelRace) r.pick = -1; for (int& n : g_turboBest) n = 0; }
}
static void knownSave() {
    static std::string last; GpuCheck& g = g_gpuCheck; if (!g.done || g.db < 38 || !g.lite || !g.plan || !g.hud || !g.split || !g.wide) return; const std::wstring key = knownKey(), f = knownFile(); if (key.empty() || f.empty()) return;
    int was[3]; for (int i = 0; i < 3; i++) { was[i] = g_turboBest[i]; if (was[i] < 2) g_turboBest[i] = 0; }   // (one at a time may have been a bad moment: found out anew)
    Ar a; std::wstring k = key; a.all(k); check(a); for (int i = 0; i < 3; i++) g_turboBest[i] = was[i]; if (a.b == last) return;
    const std::wstring t = f + L".new"; FILE* e = _wfopen(t.c_str(), L"wb"); if (!e) return; const bool ok = fwrite(a.b.data(), 1, a.b.size(), e) == a.b.size(); if (fclose(e) || !ok || !MoveFileExW(t.c_str(), f.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(t.c_str()); else last = a.b;
}
inline bool (*g_capturing)() = nullptr;                              // the engine's: a recording or the replay buffer is on
// Turbo's blur isn't put behind everything else, unless something is being recorded. On the GPU it's beside Clipper's own window, never ahead of it. Of its process alone: gone with it
static void blurPriority(HANDLE p, bool fast) {
    SetPriorityClass(p, fast ? NORMAL_PRIORITY_CLASS : BELOW_NORMAL_PRIORITY_CLASS);
    if (HMODULE g = GetModuleHandleW(L"gdi32.dll")) if (auto f = (LONG(APIENTRY*)(HANDLE, int))(void*)GetProcAddress(g, "D3DKMTSetProcessSchedulingPriorityClass")) f(p, 2);   // (normal; Clipper's own recording has 4)
}
static int once(const std::wstring& in, const std::wstring& part, BlendCfg& c, int fault, std::atomic<bool>& cancel, const std::function<void(double, double)>& progress, std::wstring& err, std::string& info, std::wstring& why) {
    static std::atomic<int> serial{0}; const std::wstring name = L"Local\\ClipperBlur_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(++serial);
    View v; if (!v.open(name, true)) return NOSTART;
    Shm* s = v.s(); s->live = g_liveTap.intervalMs.load(); knownLoad();
    { Ar a; std::wstring i2 = in, p2 = part; a.all(i2, p2, fault); fields(a, c); fields(a, g_scanCache); check(a); if (a.b.size() > kBlob || !v.put(kJobAt, a.b.data(), a.b.size())) return NOSTART; s->jobLen = (uint32_t)a.b.size(); }
    s->magic = kMagic; struct Ev { HANDLE h; ~Ev() { if (h) CloseHandle(h); } } ev{CreateEventW(nullptr, FALSE, FALSE, (name + L"_pic").c_str())}; const HANDLE fresh = ev.h;
    wchar_t exe[MAX_PATH * 2]; if (!GetModuleFileNameW(nullptr, exe, MAX_PATH * 2)) return NOSTART;
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --blur-worker " + name; STARTUPINFOW si{}; si.cb = sizeof si; PROCESS_INFORMATION pi{};
    HANDLE job = CreateJobObjectW(nullptr, nullptr); JOBOBJECT_EXTENDED_LIMIT_INFORMATION jl{}; jl.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jl, sizeof jl);
    if (!CreateProcessW(exe, &cmd[0], nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &pi)) { if (job) CloseHandle(job); return NOSTART; }
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread); CloseHandle(pi.hThread);
    int ease = -1; uint32_t ps = 0, ns = 0, fs = 0, beat = 0; ULONGLONG beatAt = GetTickCount64(), cancelAt = 0; bool hung = false;
    auto relay = [&] {
        if (c.turbo) { const int e = g_capturing && g_capturing(); s->ease = e; if (e != ease) blurPriority(pi.hProcess, !e); ease = e; }
        s->stopEarly = g_blendStopEarly ? 1 : 0; s->live = g_liveTap.intervalMs.load(); if (cancel) s->cancel = 1;
        if (s->noteSeq != ns) { ns = s->noteSeq; s->note[511] = 0; if (g_blendNote) g_blendNote(s->note); }
        if (s->progSeq != ps) { ps = s->progSeq; { char b[256]; memcpy(b, s->made, sizeof b); b[255] = 0; g_liveMade.set(b); } progress(s->prog / 1e6, s->speed / 1e6); }
        if (s->picSeq != fs && g_liveTap.publish && g_liveTap.taken()) {   // (the newest there is by the time the last one was taken)
            const uint32_t q = fs = s->picSeq; const auto i = s->pic[q % 3]; const size_t n = (size_t)std::max(0, i.P) * std::max(0, i.H) * 3 / 2; if (n && n <= kPic && i.W <= i.P) g_liveTap.publish(v.p + kPicAt + q % 3 * kPic, i.P, i.W, i.H, i.k); }
    };
    const HANDLE both[2] = {pi.hProcess, fresh};                         // (a picture is handed on the moment it's there)
    for (DWORD w; (w = WaitForMultipleObjects(fresh ? 2 : 1, both, FALSE, 12)) == WAIT_TIMEOUT || w == WAIT_OBJECT_0 + 1;) {
        relay(); const ULONGLONG now = GetTickCount64();
        if (s->beat != beat) { beat = s->beat; beatAt = now; }
        if (cancel) { if (!cancelAt) cancelAt = now; if (now - cancelAt > 8000) TerminateProcess(pi.hProcess, 1); }
        else if (now - beatAt > (beat ? g_hangMs : 3 * g_hangMs)) { hung = true; TerminateProcess(pi.hProcess, 1); }   // (stuck in a driver call: no picture decoded or blended all that time. Before the first one the driver may be compiling the kernels: longer)
    }
    if (fs != s->picSeq && g_liveTap.publish) for (int i = 0; i < 25 && !g_liveTap.taken(); i++) Sleep(4);   // (the last picture is shown too)
    relay(); DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hProcess); if (job) CloseHandle(job);
    s->err[2047] = 0; s->crash[255] = 0;
    if (s->state == 0) {
        if (cancel) { err = L"cancelled"; return FAILED; }
        why = (hung ? L"no answer" : s->crash[0] ? std::wstring(s->crash) : fmt(L"code 0x%08lX", (unsigned long)code)) + place(s->trace); return DIED;
    }
    if (s->trace.error) why = L"GPU error" + place(s->trace);
    if (s->outLen && s->outLen <= kBlob) { Ar o; o.out = false; o.b.assign((const char*)v.p + kOutAt, s->outLen); o.all(info); fields(o, g_scanCache); check(o); if (!o.bad && s->state == 1 && !c.careful) knownSave(); }
    err = s->err; return s->state == 1 ? DONE : FAILED;
}
static void dropPart(const std::wstring& p) { for (int i = 0; i < 40 && !DeleteFileW(p.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND; i++) Sleep(50); }
static int g_known = 0, g_again = 0;                                    // BlendCfg::careful to start with (two blurs in a row needed it), for as long as Clipper runs
static bool run(const std::wstring& in, const std::wstring& part, const BlendCfg& c0, std::atomic<bool>& cancel, std::function<void(double, double)> progress, std::wstring& err, std::string* info) {
    std::string in2; std::wstring why; int tries = 0, win = 0;           // win: Windows' decoder 1 wanted, -1 doesn't take this clip
    bool stopped = false;                                                // the driver stopped a try (not: it said no to the clip, or had no memory for it)
    bool turbo = c0.turbo;                                               // (once: whatever stopped it, the clip starts again without, and has all its tries)
    for (int care = g_known;; tries++) {
        BlendCfg c = c0; c.preview = nullptr; c.careful = care; c.safeDecode = win >= 0 && (win || care >= 2); err.clear(); in2.clear(); why.clear();
        c.turbo = turbo; const int r = once(in, part, c, g_testFault && tries < g_testFaults ? g_testFault : 0, cancel, progress, err, in2, why);
        if (r == NOSTART) {                                             // (a security program that won't let it start: here, as a last resort)
            fprintf(stderr, "blur: its own process didn't start (%lu)\n", GetLastError()); BlendRun b; b.cancel = &cancel; c.turbo = false; const bool ok = b.run(in, part, c, progress); err = b.err; if (info) *info = b.info; return ok; }
        if (r == DONE) { if (!stopped) g_again = 0; else if (++g_again > 1) g_known = care;
            if (info) *info = in2 + (stopped ? "\nRetries: done again after the graphics driver stopped" : tries ? win > 0 ? "\nRetries: done again with Windows' decoder" : "\nRetries: done again" : ""); return true; }
        dropPart(part);
        if (cancel || err == L"cancelled") { err = L"cancelled"; return false; }
        if (turbo) { turbo = false; tries--; fprintf(stderr, "blur: Turbo: %ls %ls\n", err.c_str(), why.c_str()); fflush(stderr); if (g_blendStopEarly) return false; if (g_blendNote) g_blendNote(L"Trying again without Turbo..."); for (int i = 0; i < 20 && !cancel; i++) Sleep(50); continue; }
        const bool dead = r == DIED || !why.empty(); auto say = [](const wchar_t* t) { if (g_blendNote) g_blendNote(t); };
        if (!dead && (err.find(L"GPU memory") != err.npos || err.find(L"ut of memory") != err.npos)) {   // (NVIDIA's decoder keeps its pictures there too: once more without it)
            fprintf(stderr, "blur: %ls, try %d\n", err.c_str(), tries + 1); fflush(stderr);
            if (!win && tries < 2) { win = 1; say(L"Not enough graphics memory. Trying again with Windows' decoder..."); continue; }
            err = L"Not enough free graphics memory for this clip. Close the game or whatever else is using the graphics card, then blur it again"; return false; }
        const bool dec = why.find(L"nvcuvid") != why.npos || err.find(L"NVDEC") != err.npos || err == L"Decode error.";
        fprintf(stderr, dead ? "blur: the graphics driver stopped it (%ls), try %d%s%s\n" : "blur: %ls, try %d%s%s\n", dead ? why.c_str() : err.c_str(), tries + 1, care ? care > 1 ? ", plainest kernels" : ", one kernel at a time" : "", c.safeDecode ? ", Windows' decoder" : ""); fflush(stderr);
        if (r == DIED && g_blendStopEarly) { err = L"the graphics driver stopped while finishing the shortened clip"; return false; }
        if (!dead && !dec && err.find(L"GPU error") == err.npos && err.find(L"NVENC") == err.npos) {   // it said what's wrong: that's the answer -
            if (tries && c.safeDecode && win >= 0) { win = -1; continue; }   // but Windows' decoder not taking the clip: with NVIDIA's again
            return false;
        }
        if (tries >= 2 || (tries && care >= 2)) { if (dead) err = L"the graphics driver stopped this blur " + std::to_wstring(tries + 1) + L" times (" + why + L"). Restart the PC or update the NVIDIA driver, then blur it again"; return false; }
        const bool other = dec && !win; if (other) win = 1;
        if (dead) { stopped = true; care = std::min(2, care + 1); say(L"The graphics driver stopped. Doing this clip again in a safer way..."); }
        else if (other) { say(L"The graphics card doesn't decode this clip. Trying again with Windows' decoder..."); continue; }   // (HEVC on a GTX 970 / 980: they only encode it)
        else say(L"Trying again...");
        for (int i = 0; i < 20 && !cancel; i++) Sleep(50);              // (a driver that was reset needs a moment)
    }
}
}
