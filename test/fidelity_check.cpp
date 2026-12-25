// The last step of a blur (src/interp_core.h): dithering against banding, and 4:4:4 -> 4:2:0. Impulse, ramp and checkerboard pictures.
// Build: g++ -std=c++17 -O2 -w test/fidelity_check.cpp -o fidelity_check
#include "../src/interp_core.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>
static const int W = 960, H = 540;
typedef std::vector<float> F; typedef std::vector<ic_u8> B;
static B final(const F& y, const F& uv, int filt) { B o((size_t)W * H * 3 / 2); for (int j = 0; j < H / 2; j++) for (int i = 0; i < W / 2; i++) ic_final_quad(y.data(), uv.data(), o.data(), W, W, H, filt, 0, 1, 1, i, j); return o; }
static double psnr(double mse) { return 10 * std::log10(65025 / std::max(mse, 1e-12)); }
// what the eye (or a player's scaler) sees: the picture averaged over n x n
static double seen(const B& o, const F& t, int n) { double e = 0; int c = 0; for (int y = 8; y + n + 8 < H; y += 3) for (int x = 8; x + n + 8 < W; x += 3) { double s = 0; for (int j = 0; j < n; j++) for (int i = 0; i < n; i++) s += o[(y + j) * W + x + i] - t[(y + j) * W + x + i]; s /= n * n; e += s * s; c++; } return psnr(e / c); }
static int widest(const B& o) { int m = 0; for (int y = 20; y < H; y += 50) { int r = 1; for (int x = 9; x < W - 8; x++) { r = o[y * W + x] == o[y * W + x - 1] ? r + 1 : 1; m = std::max(m, r); } } return m; }
int main() {
    int fail = 0; auto ok = [&](const char* n, bool b) { printf("%-58s %s\n", n, b ? "ok" : "FAIL"); fail += !b; };
    F y((size_t)W * H), uv((size_t)W * H / 2, 128.f);
    for (int j = 0; j < H; j++) for (int i = 0; i < W; i++) y[j * W + i] = 40 + 7.3f * i / W + 2.1f * j / H;             // a dark sky: 9 levels over the whole picture
    const B r = final(y, uv, 0), d = final(y, uv, 16);
    double m = 0; for (int i = 0; i < W * H; i++) m += d[i] - y[i]; m /= W * H;
    printf("ramp, seen from a distance (5x5 averaged): rounded %.1f dB, dithered %.1f dB; widest flat band %d -> %d px; level shift %.4f\n", seen(r, y, 5), seen(d, y, 5), widest(r), widest(d), m);
    ok("dithered ramp is at least 10 dB closer to the truth", seen(d, y, 5) > seen(r, y, 5) + 10); ok("no level shift", std::fabs(m) < 0.02);
    F s = y; for (auto& v : s) v = std::floor(v); ok("a picture of whole levels (nothing blurred) is unchanged", final(s, uv, 0) == final(s, uv, 16));
    F t((size_t)W * H); for (int j = 0; j < H; j++) for (int i = 0; i < W; i++) t[j * W + i] = ((i / 7 + j / 5) & 1) ? 200.4f : 30.3f;
    ok("detail (checkerboard) is unchanged", final(t, uv, 0) == final(t, uv, 16)); ok("the same every time (nothing flickers)", final(y, uv, 16) == d);
    // 4:4:4
    B c((size_t)W * H, 77); bool flat = true; for (int j = 0; j < H / 2; j++) for (int i = 0; i < W / 2; i++) flat &= ic_c444(c.data(), W, W, H, i, j) == 77; ok("4:4:4: a flat colour stays exactly that colour", flat);
    auto run = [&](auto pic, const char* n) {                          // chroma plane pic(x, y): error of the picture's local average, filtered against every second sample
        for (int j = 0; j < H; j++) for (int i = 0; i < W; i++) c[j * W + i] = (ic_u8)std::lround(pic(i, j)); double e0 = 0, e1 = 0; int k = 0;
        for (int j = 8; j < H / 2 - 8; j += 2) for (int i = 8; i < W / 2 - 8; i += 2) { double a = 0, b = 0, q = 0; for (int v = 0; v < 4; v++) for (int u = 0; u < 4; u++) { a += ic_c444(c.data(), W, W, H, i + u, j + v); b += c[(2 * (j + v)) * W + 2 * (i + u)]; }
            for (int v = 0; v < 8; v++) for (int u = -1; u <= 8; u++) q += pic(2 * i + u, 2 * j + v) * (u == -1 || u == 8 ? 0.25 : u == 0 || u == 7 ? 0.75 : 1.0); a /= 16; b /= 16; q /= 8 * 8; e0 += (b - q) * (b - q); e1 += (a - q) * (a - q); k++; }
        printf("%s: every second sample %.1f dB, filtered %.1f dB\n", n, psnr(e0 / k), psnr(e1 / k)); return psnr(e1 / k) - psnr(e0 / k); };
    ok("coloured 1 px lines keep their colour's strength", run([](int x, int) { return x % 6 == 3 ? 220. : 110.; }, "1 px lines") > 6);
    ok("fine colour detail doesn't shimmer", run([](int x, int y) { return 128 + 90 * std::sin(x * 2.4) * std::cos(y * 0.9); }, "fine detail") > 6);
    printf(fail ? "FAILED\n" : "all ok\n"); return fail;
}
