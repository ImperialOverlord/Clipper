// The mouse over a still menu: it moves the pointer, not the view. The pointer has to blur along its way, the menu behind it stays as sharp as
// it was, at every stop of Smart Blur Quality - although the counts the mouse sends are the same as in a turn of the view.
//   g++ -O2 -std=c++17 -w -Isrc -Isrc/ffnvcodec test/mouse_menu.cpp -o mouse_menu -lpthread && ./mouse_menu
#include "../src/blend.h"
#include <cmath>
static const int W = 480, H = 272, SW = 12, SH = 18; static int bad = 0;
static float hs(int x, int y) { unsigned n = (unsigned)x * 374761393u + (unsigned)y * 668265263u; n = (n ^ (n >> 13)) * 1274126177u; return ((n ^ (n >> 16)) & 0xffffff) / 16777215.f; }
static float menu(int x, int y) { const bool row = y % 24 > 5 && y % 24 < 17 && x > 40 && x < 300; return row && hs(x / 2 + 900 * (y / 24), y / 2) > .55f ? 210.f : x > 320 ? 70 + 40 * hs(x / 6, y / 6) : 38 + y * .1f; }
static bool in(int x, int y) { return x >= 0 && y >= 0 && x < SW && y < SH && x <= y * .7; }
static void at(double t, double& x, double& y) { x = 60 + 900 * t + 40 * std::sin(t * 9); y = 60 + 70 * std::sin(t * 6) + 40; }
int main() {
    std::vector<uint8_t> spr(5 * SW * SH, 0); for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) if (in(x, y)) { uint8_t* s = &spr[5 * (y * SW + x)]; s[0] = in(x + 1, y) && x > 0 && y < SH - 1 ? 235 : 16; s[1] = s[2] = 128; s[3] = 255; }
    for (double src : {60., 144.}) for (int q = 0; q < 3; q++) for (int mouse = 0; mouse < 2; mouse++) {
        BlurSettings b; b.outFps = 60; b.weighting = "equal"; b.interpolate = b.hudSharp = b.retime = true; b.camModel = 1; { char f[32]; snprintf(f, sizeof f, "%.0f", gaplessFps(src, 60)); b.interpolatedFps = f; }
        BlendCfg c; c.autoConfig = c.autoBlur = true; c.smartQuality = q; InterpSettings s; double pre = 0; std::wstring e; if (!blurSetup(b, c, src, 60, false, s, pre, e)) return 1;
        const int N = (int)(src * .5); std::vector<ic_cursor> dr; std::vector<uint64_t> sp; std::vector<int64_t> mx, my; std::vector<double> pp; std::vector<float> px, py;
        for (int i = 0; i < N; i++) { double x, y; at(i / src, x, y); dr.push_back({1, (float)std::floor(x + .5), (float)std::floor(y + .5), SW, SH}); sp.push_back((uint64_t)(uintptr_t)spr.data()); mx.push_back(std::llround(1.7 * x)); my.push_back(std::llround(1.7 * y)); }
        for (int i = 0; i < N * 8; i++) { double x, y; at(i / 8. / src, x, y); pp.push_back(i / 8.); px.push_back((float)x); py.push_back((float)y); }
        CpuBackend be; InterpPipeline eng; std::vector<uint8_t> dst((size_t)W * H * 3 / 2); std::vector<std::vector<uint8_t>> got; if (!eng.init(&be, W, H, W, s, pre, &dr, &sp)) return 1;
        eng.post->outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)dst.data(); }; eng.post->emit = [&](uint64_t, int64_t) { got.push_back(dst); return true; }; if (mouse) eng.setMouse(mx, my); eng.setCursorFine(pp, px, py);
        for (int i = 0; i < N; i++) { const uint64_t h = eng.acquireFrame(); uint8_t* v = (uint8_t*)(uintptr_t)h; memset(v + W * H, 128, (size_t)W * H / 2);
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { const int a = x - (int)dr[i].x, g = y - (int)dr[i].y; v[y * W + x] = in(a, g) ? spr[5 * (g * SW + a)] : (uint8_t)menu(x, y); } if (!eng.pushFrame(h, i)) return 1; }
        eng.finish(); double sm = 0, sp2 = 0, still = 0; size_t nm = 0, np = 0; long long off = 0; const int M = 48;
        for (int k = 3; k + 4 < (int)got.size(); k++) { std::vector<float> acc((size_t)W * H, 0.f); std::vector<uint8_t> way((size_t)W * H, 0);
            for (int j = 0; j < M; j++) { double x, y; at((k - .5 + (j + .5) / M) / 60., x, y); const int X = (int)std::floor(x + .5), Y = (int)std::floor(y + .5); for (int g = -2; g < SH + 2; g++) for (int a = -2; a < SW + 2; a++) if (Y + g >= 0 && Y + g < H && X + a >= 0 && X + a < W) { const int o = (Y + g) * W + X + a; way[o] = 1; if (in(a, g)) acc[o] += (spr[5 * (g * SW + a)] - (float)(uint8_t)menu(X + a, Y + g)) / M; } }
            for (int i = 0; i < W * H; i++) { const float m = (uint8_t)menu(i % W, i / W), d = got[k][i] - (m + acc[i]); if (way[i]) { sp2 += d * d; np++; } else { sm += d * d; nm++; off += std::fabs(d) > 4; } } }
        const double dm = sm > 0 ? 10 * std::log10(65025. * nm / sm) : 99, dp = 10 * std::log10(65025. * np / std::max(1e-9, sp2)); const double of = 100. * off / nm; const bool ok = dm > 60 && of < .05 && dp > 30 && eng.camDrawn() == 0; bad += !ok;
        printf("%s %.0f fps, %-7s %s: the menu %.1f dB (%.4f%% of it off by more than 4 levels), the pointer's streak %.1f dB, turns drawn %lld\n", ok ? "ok  " : "FAIL", src, q == 2 ? "Perfect" : q ? "Middle" : "Fast", mouse ? "mouse data" : "no counts ", dm, of, dp, (long long)eng.camDrawn());
    }
    puts(bad ? "FAILED" : "all ok"); return bad != 0;
}
