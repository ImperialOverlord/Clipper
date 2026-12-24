// Every blend mode on one drawn game-like clip (camera pan with a turn, a mover, a crosshair and HUD, film noise): a fingerprint of the
// output (so a speed-up can be shown to change nothing), PSNR against the true continuous exposure, and the time taken.
// Usage: blend_regress [only this mode]      SRC=<fps> forces the source rate. Build: g++ -O3 -march=native -std=c++17 -w ... -lpthread
#include "../src/interp_engine.h"
#include "../src/blend.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
static int W = 480, H = 272;
static float hashf(int x, int y) { unsigned n = x * 374761393u + y * 668265263u; n = (n ^ (n >> 13)) * 1274126177u; return ((n ^ (n >> 16)) & 0xffffff) / 16777215.f; }
static const int TS = 2048; static std::vector<float> g_tex;
static void mkTex() {
    g_tex.assign((size_t)TS * TS, 0.f);
    for (int o = 0; o < 6; o++) { const int c = 128 >> o; const float a = 0.55f / (1 << o) * (o > 3 ? 1.6f : 1.f);
        for (int y = 0; y < TS; y++) for (int x = 0; x < TS; x++) {
            const int x0 = x / c, y0 = y / c, n = TS / c; float tx = (x % c) / (float)c, ty = (y % c) / (float)c; tx = tx * tx * (3 - 2 * tx); ty = ty * ty * (3 - 2 * ty);
            const float p = hashf(x0 % n + o * 999, y0 % n), q = hashf((x0 + 1) % n + o * 999, y0 % n), r = hashf(x0 % n + o * 999, (y0 + 1) % n), s = hashf((x0 + 1) % n + o * 999, (y0 + 1) % n);
            g_tex[(size_t)y * TS + x] += a * ((p + (q - p) * tx) * (1 - ty) + (r + (s - r) * tx) * ty); } }
    for (auto& v : g_tex) v = std::min(1.f, std::max(0.f, (v - 0.25f) * 1.5f));
}
static float tx(double x, double y) {
    const double fx = std::floor(x), fy = std::floor(y); const int x0 = (int)((long long)fx & (TS - 1)), y0 = (int)((long long)fy & (TS - 1)), x1 = (x0 + 1) & (TS - 1), y1 = (y0 + 1) & (TS - 1);
    const float a = (float)(x - fx), b = (float)(y - fy);
    return (g_tex[(size_t)y0 * TS + x0] * (1 - a) + g_tex[(size_t)y0 * TS + x1] * a) * (1 - b) + (g_tex[(size_t)y1 * TS + x0] * (1 - a) + g_tex[(size_t)y1 * TS + x1] * a) * b;
}
static double SPD = 1;
static double camX(double t) { return SPD * (900 * t + 500 * std::sin(t * 5)); }
static double camY(double t) { return SPD * 160 * std::sin(t * 3.1); }
struct Fl { std::vector<float> y, uv; };
static void scene(double t, Fl& f) {
    f.y.resize(W * H); f.uv.resize(W * H / 2);
    const double cx = camX(t), cy = camY(t), mx = W * 0.5 + W * 0.3 * std::sin(t * 7), my = H * 0.45 + 30 * std::cos(t * 5), hw = W * 0.05, hh = H * 0.14;
    auto col = [&](double x, double y, float* c) {
        const bool cross = (std::fabs(x - W / 2) < 1 && std::fabs(y - H / 2) < 6) || (std::fabs(y - H / 2) < 1 && std::fabs(x - W / 2) < 6);
        const bool hud = x > 12 && x < 92 && y > H - 28 && y < H - 12;
        if (cross) { c[0] = 235; c[1] = c[2] = 128; return; }
        if (hud) { const bool k = hashf((int)x / 2 + 5000, (int)y / 2 + 77) > 0.55f; c[0] = k ? 220 : 45 ;c[1] = 110; c[2] = 150; return; }
        if (std::fabs(x - mx) < hw && std::fabs(y - my) < hh) { c[0] = 60 + 150 * tx((x - mx) * 1.3 + 700, (y - my) * 1.3 + 300); c[1] = 100; c[2] = 175; return; }
        c[0] = 25 + 200 * tx(x + cx, y + cy); c[1] = 118 + 20 * tx((x + cx) * 0.3, (y + cy) * 0.3); c[2] = 122 + 16 * tx((y + cy) * 0.3 + 50, (x + cx) * 0.3); };
    float c[3];
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { col(x + 0.5, y + 0.5, c); f.y[y * W + x] = c[0]; }
    for (int y = 0; y < H / 2; y++) for (int x = 0; x < W / 2; x++) { col(2 * x + 1, 2 * y + 1, c); f.uv[y * W + 2 * x] = c[1]; f.uv[y * W + 2 * x + 1] = c[2]; }
}
struct Mode { const char* name; double src, interp, out; double amount; int kind; double gamma; };   // kind 0 manual, 1 auto (continuous), 2 smart blur, 3 manual + dedup
static uint64_t fnv(const std::vector<uint8_t>& v, uint64_t h) { for (uint8_t b : v) { h ^= b; h *= 1099511628211ull; } return h; }
int main(int argc, char** argv) {
    mkTex(); const char* only = argc > 1 ? argv[1] : nullptr; if (getenv("SPD")) SPD = atof(getenv("SPD"));
    if (getenv("BW")) { W = atoi(getenv("BW")); H = W * 9 / 16 / 2 * 2; }
    const Mode modes[] = {
        {"manual480", 480, 480, 60, 1.0, 0, 1}, {"manual240", 240, 240, 60, 1.0, 0, 1}, {"manual480half", 480, 480, 60, 0.5, 0, 1}, {"manualGamma", 480, 480, 60, 1.0, 0, 2.2},
        {"manualInterp", 240, 1920, 60, 1.0, 3, 1}, {"manualInterpG", 240, 1920, 60, 1.0, 3, 2.2}, {"manual60to1920", 60, 1920, 60, 1.0, 3, 1}, {"auto240", 240, 1920, 60, 1.0, 1, 1}, {"auto60", 60, 1920, 60, 1.0, 1, 1},
        {"auto30", 30, 1920, 30, 1.0, 1, 1}, {"smart120", 120, 1920, 60, 0.8, 2, 1}, {"smart60", 60, 1920, 60, 0.8, 2, 1}};
    for (const Mode& m : modes) {
        if (only && strcmp(only, m.name)) continue;
        BlurSettings b; b.blur = true; b.amount = m.amount; b.outFps = (int)m.out; b.weighting = "equal"; std::string e8;
        const int gap = (int)(m.interp / m.out); int bf = (int)(gap * m.amount); if (bf < 1) bf = 1; if (bf % 2 == 0) bf++;
        CpuBackend cpu; InterpPipeline e; InterpSettings s; s.srcFps = m.src; s.interpFps = m.interp; s.outFps = m.out; blurWeights(b, bf, s.weights, e8);
        if (m.kind == 0 || m.kind == 3) { s.manualBlend = true; s.sampleStep = 0; s.continuous = s.overlay = s.retime = s.linear = s.hudSharp = s.dragLock = false; s.camModel = s.noBlocks = 0; s.rgbGamma = m.gamma; s.dedup = m.kind == 3; s.dedupThreshold = 0.0014; }
        else { s.hudSharp = true; s.continuous = true; if (m.kind == 2) { s.hq = s.sharp = s.accurate = true; s.sampleStep = 0.5f; } }
        if (!e.init(&cpu, W, H, W, s, 0, nullptr, nullptr)) { printf("init\n"); return 1; }
        std::vector<uint8_t> dst((size_t)W * H * 3 / 2); std::vector<std::vector<uint8_t>> got;
        e.post->outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)dst.data(); }; e.post->emit = [&](uint64_t, int64_t) { got.push_back(dst); return true; };
        const double secs = getenv("SECS") ? atof(getenv("SECS")) : (m.out < 50 ? 0.5 : 0.35); const int n = (int)(m.src * secs) + 1;
        std::vector<std::vector<uint8_t>> in((size_t)n); Fl f;
        for (int j = 0; j < n; j++) { scene(j / m.src, f); in[j].resize(dst.size()); for (int i = 0; i < W * H; i++) in[j][i] = (uint8_t)std::min(235.f, std::max(16.f, f.y[i] + 2.f * (hashf(i, j * 7 + 3) - 0.5f) + 0.5f)); for (int i = 0; i < W * H / 2; i++) in[j][W * H + i] = (uint8_t)(f.uv[i] + 0.5f); }
        auto t0 = std::chrono::steady_clock::now();
        for (int j = 0; j < n; j++) { uint64_t h = e.acquireFrame(); memcpy((void*)(uintptr_t)h, in[j].data(), in[j].size()); if (!e.pushFrame(h, j)) { printf("push: %s\n", e.err.c_str()); return 1; } }
        if (!e.finish()) { printf("finish: %s\n", e.err.c_str()); return 1; }
        const double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        uint64_t h = 1469598103934665603ull; for (auto& g : got) h = fnv(g, h);
        // truth: the continuous exposure the window stands for (its centre c, its width)
        double sse = 0, worst = 99, rs[4] = {}; long long rn[4] = {}; long long cnt = 0; int from = 2, to = (int)got.size() - 3; std::vector<float> acc((size_t)W * H);
        if (!getenv("NOPSNR")) for (int k = from; k < to; k += 2) {
            std::fill(acc.begin(), acc.end(), 0.f); const double c = std::floor(k * m.interp / m.out + 1e-9) / m.interp, half = 0.5 * bf / m.interp; const int N = 48;
            for (int q = 0; q < N; q++) { scene(c - half + 2 * half * (q + 0.5) / N, f); for (int i = 0; i < W * H; i++) acc[i] += f.y[i] / N; }
            double se = 0; for (int i = 0; i < W * H; i++) { const double d = got[k][i] - acc[i]; se += d * d; const int x = i % W, y = i / W; const int r = x > 4 && x < 100 && y > H - 36 && y < H - 4 ? 1 : std::abs(x - W / 2) < 16 && std::abs(y - H / 2) < 16 ? 2 : x < 24 || y < 16 || x >= W - 24 || y >= H - 16 ? 3 : 0; rs[r] += d * d; rn[r]++; } sse += se; cnt += W * H; worst = std::min(worst, 10 * std::log10(65025. * W * H / se)); }
        auto P_ = [&](int r) { return rn[r] ? 10 * std::log10(65025. * rn[r] / std::max(1e-9, rs[r])) : 0.; };
        printf("%-16s %016llx  %3d frames  %6.2f dB (worst %.2f) scene %.1f hud %.1f crosshair %.1f edges %.1f  %7.1f ms\n", m.name, (unsigned long long)h, (int)got.size(), cnt ? 10 * std::log10(65025. * cnt / sse) : 0., worst, P_(0), P_(1), P_(2), P_(3), el * 1000);
        fflush(stdout);
        if (const char* d = getenv("DUMP")) { FILE* o = fopen((std::string(d) + "/" + m.name + ".yuv").c_str(), "wb"); for (auto& g : got) fwrite(g.data(), 1, g.size(), o); fclose(o); }
    }
}
