// Forward motion (zoom out from the centre) through a bright, detailed scene with blown-out highlights, like walking toward a
// doorway. Counts "dots": single pixels far off the ideal blur (> 40 levels) that the neighbours don't share.
#include "../src/interp_engine.h"
#include "../src/blend.h"
#include <cstdio>
#include <cmath>
#include <vector>
#include <cstdlib>
static const int W = 640, H = 360;
static unsigned hsh(int a, int b) { unsigned n = a * 374761393u + b * 668265263u; n = (n ^ (n >> 13)) * 1274126177u; return n ^ (n >> 16); }
static double SPEED = 0.8;
static float scene(double u, double v) {           // continuous picture: blocks of detail, thin lines, a bright clipped window
    int cu = (int)floor(u / 6), cv = (int)floor(v / 6);
    float base = 60.f + (float)(hsh(cu, cv) % 120);
    if (fabs(u - 320) < 90 && fabs(v - 180) < 60) base = 200.f + (float)(hsh(cu + 7, cv) % 120);   // bright window, partly > 255
    if (fmod(fabs(u * 0.37 + v * 0.11), 9.0) < 1.0) base -= 50.f;
    return base;
}
static void render(double t, std::vector<uint8_t>& f) {
    f.assign(W * H * 3 / 2, 128);
    double s = exp(SPEED * t);                       // zoom factor
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        double u = 320 + (x + 0.5 - 320) / s, v = 180 + (y + 0.5 - 180) / s;
        float a = 0; for (int k = 0; k < 4; k++) a += scene(u + (k & 1) * 0.5 / s, v + (k >> 1) * 0.5 / s);   // 2x2 supersample
        a *= 0.25f; f[y * W + x] = (uint8_t)std::min(255.f, std::max(0.f, a));
    }
}
int main(int argc, char** argv) {
    if (getenv("SPEED")) SPEED = atof(getenv("SPEED"));
    CpuBackend be; InterpSettings st; st.srcFps = 200; st.interpFps = 1920; st.outFps = 60; st.weights.assign(33, 1.0 / 33); st.linear = false;
    if (getenv("NOOVL")) st.overlay = false;
    InterpEngine e; e.init(&be, W, H, W, st);
    std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2), f;
    e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); };
    e.emit = [&](uint64_t, int64_t) { outs.push_back(ob); return true; };
    const int NF = 120;
    for (int j = 0; j < NF; j++) { render(j / 200.0, f); uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, f.data(), f.size()); e.pushFrame(b, j); }
    e.finish();
    long dots = 0, big = 0; double se = 0; int n = 0; std::vector<double> acc(W * H);
    for (size_t k = 2; k + 2 < outs.size(); k++) {
        std::fill(acc.begin(), acc.end(), 0.0); const int per = 6;
        for (int i = 0; i < 33 * per; i++) { double t = (k * 32.0 - 16.5 + (i + 0.5) / per) / 1920.0; render(std::max(0.0, t), f); for (int q = 0; q < W * H; q++) acc[q] += f[q]; }
        std::vector<float> err(W * H);
        for (int q = 0; q < W * H; q++) { err[q] = (float)(outs[k][q] - acc[q] / (33 * per)); se += err[q] * err[q]; }
        int printed = 0;
        for (int y = 1; y < H - 1; y++) for (int x = 1; x < W - 1; x++) {
            float e0 = err[y * W + x]; if (fabs(e0) <= 40) continue; big++;
            float nb = 0; for (int d = 0; d < 4; d++) { int X = x + (d == 0) - (d == 1), Y = y + (d == 2) - (d == 3); nb += fabs(err[Y * W + X]); }
            if (nb / 4 < fabs(e0) * 0.4f) { dots++; if (getenv("SHOW") && printed < 6) { printf("  k%zu dot (%d,%d) err %+.0f out %d ideal %.0f\n", k, x, y, e0, outs[k][y * W + x], acc[y * W + x] / (33 * per)); printed++; } }
        }
        n++;
    }
    printf("%-10s zoom %.2f/s: whole %.2f dB | dots (lone pixels > 40 off) %.1f per frame | pixels > 40 off %.1f per frame\n",
           argc > 1 ? argv[1] : "", SPEED, 10 * log10(65025.0 / (se / ((double)W * H * n) + 1e-9)), (double)dots / n, (double)big / n);
}
