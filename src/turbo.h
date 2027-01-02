// turbo.h - Turbo: a clip blurred in several stretches at once, each by a run of its own (BlendRun) on a queue of its own in one CUDA context, so their
// kernels overlap where one run alone leaves the GPU waiting. The frames are the same ones: every part keeps the whole clip's numbering, looks at the
// recorded frames before its first one (the HUD, the camera, the pointer: known by then as they would be), and starts with a keyframe as the encoder makes
// them every two seconds anyway. How many there are works itself out (turbo_pace.h): one more as long as that made it faster, as many as leave Windows and everything
// else their memory. Every way of blurring can do it: NVIDIA, AMD and Intel graphics, the processor alone, clips Windows decodes, frames made in between first. Nothing is set on the PC: priorities are the blur process's own and gone with it (blurproc.h).
#pragma once
#include <condition_variable>
#include "turbo_pace.h"

inline std::atomic<int> g_turboEase{0};                               // 1: Clipper is recording or holds a replay buffer: two parts at most, behind it in every queue (blurproc.h)
inline int g_turboBest[3] = {0, 0, 0};                                // how many parts were worth it last, by Smart Blur Quality (0: not known yet)

struct TurboPkt { int64_t t; bool key; std::vector<uint8_t> d; };
struct TurboPart {                                                    // one stretch of the clip
    enum { STARTING, MAKING, DONE, FAILED };
    int64_t a = 0, from = 0; std::atomic<int64_t> b{INT64_MAX}, at{0};   // output frames [a, b), the next to come; the first recorded frame it looks at
    std::atomic<bool> hold{false}, front{false}; std::atomic<bool> shown{false}; std::atomic<int> state{STARTING};   // shown: the live view is of this one
    std::mutex m; std::deque<TurboPkt> pk; std::atomic<size_t> bytes{0}; std::condition_variable* more = nullptr; std::condition_variable go;   // what it has encoded, until its turn to be written; go: held or not, first in line now
    std::wstring err; std::thread th; std::vector<uint8_t> head;   // head: how its codec is set up (the encoder behind Windows says so with its first picture)
    void wait(bool h, bool first = false) { if (h == hold && first == front) return; { std::lock_guard<std::mutex> l(m); hold = h; front = first; } go.notify_all(); }
    void put(int64_t t, bool key, std::vector<uint8_t>& d) { { std::lock_guard<std::mutex> l(m); bytes += d.size(); pk.push_back({t, key, d}); } if (more) more->notify_one(); }
};

