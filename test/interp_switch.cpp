// Sudden screen change: a textured scene pans; at a moment between two frames a big part of the screen switches to something
// else (a menu / map / scoreboard popping up, a flash, a spectate switch) - not a scene cut (most of the screen still matches
// in brightness), nothing in A is anywhere in B there. Ideal: the true moments averaged (old picture until the switch, new
// after). Reports PSNR of the frames around the switch and a blockiness figure (8x8 grid edges vs elsewhere, in the error).
//   SRCFPS=60 (default)  MODE=0 panel pops up (default) | 1 whole screen switches  NOCONF=1 (fallback off)
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <vector>
#include <chrono>
#include "../src/interp_engine.h"
static const int W = 640, H = 360;
static double SRC = 60;
static unsigned hsh(int a, int b) { unsigned n = a * 374761393u + b * 668265263u; n = (n ^ (n >> 13)) * 1274126177u; return n ^ (n >> 16); }
static int MODE = 0; static double TSW = 0.5 + 0.37 / 60;     // switch moment (between frames)
static void render(double t, std::vector<uint8_t>& f) {
    f.assign(W * H * 3 / 2, 128); double sx = 900 * t;         // pan 900 px/s
    bool on = t >= TSW;
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        double u = x + sx; int iu = (int)floor(u / 20), iy = y / 20;
        float v = 90 + (float)(hsh(iu, iy) % 70) + 15 * sinf((float)u * 0.05f);
        bool inP = MODE == 1 ? true : (x >= 120 && x < 520 && y >= 60 && y < 300);
        if (on && inP) { v = 60 + (float)(hsh(x / 12 + 999, y / 12) % 120); if ((x / 3 + y / 3) % 17 == 0) v = 230; }
        f[(size_t)y * W + x] = (uint8_t)std::min(255.f, std::max(0.f, v));
    }
}
int main() {
    if (getenv("SRCFPS")) SRC = atof(getenv("SRCFPS")); if (getenv("MODE")) MODE = atoi(getenv("MODE"));
    InterpSettings s; s.srcFps = SRC; s.interpFps = 1920; s.outFps = 60; s.weights.assign(33, 1.0 / 33); s.linear = false;
    if (getenv("NOCONF")) s.confFallback = false;
    CpuBackend be; InterpEngine e; e.init(&be, W, H, W, s);
    std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2), fr;
    e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); }; e.emit = [&](uint64_t, int64_t) { outs.push_back(ob); return true; };
    int NF = (int)(1.0 * SRC);
    for (int j = 0; j < NF; j++) { render(j / SRC, fr); uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, fr.data(), fr.size()); e.pushFrame(b, j); }
    e.finish();
    std::vector<double> acc(W * H); double worst = 1e9, sum = 0; int n = 0; double blk = 0, nblk = 0;
    for (size_t k = 26; k <= 35 && k < outs.size(); k++) {
        std::fill(acc.begin(), acc.end(), 0.0); const int per = 4;
        for (int i = 0; i < 33 * per; i++) { double t = (k * 32.0 - 16.5 + (i + 0.5) / per) / 1920.0; render(t, fr); for (int q = 0; q < W * H; q++) acc[q] += fr[q]; }
        double se = 0, eg = 0, ei = 0; int ng = 0, ni = 0;
        std::vector<double> er(W * H);
        for (int q = 0; q < W * H; q++) { er[q] = outs[k][q] - acc[q] / (33 * per); se += er[q] * er[q]; }
        for (int y = 1; y < H; y++) for (int x = 1; x < W; x++) {   // error jumps across 8x8 block edges vs inside blocks
            double d = fabs(er[y * W + x] - er[y * W + x - 1]) + fabs(er[y * W + x] - er[(y - 1) * W + x]);
            if (x % 8 == 0 || y % 8 == 0) { eg += d; ng++; } else { ei += d; ni++; }
        }
        double db = 10 * log10(255.0 * 255 / std::max(1e-9, se / (W * H)));
        printf("k%zu %.2f dB  block edges %.2f\n", k, db, (eg / ng) / std::max(1e-9, ei / ni));
        worst = std::min(worst, db); sum += db; n++; blk += (eg / ng) / std::max(1e-9, ei / ni); nblk++;
        if (getenv("DUMP") && (int)k == atoi(getenv("DUMP"))) { FILE* g = fopen("/tmp/switch_dump.y", "wb"); fwrite(outs[k].data(), 1, W * H, g);
            std::vector<uint8_t> r(W * H); for (int q = 0; q < W * H; q++) r[q] = (uint8_t)(acc[q] / (33 * per) + 0.5); fwrite(r.data(), 1, W * H, g); fclose(g); }
    }
    printf("src %g fps mode %d: mean %.2f dB, worst %.2f dB, block-edge ratio %.2f (1 = no grid)\n", SRC, MODE, sum / n, worst, blk / nblk);
}
