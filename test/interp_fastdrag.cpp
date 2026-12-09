// Fast window drag in a straight line over a non-repeating desktop (noise + random tiles + text), recorded at SRCFPS
// (default 60), interpolated to 1920 and blurred to 60. Straight constant motion: the ideal blur is reachable, so the score
// shows what the interpolation gets wrong (blocks, half-mixed strips at the window's leading/trailing edges).
//   SRCFPS=60|240|360  V=px/s (default 9000)  DUMP=file (output + ideal of the middle frame, 960x360 luma each)
#include "../src/interp_engine.h"
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <vector>
#include <chrono>
static const int W = 960, H = 360, WW = 260, WH = 170;
static double SRC = 60, V = 9000, VY = 0;
static unsigned hsh(int a, int b) { unsigned n = a * 374761393u + b * 668265263u; n = (n ^ (n >> 13)) * 1274126177u; return n ^ (n >> 16); }
static std::vector<uint8_t> bgImg, sprite; static const int SW = 12, SH = 19; static bool CUR = false;
static void makeSprite() { sprite.assign(SW * SH * 5, 0);
    for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) { bool in = x <= y * 0.62 && y < 17; if (!in) continue; bool edge = x == 0 || x >= (int)(y * 0.62) || y == 16;
        uint8_t* q = &sprite[5 * (y * SW + x)]; q[0] = (uint8_t)(edge ? 16 : 235); q[1] = 128; q[2] = 128; q[3] = 255; } }
static void makeBg() {
    bgImg.assign(W * H, 0);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        double v = 70 + 25 * sin(x * 0.013 + y * 0.007) + 15 * sin(x * 0.031 - y * 0.023);
        bgImg[y * W + x] = (uint8_t)v;
    }
    for (int k = 0; k < 40; k++) {                                // tiles of varied size/brightness, nothing periodic
        int x0 = hsh(k, 1) % (W - 60), y0 = hsh(k, 2) % (H - 60), sw = 20 + hsh(k, 3) % 50, sh = 15 + hsh(k, 4) % 45, v = 100 + hsh(k, 5) % 140;
        for (int y = y0; y < y0 + sh; y++) for (int x = x0; x < x0 + sw; x++) bgImg[y * W + x] = (uint8_t)v;
    }
    for (int r = 0; r < 12; r++) {                                // text lines
        int y0 = 12 + r * 29 + hsh(r, 7) % 9, x0 = 10 + hsh(r, 8) % 300, len = 120 + hsh(r, 9) % 400;
        for (int x = x0; x < std::min(W - 2, x0 + len); x++) { if (hsh(x / 6, r) % 5 == 0) continue; if (x % 6 >= 4) continue;
            for (int y = y0; y < y0 + 7; y++) if (hsh(x, y) % 3) bgImg[y * W + x] = 230; }
    }
}
static void winPos(double t, int& X, int& Y) { X = (int)floor(30 + V * t + 0.5); Y = (int)floor((VY < 0 ? 170 : 10) + VY * t + 0.5); }
static void render(double t, uint8_t* f) {
    memcpy(f, bgImg.data(), W * H); memset(f + W * H, 128, W * H / 2);
    int X, Y; winPos(t, X, Y);
    for (int y = 0; y < WH; y++) for (int x = 0; x < WW; x++) {
        int px = X + x, py = Y + y; if (px < 0 || py < 0 || px >= W || py >= H) continue;
        uint8_t v;
        if (y < 24) v = (x > 220) ? 190 : 225;
        else { v = 248; int ry = (y - 24) % 15; if (ry >= 4 && ry < 11 && x > 10 && x < 30 + (int)(hsh((y - 24) / 15, 9) % 200) && hsh((y - 24) / 15 * 131 + x / 6, 3) % 5 && x % 6 < 4) v = 35; }
        if (x == 0 || x == WW - 1 || y == WH - 1) v = 120;
        f[py * W + px] = v;
    }
    if (CUR) { int cx = X + 120, cy = Y + 9;                           // the pointer holding the title bar
        for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) { const uint8_t* q = &sprite[5 * (y * SW + x)]; if (q[3] && cx + x < W && cy + y < H) f[(cy + y) * W + cx + x] = q[0]; } }
}
int main() {
    if (getenv("SRCFPS")) SRC = atof(getenv("SRCFPS")); if (getenv("V")) V = atof(getenv("V")); if (getenv("VY")) VY = atof(getenv("VY"));
    makeBg(); makeSprite(); CUR = getenv("CUR") != nullptr;
    double dur = V > 0 ? (W - WW - 60) / V : 1e9; if (VY != 0) dur = std::min(dur, (H - WH - 100) / std::fabs(VY)); int NF = (int)(dur * SRC) + 1;
    InterpSettings s; s.srcFps = SRC; s.interpFps = 1920; s.outFps = 60; s.weights.assign(33, 1.0 / 33);
    if (getenv("NODRAG")) s.dragLock = false;
    CpuBackend be; InterpEngine e; e.init(&be, W, H, W, s);
    if (CUR) { std::vector<ic_cursor> tr; std::vector<uint64_t> sp;
        for (int j = 0; j < NF; j++) { int X, Y; winPos(j / SRC, X, Y); tr.push_back(ic_cursor{1, (float)(X + 120), (float)(Y + 9), SW, SH}); sp.push_back((uint64_t)(uintptr_t)sprite.data()); }
        e.hasCursor = true; e.setCursorTrack(tr, sp); }
    std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2), f(W * H * 3 / 2);
    e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); }; e.emit = [&](uint64_t, int64_t) { outs.push_back(ob); return true; };
    auto t0 = std::chrono::steady_clock::now();
    for (int j = 0; j < NF; j++) { render(j / SRC, f.data()); uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, f.data(), f.size()); e.pushFrame(b, j); }
    e.finish(); double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    // outputs whose whole exposure lies inside the recording
    double tot = 0, worst = 1e9; int n = 0; std::vector<double> acc(W * H);
    int k0 = 1, k1 = (int)floor((NF - 1) / SRC * 60 - 0.6); int mid = (k0 + k1) / 2;
    for (int k = k0; k <= k1 && k < (int)outs.size(); k++) {
        std::fill(acc.begin(), acc.end(), 0.0); const int per = 8;
        for (int i = 0; i < 33 * per; i++) { double t = (k * 32.0 - 16.5 + (i + 0.5) / per) / 1920.0; render(t, f.data()); for (int q = 0; q < W * H; q++) acc[q] += f[q]; }
        double se = 0; for (int q = 0; q < W * H; q++) { double d = outs[k][q] - acc[q] / (33 * per); se += d * d; }
        double ps = 10 * log10(65025 / (se / (W * H) + 1e-9)); tot += ps; n++; worst = std::min(worst, ps);
        if (k == mid && getenv("DUMP")) { FILE* fo = fopen(getenv("DUMP"), "wb"); fwrite(outs[k].data(), 1, W * H, fo);
            std::vector<uint8_t> r8(W * H); for (int q = 0; q < W * H; q++) r8[q] = (uint8_t)(acc[q] / (33 * per) + 0.5); fwrite(r8.data(), 1, W * H, fo); fclose(fo); }
    }
    printf("src %3.0f fps, drag %5.0f px/s (%3.0f px/frame)%s: vs ideal blur %.2f dB (worst frame %.2f, %d frames, %lld drag-locked pairs)  (%.1f s)\n", SRC, V, V / SRC, CUR ? " +pointer" : "", tot / n, worst, n, (long long)e.dragPairs, secs);
}
