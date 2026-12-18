#include "../src/interp_engine.h"
#include "../src/blend.h"
#include <cstdio>
#include <cmath>
#include <vector>
// --- synthetic scene at true high fps: textured background panning + a disc moving the other way (occlusion)
static int W = 320, H = 192;
static float g_step = 0.5f;                                   // adaptive sampling step (engine default)
static float noiseTex(float x, float y) {                     // smooth value noise, a few octaves
    auto h = [](int x, int y) { unsigned n = x * 374761393u + y * 668265263u; n = (n ^ (n >> 13)) * 1274126177u; return (n ^ (n >> 16)) / 4294967295.f; };
    float v = 0, a = 0.5f, f = 1.f / 16;
    for (int o = 0; o < 4; o++) {
        float fx = x * f, fy = y * f; int x0 = (int)floorf(fx), y0 = (int)floorf(fy); float tx = fx - x0, ty = fy - y0;
        tx = tx * tx * (3 - 2 * tx); ty = ty * ty * (3 - 2 * ty);
        float a0 = h(x0, y0) + (h(x0 + 1, y0) - h(x0, y0)) * tx, a1 = h(x0, y0 + 1) + (h(x0 + 1, y0 + 1) - h(x0, y0 + 1)) * tx;
        v += a * (a0 + (a1 - a0) * ty); a *= 0.5f; f *= 2;
    }
    return v;
}
static void render(double t, std::vector<uint8_t>& f) {        // t in seconds
    f.assign(W * H * 3 / 2, 128);
    double bx = 900 * t, by = 200 * t;                         // background pan (px/s)
    double dx = W - 60 - 1400 * t, dy = H / 2 + 30 * sin(t * 6);   // disc
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        float v = 30 + 200 * noiseTex((float)(x + bx), (float)(y + by));
        double rr = sqrt((x - dx) * (x - dx) + (y - dy) * (y - dy));
        if (rr < 22) v = 235 - 2 * (float)rr + 20 * noiseTex(x * 3 - dx * 3, y * 3);
        f[y * W + x] = (uint8_t)std::min(255.f, std::max(0.f, v));
    }
    for (int y = 0; y < H / 2; y++) for (int x = 0; x < W / 2; x++) {
        double cx = 2 * x + 1, cy = 2 * y + 1; double rr = sqrt((cx - dx) * (cx - dx) + (cy - dy) * (cy - dy));
        f[W * H + y * W + 2 * x] = rr < 22 ? 90 : (uint8_t)(110 + 30 * noiseTex((float)(cx + bx) * 0.5f, (float)(cy + by) * 0.5f));
        f[W * H + y * W + 2 * x + 1] = rr < 22 ? 200 : (uint8_t)(140 + 20 * noiseTex((float)(cy + by) * 0.5f, (float)(cx + bx) * 0.5f));
    }
}
static std::vector<std::vector<uint8_t>> runEngine(double srcFps, double interpFps, int total, int step, const std::vector<double>& wts, bool dedup = false) {
    CpuBackend be; InterpEngine e; InterpSettings s; s.srcFps = srcFps; s.interpFps = interpFps; s.outFps = 60; s.weights = wts; s.dedup = dedup; s.sampleStep = g_step;
    e.init(&be, W, H, W, s);
    std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2);
    e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); };
    e.emit = [&](uint64_t, int64_t) { outs.push_back(ob); return true; };
    std::vector<uint8_t> f;
    for (int i = 0, j = 0; i < total; i += step, j++) {
        render(i / 1920.0, f);
        uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, f.data(), f.size());
        if (!e.pushFrame(b, j)) { printf("err %s\n", e.err.c_str()); break; }
    }
    e.finish();
    return outs;
}
static double psnr(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    double se = 0; size_t n = (size_t)W * H; for (size_t i = 0; i < n; i++) { double d = (double)a[i] - b[i]; se += d * d; }
    return 10 * log10(255.0 * 255.0 / (se / n + 1e-9));
}
static std::vector<double> blurW(double fps, const char* t) {
    BlurSettings s; s.weighting = t; s.gStd = 2; s.gB0 = 0; s.gB1 = 2; int gap = (int)(fps / 60), bf = gap; if (bf % 2 == 0) bf++;
    std::vector<double> w; std::string e; blurWeights(s, bf, w, e); return w;
}
int main(int argc, char** argv) {
    const char* wt = argc > 1 ? argv[1] : "gaussian_sym";
    int total = 1920 / 2;                                      // 0.5 s
    auto gt = runEngine(1920, 1920, total, 1, blurW(1920, wt));            // Blur on true 1920 fps frames
    auto ours = runEngine(240, 1920, total, 8, blurW(1920, wt));           // 240 fps -> interpolate 1920 -> blur
    auto base = runEngine(240, 240, total, 8, blurW(240, wt));             // 240 fps, blend only (previous Clipper)
    size_t n = std::min(gt.size(), std::min(ours.size(), base.size()));
    double po = 0, pb = 0; for (size_t k = 2; k + 2 < n; k++) { po += psnr(gt[k], ours[k]); pb += psnr(gt[k], base[k]); }
    printf("weighting %-13s outputs gt %zu ours %zu base %zu | vs true-1920fps Blur: WITH interpolation %.2f dB, without %.2f dB\n",
           wt, gt.size(), ours.size(), base.size(), po / (n - 4), pb / (n - 4));
    // single interpolated frame accuracy (t = 0.5 between 240 fps frames) vs the real in-between frame
    {
        CpuBackend be; std::vector<double> one = {1.0};
        InterpSettings s; s.srcFps = 240; s.interpFps = 480; s.outFps = 480; s.weights = one;
        InterpEngine e; e.init(&be, W, H, W, s); std::vector<std::vector<uint8_t>> o; std::vector<uint8_t> ob(W * H * 3 / 2), f;
        e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); }; e.emit = [&](uint64_t, int64_t) { o.push_back(ob); return true; };
        for (int j = 0; j < 6; j++) { render(j / 240.0, f); uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, f.data(), f.size()); e.pushFrame(b, j); }
        e.finish();
        std::vector<uint8_t> truth; double p = 0, pn = 0; int c = 0;
        for (int k = 1; k + 1 < (int)o.size() && k < 9; k += 2) { render(k / 480.0, truth); std::vector<uint8_t> prev; render((k - 1) / 480.0, prev); p += psnr(o[k], truth); pn += psnr(prev, truth); c++; }
        printf("  in-between frame vs the real one: %.2f dB  (just repeating the previous frame: %.2f dB)\n", p / c, pn / c);
        if (argc > 2) { FILE* fo = fopen("mid.yuv", "wb"); fwrite(o[3].data(), 1, o[3].size(), fo); fclose(fo); render(3 / 480.0, truth); fo = fopen("truth.yuv", "wb"); fwrite(truth.data(), 1, truth.size(), fo); fclose(fo); }
    }
    if (argc > 2) {
        FILE* fo = fopen("gt.yuv", "wb"); fwrite(gt[5].data(), 1, gt[5].size(), fo); fclose(fo);
        fo = fopen("ours.yuv", "wb"); fwrite(ours[5].data(), 1, ours[5].size(), fo); fclose(fo);
        fo = fopen("base.yuv", "wb"); fwrite(base[5].data(), 1, base[5].size(), fo); fclose(fo);
    }
}
