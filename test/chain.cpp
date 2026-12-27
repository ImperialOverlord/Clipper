// Configs in a row as one blur (ICChain): its weights against the configs run one after the other, on numbers in place of pictures.
//   g++ -O2 -std=c++17 -o /tmp/chain test/chain.cpp && /tmp/chain
#include "../src/interp_engine.h"
#include <cstdio>
#include <random>
typedef std::vector<double> V;
static ICChain::Step step(double src, double interp, double out, int n, bool cont, V w = {}) { ICChain::Step s; s.src = src; s.interp = interp; s.out = out; s.cont = cont; s.w = w.empty() ? V((size_t)n, 1. / n) : w; return s; }
int main() {
    int bad = 0; std::mt19937 rng(7); auto pick = [&](std::vector<int> v) { return v[rng() % v.size()]; };
    // frames averaged as they are, no in-between ones (Blur without interpolation): to the last digit what one after the other gives
    double worst = 0; int n = 0;
    for (int it = 0; it < 4000; it++) {
        const int N = 2 + (int)(rng() % 2); double src = pick({24, 25, 30, 60, 75, 120, 144, 240, 360, 500}); const double s0 = src; ICChain c; std::vector<V> f(1); for (int i = 0; i < 1500; i++) f[0].push_back((double)(rng() % 1000));
        for (int i = 0; i < N; i++) { const double out = pick({24, 30, 48, 60, 90, 120, 144, 240, 360}); int m = (int)((int)(src / out) * pick({1, 1, 2}) * (rng() % 2 ? 1. : .5)); if (m < 1) m = 1; if (m % 2 == 0) m++; V w; double t = 0; for (int j = 0; j < m; j++) { w.push_back(1 + (double)(rng() % 5)); t += w.back(); } for (double& x : w) x /= t;
            c.s.push_back(step(src, src, out, m, false, w)); V o; const V& p = f.back(); for (int k = 0; k < (int)(p.size() * out / src); k++) { const int ce = (int)std::floor(k * src / out + 1e-9); double v = 0; for (int j = 0; j < m; j++) v += w[(size_t)j] * p[(size_t)std::max(0, std::min((int)p.size() - 1, ce + j - m / 2))]; o.push_back(v); } f.push_back(o); src = out; }
        c.init(s0, 0); const V& last = f.back(); for (int k = (int)last.size() / 3; k < (int)last.size() * 2 / 3; k += 7) { int64_t ce; V w; c.shutter(k, 0, 1, ce, w); double v = 0; const int R = (int)w.size() / 2; if (R > c.r) { bad++; continue; } for (int j = -R; j <= R; j++) { const int64_t q = ce + j; if (w[(size_t)(j + R)] != 0) v += w[(size_t)(j + R)] * f[0][(size_t)std::max<int64_t>(0, std::min<int64_t>(1499, q))]; } const double e = std::fabs(v - last[(size_t)k]); worst = std::max(worst, e); n++; } }
    printf("one by one, as they are: %d frames, largest difference %.2g\n", n, worst); if (worst > 1e-6 || bad) { printf("FAIL\n"); return 1; }
    // drawn without gaps: the mean over [t - a/2, t + a/2] of the mean over ... of a curve
    worst = 0; double tips = 0; for (int it = 0; it < 300; it++) {
        const int N = 2 + (int)(rng() % 2); double src = pick({24, 30, 60, 144, 240, 360}); const double s0 = src; ICChain c; std::vector<double> len; for (int i = 0; i < N; i++) { const double out = pick({24, 30, 48, 60, 90, 120, 144, 240, 360}) * (rng() % 4 ? 1. : 1000. / 1001); double in = std::ceil(64 * std::max(src, out) / out) * out; const int g = (int)(in / out + 1e-6); c.s.push_back(step(src, in, out, g | 1, true)); len.push_back((g & 1 ? (double)g : (double)g) / in); src = out; }
        double g = std::ceil(std::max(4. * s0, 32. * src) / src) * src; c.init(s0, g);
        const double T = 0.31, w0 = 40 + rng() % 200; const int k = (int)(T * src); const double t = k / src; int64_t ce; V w; c.shutter(k, 1e9, 1, ce, w); double v = 0, sum = 0, amp = 1; const int R = (int)w.size() / 2; if (R > c.r) bad++;
        for (int j = -R; j <= R; j++) { const double a = (double)(ce + j) / c.rate, h = .5 / c.rate; v += w[(size_t)(j + R)] * (std::sin(w0 * (a + h) + 1) * 0 + (std::cos(w0 * (a - h)) - std::cos(w0 * (a + h))) / (2 * h * w0)); sum += w[(size_t)(j + R)]; }
        for (double l : len) amp *= std::sin(w0 * l / 2) / (w0 * l / 2);   // (the mean of a sine over l: the sine there, times this)
        const double e = std::fabs(v - amp * std::sin(w0 * t)); worst = std::max(worst, e); tips = std::max(tips, std::fabs(sum - 1)); }
    printf("without gaps: largest difference %.4f of the swing, weights add up to 1 within %.1g\n", worst, tips); if (worst > .02 || tips > 1e-9) { printf("FAIL\n"); return 1; }
    // 60 -> 360 -> 60 -> 24: as long as the three together, open the middle of it
    { ICChain c; c.s = {step(60, 3600, 360, 11, true), step(360, 2160, 60, 37, true), step(60, 840, 24, 35, true)}; c.init(60, 840); int64_t ce; V w; c.shutter(10, 0, 1, ce, w); const double l = (double)w.size() / c.rate; printf("60 -> 360 -> 60 -> 24: %.1f ms at %.0f steps a second, middle at %.4f s (%.4f)\n", l * 1e3, c.rate, ce / c.rate, 10 / 24.); if (std::fabs(l - (1 / 360. + 1 / 60. + 1 / 24.)) > .006 || std::fabs(ce / c.rate - 10 / 24.) > 1 / c.rate) bad++; }
    printf(bad ? "FAIL\n" : "OK\n"); return bad != 0;
}
