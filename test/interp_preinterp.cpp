// Pre-interpolation (Blur's two-stage pipeline) vs a single stage, against Blur on real 1920 fps frames.
#define main main_unused
#include "interp_groundtruth.cpp"
#undef main
static std::vector<std::vector<uint8_t>> runPipe(double srcFps, double preFps, int total, int step, const std::vector<double>& wts) {
    CpuBackend be; InterpSettings s; s.srcFps = srcFps; s.interpFps = 1920; s.outFps = 60; s.weights = wts;
    InterpPipeline pl; if (!pl.init(&be, W, H, W, s, preFps)) { printf("init: %s\n", pl.err.c_str()); return {}; }
    std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2), f;
    pl.post->outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); };
    pl.post->emit = [&](uint64_t, int64_t) { outs.push_back(ob); return true; };
    for (int i = 0, j = 0; i < total; i += step, j++) {
        render(i / 1920.0, f); uint64_t b = pl.acquireFrame(); memcpy((void*)(uintptr_t)b, f.data(), f.size());
        if (!pl.pushFrame(b, j)) { printf("err %s\n", pl.err.c_str()); break; }
    }
    if (!pl.finish()) printf("finish err %s\n", pl.err.c_str());
    return outs;
}
int main() {
    auto w = blurW(1920, "equal"); int total = 960;
    auto gt = runEngine(1920, 1920, total, 1, w);
    for (double src : {240.0, 120.0}) {
        int step = (int)(1920 / src);
        auto one = runPipe(src, 0, total, step, w);
        printf("%3.0f fps source: single stage %.2f dB", src, [&] { double a = 0; size_t n = std::min(gt.size(), one.size()); for (size_t k = 2; k + 2 < n; k++) a += psnr(gt[k], one[k]); return a / (n - 4); }());
        for (double pre : {src * 1.5, src * 2, 360.0, 480.0}) {
            if (pre <= src) continue;
            auto two = runPipe(src, pre, total, step, w);
            double a = 0; size_t n = std::min(gt.size(), two.size()); for (size_t k = 2; k + 2 < n; k++) a += psnr(gt[k], two[k]);
            printf(" | pre %3.0f: %.2f dB (%zu out)", pre, a / (n - 4), two.size());
        }
        printf("\n");
    }
}
