#define main main_unused
#include "interp_groundtruth.cpp"
#undef main
// 240 fps recording of a screen that only refreshed at 60 Hz: each real image appears 4 times
static std::vector<std::vector<uint8_t>> runDup(bool dedup) {
    CpuBackend be; InterpEngine e; InterpSettings s; s.srcFps = 240; s.interpFps = 1920; s.outFps = 60; s.weights = blurW(1920, "gaussian_sym"); s.dedup = dedup;
    e.init(&be, W, H, W, s);
    std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2), f;
    e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); };
    e.emit = [&](uint64_t, int64_t) { outs.push_back(ob); return true; };
    for (int j = 0; j < 120; j++) { render((j / 4 * 4) / 240.0, f); uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, f.data(), f.size()); e.pushFrame(b, j); }
    e.finish(); printf("  (dedup=%d removed %lld duplicates)\n", dedup, (long long)e.dupDropped);
    return outs;
}
int main() {
    auto gt = runEngine(1920, 1920, 960, 1, blurW(1920, "gaussian_sym"));
    auto nd = runDup(false), dd = runDup(true);
    size_t n = std::min(gt.size(), std::min(nd.size(), dd.size())); double a = 0, b = 0;
    for (size_t k = 3; k + 3 < n; k++) { a += psnr(gt[k], nd[k]); b += psnr(gt[k], dd[k]); }
    printf("screen stuck at 60 Hz, recorded at 240: vs true motion blur -> without dedup %.2f dB, with dedup %.2f dB (outputs %zu/%zu)\n", a / (n - 6), b / (n - 6), nd.size(), gt.size());
}
