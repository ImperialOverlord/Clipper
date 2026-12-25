// Auto config's scan (src/blend.h): which packets it decodes. For clips of every length and rate, with B-frames, each sampled frame
// must be reachable from what's fed, in order; prints how much of the clip that is. Windows only (the engine's compiler and libraries).
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#include "../src/interp_engine.h"
#include "../src/blend.h"
#include <cstdio>
int wmain() {
    int fail = 0;
    for (double fps : {60., 144., 240., 360.}) for (double secs : {3., 10., 30., 60., 300., 1200.}) for (int bf : {0, 2}) {
        const int64_t n = (int64_t)(fps * secs), gop = (int64_t)(2 * fps); std::vector<MkvBlockRef> pk;
        for (int64_t g = 0; g < n; g += gop) { const int64_t e = std::min(n, g + gop); auto put = [&](int64_t i, bool k) { pk.push_back({1, (int64_t)((i * 1000 + (int64_t)fps / 2) / (int64_t)fps) + 40, k, 0, 1}); };
            put(g, true); for (int64_t i = g + 1; i < e; i += bf + 1) { const int64_t p = std::min(e - 1, i + bf); put(p, false); for (int64_t b = i; b < p; b++) put(b, false); } }
        std::vector<const MkvBlockRef*> v; for (auto& x : pk) v.push_back(&x);
        AutoAnalysis A; AnaFeed f = anaPlan(v, 0, v.size(), INT64_MIN, INT64_MAX, fps, A.keys); std::vector<double> mouse((size_t)n, 0.); for (int64_t i = 50; i < n; i += 377) mouse[(size_t)i] = 100 + i % 91;
        A.plan(n, fps, 1920, 1080, bf ? &mouse : nullptr); auto take = f.take(A); if (take.empty()) take.assign(v.size(), 1);
        std::vector<char> fed((size_t)n, 0); size_t cnt = 0; bool ok = f.idx.size() == v.size(); int64_t lastKey = -1; bool whole = true;
        for (size_t i = 0; i < v.size(); i++) { if (f.key[i]) { lastKey = (int64_t)i; whole = true; } if (take[i]) { ok = ok && lastKey >= 0 && whole; fed[(size_t)f.idx[i]] = 1; cnt++; } else whole = false; }
        int win = 0; for (int64_t i = 0; i < n; i++) if (A.wants(i)) { win++; ok = ok && fed[(size_t)i]; }
        ok = ok && (win >= 4 * 24 || n < 400 || win * 2 >= n / 8);
        if (!ok || bf == 2 && fps >= 240) printf("%4.0f fps %5.0f s: %3d sampled, %6zu of %7zu frames decoded (%.1f%%) %s\n", fps, secs, win, cnt, v.size(), 100. * cnt / v.size(), ok ? "ok" : "FAIL");
        fail += !ok;
    }
    printf(fail ? "FAILED\n" : "all ok\n"); return fail;
}
