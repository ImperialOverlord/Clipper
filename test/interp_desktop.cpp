// Desktop scenes that looked wrong in blended clips: dragging a selection box, scrolling a list, and a cursor whose
// recorded position only updated at 60 Hz. Each is rendered at a true 1920 fps (ground truth = Blur on real frames)
// and at 240 fps through the engine. Build twice: against the new engine and with -DOLDAPI against the previous one.
#include "../src/interp_engine.h"
#include "../src/blend.h"
#include <cstdio>
#include <cmath>
#include <vector>
static const int W = 320, H = 192;
static double g_pre = 0;                                     // pre-interpolated fps (0 = off)
static std::vector<uint8_t> sprite; static const int SW = 12, SH = 19;
static void makeSprite() {
    sprite.assign(SW * SH * 5, 0);
    for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) {
        bool in = x <= y * 0.62 && y < 17;
        bool edge = in && (x == 0 || x >= (int)(y * 0.62) || y == 16);
        if (!in) continue;
        uint8_t* q = &sprite[5 * (y * SW + x)]; q[0] = (uint8_t)(edge ? 16 : 235); q[1] = 128; q[2] = 128; q[3] = 255;
    }
}
static unsigned hsh(int a, int b) { unsigned n = a * 374761393u + b * 668265263u; n = (n ^ (n >> 13)) * 1274126177u; return n ^ (n >> 16); }
static uint8_t desk(int x, int y) { return (uint8_t)(70 + (((x / 24 + y / 24) & 1) ? 6 : 0) + ((x % 48 < 14 && y % 48 < 14) ? 90 + (hsh(x / 48, y / 48) & 63) : 0)); }

enum Scene { DRAG, SCROLL, STEP };
static void curPos(Scene sc, double t, double& x, double& y) {
    if (sc == DRAG) { x = 30 + 480 * t + 25 * sin(t * 9); y = 25 + 250 * t; }
    else if (sc == SCROLL) { x = 200; y = 96; }
    else { x = 160 + 110 * cos(t * 13); y = 96 + 70 * sin(t * 13); }
}
static double scrollOff(double t) {
    double o = 0;
    if (t > 0.05) o += 420 * (1 - exp(-(t - 0.05) * 7));
    if (t > 0.30) o += 280 * (1 - exp(-(t - 0.30) * 9));
    return o;
}
static void drawCur(std::vector<uint8_t>& f, double cx, double cy) {
    int x0 = (int)floor(cx + 0.5), y0 = (int)floor(cy + 0.5);
    for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) {
        const uint8_t* q = &sprite[5 * (y * SW + x)]; if (!q[3]) continue;
        int X = x0 + x, Y = y0 + y; if (X < 0 || Y < 0 || X >= W || Y >= H) continue;
        f[Y * W + X] = q[0]; f[W * H + (Y / 2) * W + (X / 2) * 2] = 128; f[W * H + (Y / 2) * W + (X / 2) * 2 + 1] = 128;
    }
}
// content at time t, cursor drawn at (cx, cy)
static void render(Scene sc, double t, double cx, double cy, std::vector<uint8_t>& f) {
    f.assign(W * H * 3 / 2, 128);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) f[y * W + x] = desk(x, y);
    if (sc == DRAG) {
        double ax = 30, ay = 25, bx, by; curPos(sc, t, bx, by);
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            double fx = std::min(1.0, std::max(0.0, std::min(x + 1 - ax, bx - x))), fy = std::min(1.0, std::max(0.0, std::min(y + 1 - ay, by - y)));
            double cov = fx * fy; if (cov <= 0) continue;                       // anti-aliased edges = sub-pixel growth
            bool border = (x - ax < 1 || bx - x < 1 || y - ay < 1 || by - y < 1);
            double v = border ? 210 : f[y * W + x] * 0.65 + 0.35 * 190;
            f[y * W + x] = (uint8_t)(f[y * W + x] * (1 - cov) + v * cov + 0.5);
            if (!(x & 1) && !(y & 1)) { f[W * H + (y / 2) * W + x] = (uint8_t)(128 + 22 * cov); f[W * H + (y / 2) * W + x + 1] = (uint8_t)(128 - 12 * cov); }
        }
    } else if (sc == SCROLL) {
        double off = scrollOff(t);
        for (int y = 20; y < 176; y++) for (int x = 40; x < 280; x++) {
            uint8_t v;
            if (y < 34) v = 225;                                                 // column header (static)
            else if (x >= 270) v = (y - 34 > (int)(off * 0.12) % 120 && y - 34 < (int)(off * 0.12) % 120 + 22) ? 150 : 215;   // scrollbar
            else {
                double ly = y - 34 + off; int row = (int)floor(ly / 14); double ry = ly - row * 14;
                v = 245;
                if (ry >= 3 && ry < 11 && x >= 46 && x < 54) v = (uint8_t)(90 + (hsh(row, 7) & 100));      // icon
                int tx = x - 60;
                if (ry >= 4 && ry < 10 && tx >= 0 && tx < 60 + (int)(hsh(row, 1) % 120)) {                  // "file name" text
                    int g = tx / 5; if (hsh(row * 131 + g, 3) % 5 && (tx % 5) < 3 + ((int)ry & 1)) v = 40;
                }
                if (ry < 1) v = 236;
            }
            f[y * W + x] = v;
        }
    }
    drawCur(f, cx, cy);
}