// an output frame of a part: 1 its own, 0 before its stretch (drawn only so that the exposure has settled), 2 past it, -1 cancelled. Waits while it's held
static int turboTake(TurboPart* t, int64_t k, const std::atomic<bool>* stop) {
    if (t->hold) { std::unique_lock<std::mutex> l(t->m); while (t->hold && !t->front) { if (stop && *stop) return -1; t->go.wait_for(l, std::chrono::milliseconds(200)); } }
    if (k < t->a) return 0; if (k >= t->b) return 2; t->at = k + 1; return 1;
}
static void turboPut(TurboPart* t, int64_t ms, bool key, std::vector<uint8_t>& d) { t->put(ms, key, d); }
static void turboHead(TurboPart* t, const std::vector<uint8_t>& h) { std::lock_guard<std::mutex> l(t->m); t->head = h; }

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
    if (parts > 1 || recording) if (cores - 2 * (parts + 1) < (recording ? 4 : 2)) return false;   // (a part keeps a thread and a bit busy; a second one is tried on any PC, and goes if it's no use)
    return m.ramFree >= turboRamKeep(m.ramAll) + host && m.commit >= (1ull << 30) + host && m.vramFree >= turboVramKeep(m.vramAll) + cost + cost / 6;
}
// how much may be made ahead of what's written: that's all that grows while the parts run. What they work in is theirs from the start, and a part that
// waits gives none of it back - with little memory left in Windows they waited for nothing, and the clip was made one part after the other
static inline uint64_t turboAhead(const TurboMem& m, bool low) {
    uint64_t most = std::min<uint64_t>(1ull << 30, m.ramAll / 16); if (m.ramFree < turboRamKeep(m.ramAll) / 2) most = std::min<uint64_t>(most, std::max<uint64_t>(64ull << 20, m.ramFree / 4)); return low ? most / 2 : most; }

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
        if (w.gpuHip) {                                                // (OpenCL doesn't say what's free: all of it but what we hold, and a graphics card in the processor has the PC's)
            uint64_t all = 0, ours = 0; bool shared = false; w.vram(all, ours, shared); m.vramAll = all; m.vramFree = all > ours ? all - ours : 0; if (shared) m.vramFree = std::min(m.vramFree, m.ramFree); return m; }
        if (w.host) { m.vramAll = m.ramAll; m.vramFree = m.ramFree; return m; }
        size_t f = 0, a = 0; if (info && info(&f, &a) == CUDA_SUCCESS) { m.vramFree = f; m.vramAll = a; } return m; }
    // does the driver give n more encoder sessions? (consumer cards allow a few in all; asked by opening them)
    bool encoders(int n) const {
        if (w.host) return true;                                       // (Windows' encoder: a part that gets none gives its stretch back)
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
            if (r.host != w.host || r.gpuHip != w.gpuHip) { r.err = L"internal: part"; break; }   // (all of it on the same card)
            CudaFunctions* const F = r.host ? r.hf : r.cu;
            if (r.cb && F->cuStreamCreate(&r.cb->mq, CU_STREAM_NON_BLOCKING) != CUDA_SUCCESS) { r.cb->mq = nullptr; r.err = L"Out of GPU memory."; break; }
            if (r.cb) for (int k = 0; k < 4; k++) if (g_kernelRace[k].pick < 0) r.cb->fRace[k][1] = nullptr;   // (with others at work which build is faster can't be told)
            r.winDec = w.winDec; if (!(r.host ? r.initEncoderMf(cc) : r.initEncoder(cc))) break;
            if (!r.host && r.av1 != w.av1) { r.err = L"NVENC session failed."; break; }   // (one file, one codec)
            if (!w.is.overlay) r.is.overlay = false;
            if (!r.initEngine(cc)) break;
            if (t->from > 0) { r.eng->post->startAt(std::max<int64_t>(0, t->a - warm)); if (r.eng->pre) r.eng->pre->startAt((int64_t)std::ceil((double)t->from * r.preFps / r.srcFps)); }
            t->state = TurboPart::MAKING;
            if (!(r.host || r.winDec ? r.decodeWin(nullptr, began) : r.decodeNv(nullptr, began))) break;
            if (!r.rangeDone || r.stoppedEarly) if (!r.eng->finish()) { if (r.err.empty()) r.err = std::wstring(r.eng->err.begin(), r.eng->err.end()); break; }   // (the clip's end; else another part goes on from here)
            if (r.host ? !r.me->finish(r.hpk) || !r.writeHostPkts() : !r.flushEnc()) { if (r.err.empty() && r.me) r.err = r.me->err; break; }
            ok = true;
        } while (false);
        if (ok) { std::lock_guard<std::mutex> l(tm); w.times.enc += r.times.enc; w.times.gpu += r.times.gpu; w.tally(r); }
        t->err = r.err; CudaFunctions* cu = w.host ? w.hf : w.cu; CUstream mq = r.cb ? r.cb->mq : nullptr; if (mq) cu->cuStreamSynchronize(mq); rp.reset(); if (mq) cu->cuStreamDestroy(mq);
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
        double lastSay = -1, tick = -1; std::deque<std::pair<double, int64_t>> hist; bool low = false, costKnown = false; int washeld = 0, peak = 1;
        TurboPace pace;
        auto made = [&] { int64_t n = 0; for (auto& p : parts) n += std::max<int64_t>(0, std::min(p->at.load(), p->b.load()) - p->a); return n; };
        for (;;) {
            { std::unique_lock<std::mutex> l(mm); more.wait_for(l, std::chrono::milliseconds(15)); }
            const double t = now(); if (w.cancel && *w.cancel) { w.err = L"cancelled"; return false; }
            // --- what's finished goes into the file, in order
            while (wr < parts.size()) {
                TurboPart& p = *parts[wr]; p.wait(false, true); std::deque<TurboPkt> got; const int st = p.state; { std::lock_guard<std::mutex> l(p.m); got.swap(p.pk); }
                if (!w.begun && !got.empty()) { { std::lock_guard<std::mutex> l(p.m); w.hvcc = p.head; } if (w.hvcc.empty() || !w.beginOut()) { if (w.err.empty()) w.err = L"Couldn't write the output file."; return false; } w.begun = true; }
                for (auto& k : got) { p.bytes -= k.d.size(); if (!w.writeAudioUpTo(k.t) || !w.mw.block(1, k.t, k.key, k.key, k.d.data(), k.d.size())) { w.err = L"Couldn't write the output file (disk full?)."; return false; } w.nOut++; }
                if (st == TurboPart::FAILED) { w.err = p.err.empty() ? L"Blur failed." : p.err; return false; }
                if (st != TurboPart::DONE) break;
                { std::lock_guard<std::mutex> l(p.m); if (!p.pk.empty()) continue; }
                p.th.join(); wr++; if (g_blendStopEarly && p.at < std::min(p.b.load(), K1)) { w.stoppedEarly = true; return true; }   // ("Keep progress": what's in one piece from the start)
            }
            if (wr >= parts.size()) break;
            for (size_t i = wr + 1; i < parts.size(); i++) if (parts[i]->state == TurboPart::FAILED) { const std::wstring e = parts[i]->err;
                most = (int)(parts.size() - wr) - 1; if (!giveBack(i)) { w.err = e.empty() ? L"Blur failed." : e; return false; } break; }
            // --- progress
            hist.emplace_back(t, made()); while (hist.size() > 2 && t - hist[1].first >= 3.0) hist.pop_front();
            if (progress && t - lastSay > .1) { lastSay = t; const double dt = t - hist.front().first; g_liveMade.set(ranges()); progress(std::min(1., (double)made() / (double)std::max<int64_t>(1, K1 - K0)), dt > .5 ? (double)(hist.back().second - hist.front().second) / w.outFps / dt : 0.); }
            show();
            if (t - tick < .1) continue; tick = t;
            // --- memory: parts wait their turn when it runs low (never the one being written), or when what they've made ahead piles up
            const TurboMem m = mem(); const int ease = g_turboEase; size_t ahead = 0; for (size_t i = wr + 1; i < parts.size(); i++) ahead += parts[i]->bytes;
            const bool waslow = low; low = ahead > turboAhead(m, low);
            if (low != waslow) TURBO_SAY("memory %s: %.1f GB free of %.1f, %.0f MB ahead", low ? "low" : "fine", m.ramFree / 1e9, m.ramAll / 1e9, ahead / 1e6);
            { const double d = lastTick < 0 ? 0 : t - lastTick; lastTick = t; int at = 0; for (size_t i = wr; i < parts.size(); i++) at += parts[i]->state == TurboPart::MAKING && parts[i]->at > parts[i]->a && !(parts[i]->hold && !parts[i]->front); peak = std::max(peak, at); if (at > 1) together += d; else if (at == 1) alone += d; if (low) piled += d; }
            if (low) { for (size_t i = wr + 1; i < parts.size(); i++) parts[i]->wait(true); continue; }
            if (g_blendStopEarly) continue;
            // --- how many (a recording started meanwhile: two at most until it's over)
            TurboMem left = m; int there = 0; std::vector<TurboPace::Seen> at; for (size_t i = wr; i < parts.size(); i++) if (parts[i]->state <= TurboPart::MAKING) { there++;
                if (parts[i]->at > parts[i]->a) { if (!(parts[i]->hold && !parts[i]->front)) at.push_back({parts[i].get(), parts[i]->at - parts[i]->a}); }
                else if (i > wr) { const uint64_t v = cost + cost / 6, r = 400ull << 20; left.vramFree -= std::min(left.vramFree, v); left.ramFree -= std::min(left.ramFree, r); left.commit -= std::min(left.commit, r); } }   // (what those just started haven't taken yet)
            if (parts[0]->at > K0 && vramAt > m.vramFree && !costKnown) { cost = std::max<uint64_t>(cost, vramAt - m.vramFree); costKnown = true; }   // (what the first one took)
            const int want = pace.tick(t, at, there >= pace.want, (there > pace.want || turboRoom(left, cost, 400ull << 20, there, cores, ease > 0)) && there <= most, std::min(ease ? 2 : 6, most), best);
            int on = 1; for (size_t i = wr + 1; i < parts.size(); i++) if (parts[i]->state <= TurboPart::MAKING) parts[i]->wait(++on > want); if (on - 1 != washeld) TURBO_SAY("%d there, %d to be at work (look %d: %.2fx)", on, want, pace.done, pace.gain); washeld = on - 1;
            if (there < want && there < most && turboRoom(left, cost, 400ull << 20, there, cores, ease > 0)) split();
        }
        best = std::min(pace.want, std::max(1, peak)); g_turboBest[std::max(0, std::min(2, c.smartQuality))] = best; return true;
    }
};
// whether a clip is long enough to be cut up, and nothing in its way: its frames numbered then, as the parts will count them
static std::shared_ptr<TurboRun> turboPlan(BlendRun& w, const BlendCfg& c, const std::wstring& in, const std::function<void(double, double)>& progress, std::chrono::steady_clock::time_point began) {
    std::shared_ptr<TurboRun> r(new TurboRun(w, c, in, progress, began)); TurboRun& t = *r;
    if (w.prev || turboCores() < 2) return nullptr;
    std::vector<int64_t> tv; for (size_t i = w.feedFrom; i < w.feedTo; i++) if (w.vids[i]->t >= w.accA && w.vids[i]->t <= w.accB) tv.push_back(w.vids[i]->t); std::sort(tv.begin(), tv.end()); tv.erase(std::unique(tv.begin(), tv.end()), tv.end()); if (tv.size() < 60) return nullptr;
    int64_t last = -1; for (int64_t x : tv) { last = w.slotOf(x, tv[0], last, nullptr); t.fr.push_back({x, last}); }
    w.rangeStart(tv[0]); t.sf = w.srcFps / w.outFps; t.K0 = w.k0; t.K1 = std::min<int64_t>(w.kEnd, std::max<int64_t>(1, (int64_t)std::floor((double)(last + 1) * w.outFps / w.srcFps + 1e-9)));
    t.lead = std::max<int64_t>(48, std::min<int64_t>(120, (int64_t)std::ceil(.75 * w.srcFps))); t.least = (int64_t)std::ceil(std::max(1.0, 3.0 * (double)t.lead / w.srcFps) * w.outFps);
    if (t.K1 - t.K0 < 2 * t.least) return nullptr;
    w.firstT = tv[0]; return r;
}
static bool turboWork(TurboRun& t) { const bool ok = t.run(); t.stop = true; for (auto& p : t.parts) if (p->th.joinable()) p->th.join(); t.w.turboParts = t.best; t.w.turboAlone = t.alone; t.w.turboTogether = t.together; t.w.turboPiled = t.piled; return ok; }
