// Cursor streak quality at any frame rate, with and without interpolation: the recorded cursor must come out as one smooth
// streak (no separate copies, no edges, no stale background patches under it). Scenes:
//   desk  - still desktop, cursor moving fast along a curve
//   drag  - a window dragged by the cursor (the cursor sits on the moving window)
//   game  - panning picture (camera moving), cursor moving across it
// Reference: the true continuous scene averaged over each output frame's shutter. Reported: PSNR around the cursor's path
// (where copies / edges would show) and over the whole frame.
// env: SCENE=desk|drag|game  SRC=fps  INTERP=fps (0: off = SRC)  DWM=Hz the desktop updates at (default SRC)  SPEED=x
#include "../src/interp_engine.h"
#include <cstdio>
#include <cmath>
#include <vector>
#include <string>
#include <cstdlib>
#include <cstring>
static const int W = 480, H = 270;
static std::vector<uint8_t> sprite; static const int SW = 12, SH = 19;
static bool inArrow(int x, int y) { return x >= 0 && y >= 0 && x <= y * 0.62 && y < 17; }
static void makeSprite() { sprite.assign(SW * SH * 5, 0);
    for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) {
        uint8_t* q = &sprite[5 * (y * SW + x)];
        if (inArrow(x, y)) { bool edge = x == 0 || x >= (int)(y * 0.62) || y == 16; q[0] = (uint8_t)(edge ? 16 : 235); q[1] = 128; q[2] = 128; q[3] = 255; continue; }
        int sh = 0; for (int dy = 1; dy <= 2; dy++) for (int dx = 1; dx <= 2; dx++) sh += inArrow(x - dx, y - dy);   // soft shadow, alpha 6..48
        if (sh && getenv("SHADOW")) { int a = sh * 12; q[0] = (uint8_t)(16 * a / 255); q[1] = (uint8_t)(128 * a / 255); q[2] = (uint8_t)(128 * a / 255); q[3] = (uint8_t)a; } } }