static std::vector<double> blurW(double fps) {
    BlurSettings s; s.weighting = "equal"; int bf = (int)(fps / 60); if (bf % 2 == 0) bf++;
    std::vector<double> w; std::string e; blurWeights(s, bf, w, e); return w;
}
// stepCur: the recorded pointer position only refreshes every 4th frame (60 Hz desktop in a 240 fps recording)
static std::vector<std::vector<uint8_t>> run(Scene sc, double srcFps, bool interp, bool dedup, double thr, int range, bool curData, bool stepCur) {
    CpuBackend be; InterpEngine e; InterpSettings s; s.srcFps = srcFps; s.interpFps = interp ? 1920 : srcFps; s.outFps = 60; s.weights = blurW(1920);
    s.dedup = dedup; s.dedupThreshold = thr;
#ifndef OLDAPI
    s.dedupRange = range;
#endif
#ifndef OLDAPI
    InterpPipeline pl;
    { std::vector<ic_cursor> tr; std::vector<uint64_t> sp; int step0 = (int)(1920 / srcFps), n0 = 960 / step0;
      for (int j = 0; curData && j < n0; j++) { double tc = (stepCur ? (j / 4 * 4) : j) / srcFps, x, y; curPos(sc, tc, x, y);
          tr.push_back(ic_cursor{1, (float)floor(x + 0.5), (float)floor(y + 0.5), SW, SH}); sp.push_back((uint64_t)(uintptr_t)sprite.data()); }
      if (!pl.init(&be, W, H, W, s, interp ? g_pre : 0, curData ? &tr : nullptr, curData ? &sp : nullptr)) printf("init %s\n", pl.err.c_str()); }
    InterpEngine& e2 = *pl.post;
#define e e2
#else
    e.init(&be, W, H, W, s); e.hasCursor = curData;
#endif
    std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2), f;
    e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); };
    e.emit = [&](uint64_t, int64_t) { outs.push_back(ob); return true; };
    int step = (int)(1920 / srcFps), n = 960 / step;
    auto cpos = [&](int j, double& x, double& y) { double tc = (stepCur ? (j / 4 * 4) : j) / srcFps; curPos(sc, tc, x, y); };

    for (int j = 0; j < n; j++) {
        double x, y; cpos(j, x, y); render(sc, j / srcFps, x, y, f);
#ifndef OLDAPI
        uint64_t b = pl.acquireFrame(); memcpy((void*)(uintptr_t)b, f.data(), f.size());
#else
        uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, f.data(), f.size());
