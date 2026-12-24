// Clipper's manual blending (Auto config and Smart Blur off) against Blur (f0e) on real frames: for each output frame k,
// Blur blends frames floor(k * src / out) - r .. + r (clamped to the clip) with its weights, after VapourSynth's FrameBlend.
// Each source frame here is one flat grey level, so the expected luma is exactly the weighted sum.
#include "../src/interp_engine.h"
#include "../src/blend.h"
#include <cstdio>
#include <cmath>
static const int W = 64, H = 36;
static int lvl(int64_t j) { return 16 + std::abs((int)((j * 5) % 400) - 200); }   // (a smooth ramp: no jump a scene cut would explain)
int main() {
    int fails = 0, cases = 0;
    const double MUL = getenv("MUL") ? atof(getenv("MUL")) : 1;
    for (double src : {240.0, 144.0, 360.0, 165.0, 120.0}) for (double out : {60.0, 30.0}) for (const char* wt : {"equal", "gaussian_sym", "pyramid", "ascending"}) for (double amt : {1.0, 0.5}) {
        const double I = getenv("ABS") ? atof(getenv("ABS")) : src * MUL;
        BlurSettings b; b.blur = true; b.amount = amt; b.outFps = (int)out; b.weighting = wt; std::string err;
        int gap = (int)(I / out), bf = (int)(gap * amt); if (bf < 1) bf = 1; if (bf % 2 == 0) bf++;
        std::vector<double> w; if (!blurWeights(b, bf, w, err)) { printf("weights %s\n", err.c_str()); return 1; }
        CpuBackend cpu; InterpEngine e; InterpSettings s; s.srcFps = src; s.interpFps = I; s.outFps = out; s.weights = w;
        s.manualBlend = true; s.sampleStep = 0; s.continuous = s.overlay = s.retime = s.linear = false;
        if (!e.init(&cpu, W, H, W, s)) { printf("init\n"); return 1; }
        std::vector<uint8_t> dst((size_t)W * H * 3 / 2); std::vector<int> got;
        e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)dst.data(); };
        e.emit = [&](uint64_t, int64_t) { got.push_back(dst[(H / 2) * W + W / 2]); return true; };
        const int n = (int)(src * 1.0);
        for (int j = 0; j < n; j++) { uint64_t h = e.acquireFrame(); uint8_t* p = (uint8_t*)(uintptr_t)h; memset(p, lvl(j), W * H); memset(p + W * H, 128, W * H / 2); e.pushFrame(h, j); }
        e.finish();
        const int r = bf / 2; int bad = 0, worst = 0; size_t K = (size_t)std::floor((n - 1) * out / src + 1e-9) + 1;
        for (size_t k = 0; k < got.size() && k < K; k++) {
            int64_t c = (int64_t)std::floor(k * I / out); double acc = 0; const int64_t last = (int64_t)std::floor((n - 1) * I / src + 1e-9);
            for (int i = -r; i <= r; i++) { int64_t f = std::min<int64_t>(last, std::max<int64_t>(0, c + i)); double t = f * src / I; int64_t a = (int64_t)std::floor(t); double fr = t - a;
                acc += w[i + r] * (fr > 1e-9 ? (1 - fr) * lvl(a) + fr * lvl(std::min<int64_t>(n - 1, a + 1)) : lvl(a)); }
            int d = std::abs(got[k] - (int)std::lround(acc)); if (d > 1) bad++; worst = std::max(worst, d);
        }
        cases++;
        if (bad || got.size() != K) { fails++; printf("%3.0f->%2.0f %-12s amt %.1f: %zu frames (Blur %zu), %d off by >1 (worst %d)\n", src, out, wt, amt, got.size(), K, bad, worst); }
    }
    printf("%d of %d cases match Blur\n", cases - fails, cases);
    return fails != 0;
}
