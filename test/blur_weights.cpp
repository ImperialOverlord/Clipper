// How much each frame counts in the blur (ShutterCurve in src/blend.h): every weighting against its definition, for every number of frames.
// Build: g++ -O2 -std=c++17 -w test/blur_weights.cpp -o /tmp/blur_weights -lpthread -ldl
#include "../src/blend.h"
#include <cstdio>
static int fails = 0, checks = 0;
static void ok(bool good, const char* what, int n) { checks++; if (!good && fails++ < 20) printf("FAIL %s, %d frames\n", what, n); }
static std::vector<double> get(const char* name, int n, double sd = 1, double mean = 2, double b0 = 0, double b1 = 2, bool rev = false) {
    BlurSettings s; s.weighting = name; s.gStd = sd; s.gMean = mean; s.gB0 = b0; s.gB1 = b1; s.triangleReverse = rev;
    std::vector<double> w; std::string e; if (!blurWeights(s, n, w, e)) w.clear(); return w; }
static bool near(double a, double b) { return std::fabs(a - b) < 1e-12; }
// is w what it should be, but for its scale?
static bool is(const std::vector<double>& w, const std::function<double(int)>& f) {
    double t = 0; for (size_t i = 0; i < w.size(); i++) t += f((int)i);
    for (size_t i = 0; i < w.size(); i++) if (!near(w[i], f((int)i) / t)) return false;
    return !w.empty(); }
int main() {
    for (int n = 1; n <= 1100; n++) {
        ok(is(get("equal", n), [](int) { return 1.; }), "equal", n);
        for (const char* k : {"ascending", "triangle"}) ok(is(get(k, n), [](int i) { return i + 1.; }), k, n);
        ok(is(get("descending", n), [&](int i) { return (double)(n - i); }), "descending", n);
        ok(get("triangle", n, 1, 2, 0, 2, true) == get("descending", n), "triangle reversed", n);
        for (const char* k : {"pyramid", "pyramid_sym"}) ok(is(get(k, n), [&](int i) { return 1. + std::min(i, n - 1 - i); }), k, n);
        ok(is(get("vegas", n), [&](int i) { return n % 2 || i && i < n - 1 ? (n % 2 ? 1. : 2.) : 1.; }), "vegas", n);
        ok(is(get("gaussian", n, .7, 1.2, -1, 3), [&](int i) { const double x = n > 1 ? -1 + 4. * i / (n - 1) : -1; return std::exp(-(x - 1.2) * (x - 1.2) / .98); }), "gaussian", n);
        std::vector<double> a = get("gaussian", n, .7, 1.2, -1, 3), b = get("gaussian_reverse", n, .7, 1.2, -1, 3), c = get("gaussian_sym", n, .7, 1.2, -1, 3);
        std::reverse(b.begin(), b.end()); ok(a == b, "gaussian_reverse", n);
        bool even = c.size() == (size_t)n; for (int i = 0; i < n && even; i++) even = std::fabs(c[i] - c[n - 1 - i]) < 1e-12; ok(even || n == 1, "gaussian_sym", n);
        for (const char* k : {"equal", "ascending", "descending", "pyramid", "gaussian", "gaussian_sym", "vegas", "1, 2, 3, 2, 1", "-3, 4, 0"}) {
            std::vector<double> w = get(k, n); double t = 0; bool pos = true; for (double x : w) { t += x; pos = pos && x >= 0; }
            ok(w.size() == (size_t)n && pos && std::fabs(t - 1) < 1e-9, k, n); }
    }
    ok(is(get("1, 2, 3, 2, 1", 5), [](int i) { return 3. - std::abs(i - 2); }), "a list as long as the window", 5);
    ok(is(get("1, 3", 10), [](int i) { return i < 5 ? 1. : 3.; }), "a list over a longer window", 10);
    ok(is(get("-1, 1", 2), [](int i) { return i ? 3. : 1.; }), "a list below zero", 2);
    for (const char* k : {"", "foo", "1, 2x", "1;2", "3.5", ", ,", "0", "0, 0"}) ok(get(k, 7).empty(), k, 7);
    ok(get("gaussian", 7, 0).empty(), "a bell without a width", 7);
    printf("%s: %d checks, %d failed\n", fails ? "FAILED" : "passed", checks, fails); return fails != 0;
}
