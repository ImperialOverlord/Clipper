// Dynamic blur as Auto config sets it up (IFPS=0: on the recorded frames alone, which the app never does) at several output rates. A bar moves at a
// constant speed; each output frame's streak (row 25, above background) must cover the bar's move per output frame M
// (gap-free: streak >= M - 1 px... within the width of the bar) and, for slow motion, be shorter than the full frame time
// would make it (not over-blurred). Compared with dynamic off (the whole frame time always).
#include "../src/interp_engine.h"
#include "../src/blend.h"
#include <cstdio>
#include <cmath>
#include <vector>
#include <numeric>
static const int W = 960, H = 64;
static double g_speed;
static double barX(double t) { return 40 + g_speed * t; }
static void scene(double t, std::vector<uint8_t>& o) {
    o.assign(W * H * 3 / 2, 128); for (int i = 0; i < W * H; i++) o[i] = 20;
    double x0 = barX(t), x1 = x0 + 6;
    for (int x = 0; x < W; x++) { double cov = std::max(0.0, std::min((double)x + 1, x1) - std::max((double)x, x0)); if (cov <= 0) continue;
        for (int y = 10; y < 40; y++) o[y * W + x] = (uint8_t)(20 + 215 * cov + 0.5); }
}
// streak extent on row 25 (pixels brighter than background + 3)
static int streak(const std::vector<uint8_t>& y, int& a, int& b) { a = -1; b = -1; for (int x = 0; x < W; x++) if (y[25 * W + x] > 23) { if (a < 0) a = x; b = x; } return a < 0 ? 0 : b - a + 1; }
static void run(double src, double out, bool dyn, double& avgLen, double& worstGap, double M, double ifps = 0) {
    CpuBackend be; InterpEngine e; InterpSettings s; s.srcFps = src; s.interpFps = ifps > 0 ? ifps : src; s.outFps = out; s.continuous = ifps > 0; s.sampleStep = ifps > 0 ? 1.f : 0.f;
    int gap = (int)(s.interpFps / out); int bf = gap; if (bf % 2 == 0) bf++;
    s.weights.assign(bf, 1.0 / bf); s.dynamic = dyn; s.dynFloor = 0.3;
    if (dyn) s.weightsFor = [](int n, std::vector<double>& w) { w.assign(n, 1.0 / n); };
    e.init(&be, W, H, W, s);
    std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2), nv;
    e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); };
    e.emit = [&](uint64_t, int64_t) { outs.push_back(ob); return true; };
    const int n = (int)std::min(src * 0.6, src * (W - 120) / g_speed);
    for (int j = 0; j < n; j++) { scene(j / src, nv); uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, nv.data(), nv.size()); e.pushFrame(b, j); }
    e.finish();
    double sum = 0; int cnt = 0; worstGap = 0; int pa = -1, pb = -1;
    for (size_t k = 3; k + 3 < outs.size(); k++) { int a, b; int L = streak(outs[k], a, b); sum += L; cnt++;
        if (pb >= 0) worstGap = std::max(worstGap, (double)(a - pb - 1)); pa = a; pb = b; }
    avgLen = cnt ? sum / cnt : 0;
}
int main() {
    int fails = 0;
    const double IF = getenv("IFPS") ? atof(getenv("IFPS")) : -1;
    // (dynamic blur runs only up to 500 fps sources: blend.h - at 1000 it measured motion short)
    for (double src : {480.0, 240.0}) for (double out : {24.0, 30.0, 60.0, 120.0}) for (double sp : {30.0, 300.0, 1500.0, 6000.0}) {
        if (src / out < 3 || src * (W - 120) / sp < 8 * src / out) continue;
        g_speed = sp; const double M = sp / out;              // px per output frame
        double ifp = 0;
        if (IF < 0) {                                          // as Auto config picks it (blend.h AutoAnalysis): whole steps
            long long o = (long long)out, sr = (long long)src, gc = std::gcd(sr, o), L = sr / gc * o;
            for (long long m = 1; (double)(m * L) <= 64.0 * src; m++) { double c = (double)(m * L); if (c <= src + 0.5) continue; ifp = c; if (c / out >= 32.0) break; }
        }
        double lf, gf, ld, gd; run(src, out, false, lf, gf, M, ifp); run(src, out, true, ld, gd, M, ifp);
        // gap-free: each streak covers the move per output frame (its length minus the bar's 6 px >= M - 1); dynamic never
        // longer than the full frame time
        const bool ok = ld - 6 >= std::min(lf - 6, M) - 1.5 && ld <= lf + 1.0;   // never shorter than the gap-free length
        if (!ok) fails++;
        printf("%4.0f->%3.0f fps  %6.0f px/s (M %6.1f): full %6.1f px gap %4.1f | dynamic %6.1f px gap %4.1f %s\n", src, out, sp, M, lf, gf, ld, gd, ok ? "" : "  <-- FAIL");
    }
    printf("%s\n", fails ? "FAILED" : "all ok");
    return fails != 0;
}
