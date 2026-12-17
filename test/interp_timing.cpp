// Frame timing from the motion. A full-screen pan (textured, sub-pixel exact) from a game running at GAME fps, recorded at
// 240: each recorded frame holds the latest game frame, so the steps between recorded frames are uneven. Reference = ideal
// motion blur over true time. Compares the blend with even timing vs timing from the motion; GAME=0 = even capture (control).
#include "../src/interp_engine.h"
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <vector>
static int W = 320, H = 96;
static double g_speed = 2400, g_game = 365;
static double hsh(int x, int y) { unsigned h = (unsigned)x * 374761393u + (unsigned)y * 668265263u; h = (h ^ (h >> 13)) * 1274126177u; return ((h ^ (h >> 16)) & 1023) / 1023.0; }
static double vnoise(double x, double y) {           // smooth value noise (smoothstep), exact at any sub-pixel position
    int x0 = (int)std::floor(x), y0 = (int)std::floor(y); double fx = x - x0, fy = y - y0;
    fx = fx * fx * (3 - 2 * fx); fy = fy * fy * (3 - 2 * fy);
    double a = hsh(x0, y0), b = hsh(x0 + 1, y0), c = hsh(x0, y0 + 1), d = hsh(x0 + 1, y0 + 1);
    return a + (b - a) * fx + (c - a) * fy + (a - b - c + d) * fx * fy;
}
static float tex(double x, double y) { return (float)(40 + 120 * vnoise(x / 9.0, y / 9.0) + 80 * vnoise(x / 31.0 + 50, y / 31.0)); }
static void scene(double t, std::vector<float>& f) {
    f.resize(W * H); double ox = g_speed * t;
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) f[y * W + x] = tex(x + ox, y);
}
static double g_src = 240;
static double captured(int j) { double t = j / g_src; return g_game > 0 ? std::floor(t * g_game + 1e-9) / g_game : t; }
static std::vector<std::vector<uint8_t>> run(bool retime, double& avg) {
    CpuBackend be; InterpEngine e; InterpSettings s; s.srcFps = g_src; s.interpFps = 1920; s.outFps = 60; s.continuous = true;
    s.retime = retime; s.overlay = false; s.weights.assign(33, 1.0 / 33);
    e.init(&be, W, H, W, s);
    std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2); std::vector<float> f;
    e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); };
    e.emit = [&](uint64_t, int64_t) { outs.push_back(ob); return true; };
    for (int j = 0; j < (int)(72 * g_src / 240); j++) {
        scene(captured(j), f); uint64_t b = e.acquireFrame(); uint8_t* p = (uint8_t*)(uintptr_t)b;
        for (int i = 0; i < W * H; i++) p[i] = (uint8_t)std::min(255.f, std::max(0.f, f[i] + 0.5f));
        memset(p + W * H, 128, W * H / 2); e.pushFrame(b, j);
    }
    e.finish(); avg = e.avgRetime(); return outs;
}
// ideal blur of a pan = the texture averaged over the travel: prefix sums along x (1/8 px), any exposure window, any time offset
static std::vector<std::vector<double>> P; static const double XS = 8;
static void buildP() {
    int n = (int)((W + g_speed * 0.4 + 64) * XS); P.assign(H, std::vector<double>(n + 1, 0));
    for (int y = 0; y < H; y++) for (int i = 0; i < n; i++) P[y][i + 1] = P[y][i] + tex((i + 0.5) / XS - 16, y) / XS;
}
static double Pat(int y, double x) { double u = (x + 16) * XS; int i = (int)u; double f = u - i; return P[y][i] + f * (P[y][i + 1] - P[y][i]); }
// PSNR vs the ideal blur, at the best constant time offset (a fixed latency of a ms or two is invisible; unevenness isn't)
static double score(const std::vector<std::vector<uint8_t>>& o, double& bestD) {
    double best = -1;
    for (double d = -0.8; d <= 0.8001; d += 0.02) {
        double ps = 0; int n = 0;
        for (size_t k = 3; k + 3 < o.size(); k++) {
            double t0 = ((k * 32.0 - 16.5) / 1920.0 * g_src + d) / g_src, t1 = ((k * 32.0 + 16.5) / 1920.0 * g_src + d) / g_src;
            double o0 = g_speed * t0, o1 = g_speed * t1, se = 0;
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { double r = (Pat(y, x + o1) - Pat(y, x + o0)) / (o1 - o0), e = o[k][y * W + x] - r; se += e * e; }
            ps += 10 * log10(65025.0 / (se / (W * H) + 1e-9)); n++;
        }
        if (ps / n > best) { best = ps / n; bestD = d; }
    }
    return best;
}
int main() {
    if (getenv("SPEED")) g_speed = atof(getenv("SPEED")); if (getenv("SRC")) g_src = atof(getenv("SRC")); if (getenv("BIG")) { W = 640; H = 360; }
    buildP();
    for (double game : {getenv("LOCKED") ? 0.0 : 365.0, 0.0}) {
        g_game = game; double a0, a1, d0, d1;
        auto ev = run(false, a0), mo = run(true, a1);
        double pe = score(ev, d0), pm = score(mo, d1);
        if (getenv("DUMPT") && game == 0) { FILE* fo = fopen(getenv("DUMPT"), "wb"); size_t k = mo.size() / 2; fwrite(mo[k].data(), 1, W * H, fo); fclose(fo); }
        printf("game %3.0f fps (0 = locked), pan %.0f px/s: vs ideal blur  even timing %.2f dB -> motion timing %.2f dB  (steps corrected by %.0f%%)\n",
               game, g_speed, pe, pm, a1 * 100);
    }
}
