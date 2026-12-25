// What a blurred clip can get wrong, measured one by one on drawn scenes whose true blur is known, at any input and output rate - with
// the settings the app itself uses (blurSetup: Auto config and Smart Blur on).
//   artifacts [scene] [src] [out]     no arguments: the whole table.   DUMP=dir: an output frame (K=number, else the middle one), its ideal and the source frame (.y)
// scenes: pan turn zoom depth still cut light (cut between two dark scenes) grad (a slow gradient) hud (every kind of HUD over a fast pan)
//   scene   dB in the picture away from everything special      hud     dB on what's drawn over the picture (ideal: as in the nearest frame)
//   halo    dB within 6 px round the HUD                        edge    dB within 16 px of the picture's border
//   ghost   0 none, 1 as much as plain blending of the frames   block   steps at 8 px block borders beyond those the true blur has (levels)
//   colour  dB of the chroma                                    ripple  unevenness of a passing bar's light along its way (%): gaps, doubled frames
//   band    longest run of one level in a slow gradient, x the true blur's own (1: none added)
// Build: g++ -O3 -march=native -std=c++17 -w -Isrc -Isrc/ffnvcodec test/artifacts.cpp -o artifacts -lpthread
#include "../src/blend.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
static int W = 480, H = 272;
static float hs(int x, int y) { unsigned n = (unsigned)x * 374761393u + (unsigned)y * 668265263u; n = (n ^ (n >> 13)) * 1274126177u; return ((n ^ (n >> 16)) & 0xffffff) / 16777215.f; }
static const int TS = 2048; static std::vector<float> g_tex;
static void mkTex() {
    g_tex.assign((size_t)TS * TS, 0.f);
    for (int o = 0; o < 6; o++) { const int c = 128 >> o, n = TS / c; const float a = 0.55f / (1 << o) * (o > 3 ? 1.6f : 1.f);
        for (int y = 0; y < TS; y++) for (int x = 0; x < TS; x++) { const int x0 = x / c, y0 = y / c; float tx = (x % c) / (float)c, ty = (y % c) / (float)c; tx = tx * tx * (3 - 2 * tx); ty = ty * ty * (3 - 2 * ty);
            const float p = hs(x0 % n + o * 999, y0 % n), q = hs((x0 + 1) % n + o * 999, y0 % n), r = hs(x0 % n + o * 999, (y0 + 1) % n), s = hs((x0 + 1) % n + o * 999, (y0 + 1) % n);
            g_tex[(size_t)y * TS + x] += a * ((p + (q - p) * tx) * (1 - ty) + (r + (s - r) * tx) * ty); } }
    for (auto& v : g_tex) v = std::min(1.f, std::max(0.f, (v - 0.25f) * 1.5f));
}
static float tx(double x, double y) {
    const double fx = std::floor(x), fy = std::floor(y); const int x0 = (int)((long long)fx & (TS - 1)), y0 = (int)((long long)fy & (TS - 1)), x1 = (x0 + 1) & (TS - 1), y1 = (y0 + 1) & (TS - 1);
    const float a = (float)(x - fx), b = (float)(y - fy);
    return (g_tex[(size_t)y0 * TS + x0] * (1 - a) + g_tex[(size_t)y0 * TS + x1] * a) * (1 - b) + (g_tex[(size_t)y1 * TS + x0] * (1 - a) + g_tex[(size_t)y1 * TS + x1] * a) * b;
}
struct Px { float y, u, v; };
static Px world(int sc, double t, double x, double y) {              // the picture without its HUD
    const double cx = W * .5, cy = H * .5; auto paint = [](double u, double v, double lo, double hi) { const float a = tx(u, v), b = tx(u * .31 + 90, v * .31), c = tx(v * .27 + 50, u * .27); return Px{(float)(lo + (hi - lo) * a), 108 + 40 * b, 108 + 40 * c}; };
    if (sc == 7) { const double g = 60 + 40 * (x + 900 * t) / W * .25 + 12 * y / H; return {(float)g, 124, 132}; }                 // sky: 10 levels across the picture
    if (sc == 5 || sc == 6) { const bool b = t >= .1; const double lo = sc == 6 ? (b ? 24 : 18) : (b ? 40 : 70), hi = sc == 6 ? (b ? 70 : 52) : (b ? 190 : 235); const double s = b ? 700 : -900; return paint(x + s * t + (b ? 911 : 0), y + (b ? 377 : 0), lo, hi); }
    if (sc == 4) { return paint(x, y, 25, 225); }
    if (sc == 3) {                                                  // two depths: posts in front go by three times as fast
        const double wx = x + 1500 * t, m = std::fmod(wx, 230.); if (m < 34) return paint(wx * 1.1 + 400, y * 1.1, 120, 235); return paint(x + 500 * t, y, 20, 150); }
    if (sc == 2) { const double z = std::exp(-1.6 * t), dx = (x - cx) * z, dy = (y - cy) * z; return paint(dx + 700, dy + 300, 25, 225); }
    if (sc == 1) { return paint(x + 900 * t + 500 * std::sin(t * 5), y + 160 * std::sin(t * 3.1), 25, 225); }
    return paint(x + 1000 * t, y + 130 * t, 25, 225);                  // pan (and under the HUD)
}
// what's drawn over the picture at frame time t: how much it covers (0..1) and its colour
static float glyph(double x, double y, int seed) { x -= .37; y -= .21; const int c = (int)std::floor(x / 7), i = (int)std::floor(x) - c * 7, j = (int)std::floor(y); if (i > 4 || j < 0 || j > 8) return 0; return hs(c * 31 + seed * 977 + i / 2 * 7, j / 2 + 5) > .45f ? 1.f : 0.f; }   // letters: 2 px strokes
static float hud(int sc, double t, double x, double y, Px& c, int* id) {
    *id = 0; if (sc != 8) return 0; auto box = [&](double x0, double y0, double w, double h) { return x >= x0 && y >= y0 && x < x0 + w && y < y0 + h; }; const double cx = W / 2, cy = H / 2;
    const Px white{225, 128, 128}, red{95, 100, 210}, dark{28, 128, 128}, green{160, 90, 90};
    if ((std::fabs(x - cx) < 1 && std::fabs(y - cy) < 7 && std::fabs(y - cy) > 2) || (std::fabs(y - cy) < 1 && std::fabs(x - cx) < 7 && std::fabs(x - cx) > 2)) { *id = 1; c = white; return 1; }    // crosshair
    if (box(12, H - 30, 85, 10) && glyph(x - 12, y - (H - 30), 1)) { *id = 2; c = white; return 1; }                                    // text straight on the picture
    if (box(12, 12, 110, 26)) { *id = 3; const bool g = box(18, 20, 99, 10) && glyph(x - 18, y - 20, 2); c = g ? white : dark; return g ? 1.f : .55f; }                // a see-through panel with text
    if (box(W - 110, H - 24, 96, 8)) { *id = 4; const double f = 96 * (1 - .8 * t * 4); c = x - (W - 110) < f ? green : dark; return 1; }                     // a health bar going down
    if (box(W - 60, H - 44, 43, 10) && glyph(x - (W - 60), y - (H - 44), 10 + (int)std::floor(t * 12 + 1e-6))) { *id = 5; c = white; return 1; }        // ammo: other digits 12 times a second
    { const double dx = x - (W - 45), dy = y - 45, r = std::sqrt(dx * dx + dy * dy); if (r < 32) { *id = 6; if (r > 30) { c = white; return 1; } const double a = t * 2; const float m = tx(dx * std::cos(a) + dy * std::sin(a) + 55, dy * std::cos(a) - dx * std::sin(a) + 99); c = {40 + 90 * m, 120, 124}; return 1; } }   // a minimap turning in its ring
    if (box(W - 190, 84, 101, 10) && t >= .1 && glyph(x - (W - 190), y - 84, 30)) { *id = 7; c = red; return 1; }                                      // kill feed: a line pops in
    if (box(cx - 80, H - 60, 161, 10) && t < .115 && glyph(x - cx + 80, y - H + 60, 40)) { *id = 8; c = white; return 1; }                             // a subtitle, gone at .115 s
    { const double a = std::fabs(std::fabs(x - cx) - std::fabs(y - cy)), r = std::max(std::fabs(x - cx), std::fabs(y - cy)); if (t >= .095 && t < .128 && a < 1.2 && r > 9 && r < 17) { *id = 9; c = white; return 1; } }     // a hitmarker, 33 ms
    if (box(150, 40, 60, 20)) { const double f = std::min(1., std::max(0., 1.2 - t * 4)); *id = 10; const bool g = glyph(x - 153, y - 46, 50); c = g ? white : dark; return (float)(f * (g ? 1 : .6)); }                    // a note fading away
    return 0;
}
// ... over a whole pixel (anti-aliased, as games draw it): m = how much of the picture shows through, c = what's added
struct Hud { float m; Px c; int id; };
static Hud hudPx(int sc, double t, double x, double y) {
    Hud r{1, {0, 0, 0}, 0}; if (sc != 8) return r; r.m = 0; float best = 0;
    for (int k = 0; k < 9; k++) { Px c{}; int id; const float a = hud(sc, t, x + (k % 3 - 1) / 3., y + (k / 3 - 1) / 3., c, &id); r.m += (1 - a) / 9; r.c.y += a * c.y / 9; r.c.u += a * c.u / 9; r.c.v += a * c.v / 9; if (a > best) { best = a; r.id = id; } }
    if (r.m > .97f) r.id = 0; return r;
}
static const char* const kSc[] = {"pan", "turn", "zoom", "depth", "still", "cut", "light", "grad", "hud", "bar"};
static const char* const kHud[] = {"", "crosshair", "text", "see-through panel", "health bar", "ammo digits", "minimap", "kill feed", "subtitle", "hitmarker", "fading note"};
struct Pic { std::vector<float> y, uv; void init() { y.assign((size_t)W * H, 0); uv.assign((size_t)W * H / 2, 0); } };
template <class F> static void rows(int n, F f) { std::thread o([&] { for (int i = 1; i < n; i += 2) f(i); }); for (int i = 0; i < n; i += 2) f(i); o.join(); }
static void draw(int sc, double t, Pic& p, bool withHud = true) {
    if (sc == 9) { for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) p.y[(size_t)y * W + x] = 40 + 12 * tx(x, y) + 170 * (float)std::max(0., std::min({1., 2.5 - std::fabs(x + .5 - (30 + 700 * t))})); for (auto& v : p.uv) v = 128; return; }
    rows(H, [&](int y) { for (int x = 0; x < W; x++) { Px b = world(sc, t, x + .5, y + .5); if (withHud) { const Hud q = hudPx(sc, t, x + .5, y + .5); b.y = b.y * q.m + q.c.y; } p.y[(size_t)y * W + x] = b.y; } });
    rows(H / 2, [&](int y) { for (int x = 0; x < W / 2; x++) { float u = 0, v = 0; for (int k = 0; k < 4; k++) { const double X = 2 * x + .5 + (k & 1), Y = 2 * y + .5 + (k >> 1); Px b = world(sc, t, X, Y); if (withHud) { const Hud q = hudPx(sc, t, X, Y); b.u = b.u * q.m + q.c.u; b.v = b.v * q.m + q.c.v; } u += b.u / 4; v += b.v / 4; } p.uv[(size_t)y * W + 2 * x] = u; p.uv[(size_t)y * W + 2 * x + 1] = v; } });
}
struct Res { double scene, hud, halo, edge, ghost, block, colour, ripple, band, sec; double el[11]; };
static double db(double s, double n) { return n > 0 ? std::min(99., 10 * std::log10(65025. * n / std::max(1e-9, s))) : 0; }
// the frames' times: even, or (vfr) as a screen recorder leaves them: late by up to 60% of a frame, some missing
static std::vector<double> times(double src, double len, bool vfr) { std::vector<double> t; for (int i = 0; i / src < len; i++) { if (vfr && i > 1 && hs(i, 7) < .12f) continue; t.push_back((i + (vfr ? .6 * hs(i, 3) : 0)) / src); } return t; }
static Res one(int sc, double src, double out, bool vfr, const char* dump) {
    Res R{}; const auto T0 = std::chrono::steady_clock::now(); const double len = .22 + 4 / src, off = 0;
    BlurSettings b; b.outFps = (int)out; b.weighting = "equal"; b.interpolate = true; b.retime = true; b.hudSharp = true; b.camModel = 1; BlendCfg c; c.autoConfig = c.autoBlur = true; c.dynamicBlur = getenv("DYN") != nullptr;
    { char f[32]; snprintf(f, sizeof f, "%.0f", gaplessFps(src, out)); b.interpolatedFps = f; }
    InterpSettings is; double pre = 0; std::wstring e; if (!blurSetup(b, c, src, out, false, is, pre, e)) { printf("setup failed\n"); exit(1); }
    CpuBackend cpu; InterpPipeline eng; if (!eng.init(&cpu, W, H, W, is, pre, nullptr, nullptr)) { printf("init failed\n"); exit(1); }
    std::vector<double> ft = times(src, len, vfr); std::vector<std::vector<uint8_t>> in; std::vector<std::vector<uint8_t>> got; std::vector<uint8_t> dst((size_t)W * H * 3 / 2); Pic p; p.init();
    auto q8 = [](float v, float d) { return (uint8_t)std::min(235.f, std::max(16.f, std::floor(v + d))); };
    eng.post->outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)dst.data(); }; eng.post->emit = [&](uint64_t, int64_t) { got.push_back(dst); return true; };
    double sec = 0; int64_t last = -1;
    for (size_t j = 0; j < ft.size(); j++) { draw(sc, ft[j], p); in.emplace_back((size_t)W * H * 3 / 2); auto& v = in.back();
        for (int i = 0; i < W * H; i++) v[i] = q8(p.y[i], sc == 7 ? .5f : .5f + .8f * (hs(i, (int)j) - .5f)); for (int i = 0; i < W * H / 2; i++) v[(size_t)W * H + i] = q8(p.uv[i], .5f);
        const uint64_t h = eng.acquireFrame(); memcpy((void*)(uintptr_t)h, v.data(), v.size()); int64_t pos = std::llround((ft[j] - ft[0]) * src); if (pos <= last) pos = last + 1; last = pos; if (vfr) eng.exactTau(pos, (ft[j] - ft[0]) * src);
        const auto t0 = std::chrono::steady_clock::now(); if (!eng.pushFrame(h, pos)) { printf("push failed %s\n", eng.err.c_str()); exit(1); } sec += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }
    { const auto t0 = std::chrono::steady_clock::now(); if (!eng.finish()) { printf("finish failed\n"); exit(1); } sec += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }
    R.sec = got.empty() ? 0 : sec / got.size(); const int want = std::max(1, (int)std::floor((last + 1) * out / src + 1e-9)); if ((int)got.size() != want) printf("!! %d output frames, %d expected\n", (int)got.size(), want);
    if (sc == 9) {                                                  // the bar's light, summed over all output frames, at every place it passed
        std::vector<double> L(W, 0); for (auto& g : got) for (int x = 0; x < W; x++) { double s = 0; for (int y = 100; y < 140; y++) s += g[(size_t)y * W + x] - (40 + 12 * tx(x, y)); L[x] += s / 40; }
        const int x0 = (int)(30 + 700 * (2.5 / out) + 12), x1 = (int)(30 + 700 * ((got.size() - 2.5) / out) - 12); double m = 0, v = 0; int n = 0; for (int x = x0; x < x1; x++) { m += L[x]; n++; } m /= std::max(1, n); for (int x = x0; x < x1; x++) v += (L[x] - m) * (L[x] - m); R.ripple = n > 8 && m > 0 ? 100 * std::sqrt(v / n) / m : -1;
        if (dump) { FILE* o = fopen(dump, "wb"); for (auto& g : got) fwrite(g.data() + (size_t)120 * W, 1, W * 8, o); fclose(o); } return R; }
    double s[9] = {}, n[9] = {}, ge = 0, gg = 0, bo = 0, bt = 0; double es[11] = {}, en[11] = {}; double bandO = 0, bandT = 0; int64_t bn = 0; const int Q = 48;
    int from = std::max(2, (int)std::ceil((is.srcFps > 0 ? 3 / src : 0) * out)), to = (int)got.size() - std::max(2, (int)std::ceil(3 * out / src)); if (to <= from) { from = std::min(from, (int)got.size() / 2); to = from + 1; }
    std::vector<int> ks; if (sc == 5 || sc == 6 || sc == 8) for (int k = from; k < to; k++) ks.push_back(k); else for (int k = from; k < to; k += std::max(1, (to - from) / 4)) ks.push_back(k);
    for (int k : ks) {
        const double t = ft[0] + k / out; Pic id; id.init(); int cnt = 0; const bool cutA = (sc == 5 || sc == 6);
        for (int q = 0; q < Q; q++) { const double tq = t + ((q + .5) / Q - .5) / out; if (cutA && (tq >= .1) != (t >= .1)) continue; draw(sc, tq, p, false); for (size_t i = 0; i < id.y.size(); i++) id.y[i] += p.y[i]; for (size_t i = 0; i < id.uv.size(); i++) id.uv[i] += p.uv[i]; cnt++; }
        for (auto& v : id.y) v /= cnt; for (auto& v : id.uv) v /= cnt;
        size_t nj = 0; for (size_t j = 0; j < ft.size(); j++) if (std::fabs(ft[j] - t) < std::fabs(ft[nj] - t)) nj = j;
        // where the frames of a cut lie: the picture changes with the first frame of the new scene, not at the exact moment
        if (cutA) { size_t a = 0; while (a + 1 < ft.size() && ft[a + 1] < .1) a++; const double mid = .5 * (ft[a] + ft[a + 1]); if (std::fabs(t - mid) < .5 / out + .5 / src) continue; }
        std::vector<float> plain((size_t)W * H, 0.f); double ws = 0; for (size_t j = 0; j < ft.size(); j++) { const double a = std::max(t - .5 / out, ft[j] - .5 / src), z = std::min(t + .5 / out, ft[j] + .5 / src); if (z <= a) continue; ws += z - a; for (int i = 0; i < W * H; i++) plain[i] += (float)((z - a) * in[j][i]); } for (auto& v : plain) v /= (float)ws;
        std::vector<uint8_t> near((size_t)W * H, 0), kind((size_t)W * H, 0); std::vector<float> ideal = id.y;
        if (sc == 8) { for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { const Hud q = hudPx(sc, ft[nj], x + .5, y + .5); if (q.id) { kind[(size_t)y * W + x] = (uint8_t)q.id; ideal[(size_t)y * W + x] = ideal[(size_t)y * W + x] * q.m + q.c.y; } }
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) if (kind[(size_t)y * W + x]) for (int dy = -6; dy <= 6; dy++) for (int dx = -6; dx <= 6; dx++) { const int X = x + dx, Y = y + dy; if (X >= 0 && Y >= 0 && X < W && Y < H) near[(size_t)Y * W + X] = 1; } }
        const uint8_t* g = got[k].data();
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { const size_t i = (size_t)y * W + x; const double d = g[i] - ideal[i], e2 = d * d; const bool border = x < 16 || y < 16 || x >= W - 16 || y >= H - 16;
            if (kind[i]) { s[1] += e2; n[1]++; es[kind[i]] += e2; en[kind[i]]++; } else if (near[i]) { s[2] += e2; n[2]++; } else if (border) { s[3] += e2; n[3]++; } else { s[0] += e2; n[0]++; const double pl = plain[i] - ideal[i]; ge += pl * d; gg += pl * pl; } }
        for (int y = 16; y < H - 16; y++) for (int x = 24; x < W - 24; x += 8) { if (near[(size_t)y * W + x]) continue; auto st = [&](auto* a, int X) { return std::fabs((double)a[(size_t)y * W + X] - a[(size_t)y * W + X - 1]); }; bo += st(g, x) - .5 * (st(g, x - 3) + st(g, x + 4)); bt += st(ideal.data(), x) - .5 * (st(ideal.data(), x - 3) + st(ideal.data(), x + 4)); bn++; }
        for (int y = 8; y < H / 2 - 8; y++) for (int x = 8; x < W / 2 - 8; x++) if (!near[(size_t)2 * y * W + 2 * x]) for (int c2 = 0; c2 < 2; c2++) { const double d = g[(size_t)W * H + (size_t)y * W + 2 * x + c2] - id.uv[(size_t)y * W + 2 * x + c2]; s[4] += d * d; n[4]++; }
        if (sc == 7) for (int y = 20; y < H - 20; y += 9) { int run = 1, mx = 1, rt = 1, mt = 1; for (int x = 1; x < W; x++) { run = g[(size_t)y * W + x] == g[(size_t)y * W + x - 1] ? run + 1 : 1; mx = std::max(mx, run); const int a = (int)(id.y[(size_t)y * W + x] + hs(x, y)), a0 = (int)(id.y[(size_t)y * W + x - 1] + hs(x - 1, y)); rt = a == a0 ? rt + 1 : 1; mt = std::max(mt, rt); } bandO += mx; bandT += mt; }
        if (dump && k == (getenv("K") ? atoi(getenv("K")) : ks[ks.size() / 2])) { FILE* o = fopen(dump, "wb"); fwrite(g, 1, W * H, o); std::vector<uint8_t> z((size_t)W * H); for (int i = 0; i < W * H; i++) z[i] = (uint8_t)std::min(255.f, std::max(0.f, ideal[i] + .5f)); fwrite(z.data(), 1, z.size(), o); fwrite(in[nj].data(), 1, W * H, o); fclose(o); }
    }
    R.scene = db(s[0], n[0]); R.hud = db(s[1], n[1]); R.halo = db(s[2], n[2]); R.edge = db(s[3], n[3]); R.colour = db(s[4], n[4]); R.ghost = gg > 1e-6 ? std::max(0., ge / gg) : 0; R.block = bn ? (bo - bt) / bn : 0; R.band = bandT > 0 ? bandO / bandT : 0; for (int i = 1; i < 11; i++) R.el[i] = db(es[i], en[i]);
    return R;
}
int main(int argc, char** argv) {
    mkTex(); struct C { int sc; double src, out; bool vfr; }; std::vector<C> cs; auto scOf = [](const char* a) { for (int i = 0; i < 10; i++) if (!strcmp(a, kSc[i])) return i; return -1; };
    const double rates[][2] = {{24, 60}, {30, 60}, {30, 30}, {50, 60}, {59.94, 60}, {60, 60}, {60, 24}, {75, 60}, {90, 60}, {100, 60}, {120, 60}, {144, 60}, {165, 60}, {240, 60}, {360, 60}, {120, 120}, {144, 30}};
    const int only = argc > 1 ? scOf(argv[1]) : -1; if (argc > 1 && only < 0) { printf("no such scene\n"); return 2; } const bool vfr = getenv("VFR") != nullptr;
    if (argc > 3) cs.push_back({only, atof(argv[2]), atof(argv[3]), vfr});
    else for (int sc = 0; sc < 10; sc++) { if (only >= 0 && sc != only) continue; for (auto& r : rates) { if (only < 0 && sc != 9 && sc != 0 && sc != 8 && !(r[0] == 30 && r[1] == 30) && !(r[0] == 60 && r[1] == 60) && !(r[0] == 144 && r[1] == 60) && !(r[0] == 240)) continue; cs.push_back({sc, r[0], r[1], vfr}); } }
    printf("%-6s %6s %4s |  scene   edge colour  ghost  block |    hud   halo | ripple  band |  s/frame\n", "", "src", "out");
    for (auto& c : cs) { char f[300] = ""; if (getenv("DUMP")) snprintf(f, sizeof f, "%s/%s_%g_%g.y", getenv("DUMP"), kSc[c.sc], c.src, c.out); const Res r = one(c.sc, c.src, c.out, c.vfr, f[0] ? f : nullptr);
        if (c.sc == 9) printf("%-6s %6.5g %4.3g |                                      |               | %5.1f%%\n", kSc[c.sc], c.src, c.out, r.ripple);
        else { printf("%-6s %6.5g %4.3g | %6.1f %6.1f %6.1f  %5.2f  %5.2f | ", kSc[c.sc], c.src, c.out, r.scene, r.edge, r.colour, r.ghost, r.block); if (c.sc == 8) printf("%6.1f %6.1f |", r.hud, r.halo); else printf("              |"); if (c.sc == 7) printf("         %4.1f", r.band); else printf("             "); printf(" | %6.2f\n", r.sec);
            if (c.sc == 8 && getenv("ELEMENTS")) { for (int i = 1; i < 11; i++) printf("        %-18s %5.1f dB\n", kHud[i], r.el[i]); } }
        fflush(stdout); }
}
