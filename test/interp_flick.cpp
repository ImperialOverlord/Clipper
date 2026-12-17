// Shooter-style camera flick, recorded at SRCFPS (default 60), interpolated to 1920, blurred to 60. Real perspective: the camera
// yaws inside a textured cylinder (a 100 degree view), so the motion grows toward the screen edges and bends vertically. A static
// first-person gun (bottom right), a HUD panel (bottom left), a compass strip that scrolls with the yaw (top), a crosshair dot.
// Reference: the true blur (8 instants per 1/1920 s). Scores: whole frame, around the crosshair, the HUD panel's surroundings,
// the gun's edge, the compass.
//   SRCFPS=60  PEAK=deg/s (default 1200)  DUMP=k (writes flick_dump.y: output + reference, 640x360 luma each)  NORETIME/NOOVL
#include "../src/interp_engine.h"
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <vector>
#include <chrono>
static const int W = 640, H = 360, TW = 4096, TH = 1024;
static double SRC = 60, PEAK = 1200, OUT = 60, IFPS = 1920;   // OUT / INTERP env: output fps and interpolated fps
static std::vector<float> tex; static std::vector<float> dth, tv;  // per-pixel view angle offset and cylinder height
static unsigned hsh(int a, int b) { unsigned n = a * 374761393u + b * 668265263u; n = (n ^ (n >> 13)) * 1274126177u; return n ^ (n >> 16); }
static double yaw(double t) {                       // flick right (0.3 s), hold 0.2 s, flick back; sin^2 speed profile; degrees
    double T = 0.3, cyc = fmod(t, 1.0), dir = cyc < 0.5 ? 1 : -1, a = fmod(cyc, 0.5), base = cyc < 0.5 ? 0 : 1;
    double amp = PEAK * T / 2;                        // integral of PEAK sin^2 over T
    double p = a < T ? PEAK * (a / 2 - T / (4 * M_PI) * sin(2 * M_PI * a / T)) : amp;
    return base * amp + dir * p;
}
static float texAt(double u, double v) {
    u = fmod(u, (double)TW); if (u < 0) u += TW; v = std::min((double)TH - 2, std::max(0.0, v));
    int x0 = (int)u, y0 = (int)v; double fx = u - x0, fy = v - y0; int x1 = (x0 + 1) % TW;
    const float* r0 = &tex[(size_t)y0 * TW]; const float* r1 = r0 + TW;
    return (float)((1 - fy) * ((1 - fx) * r0[x0] + fx * r0[x1]) + fy * ((1 - fx) * r1[x0] + fx * r1[x1]));
}
static bool inGun(int x, int y) { double dx = x - 520, dy = y - 330; return (dx * dx / (150.0 * 150) + dy * dy / (95.0 * 95) < 1.0) && y > 250; }
static bool inPanel(int x, int y) { return x >= 12 && x < 150 && y >= H - 50 && y < H - 14; }
static void render(double t, std::vector<uint8_t>& f) {
    static const char* smoke = getenv("SMOKE");
    f.assign(W * H * 3 / 2, 128); double ya = yaw(t) * M_PI / 180.0, R = TW / (2 * M_PI);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        size_t i = (size_t)y * W + x; float v = texAt((ya + dth[i]) * R, tv[i]);
        if (smoke) v = 128 + (v - 128) * (float)atof(smoke);           // haze: 20% contrast, the picture fit can't tell
        if (inGun(x, y)) { double dx = x - 520, dy = y - 330; v = (float)(60 + 25 * sin(dx * 0.08) + 0.3 * dy + ((hsh(x / 6, y / 6) % 3) ? 0 : 30)); }
        if (inPanel(x, y)) { bool on = (y - (H - 50)) % 12 < 7 && (x - 12) % 7 < 5 && hsh((x - 12) / 7, (y - (H - 50)) / 12) % 3; v = on ? 240 : 30; }
        f[i] = (uint8_t)std::min(255.f, std::max(0.f, v + 0.5f));
    }
    // ejected casings (CASES=1): small brass rectangles flung up-right from the gun, spinning, falling - fast, small, rotating:
    // the hardest thing for motion search (they barely match from one frame to the next)
    if (getenv("CASES")) for (int c = 0; c < 6; c++) {
        double born = c * 0.11 + 0.02, a = fmod(t - born + 10.0, 0.66); if (a > 0.45) continue;
        double cx = 560 + 700 * a, cy = 300 - 900 * a + 0.5 * 2600 * a * a, ang = 22 * a + c;
        double ca = cos(ang), sa = sin(ang);
        for (int y = (int)cy - 10; y <= (int)cy + 10; y++) for (int x = (int)cx - 10; x <= (int)cx + 10; x++) {
            if (x < 0 || y < 0 || x >= W || y >= H) continue;
            double u = (x + 0.5 - cx) * ca + (y + 0.5 - cy) * sa, v = -(x + 0.5 - cx) * sa + (y + 0.5 - cy) * ca;
            if (fabs(u) < 7 && fabs(v) < 3) f[(size_t)y * W + x] = (uint8_t)(fabs(u) > 5.5 || fabs(v) > 2 ? 90 : 200);
        }
    }
    // compass: ticks every 15 degrees + letters every 90, scrolls with the yaw (6 px per degree), on a dark strip
    double yd = yaw(t);
    for (int y = 8; y < 26; y++) for (int x = 170; x < 470; x++) {
        double deg = yd + (x - 320) / 6.0; double m = fmod(deg, 15.0); if (m < 0) m += 15;
        bool tick = (m < 0.5 || m > 14.5) && y < 16; double m90 = fmod(deg, 90.0); if (m90 < 0) m90 += 90;
        bool letter = (m90 < 2.5 || m90 > 87.5) && y >= 14 && y < 24;
        f[(size_t)y * W + x] = tick || letter ? 235 : (uint8_t)(f[(size_t)y * W + x] * 0.45);
    }
    for (int y = -3; y < 3; y++) for (int x = -3; x < 3; x++) f[(size_t)(H / 2 + y) * W + W / 2 + x] = (x < -2 || y < -2 || x > 1 || y > 1) ? 20 : 240;
}
int main(int argc, char** argv) {
    if (getenv("SRCFPS")) SRC = atof(getenv("SRCFPS")); if (getenv("PEAK")) PEAK = atof(getenv("PEAK"));
    if (getenv("OUT")) OUT = atof(getenv("OUT")); if (getenv("INTERP")) IFPS = atof(getenv("INTERP"));
    const int RR = (int)std::lround(IFPS / OUT);   // sub-frames per output frame
    tex.resize((size_t)TW * TH);
    for (int y = 0; y < TH; y++) for (int u = 0; u < TW; u++) {
        float v = 95 + 30 * sinf(u * 0.021f) * cosf(y * 0.033f) + (float)(hsh(u / 24, y / 24) % 40) + ((u / 96 + y / 72) % 2) * 22;
        if (u % 173 < 4) v += 70;                    // posts
        if ((y % 131) < 3) v -= 40;                  // ledges
        tex[(size_t)y * TW + u] = v;
    }
    double f = (W / 2) / tan(50 * M_PI / 180), R = TW / (2 * M_PI);
    dth.resize(W * H); tv.resize(W * H);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { double X = x - W / 2 + 0.5, Y = y - H / 2 + 0.5; dth[y * W + x] = atan2(X, f); tv[y * W + x] = TH / 2 + R * Y / sqrt(X * X + f * f); }
    InterpSettings s; s.srcFps = SRC; s.interpFps = IFPS; s.outFps = OUT; s.weights.assign(RR + 1, 1.0 / (RR + 1)); if (getenv("NOINTERP")) { s.interpFps = SRC; s.weights.assign((int)std::lround(SRC / OUT) + 1, 1.0 / (std::lround(SRC / OUT) + 1)); } s.linear = false;
    if (getenv("NORETIME")) s.retime = false; if (getenv("NOCAM")) s.camModel = 0; if (getenv("NOCONF")) s.confFallback = false; if (getenv("NOCAMDRAW")) s.camDraw = false; if (getenv("PATHDBG")) s.pathDebug = true; if (getenv("SHARP")) s.sharp = true; if (getenv("CAMON")) s.camModel = 2; if (getenv("NOOF")) s.occFill = false; if (getenv("NOOVL")) s.overlay = false; if (getenv("HQ")) s.hq = true;
    if (getenv("AUTO28")) {
        s.hq = s.sharp = s.hudSharp = s.accurate = s.dynamic = true;
        s.sampleStep = 0.5f;
        s.weightsFor = [](int n,std::vector<double>& w){ w.assign(n,1.0/n); };
    }
    CpuBackend be; InterpEngine e; e.init(&be, W, H, W, s);
    if (getenv("ORACLE")) {                                          // the true turn (pure yaw), to tell motion errors from drawing errors
        e.camOracle = [](int64_t p0, int64_t p1, double* R, double& f) { double th = -(yaw(p1 / SRC) - yaw(p0 / SRC)) * M_PI / 180.0, c = cos(th), s2 = sin(th);
            double Rm[9] = {c, 0, s2, 0, 1, 0, -s2, 0, c}; memcpy(R, Rm, sizeof Rm); f = (W / 2) / tan(50 * M_PI / 180); return fabs(th) > 1e-5; };
        e.camStrict = atoi(getenv("ORACLE")) > 1;
    }
    const double DUR = 1.0; int NF = (int)(DUR * SRC);
    if (getenv("MOUSE")) {                                           // raw mouse: 30 counts per degree, the picture trails it by a frame
        std::vector<int64_t> mx, my; for (int j = 0; j < NF; j++) { mx.push_back((int64_t)std::llround(yaw((j + 1) / SRC) * 30.0)); my.push_back(0); }
        e.setMouse(mx, my);
    }
    std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2), fr;
    e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); }; e.emit = [&](uint64_t, int64_t) { outs.push_back(ob); return true; };
    auto t0 = std::chrono::steady_clock::now();
    for (int j = 0; j < NF; j++) { render(j / SRC, fr); if (getenv("DUMPSRC")) { char nm[64]; snprintf(nm, sizeof nm, "/tmp/src_%d.y", j); FILE* g = fopen(nm, "wb"); fwrite(fr.data(), 1, W * H, g); fclose(g); } uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, fr.data(), fr.size()); e.pushFrame(b, j); }
    e.finish(); double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); fprintf(stderr, "camera-model pairs %lld of %d (from the mouse %lld, turns drawn exactly %lld)\n", (long long)e.camPairs, NF - 1, (long long)e.mousePairs, (long long)e.camDrawn);
    if (getenv("DUMPC") && atoi(getenv("DUMPC")) < (int)outs.size()) { FILE* fo = fopen("/tmp/flick_full.yuv", "wb"); fwrite(outs[atoi(getenv("DUMPC"))].data(), 1, W * H * 3 / 2, fo); fclose(fo); }
    if (getenv("NOREF")) return 0;
    double tot = 0, cen = 0, pan = 0, gun = 0, cmp = 0, cas = 0, blk = 0; int n = 0, ncas = 0, nblk = 0; std::vector<double> acc(W * H);
    double smokeScale = getenv("SMOKE") ? atof(getenv("SMOKE")) : 1.;
    int DK = getenv("DUMP") ? atoi(getenv("DUMP")) : -1;
    for (size_t k = 2; k + 3 < outs.size() && (k + 1.0) / OUT < DUR - 2 / SRC; k++) {
        std::fill(acc.begin(), acc.end(), 0.0); const int per = 8;
        char cn[128]; snprintf(cn, sizeof cn, "flickref_%g_%g_%d_%g_%g_%g_%zu.bin", SRC, PEAK, getenv("CASES") ? 1 : 0, OUT, IFPS, smokeScale, k);   // ideal blur cache
        FILE* cf = fopen(cn, "rb"); bool have = cf && fread(acc.data(), sizeof(double), acc.size(), cf) == acc.size(); if (cf) fclose(cf);
        if (!have) { for (int i = 0; i < 33 * per; i++) { double t = k / OUT + (((i + 0.5) / per) / 33.0 - 0.5) * (RR + 1) / IFPS; render(std::max(0.0, t), fr); for (int q = 0; q < W * H; q++) acc[q] += fr[q]; }
            cf = fopen(cn, "wb"); if (cf) { fwrite(acc.data(), sizeof(double), acc.size(), cf); fclose(cf); } }
        double se = 0, sc = 0, sp = 0, sg = 0, sm = 0, scs = 0; int nc = 0, np = 0, ng = 0, nm = 0, ncs = 0;
        { double tv = 0; for (int y = 0; y + 1 < H; y++) for (int x = 0; x + 1 < W; x++) {
              double e0 = outs[k][y * W + x] - acc[y * W + x] / (33 * per), ex = outs[k][y * W + x + 1] - acc[y * W + x + 1] / (33 * per), ey = outs[k][(y + 1) * W + x] - acc[(y + 1) * W + x] / (33 * per);
              double gx = fabs(ex - e0), gy = fabs(ey - e0); if (gx > 8) tv += gx - 8; if (gy > 8) tv += gy - 8; }
          blk += tv / (W * H); nblk++; }
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            double d = outs[k][y * W + x] - acc[y * W + x] / (33 * per), d2 = d * d; se += d2;
            if (abs(x - W / 2) < 24 && abs(y - H / 2) < 24) { sc += d2; nc++; }
            if (x >= 0 && x < 170 && y >= H - 64 && y < H) { sp += d2; np++; }
            bool g = inGun(x, y), edge = false; for (int k2 = 0; k2 < 4 && !edge; k2++) edge = inGun(x + (k2 == 0 ? 6 : k2 == 1 ? -6 : 0), y + (k2 == 2 ? 6 : k2 == 3 ? -6 : 0)) != g;
            if (edge) { sg += d2; ng++; }
            if (y >= 4 && y < 30 && x >= 166 && x < 474) { sm += d2; nm++; }
            if (x >= 540 && x < 640 && y >= 120 && y < 300 && !inGun(x, y)) { scs += d2; ncs++; }
        }
        auto db = [](double s2, int c) { return 10 * log10(65025 / (s2 / std::max(1, c) + 1e-9)); };
        double spd = fabs(yaw(k / OUT + 0.002) - yaw(k / OUT - 0.002)) / 0.004;
        if (getenv("CASES")) { cas += scs / std::max(1, ncs); ncas++; }
        if (spd > 100 || getenv("CASES")) { tot += se / (W * H); cen += sc / std::max(1, nc); pan += sp / std::max(1, np); gun += sg / std::max(1, ng); cmp += sm / std::max(1, nm); n++; }   // moving frames only, mean error
        if (getenv("PERF")) printf("k%zu whole %.1f centre %.1f hud %.1f gun %.1f compass %.1f  yaw speed %.0f deg/s\n", k, db(se, W * H), db(sc, nc), db(sp, np), db(sg, ng), db(sm, nm), (yaw((k * 32.0 + 16) / 1920.0 + 0.002) - yaw((k * 32.0 + 16) / 1920.0 - 0.002)) / 0.004);
        if ((int)k == DK) { FILE* fo = fopen("flick_dump.y", "wb"); fwrite(outs[k].data(), 1, W * H, fo); std::vector<uint8_t> r8(W * H); for (int q = 0; q < W * H; q++) r8[q] = (uint8_t)(acc[q] / (33 * per) + 0.5); fwrite(r8.data(), 1, W * H, fo); fclose(fo); }
    }
    if (ncas) printf("casings area %.2f dB\n", 10 * log10(65025 / (cas / ncas)));
    printf("%-10s src %3.0f fps flick %4.0f deg/s (centre %3.0f px/frame): whole %.2f | crosshair area %.2f | HUD area %.2f | gun edge %.2f | compass %.2f dB | hard-edged error %.3f  (%.1f s)\n",
           argc > 1 ? argv[1] : "", SRC, PEAK, PEAK / SRC * M_PI / 180 * f, 10 * log10(65025 / (tot / n)), 10 * log10(65025 / (cen / n)), 10 * log10(65025 / (pan / n)), 10 * log10(65025 / (gun / n)), 10 * log10(65025 / (cmp / n)), blk / std::max(1, nblk), secs);
}
