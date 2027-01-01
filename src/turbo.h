// turbo.h - Turbo: a clip blurred in several stretches at once, each by a run of its own (BlendRun) on a queue of its own in one CUDA context, so their
// kernels overlap where one run alone leaves the GPU waiting. The frames are the same ones: every part keeps the whole clip's numbering, looks at the
// recorded frames before its first one (the HUD, the camera, the pointer: known by then as they would be), and starts with a keyframe as the encoder makes
// them every two seconds anyway. How many there are works itself out: one more as long as that made it faster, as many as leave Windows and everything
// else their memory. Nothing is set on the PC: priorities are the blur process's own and gone with it (blurproc.h).
#pragma once
#include <condition_variable>

inline std::atomic<int> g_turboEase{0};                               // 1: Clipper is recording or holds a replay buffer: two parts at most, behind it in every queue (blurproc.h)
inline int g_turboBest[3] = {0, 0, 0};                                // how many parts were worth it last, by Smart Blur Quality (0: not known yet)

struct TurboPkt { int64_t t; bool key; std::vector<uint8_t> d; };
struct TurboPart {                                                    // one stretch of the clip
    enum { STARTING, MAKING, DONE, FAILED };
    int64_t a = 0, from = 0; std::atomic<int64_t> b{INT64_MAX}, at{0};   // output frames [a, b), the next to come; the first recorded frame it looks at
    std::atomic<bool> hold{false}, front{false}; std::atomic<bool> shown{false}; std::atomic<int> state{STARTING};   // shown: the live view is of this one
    std::mutex m; std::deque<TurboPkt> pk; std::atomic<size_t> bytes{0}; std::condition_variable* more = nullptr; std::condition_variable go;   // what it has encoded, until its turn to be written; go: held or not, first in line now
    std::wstring err; std::thread th;
    void wait(bool h, bool first = false) { if (h == hold && first == front) return; { std::lock_guard<std::mutex> l(m); hold = h; front = first; } go.notify_all(); }
    void put(int64_t t, bool key, std::vector<uint8_t>& d) { { std::lock_guard<std::mutex> l(m); bytes += d.size(); pk.push_back({t, key, d}); } if (more) more->notify_one(); }
};

// an output frame of a part: 1 its own, 0 before its stretch (drawn only so that the exposure has settled), 2 past it, -1 cancelled. Waits while it's held
static int turboTake(TurboPart* t, int64_t k, const std::atomic<bool>* stop) {
    if (t->hold) { std::unique_lock<std::mutex> l(t->m); while (t->hold && !t->front) { if (stop && *stop) return -1; t->go.wait_for(l, std::chrono::milliseconds(200)); } }
    if (k < t->a) return 0; if (k >= t->b) return 2; t->at = k + 1; return 1;
}
static void turboPut(TurboPart* t, int64_t ms, bool key, std::vector<uint8_t>& d) { t->put(ms, key, d); }

struct TurboMem { uint64_t ramFree = 0, ramAll = 0, commit = 0, vramFree = 0, vramAll = 0; };
// what stays free whatever is gained by using it: a few GB of memory, a tenth of the graphics memory
static inline uint64_t turboRamKeep(uint64_t all) { return std::max<uint64_t>(2ull << 30, all / 8); }
static inline uint64_t turboVramKeep(uint64_t all) { return std::max<uint64_t>(768ull << 20, all / 10); }
static inline int turboCores() {
#ifdef CLIPPER_DEV
    if (const char* e = getenv("CLIPPER_CORES")) return atoi(e);        // (tests)
#endif
    return (int)std::max(1u, std::thread::hardware_concurrency()); }
// another part: may it start? (cost: the graphics memory one takes; host: the memory)
static inline bool turboRoom(const TurboMem& m, uint64_t cost, uint64_t host, int parts, int cores, bool recording) {
    const int most = recording ? 2 : 6; if (parts >= most) return false;
    if (cores - 2 * (parts + 1) < (recording ? 4 : 2)) return false;    // (a part keeps a thread and a bit busy)
    return m.ramFree >= turboRamKeep(m.ramAll) + host && m.commit >= (1ull << 30) + host && m.vramFree >= turboVramKeep(m.vramAll) + cost + cost / 6;
}
// how much may be made ahead of what's written: that's all that grows while the parts run. What they work in is theirs from the start, and a part that
// waits gives none of it back - with little memory left in Windows they waited for nothing, and the clip was made one part after the other
static inline uint64_t turboAhead(const TurboMem& m, bool low) {
    uint64_t most = std::min<uint64_t>(1ull << 30, m.ramAll / 16); if (m.ramFree < turboRamKeep(m.ramAll) / 2) most = std::min<uint64_t>(most, std::max<uint64_t>(64ull << 20, m.ramFree / 4)); return low ? most / 2 : most; }
