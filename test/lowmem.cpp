// Every allocation of a Smart Blur run refused in turn (one alone, or that one and all after it, as when the graphics memory is full): the
// blur ends with an error or carries on without what it couldn't get - it never touches memory it wasn't given, gives nothing back twice, and
// a run that carried on leaves nothing behind (after an error the whole GPU context goes, Rig's destructor).
//   lowmem [step]     every step-th allocation (1)
// Build: g++ -O2 -g -fsanitize=address,undefined -fno-sanitize-recover=address -std=c++17 -w -Isrc -Isrc/ffnvcodec test/lowmem.cpp -o lowmem -lpthread
#include "../src/blend.h"
#include <cmath>
#include <set>
static const int W = 256, H = 144;
struct Short : CpuBackend {
    long long n = 0, no = -1; bool rest = false; std::set<uint64_t> have; int bad = 0;
    ~Short() { for (uint64_t d : have) CpuBackend::release(d); }
    bool alloc(uint64_t& d, size_t s) override { const long long k = n++; if (no >= 0 && (rest ? k >= no : k == no)) { d = 0; return false; } if (!CpuBackend::alloc(d, s)) return false; have.insert(d); return true; }
    void release(uint64_t d) override { if (d && !have.erase(d)) bad++; CpuBackend::release(d); }
};
static float tex(double x, double y) { return 120 + 50 * sin(x * .11) * cos(y * .13) + 30 * sin(x * .37 + y * .21) + 12 * sin(x * 1.1); }
int main(int argc, char** argv) {
    const int step = argc > 1 ? atoi(argv[1]) : 1; BlurSettings b; b.outFps = 60; b.weighting = "equal"; b.interpolate = true; b.hudSharp = b.retime = true; BlendCfg c; c.autoConfig = c.autoBlur = true;
    { char f[32]; snprintf(f, sizeof f, "%.0f", gaplessFps(60, 60)); b.interpolatedFps = f; }
    auto once = [&](long long no, bool rest, long long& count, int& out) {
        Short be; be.no = no; be.rest = rest; be.threads = 1; bool ok = true; out = 0; {
            InterpSettings is; double pre = 0; std::wstring e; if (!blurSetup(b, c, 60, 60, false, is, pre, e)) return -1;
            InterpPipeline eng; std::vector<uint8_t> dst((size_t)W * H * 3 / 2); ok = eng.init(&be, W, H, W, is, pre, nullptr, nullptr);
            if (ok) { eng.post->outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)dst.data(); }; eng.post->emit = [&](uint64_t, int64_t) { out++; return true; };
                for (int j = 0; j < 9 && ok; j++) { const uint64_t h = eng.acquireFrame(); if (!h) { ok = false; break; } uint8_t* v = (uint8_t*)(uintptr_t)h; const double t = j / 60., px = 1100 * t + 90 * sin(t * 9);
                    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) v[y * W + x] = (uint8_t)(x > 20 && x < 80 && y > 10 && y < 40 ? .5 * tex(x + px, y) + 14 : x > 100 && x < 130 && y == 20 ? 230 : tex(x + px, y + 40 * t)); memset(v + W * H, 128, W * H / 2);
                    ok = eng.pushFrame(h, j); }
                if (ok) ok = eng.finish(); } }
        count = be.n; if ((ok && !be.have.empty()) || be.bad) { printf("allocation %lld%s refused: %d buffers never given back, %d given back twice\n", no, rest ? " and all after" : "", (int)be.have.size(), be.bad); return -1; }
        return ok ? 1 : 0; };
    long long n = 0, m; int out = 0, bad = 0, went = 0, ended = 0; if (once(-1, false, n, out) != 1) { puts("FAIL: the blur itself"); return 1; } const int all = out;
    for (long long k = 0; k < n; k += step) for (int rest = 0; rest < 2; rest++) { const int r = once(k, rest != 0, m, out); if (r < 0) bad++; else if (r) { went++; if (out != all) { printf("allocation %lld: %d of %d frames\n", k, out, all); bad++; } } else ended++; }
    printf("%s: %lld allocations refused in turn: %d times it carried on, %d times it ended with an error\n", bad ? "FAIL" : "PASS", n, went, ended); return bad != 0;
}
