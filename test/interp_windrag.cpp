// Window drag: desktop with icons, a window (title bar + text) dragged by the cursor along a curve, positions in whole
// pixels like DWM. 240 fps recording vs ideal continuous motion blur.
#include "../src/interp_engine.h"
#include "../src/blend.h"
#include <cstdio>
#include <cmath>
#include <vector>
#include <chrono>
#include <cstdlib>
static const int W = 640, H = 360;
static std::vector<uint8_t> sprite; static const int SW = 12, SH = 19;
static void makeSprite() { sprite.assign(SW * SH * 5, 0);
    for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) { bool in = x <= y * 0.62 && y < 17; if (!in) continue; bool edge = x == 0 || x >= (int)(y * 0.62) || y == 16;
        uint8_t* q = &sprite[5 * (y * SW + x)]; q[0] = (uint8_t)(edge ? 16 : 235); q[1] = 128; q[2] = 128; q[3] = 255; } }
static unsigned hsh(int a, int b) { unsigned n = a * 374761393u + b * 668265263u; n = (n ^ (n >> 13)) * 1274126177u; return n ^ (n >> 16); }
static double SPEED = 1.0, SRC = 240; static int DROP = 0;
static void winPos(double t, double& x, double& y) { double a = t * 5.0 * SPEED; x = 220 + 170 * sin(a); y = 110 + 80 * sin(a * 1.7); }   // up to ~1700*SPEED px/s
static void render(double t, std::vector<uint8_t>& f, bool cursor) {
    f.assign(W * H * 3 / 2, 128);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        uint8_t v = (uint8_t)(60 + ((x + 2 * y) / 40 % 2) * 8);
        if (x % 80 < 40 && y % 90 < 40 && x % 80 > 4 && y % 90 > 4) v = (uint8_t)(110 + (hsh(x / 80, y / 90) % 100));   // icons
        f[y * W + x] = v; }
    double wx, wy; winPos(t, wx, wy); int X = (int)floor(wx + 0.5), Y = (int)floor(wy + 0.5);
    for (int y = 0; y < 150; y++) for (int x = 0; x < 220; x++) {
        int px = X + x, py = Y + y; if (px < 0 || py < 0 || px >= W || py >= H) continue;
        uint8_t v;
        if (y < 22) v = (x > 190) ? 200 : 235;                               // title bar
        else { v = 250; int ry = (y - 22) % 14, g = x / 5;
               if (ry >= 4 && ry < 10 && x > 8 && x < 40 + (int)(hsh((y - 22) / 14, 9) % 160) && hsh((y - 22) / 14 * 131 + g, 3) % 5 && x % 5 < 3) v = 30; }   // text
        if (x == 0 || y == 0 || x == 219 || y == 149) v = 90;              // border
        f[py * W + px] = v; }
    if (cursor) { int cx = X + 100, cy = Y + 8;
        for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) { const uint8_t* q = &sprite[5 * (y * SW + x)]; if (q[3] && cx + x < W && cy + y < H && cx + x >= 0 && cy + y >= 0) f[(cy + y) * W + cx + x] = q[0]; } }
}
int main(int argc, char** argv) {
    makeSprite(); if (getenv("SPEED")) SPEED = atof(getenv("SPEED")); if (getenv("SRCFPS")) SRC = atof(getenv("SRCFPS")); if (getenv("DROP")) DROP = atoi(getenv("DROP")); const int NF = (int)(SRC / 2);
    CpuBackend be; InterpSettings s; s.srcFps = SRC; s.interpFps = 1920; s.outFps = 60; s.weights.assign(33, 1.0 / 33);
    s.dedup = true; s.dedupThreshold = 0.0014; s.dedupRange = 2;
#ifdef SETUP
    SETUP
#endif
    InterpEngine e; e.init(&be, W, H, W, s);
#ifndef NOCUR
    std::vector<ic_cursor> tr; std::vector<uint64_t> sp;
    for (int j = 0; j < NF; j++) { double wx, wy; winPos(j / SRC, wx, wy); tr.push_back(ic_cursor{1, (float)(floor(wx + 0.5) + 100), (float)(floor(wy + 0.5) + 8), SW, SH}); sp.push_back((uint64_t)(uintptr_t)sprite.data()); }
    e.hasCursor = true; e.setCursorTrack(tr, sp);
#endif
    std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2), f;
    e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); }; e.emit = [&](uint64_t, int64_t) { outs.push_back(ob); return true; };
    auto t0 = std::chrono::steady_clock::now();
    for (int j = 0; j < NF; j++) { if (getenv("VECDBG") && j) { double ax, ay, bx2, by2; winPos((j - 1) / SRC, ax, ay); winPos(j / SRC, bx2, by2); fprintf(stderr, "true %d: (%d,%d)\n", j, (int)floor(bx2 + .5) - (int)floor(ax + .5), (int)floor(by2 + .5) - (int)floor(ay + .5)); } if (DROP > 1 && j % DROP == DROP - 1 && j > 2) continue;   // a recording that lost every DROP-th frame (the cursor track stays complete)
        render(j / SRC, f, true); uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, f.data(), f.size()); e.pushFrame(b, j); }
    e.finish(); if (getenv("DRAGN")) fprintf(stderr, "drag pairs %lld\n", (long long)e.dragPairs);
    double secs0 = 0; (void)secs0; double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    double tot = 0, win = 0; int n = 0; std::vector<double> acc(W * H);
    for (size_t k = 2; k + 2 < outs.size(); k++) {
        std::fill(acc.begin(), acc.end(), 0.0); const int per = 16;
        for (int i = 0; i < 33 * per; i++) { double t = (k * 32.0 - 16.5 + (i + 0.5) / per) / 1920.0; render(std::max(0.0, t), f, true); for (int q = 0; q < W * H; q++) acc[q] += f[q]; }
        double se = 0, sw = 0; int nw = 0; double wx, wy; winPos(k / 60.0, wx, wy);
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { double d = outs[k][y * W + x] - acc[y * W + x] / (33 * per); se += d * d;
            if (x > wx - 40 && x < wx + 260 && y > wy - 40 && y < wy + 190) { sw += d * d; nw++; } }
        tot += 10 * log10(65025 / (se / (W * H) + 1e-9)); win += 10 * log10(65025 / (sw / nw + 1e-9)); n++;
        if ((int)k == (getenv("DUMPK") ? atoi(getenv("DUMPK")) : 15) && argc > 2) { FILE* fo = fopen(argv[2], "wb"); fwrite(outs[k].data(), 1, W * H, fo);
            std::vector<uint8_t> r8(W * H); for (int q = 0; q < W * H; q++) r8[q] = (uint8_t)(acc[q] / (33 * per) + 0.5); fwrite(r8.data(), 1, W * H, fo); fclose(fo); }
    }
    printf("%-34s whole %.2f dB, around window %.2f dB  (%.1f s)\n", argc > 1 ? argv[1] : "", tot / n, win / n, secs);
}