// was the last part worth it? before, after: how fast the parts that were there already went, without it and with it; n: how many there are now
static inline bool turboWorth(double before, double after, int n) { return before > 0 && after / before * n / (n - 1) > 1.05; }

#ifdef CLIPPER_DEV
#define TURBO_SAY(...) do { if (getenv("TURBO_SAY")) { fprintf(stderr, "turbo %.2f: ", now()); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)
#else
#define TURBO_SAY(...) do {} while (0)
#endif
struct TurboRun {
    BlendRun& w; const BlendCfg& c; const std::wstring& in; const std::function<void(double, double)>& progress; std::chrono::steady_clock::time_point began;
    std::vector<std::pair<int64_t, int64_t>> fr;                      // the recorded frames: when, and their numbers
    std::vector<std::unique_ptr<TurboPart>> parts; size_t wr = 0;     // in the clip's order; the one being written
    std::atomic<bool> stop{false}; std::mutex mm; std::condition_variable more; std::mutex tm;
    int64_t K0 = 0, K1 = 0; double sf = 1; int64_t lead = 60, warm = 12, least = 1; int most = 99, best = 0; uint64_t cost = 0, vramAt = 0; double lastTick = -1, alone = 0, together = 0, piled = 0;   // alone, together, piled: seconds with one part at work, with more, and with the others waiting because of what they had made ahead
   
