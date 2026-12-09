// Blend light modes on two fast pans (240 fps -> 60):
//  - stripes: fine bright/dark detail (stored-value blending dims it)
//  - mountain: a dark shape over a bright sky (true-light blending turns its smear into a light haze)
// Prints the average brightness of the smeared parts for: stored values (Blur), balanced (default), full linear light.
// Also checks that still areas come out bit-identical in every mode.
#include "../src/interp_engine.h"
#include "../src/blend.h"
#include <cstdio>
#include <cmath>
#include <vector>
static const int W = 480, H = 128;
static double SPEED = 3000; static int SCENE = 0;
static void render(double t, std::vector<uint8_t>& f) {
    f.assign(W * H * 3 / 2, 128); double off = SPEED * t;
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        double v;
        if (SCENE == 0) { double u = fmod(x + off, 24.0); double cov = std::min(1.0, std::max(0.0, std::min(u + 1, 12.0) - std::max(u, 0.0)));
                          v = 16 + 219 * sqrt(cov); }                                    // AA stripes, 0/1 light
        else { double u = fmod(x + off, 240.0); v = (u > 60 && u < 160) ? 45 : 200; }   // dark mountain 100 px wide, bright sky
        if (y > H / 2) v = (x / 40 + y / 40) % 2 ? 200 : 40;                             // lower half: still checker
        f[y * W + x] = (uint8_t)(v + 0.5);
    }
}
static std::vector<std::vector<uint8_t>> run(int mode) {
    CpuBackend be; InterpEngine e; InterpSettings s; s.srcFps = 240; s.interpFps = 1920; s.outFps = 60; s.weights.assign(33, 1.0 / 33);
    s.linear = mode > 0; s.linearMode = mode; if (getenv("NOOVL")) s.overlay = false;
    e.init(&be, W, H, W, s); std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2), f;
    e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); }; e.emit = [&](uint64_t, int64_t) { outs.push_back(ob); return true; };
    for (int j = 0; j < 96; j++) { render(j / 240.0, f); uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, f.data(), f.size()); e.pushFrame(b, j); }
    e.finish(); return outs;
}
int main() {
    const char* names[] = {"stored values (Blur)", "balanced (default)", "full linear light"};
    for (SCENE = 0; SCENE < 2; SCENE++) {
        printf(SCENE == 0 ? "stripes, 1500 px/s (unblurred average: stored 125.5)\n" : "dark mountain (45) over sky (200), 3000 px/s\n");
        SPEED = SCENE == 0 ? 1500 : 3000;
        for (int m = 0; m < 3; m++) {
            auto o = run(m); double sm = 0, core = 0; int n = 0, nc = 0, diff = 0;
            for (size_t k = 2; k + 2 < o.size(); k++) {
                double off = SPEED * k / 60.0;
                for (int y = 4; y < H / 2 - 4; y++) for (int x = 0; x < W; x++) {
                    int v = o[k][y * W + x];
                    if (SCENE == 0) { sm += v; n++; }
                    else { double u = fmod(x + off, 240.0);                        // smear = 25 px each side of the mountain's edges
                           if ((u > 35 && u < 60) || (u > 160 && u < 185)) { sm += v; n++; } else if (u > 85 && u < 135) { core += v; nc++; } }
                }
                std::vector<uint8_t> f; render(k / 60.0, f);
                for (int y = H / 2 + 4; y < H; y++) for (int x = 0; x < W; x++) { bool dd = o[k][y * W + x] != f[y * W + x]; diff += dd; if (dd && getenv("WHERE") && m == 1) printf("k%zu y%d x%d %d vs %d\n", k, y, x, o[k][y*W+x], f[y*W+x]); }
            }
            if (SCENE == 0) printf("  %-22s average %.1f", names[m], sm / n);
            else printf("  %-22s smear %.1f, mountain middle %.1f", names[m], sm / n, core / nc);
            printf("   (still area: %d pixels differ)\n", diff);
        }
    }
}
