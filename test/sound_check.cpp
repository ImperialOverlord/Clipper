// Sound in exports and recordings (src/audioconv.h). ac_limit: tracks mixed past full scale. Never above it, untouched when it fits, and far less distortion than the
// per-sample soft clip it replaces.   g++ -O2 -std=c++17 test/sound_check.cpp -o sound_check
#include <vector>
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <algorithm>
#include <random>
#include "../src/audioconv.h"
static double sinad(const std::vector<float>& x, std::vector<double> f, int rate) {     // level of the tones over everything else, dB (last second)
    const size_t n = x.size() / 2, a = n - rate; double tot = 0, sig = 0; for (size_t i = a; i < n; i++) tot += (double)x[i * 2] * x[i * 2];
    for (double w : f) { double c = 0, s = 0; for (size_t i = a; i < n; i++) { const double p = 2 * M_PI * w * i / rate; c += x[i * 2] * cos(p); s += x[i * 2] * sin(p); } sig += 2 * (c * c + s * s) / rate; }
    return 10 * log10(sig / std::max(1e-12, tot - sig));
}
int main() {
    const int R = 48000; bool ok = true; std::vector<float> x(R * 4 * 2), o;
    for (size_t i = 0; i < x.size() / 2; i++) x[i * 2] = x[i * 2 + 1] = (float)(0.8 * sin(2 * M_PI * 440 * i / R) + 0.7 * sin(2 * M_PI * 1000 * i / R));   // a game and a voice
    o = x; for (auto& v : o) { float a = std::fabs(v); if (a > 0.8f) v = (v > 0 ? 1.f : -1.f) * (0.8f + 0.2f * std::tanh((a - 0.8f) / 0.2f)); }
    std::vector<float> l = x; ac_limit(l, R); float pk = 0; for (float v : l) pk = std::max(pk, std::fabs(v));
    const double d0 = sinad(o, {440, 1000}, R), d1 = sinad(l, {440, 1000}, R); ok &= pk <= 1.f && d1 > d0 + 10;
    printf("two loud tracks: tones over distortion, soft clip %.1f dB, limiter %.1f dB (peak %.3f)\n", d0, d1, pk);
    for (auto& v : x) v *= 0.6f; l = x; ac_limit(l, R); const bool same = l == x; ok &= same; printf("a mix that fits: %s\n", same ? "untouched" : "CHANGED");
    std::mt19937 r(5); float worst = 0; for (int it = 0; it < 300; it++) { std::vector<float> y(2 * (1 + r() % 3000)); for (auto& v : y) v = (float)((int)(r() % 2001) - 1000) / 1000 * (r() % 50 ? 0.5f : 6.f); ac_limit(y, it % 2 ? 48000 : 44100); for (float v : y) worst = std::max(worst, std::fabs(v)); }
    { // an imported 44.1 kHz track in a 48 kHz mix, against the way it was (a straight line between two samples)
      std::vector<float> a(44100 * 3 * 2), c(R * 3 * 2); for (size_t i = 0; i < a.size() / 2; i++) a[i * 2] = a[i * 2 + 1] = (float)(0.5 * sin(2 * M_PI * 6000 * i / 44100.));
      for (size_t i = 0; i < c.size() / 2; i++) { const double q = i * 44100. / R; const size_t k = (size_t)q, m = std::min(k + 1, a.size() / 2 - 1); c[i * 2] = c[i * 2 + 1] = (float)(a[k * 2] * (1 - (q - k)) + a[m * 2] * (q - k)); }
      std::vector<float> b = ac_rate(a, 44100, R); b.resize(c.size()); double e = 0, g = 0; for (size_t i = R; i < (size_t)R * 2; i++) { const double w = 0.5 * sin(2 * M_PI * 6000 * i / R); e += (b[i * 2] - w) * (b[i * 2] - w); g += w * w; }
      const double was = sinad(c, {6000}, R), now = 10 * log10(g / e); ok &= now > 60; printf("44.1 kHz track mixed at 48 kHz, 6 kHz tone: was %.1f dB, now %.1f dB (exact in time)\n", was, now); }
    { // the clock correction setting in while sound plays: no jump
      AudioConverter cv; cv.setup(48000, 2, AC_F32, 48000, 2); std::vector<float> p(480 * 2); std::vector<int16_t> all; size_t at = 0;
      for (int k = 0; k < 20; k++) { for (int i = 0; i < 480; i++, at++) p[i * 2] = p[i * 2 + 1] = (float)(0.8 * sin(2 * M_PI * 200 * at / R)); if (k == 10) cv.follow(48000, 48000); cv.process((const uint8_t*)p.data(), 480, false); all.insert(all.end(), cv.out.begin(), cv.out.end()); }
      int jump = 0; for (size_t i = 2; i < all.size(); i += 2) jump = std::max(jump, std::abs(all[i] - all[i - 2])); const int natural = (int)(0.8 * 32767 * 2 * M_PI * 200 / R) + 3; ok &= jump <= natural; printf("clock correction sets in: biggest step %d (the tone's own: %d)\n", jump, natural); }
    { // 24-bit and 32-bit devices: nearest 16-bit value
      double e24 = 0, e32 = 0; const int N = 40000; std::vector<uint8_t> d(N * 3); std::vector<int32_t> q(N); std::mt19937 z(3); for (int i = 0; i < N; i++) { q[i] = (int32_t)z(); if (i < 4) q[i] = i & 1 ? INT32_MAX : INT32_MIN; const int32_t v = q[i] >> 8; d[i * 3] = (uint8_t)v; d[i * 3 + 1] = (uint8_t)(v >> 8); d[i * 3 + 2] = (uint8_t)(v >> 16); }
      AudioConverter a, b; a.setup(R, 1, AC_S24, R, 1); b.setup(R, 1, AC_S32, R, 1); a.process(d.data(), N, false); b.process((const uint8_t*)q.data(), N, false);
      for (int i = 0; i < N; i++) { const double w = q[i] / 65536.; e24 += (a.out[i] - w) * (a.out[i] - w); e32 += (b.out[i] - w) * (b.out[i] - w); } e24 = sqrt(e24 / N); e32 = sqrt(e32 / N); ok &= e24 < 0.3 && e32 < 0.3; printf("24 / 32-bit devices: error %.2f / %.2f of a step (cutting off: 0.58)\n", e24, e32); }
    ok &= worst <= 1.f; printf("300 random mixes: loudest %.4f\n", worst); printf(ok ? "all ok\n" : "FAILED\n"); return !ok;
}