static unsigned hsh(int a, int b) { unsigned n = a * 374761393u + b * 668265263u; n = (n ^ (n >> 13)) * 1274126177u; return n ^ (n >> 16); }
static std::string SCENE = "desk"; static double SPEED = 1.0, SRC = 360, DWM = 0;
static void curPos(double t, double& x, double& y) {
    double a = t * 6.0 * SPEED;
    if (SCENE == "drag") { x = 120 + 100 * sin(a) + 100; y = 90 + 60 * sin(a * 1.7) + 8; return; }   // = window pos + grab point
    x = 240 + 190 * sin(a); y = 135 + 100 * sin(a * 1.3);               // up to ~1500 px/s at SPEED 1
}
static void render(double t, std::vector<uint8_t>& f, bool cursor, double tc = -1) {   // tc: cursor time (Clipper draws it live; the desktop may lag)
    if (tc < 0) tc = t;
    f.assign(W * H * 3 / 2, 128);
    const double cam = SCENE == "game" ? t * 600.0 * SPEED : 0.0;         // camera pan (px/s)
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        int X = x + (int)floor(cam + 0.5);
        uint8_t v = (uint8_t)(60 + ((X + 2 * y) / 30 % 2) * 30);
        if ((X % 70 + 70) % 70 < 34 && y % 60 < 30 && y % 60 > 4) v = (uint8_t)(110 + (hsh((X + 7000) / 70, y / 60) % 120));
        f[y * W + x] = v; }
    for (int y = 0; y < H / 2; y++) for (int x = 0; x < W / 2; x++) { int X = 2 * x + (int)floor(cam + 0.5);
        f[W * H + y * W + 2 * x] = (uint8_t)(128 + 60 * sin(X * 0.05)); f[W * H + y * W + 2 * x + 1] = (uint8_t)(128 + 50 * cos(y * 0.09 + X * 0.02)); }
    double cx, cy; curPos(t, cx, cy); int CX = (int)floor(cx + 0.5), CY = (int)floor(cy + 0.5);
    double kx, ky; curPos(tc, kx, ky); const int KX = (int)floor(kx + 0.5), KY = (int)floor(ky + 0.5);
    if (SCENE == "drag") {                                                // window, grabbed at (100, 8)
        int X0 = CX - 100, Y0 = CY - 8;
        for (int y = 0; y < 110; y++) for (int x = 0; x < 180; x++) { int px = X0 + x, py = Y0 + y; if (px < 0 || py < 0 || px >= W || py >= H) continue;
            uint8_t v = y < 20 ? (x > 150 ? 200 : 235) : 250;
            if (y >= 20) { int ry = (y - 20) % 12; if (ry >= 3 && ry < 8 && x > 6 && x < 30 + (int)(hsh((y - 20) / 12, 9) % 140) && x % 5 < 3) v = 30; }
            if (y < 20 && x > 20 && x < 90 && y > 6 && y < 13 && x % 4 < 2) v = 40;   // title text under the grab point
            if (x == 0 || y == 0 || x == 179 || y == 109) v = 90;
            f[py * W + px] = v; } }
    if (cursor) {
        std::vector<float> cov(W * H / 4, 0.f);
        for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) { const uint8_t* q = &sprite[5 * (y * SW + x)]; int X = KX + x, Y = KY + y;
            if (!q[3] || X >= W || Y >= H || X < 0 || Y < 0) continue; float a = q[3] / 255.f;
            f[Y * W + X] = (uint8_t)std::lround(q[0] + (1 - a) * f[Y * W + X]); cov[(Y / 2) * (W / 2) + X / 2] += a * 0.25f; }
        for (int i = 0; i < W * H / 4; i++) if (cov[i] > 0) for (int c = 0; c < 2; c++) { uint8_t& u = f[W * H + (i / (W / 2)) * W + 2 * (i % (W / 2)) + c]; u = (uint8_t)std::lround(128 * cov[i] + (1 - cov[i]) * u); }
    }
}
static double capT(double t) { return DWM > 0 ? floor(t * DWM + 1e-9) / DWM : t; }   // what the desktop showed at capture time t
int main(int argc, char** argv) {
    makeSprite();
    if (getenv("SCENE")) SCENE = getenv("SCENE"); if (getenv("SPEED")) SPEED = atof(getenv("SPEED"));
    if (getenv("SRC")) SRC = atof(getenv("SRC")); if (getenv("DWM")) DWM = atof(getenv("DWM"));
    double INTERP = getenv("INTERP") ? atof(getenv("INTERP")) : 0; if (INTERP <= 0) INTERP = SRC;
    const int NF = (int)(SRC * 0.5);
    CpuBackend be; InterpSettings s; s.srcFps = SRC; s.interpFps = INTERP; s.outFps = 60;
    const int nW = (int)std::lround(INTERP / 60.0) + 1; s.weights.assign(nW, 1.0 / nW);
    if (DWM > 0 && DWM < SRC && !getenv("NODEDUP")) { s.dedup = true; s.dedupThreshold = 0.0014; s.dedupRange = 2; }
    if (getenv("NORETIME")) s.retime = false; if (getenv("NODRAG")) s.dragLock = false;
    InterpEngine e; e.init(&be, W, H, W, s);
    std::vector<ic_cursor> tr; std::vector<uint64_t> sp;
    for (int j = 0; j < NF; j++) { double x, y; curPos(j / SRC, x, y); tr.push_back(ic_cursor{1, (float)floor(x + 0.5), (float)floor(y + 0.5), SW, SH}); sp.push_back((uint64_t)(uintptr_t)sprite.data()); }
    e.hasCursor = true; e.setCursorTrack(tr, sp); if (getenv("NODESK")) e.deskOn = false;
    std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2), f;
    e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); }; e.emit = [&](uint64_t, int64_t) { outs.push_back(ob); return true; };
    const double REFLAG = getenv("REFLAG") ? atof(getenv("REFLAG")) / 1000.0 : 0;   // reference: window this many ms behind the cursor
    const int DROP = getenv("DROP") ? atoi(getenv("DROP")) : 0;      // the encoder lost every DROP-th frame (cursor track complete)
    for (int j = 0; j < NF; j++) { if (DROP > 1 && j % DROP == DROP - 1 && j > 2) continue; render(capT(j / SRC) - (getenv("CAPLAG") ? atof(getenv("CAPLAG")) / 1000.0 : 0.0), f, true, j / SRC); uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, f.data(), f.size()); e.pushFrame(b, j); }
    e.finish();
    double zone = 0, whole = 0, czone = 0; int n = 0; std::vector<double> acc(W * H);
    const double span = nW / INTERP; const int per = 400;
    for (size_t k = 3; k + 3 < outs.size(); k++) {
        std::fill(acc.begin(), acc.end(), 0.0);
        double bx0 = 1e9, by0 = 1e9, bx1 = -1e9, by1 = -1e9;
        for (int i = 0; i < per; i++) { double t = k / 60.0 - span / 2 + span * (i + 0.5) / per; render(t - REFLAG, f, true, t); for (int q = 0; q < W * H; q++) acc[q] += f[q];
            double x, y; curPos(t, x, y); bx0 = std::min(bx0, x); by0 = std::min(by0, y); bx1 = std::max(bx1, x + SW); by1 = std::max(by1, y + SH); }
        std::vector<double> accC(W * H / 2, 0.0);
        for (int i = 0; i < per; i++) { double t = k / 60.0 - span / 2 + span * (i + 0.5) / per; render(t - REFLAG, f, true, t); for (int q = 0; q < W * H / 2; q++) accC[q] += f[W * H + q]; }
        double scz = 0; int ncz = 0;
        for (int y = 0; y < H / 2; y++) for (int x = 0; x < W; x++) { int X = x & ~1; if (X >= bx0 - 6 && X <= bx1 + 6 && 2 * y >= by0 - 6 && 2 * y <= by1 + 6) { double d = outs[k][W * H + y * W + x] - accC[y * W + x] / per; scz += d * d; ncz++; } }
        czone += 10 * log10(65025 / (scz / std::max(1, ncz) + 1e-9));
        double sz = 0, sw = 0; int nz = 0;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { double d = outs[k][y * W + x] - acc[y * W + x] / per; sw += d * d;
            if (x >= bx0 - 6 && x <= bx1 + 6 && y >= by0 - 6 && y <= by1 + 6) { sz += d * d; nz++; } }
        zone += 10 * log10(65025 / (sz / std::max(1, nz) + 1e-9)); whole += 10 * log10(65025 / (sw / (W * H) + 1e-9)); n++;
        if ((int)k == (getenv("DUMPK") ? atoi(getenv("DUMPK")) : 12) && argc > 1) { fprintf(stderr, "box %d %d %d %d\n", (int)bx0, (int)by0, (int)bx1, (int)by1); FILE* fo = fopen(argv[1], "wb"); fwrite(outs[k].data(), 1, W * H, fo);
            std::vector<uint8_t> r8(W * H); for (int q = 0; q < W * H; q++) r8[q] = (uint8_t)(acc[q] / per + 0.5); fwrite(r8.data(), 1, W * H, fo); fclose(fo); }
    }
    fprintf(stderr, "dups dropped %lld, retimed %lld (avg %.3f) desk %lld\n", (long long)e.dupDropped, (long long)e.retimeUsed, e.avgRetime(), (long long)e.deskUsed);
    printf("%-5s src %3.0f interp %4.0f dwm %3.0f: around cursor %.2f dB (colour %.2f dB), whole %.2f dB\n", SCENE.c_str(), SRC, INTERP, DWM, zone / n, czone / n, whole / n);
}
