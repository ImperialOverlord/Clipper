// Adaptive sampling: speed and accuracy vs rendering every sub-frame (step 0) and vs Blur on real 1920 fps frames.
#define main main_unused
#include "interp_groundtruth.cpp"
#undef main
#include <chrono>
int main() {
    auto w = blurW(1920, "equal"); int total = 960;
    g_step = 0; auto gt = runEngine(1920, 1920, total, 1, w);
    W = 640; H = 384; g_step = 0;                                  // bigger frame for timing
    auto t0 = std::chrono::steady_clock::now(); auto ex = runEngine(240, 1920, total, 8, w);
    double tex = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    g_step = 0; auto gt2 = runEngine(1920, 1920, total, 1, w);
    for (float st : {0.25f, 0.5f, 1.0f}) {
        g_step = st; auto t1 = std::chrono::steady_clock::now(); auto o = runEngine(240, 1920, total, 8, w);
        double tt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count();
        size_t n = std::min(o.size(), ex.size()); double pe = 0, pg = 0, pge = 0;
        for (size_t k = 2; k + 2 < n; k++) { pe += psnr(ex[k], o[k]); pg += psnr(gt2[k], o[k]); pge += psnr(gt2[k], ex[k]); }
        printf("step %.2f px: %.2fx faster (%.2fs vs %.2fs) | vs every-sub-frame %.1f dB | vs true 1920 fps: %.2f dB (every sub-frame %.2f dB)\n",
               st, tex / tt, tt, tex, pe / (n - 4), pg / (n - 4), pge / (n - 4));
    }
}