#endif
#ifdef OLDAPI
        ic_cursor c{1, (float)floor(x + 0.5), (float)floor(y + 0.5), SW, SH};
        if (!e.pushFrame(b, j, curData ? &c : nullptr, curData ? (uint64_t)(uintptr_t)sprite.data() : 0)) { printf("err %s\n", e.err.c_str()); break; }
#else
        if (!pl.pushFrame(b, j)) { printf("err %s\n", pl.err.c_str()); break; }
#endif
    }
#ifndef OLDAPI
    pl.finish();
    if (dedup) printf("    [%s dedup removed %lld frames]\n", sc == DRAG ? "drag" : sc == SCROLL ? "scroll" : "step", (long long)pl.dupDropped());
#undef e
#else
    e.finish();
#endif
    return outs;
}
static double psnr(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int x0 = 0, int y0 = 0, int x1 = W, int y1 = H) {
    double se = 0; int n = 0;
    for (int y = std::max(0, y0); y < std::min(H, y1); y++) for (int x = std::max(0, x0); x < std::min(W, x1); x++) { double d = (double)a[y * W + x] - b[y * W + x]; se += d * d; n++; }
    return 10 * log10(255.0 * 255.0 / (se / std::max(1, n) + 1e-9));
}
static void save(const char* nm, const std::vector<uint8_t>& f) { FILE* fo = fopen(nm, "wb"); fwrite(f.data(), 1, W * H, fo); fclose(fo); }
int main(int argc, char** argv) {
    makeSprite(); if (argc > 1) g_pre = atof(argv[1]);
#ifdef OLDAPI
    const char* tag = "old";
#else
    const char* tag = "new";
#endif
    for (int pass = 0; pass < 4; pass++) {
        Scene sc = pass == 0 ? DRAG : pass == 1 ? DRAG : pass == 2 ? SCROLL : STEP;
        // pass 0: the box is small next to a 1080p screen, so the same change counts 34x less (threshold scaled by area)
        double thr = pass == 0 ? 0.0014 * (1920.0 * 1080) / (W * H) : 0.0014;
        const char* nm = pass == 0 ? "drag (1080p) " : pass == 1 ? "drag (big)   " : sc == SCROLL ? "list scroll  " : "60Hz cursor  ";
        auto gt = run(sc, 1920, false, false, 0, 0, false, false);           // Blur on real 1920 fps frames
        auto ours = run(sc, 240, true, true, thr, 2, true, sc == STEP);       // 240 fps clip, user's config
        size_t n = std::min(gt.size(), ours.size()); double p = 0, pc = 0; int c = 0;
        for (size_t k = 2; k + 2 < n; k++) {
            p += psnr(gt[k], ours[k]);
            double x, y; curPos(sc, k / 60.0, x, y); pc += psnr(gt[k], ours[k], (int)x - 40, (int)y - 30, (int)x + 40, (int)y + 40); c++;
        }
        printf("%s %s: whole frame %.2f dB, around cursor %.2f dB\n", tag, nm, p / c, pc / c);
        if (sc == SCROLL) { printf("   per-frame:"); for (size_t k = 2; k + 2 < n; k++) printf(" %.0f", psnr(gt[k], ours[k])); printf("\n");
            for (int kk : {9, 13, 19, 24}) { char f2[64]; snprintf(f2, sizeof f2, "s_%s_%d.y", tag, kk); save(f2, ours[kk]); snprintf(f2, sizeof f2, "s_gt_%d.y", kk); save(f2, gt[kk]); } }
        char fn[64]; snprintf(fn, sizeof fn, "d_%s_%d.y", tag, (int)sc); save(fn, ours[n / 2]);
        snprintf(fn, sizeof fn, "d_gt_%d.y", (int)sc); save(fn, gt[n / 2]);
    }
}
