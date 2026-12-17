// Gap-free motion blur. A bright bar (and a cursor) move fast across a dark screen. Reference = ideal continuous motion
// blur: the scene averaged over the whole exposure with 64 instants per 1/1920 s slice. A blur made of separate instants
// shows as ripples (light/dark bands) along the trail; a continuous one is a smooth ramp.
#include "../src/interp_engine.h"
#include "../src/blend.h"
#include <cstdio>
#include <cmath>
#include <vector>
#include <chrono>
static const int W = 480, H = 96;
static std::vector<uint8_t> sprite; static const int SW = 12, SH = 19;
static void makeSprite() {
    sprite.assign(SW * SH * 5, 0);
    for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) {
        bool in = x <= y * 0.62 && y < 17; if (!in) continue;
        bool edge = x == 0 || x >= (int)(y * 0.62) || y == 16;
        uint8_t* q = &sprite[5 * (y * SW + x)]; q[0] = (uint8_t)(edge ? 16 : 235); q[1] = 128; q[2] = 128; q[3] = 255;
    }
}
static double g_speed = 4000;                                  // bar speed, px/s
static double barX(double t) { return 20 + fmod(g_speed * t, W - 60); }
static void curPos(double t, double& x, double& y) { x = 30 + fmod(3000 * t, W - 80); y = 60; }
// scene at time t with exact (anti-aliased) edges; cursor drawn at its sub-pixel position (bilinear, like the engine)
static void sceneF(double t, bool cursor, std::vector<float>& f) {
    f.assign(W * H, 20.f);
    double x0 = barX(t), x1 = x0 + 6;
    for (int x = 0; x < W; x++) {
        double cov = std::max(0.0, std::min((double)x + 1, x1) - std::max((double)x, x0));
        if (cov <= 0) continue;
        for (int y = 10; y < 40; y++) f[y * W + x] = (float)(20 + 215 * cov);
    }
    if (cursor) {
        double cx, cy; curPos(t, cx, cy);
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            double u = x - cx, v = y - cy; if (u < -1 || v < -1 || u > SW || v > SH) continue;
            int u0 = (int)floor(u), v0 = (int)floor(v); double fu = u - u0, fv = v - v0; double a = 0, val = 0;
            for (int k = 0; k < 4; k++) {
                int uu = u0 + (k & 1), vv = v0 + (k >> 1); double wk = ((k & 1) ? fu : 1 - fu) * ((k >> 1) ? fv : 1 - fv);
                if (uu < 0 || vv < 0 || uu >= SW || vv >= SH) continue;
                const uint8_t* q = &sprite[5 * (vv * SW + uu)]; a += wk * q[3] / 255.0; val += wk * q[0] * q[3] / 255.0;
            }
            f[y * W + x] = (float)(f[y * W + x] * (1 - a) + val);
        }
    }
}
static void toNV12(const std::vector<float>& f, std::vector<uint8_t>& o) {
    o.assign(W * H * 3 / 2, 128); for (int i = 0; i < W * H; i++) o[i] = (uint8_t)std::min(255.f, std::max(0.f, f[i] + 0.5f));
}
static double SRC = 600, IFPS = 2400, OUT = 60;
static std::vector<std::vector<uint8_t>> runEngine(bool continuous, double& ms) {
    CpuBackend be; InterpEngine e; InterpSettings s; s.srcFps = SRC; s.interpFps = continuous ? IFPS : SRC; s.outFps = OUT; s.continuous = continuous;
    int bf = (int)(s.interpFps / OUT); if (bf % 2 == 0) bf++;
    s.weights.assign(bf, 1.0 / bf);
    e.init(&be, W, H, W, s);
    // recorded cursor: painted into each 240 fps frame at its rounded position, exact data in the track
    std::vector<ic_cursor> tr; std::vector<uint64_t> sp; const int n = (int)(SRC / 2);
    for (int j = 0; j < n; j++) { double x, y; curPos(j / SRC, x, y); tr.push_back(ic_cursor{1, (float)floor(x + 0.5), (float)floor(y + 0.5), SW, SH}); sp.push_back((uint64_t)(uintptr_t)sprite.data()); }
    e.hasCursor = true; e.setCursorTrack(tr, sp);
    std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2), nv; std::vector<float> f;
    e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); };
    e.emit = [&](uint64_t, int64_t) { outs.push_back(ob); return true; };
    auto t0 = std::chrono::steady_clock::now();
    for (int j = 0; j < n; j++) {
        sceneF(j / SRC, false, f);
        // paint the cursor the way the recorder does (rounded position, opaque sprite)
        int cx = (int)tr[j].x, cy = (int)tr[j].y;
        for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) { const uint8_t* q = &sprite[5 * (y * SW + x)]; if (q[3] && cx + x < W && cy + y < H) f[(cy + y) * W + cx + x] = q[0]; }
        toNV12(f, nv); uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, nv.data(), nv.size()); e.pushFrame(b, j);
    }
    e.finish();
    ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return outs;
}
// ideal: average over output k's exposure, the 33 slices of 1/1920 s around its centre, 64 instants per slice
static std::vector<float> ideal(int k) {
    std::vector<float> acc(W * H, 0.f), f; const int N = 2048;   // the whole output frame time, 2048 instants
    for (int i = 0; i < N; i++) {
        double t = (k - 0.5 + (i + 0.5) / N) / OUT; if (t < 0) t = 0;
        sceneF(t, true, f); for (int q = 0; q < W * H; q++) acc[q] += f[q];
    }
    for (auto& v : acc) v /= N;
    return acc;
}
// ripples along the bar's trail (row 25) and the cursor's (row 66): sign changes of the slope inside the streak
static int ripples(const uint8_t* y, const std::vector<float>& ref, int row) {
    int n = 0, last = 0;
    for (int x = 1; x < W; x++) {
        if (ref[row * W + x] < 24 && ref[row * W + x - 1] < 24) { last = 0; continue; }        // outside the streak
        int d = (int)y[row * W + x] - (int)y[row * W + x - 1];
        int sg = d > 1 ? 1 : d < -1 ? -1 : 0;
        if (sg && last && sg != last) n++;
        if (sg) last = sg;
    }
    return n;
}
int main(int argc, char** argv) {
    makeSprite();
    if (argc > 3) { SRC = atof(argv[1]); IFPS = atof(argv[2]); OUT = atof(argv[3]); }
    printf("%.0f fps -> %s%.0f -> %.0f fps\n", SRC, "interpolated ", IFPS, OUT);
    for (double sp : {1000.0, 4000.0, 12000.0}) {
        g_speed = sp;
        double msD, msC;
        auto disc = runEngine(false, msD), cont = runEngine(true, msC);
        double pd = 0, pc = 0; int rd = 0, rc = 0, rcd = 0, rcc = 0, cnt = 0;
        for (size_t k = 3; k + 3 < std::min(disc.size(), cont.size()); k++) {
            auto ref = ideal((int)k);
            double sd = 0, sc = 0;
            for (int q = 0; q < W * H; q++) { double a = disc[k][q] - ref[q], b = cont[k][q] - ref[q]; sd += a * a; sc += b * b; }
            pd += 10 * log10(255.0 * 255 / (sd / (W * H) + 1e-9)); pc += 10 * log10(255.0 * 255 / (sc / (W * H) + 1e-9));
            rd += ripples(disc[k].data(), ref, 25); rc += ripples(cont[k].data(), ref, 25);
            rcd += ripples(disc[k].data(), ref, 66); rcc += ripples(cont[k].data(), ref, 66);
            cnt++;
            if (sp == (getenv("GSP") ? atof(getenv("GSP")) : 12000.0) && k == 6) {
                FILE* fo = fopen("gaps_disc.y", "wb"); fwrite(disc[k].data(), 1, W * H, fo); fclose(fo);
                fo = fopen("gaps_cont.y", "wb"); fwrite(cont[k].data(), 1, W * H, fo); fclose(fo);
                std::vector<uint8_t> r8(W * H); for (int q = 0; q < W * H; q++) r8[q] = (uint8_t)(ref[q] + 0.5f);
                fo = fopen("gaps_ideal.y", "wb"); fwrite(r8.data(), 1, W * H, fo); fclose(fo);
            }
        }
        printf("bar %5.0f px/s: vs ideal blur  real frames only %.2f dB -> continuous %.2f dB | ripples per frame: bar %.1f -> %.1f, cursor %.1f -> %.1f | time %.0f -> %.0f ms\n",
               sp, pd / cnt, pc / cnt, (double)rd / cnt, (double)rc / cnt, (double)rcd / cnt, (double)rcc / cnt, msD, msC);
    }
}
