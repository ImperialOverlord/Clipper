// Smoothness across speeds: a bright bar accelerates from 0 to 20,000 px/s over a textured background that pans faster and
// faster too (camera turn). Each output frame vs the ideal continuous motion blur. A hard switch anywhere shows as a jump.
#include "../src/interp_engine.h"
#include "../src/blend.h"
#include <cstdio>
#include <cmath>
#include <vector>
#include <chrono>
#include <cstdlib>
#ifndef SW_W
#define SW_W 640
#define SW_H 160
#endif
static const int W = SW_W, H = SW_H;
static const double T = 1.0;                                   // clip length (s)
#ifndef SW_V
#define SW_V 20000
#endif
static double vmax = SW_V;
static double barX(double t) { return 0.5 * vmax / T * t * t; }                       // x(t), speed ramps 0 -> vmax
static double panX(double t) { return 0.25 * barX(t); }                                // background pans at a quarter of that
static float texF(double x, double y) { double v = 0; double f = 1. / 23; for (int o = 0; o < 3; o++) { v += sin(x * f * 6.1 + cos(y * f * 3.7)) * cos(y * f * 5.3 - x * f * 1.3) / (1 << o); f *= 2.3; } return (float)(110 + 45 * v); }
static const int TW = 4200; static std::vector<float> g_tex;      // precomputed texture strip, linear lookup in x
static float tex(double x, int y) {
    if (g_tex.empty()) { g_tex.resize((size_t)TW * H); for (int yy = 0; yy < H; yy++) for (int xx = 0; xx < TW; xx++) g_tex[(size_t)yy * TW + xx] = texF(xx, yy); }
    int x0 = (int)floor(x); double fx = x - x0; x0 = std::min(std::max(x0, 0), TW - 2);
    return (float)(g_tex[(size_t)y * TW + x0] * (1 - fx) + g_tex[(size_t)y * TW + x0 + 1] * fx);
}
static void scene(double t, std::vector<float>& f) {
    f.resize(W * H);
    double px = panX(t), bx = fmod(barX(t), (double)W + 40) - 20;
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        float v = tex(x + px, y);
        double cov = std::max(0.0, std::min(x + 1.0, bx + 8) - std::max((double)x, bx));
        if (y > H * 0.3 && y < H * 0.7 && cov > 0) v = (float)(v * (1 - cov) + 245 * cov);
        f[y * W + x] = v;
    }
}
static std::vector<std::vector<uint8_t>> run(const char* tag, double& secs) {
    CpuBackend be; InterpEngine e; InterpSettings s; s.srcFps = 240; s.interpFps = 1920; s.outFps = 60; s.weights.assign(33, 1.0 / 33);
    s.hq = getenv("HQ") != nullptr;                             // HQ=1: high quality blur
    e.init(&be, W, H, W, s);
    std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2), nv(W * H * 3 / 2, 128); std::vector<float> f;
    e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); }; e.emit = [&](uint64_t, int64_t) { outs.push_back(ob); return true; };
    auto t0 = std::chrono::steady_clock::now();
    for (int j = 0; j < (int)(T * 240); j++) {
        scene(j / 240.0, f); for (int i = 0; i < W * H; i++) nv[i] = (uint8_t)std::min(255.f, std::max(0.f, f[i] + 0.5f));
        uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, nv.data(), nv.size()); e.pushFrame(b, j);
    }
    e.finish(); secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return outs;
}
int main(int argc, char** argv) {
    double secs; auto o = run("", secs);
    if (argc > 2) { printf("%s: engine %.1f s\n", argv[1], secs); return 0; }
    std::vector<float> acc(W * H), f; const int per = 4;
    printf("%s  (%.1f s)\nspeed px/s : dB vs ideal blur\n", argc > 1 ? argv[1] : "", secs);
    double sum = 0; int n = 0, worstK = 0; double worstJump = 0, prev = 0;
    for (size_t k = 2; k + 2 < o.size(); k++) {
        std::fill(acc.begin(), acc.end(), 0.f);
        for (int i = 0; i < 33 * per; i++) { double t = (k * 32.0 - 16.5 + (i + 0.5) / per) / 1920.0; scene(std::max(0.0, t), f); for (int q = 0; q < W * H; q++) acc[q] += f[q]; }
        double se = 0; for (int q = 0; q < W * H; q++) { double d = o[k][q] - acc[q] / (33 * per); se += d * d; }
        double p = 10 * log10(255.0 * 255 / (se / (W * H) + 1e-9));
        double sp = vmax * (k / 60.0) / T;
        if (k % 4 == 0) printf("  %6.0f   : %.1f dB\n", sp, p);
        if (n && fabs(p - prev) > worstJump) { worstJump = fabs(p - prev); worstK = (int)k; }
        prev = p; sum += p; n++;
    }
    printf("average %.2f dB, biggest frame-to-frame jump %.1f dB (at %.0f px/s)\n", sum / n, worstJump, vmax * (worstK / 60.0) / T);
}
