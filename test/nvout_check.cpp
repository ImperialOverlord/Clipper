// The thread that collects NVENC's frames (src/nvout48.h) against a stand-in encoder: B-frames held back, uneven speed, hold-ups
// and an encoder that hangs. build: x86_64-w64-mingw32-g++ -std=c++17 -O2 -static test/nvout_check.cpp -lavrt -lwinmm -o nvout_check.exe
#include <windows.h>
#include <avrt.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <algorithm>
#include "../src/nvEncodeAPI.h"
#include "../src/nvout48.h"
struct Bs { int64_t idx = -1; bool locked = false; uint8_t b[8]; };
struct Job { Bs* b; HANDLE ev; int64_t idx; };
static std::mutex m; static std::deque<Job> q; static std::atomic<bool> quit{false}, hang{false}; static std::atomic<int> hold{0}, bad{0};
static double period = 1;                                              // ms a frame
static double ms() { static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }(); LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart * 1000.0 / f.QuadPart; }
static void encoder() {
    double at = ms();
    while (!quit) {
        Job j; { std::lock_guard<std::mutex> l(m); if (q.empty() || hang) { j.b = nullptr; } else { j = q.front(); q.pop_front(); } }
        if (!j.b) { Sleep(1); at = std::max(at, ms()); continue; }
        if (int h = hold.exchange(0)) { Sleep(h); at = ms(); }
        at += period; while (ms() < at) Sleep(at - ms() > 1.5 ? 1 : 0);
        if (j.b->locked) bad++;                                       // written while it was being read
        j.b->idx = j.idx; SetEvent(j.ev);
    }
}
static NVENCSTATUS NVENCAPI lockB(void*, NV_ENC_LOCK_BITSTREAM* l) { Bs* b = (Bs*)l->outputBitstream; if (b->idx < 0) { bad++; return NV_ENC_ERR_GENERIC; } b->locked = true; l->bitstreamBufferPtr = b->b; l->bitstreamSizeInBytes = 8; l->outputTimeStamp = b->idx; l->pictureType = b->idx % 720 ? NV_ENC_PIC_TYPE_P : NV_ENC_PIC_TYPE_IDR; return NV_ENC_SUCCESS; }
static NVENCSTATUS NVENCAPI unlockB(void*, NV_ENC_OUTPUT_PTR p) { Bs* b = (Bs*)p; b->locked = false; b->idx = -1; return NV_ENC_SUCCESS; }
struct R { double worst = 0; int64_t got = 0; bool order = true; int noRoom = 0; double endMs = 0; int tooSlow = 0; };
static R run(int fps, int frames, int pool, int bf, double per, int holdEvery, int holdMs, bool hangs) {
    period = per; hang = false; hold = 0; q.clear(); R r; NV_ENCODE_API_FUNCTION_LIST nv{}; nv.nvEncLockBitstream = lockB; nv.nvEncUnlockBitstream = unlockB;
    std::vector<Bs> b(pool); std::vector<NV_ENC_OUTPUT_PTR> bp; std::vector<HANDLE> ev; for (auto& x : b) { bp.push_back(&x); ev.push_back(CreateEventW(nullptr, FALSE, FALSE, nullptr)); }
    std::vector<char> seen(frames + 8); NvOut o; o.start(&nv, nullptr, bp.data(), ev.data(), pool, [&](const uint8_t*, size_t, int64_t i, bool) { if (i < 0 || i >= frames || seen[i]) r.order = false; else seen[i] = 1; r.got++; }, [&] { r.order = false; });
    std::vector<int64_t> held; int64_t sent = 0; EncLag lag; lag.freq = 1000000; const double t0 = ms(); std::deque<Job> back;
    auto submit = [&](int64_t i, bool eos) {                            // mini GOP of bf + 1: the last goes first, the others follow
        if (!eos) held.push_back(i);
        if ((int)held.size() == bf + 1 || eos) {
            std::vector<int64_t> ord; if (!held.empty()) { ord.push_back(held.back()); for (size_t k = 0; k + 1 < held.size(); k++) ord.push_back(held[k]); }
            std::lock_guard<std::mutex> l(m); for (auto x : ord) { static int64_t out; if (ord[0] == bf || (ord.size() && sent <= bf + 1)) if (x == ord[0]) out = 0; q.push_back({&b[out % pool], ev[out % pool], x}); out++; }
            held.clear(); return true;
        }
        return false;
    };
    for (int i = 0; i < frames; i++) {
        while (ms() < t0 + i * 1000.0 / fps) Sleep(0);
        if (holdEvery && i % holdEvery == holdEvery / 2) hold = holdMs;
        if (hangs && i == frames / 2) hang = true;
        const double a = ms(); const bool ok = o.room(sent, hangs ? 200 : 5000); const double w = ms() - a; r.worst = std::max(r.worst, w);
        if (lag.frame((int64_t)(ms() * 1000), (int64_t)(w * 1000))) r.tooSlow++;
        if (!ok) { r.noRoom++; break; }
        sent++; if (submit(i, false)) o.push(sent);
    }
    submit(0, true); o.push(sent); const double e = ms(); o.finish(); r.endMs = ms() - e;
    for (int i = 0; i < (hangs ? 0 : (int)sent); i++) if (!seen[i]) r.order = false;
    for (auto h : ev) CloseHandle(h); return r;
}
int main() {
    timeBeginPeriod(1); std::thread th(encoder); int fail = 0;
    auto say = [&](const char* n, const R& r, bool ok) { printf("%-44s %s  got %lld, longest wait %.1f ms, end %.0f ms, too slow %d\n", n, ok && !bad ? "ok" : "FAIL", (long long)r.got, r.worst, r.endMs, r.tooSlow); fail += !(ok && !bad); fflush(stdout); };
    { R r = run(360, 1801, 28, 2, 1.0, 0, 0, false); say("360 fps, fast encoder", r, r.order && r.got == 1801 && r.worst < 2 && !r.tooSlow); }
    { R r = run(360, 1801, 28, 2, 1.0, 360, 55, false); say("360 fps, held up 55 ms every second", r, r.order && r.got == 1801 && r.worst < 3 && !r.tooSlow); }
    { R r = run(360, 1800, 28, 0, 1.5, 360, 150, false); say("360 fps, held up 150 ms every second", r, r.order && r.got == 1800 && !r.tooSlow); }
    { R r = run(360, 1801, 28, 2, 4.0, 0, 0, false); say("360 fps, encoder makes 250", r, r.order && r.got == 1801 && r.tooSlow > 0); }
    { R r = run(360, 720, 28, 2, 1.0, 0, 0, true); say("the encoder hangs", r, r.noRoom == 1 && r.endMs < 4000); }
    auto f = encFits(1, true), g = encFits(6, true), h = encFits(3, false);
    if (f.size() != 3 || f[1].maxB != 0 || !f[2].lowLatency || g.size() != 5 || g[1].preset != 4 || h.size() != 2 || h[1].preset != 1) { printf("FAIL encFits\n"); fail++; }
    quit = true; th.join(); printf(fail ? "FAILED\n" : "all ok\n"); return fail;
}