    double now() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(); }
    TurboRun(BlendRun& w_, const BlendCfg& c_, const std::wstring& i, const std::function<void(double, double)>& p, std::chrono::steady_clock::time_point b) : w(w_), c(c_), in(i), progress(p), began(b) {}
    ~TurboRun() { stop = true; for (auto& p : parts) if (p->th.joinable()) p->th.join(); }

    TurboMem mem() const {
        TurboMem m; MEMORYSTATUSEX ms{}; ms.dwLength = sizeof ms; if (GlobalMemoryStatusEx(&ms)) { m.ramFree = ms.ullAvailPhys; m.ramAll = ms.ullTotalPhys; m.commit = ms.ullAvailPageFile; }
        typedef CUresult(CUDAAPI * PInfo)(size_t*, size_t*); static PInfo info = [] { HMODULE d = GetModuleHandleW(L"nvcuda.dll"); return d ? (PInfo)(void*)GetProcAddress(d, "cuMemGetInfo_v2") : nullptr; }();
        size_t f = 0, a = 0; if (info && info(&f, &a) == CUDA_SUCCESS) { m.vramFree = f; m.vramAll = a; } return m; }
    // does the driver give n more encoder sessions? (consumer cards allow a few in all; asked by opening them)
    bool encoders(int n) const {
        HMODULE d = GetModuleHandleW(L"nvEncodeAPI64.dll"); typedef NVENCSTATUS(NVENCAPI * PCreate)(NV_ENCODE_API_FUNCTION_LIST*); auto create = d ? (PCreate)(void*)GetProcAddress(d, "NvEncodeAPICreateInstance") : nullptr;
        NV_ENCODE_API_FUNCTION_LIST f{}; f.version = NV_ENCODE_API_FUNCTION_LIST_VER; if (!create || create(&f) != NV_ENC_SUCCESS) return false;
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS op{}; op.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER; op.deviceType = NV_ENC_DEVICE_TYPE_CUDA; op.device = w.ctx; op.apiVersion = NVENCAPI_VERSION;
        std::vector<void*> got; for (int i = 0; i < n; i++) { void* e = nullptr; if (f.nvEncOpenEncodeSessionEx(&op, &e) != NV_ENC_SUCCESS) { if (e) f.nvEncDestroyEncoder(e); break; } got.push_back(e); }
        for (void* e : got) f.nvEncDestroyEncoder(e); return (int)got.size() == n; }
    int64_t frameOf(int64_t k) const { return (int64_t)std::floor((double)k * sf); }

    // the first recorded frame a part from output frame a on looks at: its first shutter's (and that of the frames before it that settle the exposure), and lead before that
    int64_t firstFrame(int64_t a) const { return std::max<int64_t>(0, frameOf(std::max<int64_t>(0, a - warm)) - (int64_t)std::ceil((w.is.chain ? w.is.chain->r / w.is.chain->rate * w.srcFps : 0.5 * (double)w.is.weights.size() * w.srcFps / w.is.interpFps)) - lead); }

    void work(TurboPart* t) {                                         // the part's thread
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
        std::unique_ptr<BlendRun> rp(new BlendRun()); BlendRun& r = *rp; bool ok = false;
        do {
            r.whole = &w; r.tp = t; r.live.on = &t->shown; r.cancel = &stop; r.steps = w.steps; r.outFps = w.outFps; r.is = w.is; r.preFps = w.preFps; if (r.is.chain) r.is.chain.reset(new ICChain(*w.is.chain));
            if (!r.openClip(in)) break;
            blendParamSets(*r.vt, r.ps, r.lenSize);
            r.rTrim = w.rTrim; r.rA = w.rA; r.rB = w.rB; r.accB = w.accB; r.tClip0 = w.tClip0; r.F0 = w.F0; r.k0 = w.k0; r.kEnd = w.kEnd; r.firstT = w.firstT; r.feedTo = w.feedTo;
            auto it = std::lower_bound(fr.begin(), fr.end(), t->from, [](const std::pair<int64_t, int64_t>& f, int64_t n) { return f.second < n; }); if (it == fr.end()) { r.err = L"internal: part"; break; }
            r.accA = it->first; r.lastIdx = it == fr.begin() ? -1 : std::prev(it)->second; r.feedFrom = w.feedFrom;
            for (size_t i = 0; i < r.vids.size(); i++) { if (r.vids[i]->t > r.accA) break; if (r.vids[i]->key && i >= r.feedFrom) r.feedFrom = i; }
            BlendCfg cc = c; cc.av1 = w.av1; cc.careful = 0;
            if (!r.loadGpu(cc)) break;
            if (r.cu->cuStreamCreate(&r.cb->mq, CU_STREAM_NON_BLOCKING) != CUDA_SUCCESS) { r.cb->mq = nullptr; r.err = L"Out of GPU memory."; break; }
            for (int k = 0; k < 4; k++) if (g_kernelRace[k].pick < 0) r.cb->fRace[k][1] = nullptr;   // (with others at work which build is faster can't be told)
            r.winDec = false; if (!r.initEncoder(cc)) break;
            if (r.av1 != w.av1) { r.err = L"NVENC session failed."; break; }   // (one file, one codec)
            if (!w.is.overlay) r.is.overlay = false;
            if (!r.initEngine(cc)) break;
            if (t->from > 0) r.eng->post->startAt(std::max<int64_t>(0, t->a - warm));
            t->state = TurboPart::MAKING;
            if (!r.decodeNv(nullptr, began)) break;
            if (!r.rangeDone || r.stoppedEarly) if (!r.eng->finish()) { if (r.err.empty()) r.err = std::wstring(r.eng->err.begin(), r.eng->err.end()); break; }   // (the clip's end; else another part goes on from here)
            if (!r.flushEnc()) break;
            ok = true;
        } while (false);
        if (ok) { std::lock_guard<std::mutex> l(tm); w.times.enc += r.times.enc; w.times.gpu += r.times.gpu; w.tally(r); }
        t->err = r.err; if (r.cu && r.ctx) { if (r.cb) r.cu->cuStreamSynchronize(r.cb->mq); } CUstream mq = r.cb ? r.cb->mq : nullptr; CudaFunctions* cu = w.cu; rp.reset(); if (mq) cu->cuStreamDestroy(mq);
        t->state = ok ? TurboPart::DONE : TurboPart::FAILED; more.notify_one();
    }
    void begin(TurboPart* t) { t->more = &more; t->from = t->a == K0 ? 0 : firstFrame(t->a); t->at = t->a; t->th = std::thread([this, t] { work(t); }); }
    // the longest stretch left is halved: a part of its own from there (at most half a minute on, so that what waits to be written stays small)
    TurboPart* split() {
        size_t bi = 0; int64_t bl = 0; for (size_t i = wr; i < parts.size(); i++) { TurboPart& p = *parts[i]; if (p.state != TurboPart::MAKING) continue; const int64_t left = std::min(p.b.load(), K1) - p.at; if (left > bl) { bl = left; bi = i; } }
        if (bl < 2 * least) return nullptr;
        if (!encoders(2)) { most = 0; for (size_t i = wr; i < parts.size(); i++) most += parts[i]->state <= TurboPart::MAKING; TURBO_SAY("no encoder to spare"); return nullptr; }   // (its own, and one that a recording may start with)
        TurboPart& p = *parts[bi]; const int64_t half = std::min<int64_t>(bl / 2, (int64_t)(30 * w.outFps)), a = p.at + half;
        std::unique_ptr<TurboPart> n(new TurboPart()); n->a = a; n->b = p.b.load(); p.b = a; TurboPart* t = n.get(); TURBO_SAY("part %lld.. taken from %lld.. at %lld", (long long)a, (long long)p.a, (long long)p.at.load()); parts.insert(parts.begin() + (ptrdiff_t)bi + 1, std::move(n)); begin(t); return t;
    }
    // no room for it after all, found out before it made anything: the part before it does its stretch
    bool giveBack(size_t i) {
        TurboPart &t = *parts[i], &p = *parts[i - 1]; if (t.at != t.a || t.bytes || i == 0 || i <= wr) return false;
        if (p.state != TurboPart::MAKING || p.at + 2 >= t.a) return false;
        TURBO_SAY("part %lld given back: %ls", (long long)t.a, t.err.c_str()); p.b = t.b.load(); t.th.join(); parts.erase(parts.begin() + (ptrdiff_t)i); return true;
    }

    // the live view: the first part still at work, which goes on through the clip in order - never another one further on while it lasts, that was a
    // leap far ahead and made the picture before it look like an old one
    void show() {
        auto going = [](const TurboPart& p) { return p.state == TurboPart::MAKING && !(p.hold && !p.front) && p.at > p.a; };
        TurboPart* one = nullptr; for (size_t i = wr; i < parts.size(); i++) { TurboPart& p = *parts[i]; if (p.shown && (i == wr || p.state == TurboPart::MAKING)) one = &p; }
        for (size_t i = wr; i < parts.size() && !one; i++) if (going(*parts[i])) one = parts[i].get();
        for (auto& p : parts) p->shown = p.get() == one;
    }

    std::string ranges() const {                                       // (LiveMade; finished ones side by side are one)
        const double n = 1000. / (double)std::max<int64_t>(1, K1 - K0); std::string o; int64_t a = K0; const char* pic = "";
        for (size_t i = 0; i < parts.size() && o.size() < 200; i++) { const TurboPart& p = *parts[i]; const int64_t b = std::min(p.b.load(), K1), at = std::min(std::max(p.at.load(), p.a), b); if (p.shown) pic = "*";
            if (at >= b && i + 1 < parts.size()) { pic = ""; continue; }
            if (at > a) o += (o.empty() ? "" : ",") + std::to_string(std::llround((double)(a - K0) * n)) + "-" + std::to_string(std::llround((double)(at - K0) * n)) + pic; a = b; pic = ""; }
        return o; }

    bool run() {
        w.nOut = 0; best = std::max(1, g_turboBest[std::max(0, std::min(2, c.smartQuality))]); const int cores = turboCores();
        const uint64_t frame = (uint64_t)w.P * w.H * 3 / 2; cost = 64 * frame;   // (until the first one shows what it takes)
        vramAt = mem().vramFree; { std::unique_ptr<TurboPart> p(new TurboPart()); p->a = K0; p->front = true; p->shown = true; parts.push_back(std::move(p)); begin(parts[0].get()); }
        double lastSay = -1, tick = -1; std::deque<std::pair<double, int64_t>> hist; bool low = false; int washeld = 0;
        // finding out: how fast the parts there are go; then one more; then how fast those same parts go with it at work
        int mode = 0; double t0 = 0, before = 0, wait = .35, look = 1.1; std::vector<std::pair<TurboPart*, int64_t>> seen; TurboPart* added = nullptr;
        auto made = [&] { int64_t n = 0; for (auto& p : parts) n += std::max<int64_t>(0, std::min(p->at.load(), p->b.load()) - p->a); return n; };
        auto mark = [&](TurboPart* not_) { seen.clear(); for (size_t i = wr; i < parts.size(); i++) if (parts[i].get() != not_ && parts[i]->state == TurboPart::MAKING && !parts[i]->hold) seen.push_back({parts[i].get(), parts[i]->at.load()}); };
        auto rate = [&](double dt) { int64_t n = 0; int k = 0; for (auto& q : seen) { bool there = false; for (auto& p : parts) there = there || p.get() == q.first; if (!there || q.first->state != TurboPart::MAKING) return 0.; n += q.first->at - q.second; k++; } return k && dt > 0 ? (double)n / dt : 0.; };
        for (;;) {
            { std::unique_lock<std::mutex> l(mm); more.wait_for(l, std::chrono::milliseconds(15)); }
            const double t = now(); if (w.cancel && *w.cancel) { w.err = L"cancelled"; return false; }
            // --- what's finished goes into the file, in order
            while (wr < parts.size()) {
                TurboPart& p = *parts[wr]; p.wait(false, true); std::deque<TurboPkt> got; const int st = p.state; { std::lock_guard<std::mutex> l(p.m); got.swap(p.pk); }
                for (auto& k : got) { p.bytes -= k.d.size(); if (!w.writeAudioUpTo(k.t) || !w.mw.block(1, k.t, k.key, k.key, k.d.data(), k.d.size())) { w.err = L"Couldn't write the output file (disk full?)."; return false; } w.nOut++; }
                if (st == TurboPart::FAILED) { w.err = p.err.empty() ? L"Blur failed." : p.err; return false; }
                if (st != TurboPart::DONE) break;
                { std::lock_guard<std::mutex> l(p.m); if (!p.pk.empty()) continue; }
                p.th.join(); wr++; if (g_blendStopEarly && p.at < std::min(p.b.load(), K1)) { w.stoppedEarly = true; return true; }   // ("Keep progress": what's in one piece from the start)
            }
            if (wr >= parts.size()) break;
            for (size_t i = wr + 1; i < parts.size(); i++) if (parts[i]->state == TurboPart::FAILED) { const std::wstring e = parts[i]->err;
                if (parts[i].get() == added) { added = nullptr; mode = 3; }
                most = (int)(parts.size() - wr) - 1; if (!giveBack(i)) { w.err = e.empty() ? L"Blur failed." : e; return false; } break; }
            // --- progress
            hist.emplace_back(t, made()); while (hist.size() > 2 && t - hist[1].first >= 3.0) hist.pop_front();
            if (progress && t - lastSay > .1) { lastSay = t; const double dt = t - hist.front().first; g_liveMade.set(ranges()); progress(std::min(1., (double)made() / (double)std::max<int64_t>(1, K1 - K0)), dt > .5 ? (double)(hist.back().second - hist.front().second) / w.outFps / dt : 0.); }
            show();
            if (t - tick < .1) continue; tick = t;
            // --- memory: parts wait their turn when it runs low (never the one being written), or when what they've made ahead piles up
            const TurboMem m = mem(); const int ease = g_turboEase; size_t ahead = 0; int going = 0, held = 0; for (size_t i = wr + 1; i < parts.size(); i++) ahead += parts[i]->bytes;
            for (size_t i = wr; i < parts.size(); i++) if (parts[i]->state <= TurboPart::MAKING) { going++; held += parts[i]->hold; }
            const bool waslow = low; low = ahead > turboAhead(m, low);
            if (low != waslow) TURBO_SAY("memory %s: %.1f GB free of %.1f, %.0f MB ahead", low ? "low" : "fine", m.ramFree / 1e9, m.ramAll / 1e9, ahead / 1e6);
            { const double d = lastTick < 0 ? 0 : t - lastTick; lastTick = t; int at = 0; for (size_t i = wr; i < parts.size(); i++) at += parts[i]->state == TurboPart::MAKING && parts[i]->at > parts[i]->a && !(parts[i]->hold && !parts[i]->front); if (at > 1) together += d; else if (at == 1) alone += d; if (low) piled += d; }
            if (low) { for (size_t i = wr + 1; i < parts.size(); i++) parts[i]->wait(true); mode = 3; continue; }
            const int want = ease ? std::min(2, best) : best;         // (a recording started meanwhile: the others wait until it's over)
            if (ease && going - held > want) { mode = 3; added = nullptr; }
            if (mode == 3 && (held || (ease && going > want))) { held = 0; int on = 1; for (size_t i = wr + 1; i < parts.size(); i++) if (parts[i]->state <= TurboPart::MAKING) { parts[i]->wait(++on > std::max(1, want)); held += parts[i]->hold; } if (held != washeld) TURBO_SAY("%s: %d at work, %d wait", ease ? "recording" : "on", going - held, held); washeld = held; }
            if (g_blendStopEarly) continue;
            // --- how many
            TurboPart& f = *parts[wr];
            TurboMem left = m; for (size_t i = wr + 1; i < parts.size(); i++) if (parts[i]->state <= TurboPart::MAKING && parts[i]->at <= parts[i]->a) {   // (what those just started haven't taken yet)
                const uint64_t v = cost + cost / 6, r = 400ull << 20; left.vramFree -= std::min(left.vramFree, v); left.ramFree -= std::min(left.ramFree, r); left.commit -= std::min(left.commit, r); }
            const bool room = turboRoom(left, cost, 400ull << 20, going, cores, ease > 0) && going < most;
            if (mode == 0) {                                          // the first one: how fast alone
                if (f.state != TurboPart::MAKING || f.at < K0 + 4) continue;
                if (vramAt > m.vramFree) cost = std::max<uint64_t>(cost, vramAt - m.vramFree);
                if (best > 1) { mode = 3; continue; }                 // (known from the last clip)
                if (!t0) { t0 = t; continue; } if (t - t0 < wait) continue;
                mark(nullptr); t0 = t; mode = 1;
            } else if (mode == 1) {
                if (t - t0 < look || seen.empty()) continue; before = rate(t - t0); if (before <= 0) { mark(nullptr); t0 = t; continue; }
                added = room ? split() : nullptr; mode = added ? 2 : 3; t0 = 0;
            } else if (mode == 2) {
                if (added->state == TurboPart::STARTING || (added->state == TurboPart::MAKING && added->at <= added->a)) continue;   // (it's still looking at the frames before its first)
                if (!t0) { t0 = t; mark(added); continue; } if (t - t0 < look) continue;
                const double after = rate(t - t0); going = 0; for (size_t i = wr; i < parts.size(); i++) going += parts[i]->state <= TurboPart::MAKING;
                TURBO_SAY("%d at once: %.1f -> %.1f frames/s for those there before", going, before, after);
                if (after <= 0) { mode = 3; continue; }
                if (turboWorth(before, after, going)) { best = going; mark(nullptr); t0 = t; mode = 1; }
                else { best = std::max(1, going - 1); if (after / before * going / (going - 1) < .97) added->wait(true); mode = 3; }   // (no faster: it waits for the ones before it)
                added = nullptr;
            } else {                                                  // settled: as many as were worth it, for as long as there's a stretch worth halving
                if (going - held < want && room) split();
            }
        }
        g_turboBest[std::max(0, std::min(2, c.smartQuality))] = best; return true;
    }
};
// whether a clip is long enough to be cut up, and nothing in its way: its frames numbered then, as the parts will count them
static std::shared_ptr<TurboRun> turboPlan(BlendRun& w, const BlendCfg& c, const std::wstring& in, const std::function<void(double, double)>& progress, std::chrono::steady_clock::time_point began) {
    std::shared_ptr<TurboRun> r(new TurboRun(w, c, in, progress, began)); TurboRun& t = *r;
    if (w.host || w.winDec || w.prev || w.preFps > 0 || turboCores() < 4) return nullptr;
    std::vector<int64_t> tv; for (size_t i = w.feedFrom; i < w.feedTo; i++) if (w.vids[i]->t >= w.accA && w.vids[i]->t <= w.accB) tv.push_back(w.vids[i]->t); std::sort(tv.begin(), tv.end()); tv.erase(std::unique(tv.begin(), tv.end()), tv.end()); if (tv.size() < 60) return nullptr;
    int64_t last = -1; for (int64_t x : tv) { last = w.slotOf(x, tv[0], last, nullptr); t.fr.push_back({x, last}); }
    w.rangeStart(tv[0]); t.sf = w.srcFps / w.outFps; t.K0 = w.k0; t.K1 = std::min<int64_t>(w.kEnd, std::max<int64_t>(1, (int64_t)std::floor((double)(last + 1) * w.outFps / w.srcFps + 1e-9)));
    t.lead = std::max<int64_t>(48, std::min<int64_t>(120, (int64_t)std::ceil(.75 * w.srcFps))); t.least = (int64_t)std::ceil(std::max(1.0, 3.0 * (double)t.lead / w.srcFps) * w.outFps);
    if (t.K1 - t.K0 < 2 * t.least) return nullptr;
    w.firstT = tv[0]; return r;
}
static bool turboWork(TurboRun& t) { const bool ok = t.run(); t.stop = true; for (auto& p : t.parts) if (p->th.joinable()) p->th.join(); t.w.turboParts = t.best; t.w.turboAlone = t.alone; t.w.turboTogether = t.together; t.w.turboPiled = t.piled; return ok; }
