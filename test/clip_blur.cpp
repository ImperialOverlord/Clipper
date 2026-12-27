// A real clip through the blur engine on the CPU copy of the kernels, with Smart Blur + Auto config's settings: fingerprint, time per
// stage, which path the pixels took, and the frames themselves. For comparing two builds on real footage without a GPU.
//   ffmpeg -ss 5.4 -i clip.mkv -frames:v 8 -pix_fmt nv12 -f rawvideo in.nv12
//   g++ -O3 -march=native -std=c++17 -w -Isrc -Isrc/ffnvcodec test/clip_blur.cpp -o clip_blur -lpthread
//   LEANSTAT=1 clip_blur in.nv12 1920 1080 60 out.nv12 [reference.nv12]
#include "interp_engine.h"
#include "blend.h"
#include <map>
struct TimedCpu : CpuBackend {
    std::map<std::string, double> t; struct T { double& d; std::chrono::steady_clock::time_point s = std::chrono::steady_clock::now(); T(double& x) : d(x) {} ~T() { d += std::chrono::duration<double>(std::chrono::steady_clock::now() - s).count(); } };
    bool me(uint64_t A, uint64_t B, int p, int w, int h, uint64_t q, int a, int b, uint64_t o, int bw, int bh, int R, int l, uint64_t tf, int c, int d, int ls, float ts, int st, uint64_t ov) override { T x(t["me" + std::to_string(ls)]); return CpuBackend::me(A, B, p, w, h, q, a, b, o, bw, bh, R, l, tf, c, d, ls, ts, st, ov); }
    bool wideClean(uint64_t in, uint64_t out, int bw, int bh, uint64_t tf, int tbw, int tbh, int ls, float ts, int R, uint64_t A, uint64_t B, int p, int w, int h) override { T x(t["wideClean"]); return CpuBackend::wideClean(in, out, bw, bh, tf, tbw, tbh, ls, ts, R, A, B, p, w, h); }
    bool median(uint64_t a, uint64_t b, int c, int d) override { T x(t["median"]); return CpuBackend::median(a, b, c, d); }
    bool refine(uint64_t A, uint64_t B, int p, int w, int h, uint64_t f, uint64_t q, uint64_t tl, int sg, int bw, int bh, uint64_t o, int col) override { T x(t["refine"]); return CpuBackend::refine(A, B, p, w, h, f, q, tl, sg, bw, bh, o, col); }
    bool edgeFix(uint64_t A, uint64_t B, int p, int w, int h, uint64_t in, uint64_t out, int bw, int bh, int m, const int* vp, uint64_t o) override { T x(t["edgeFix " + std::to_string(m)]); return CpuBackend::edgeFix(A, B, p, w, h, in, out, bw, bh, m, vp, o); }
    bool overlay(uint64_t A, uint64_t B, int p, int w, int h, uint64_t f, int bw, int bh, uint64_t C) override { T x(t["overlay"]); return CpuBackend::overlay(A, B, p, w, h, f, bw, bh, C); }
    bool hudVec(uint64_t S, uint64_t O, uint64_t f, uint64_t V, int sg, int p, int w, int h, int bw, int bh, uint64_t o) override { T x(t["hudVec"]); return CpuBackend::hudVec(S, O, f, V, sg, p, w, h, bw, bh, o); }
    bool hudPlate(uint64_t S, uint64_t D, uint64_t V, uint64_t O0, uint64_t O1, uint64_t V0, uint64_t V1, uint64_t R, int how, int p, int w, int h, int bw, int bh) override { T x(t["hudPlate"]); return CpuBackend::hudPlate(S, D, V, O0, O1, V0, V1, R, how, p, w, h, bw, bh); }
    bool hudBack(uint64_t A, uint64_t B, uint64_t q, uint64_t n, int p, int w, int h, int bw, int bh) override { T x(t["hudBack"]); return CpuBackend::hudBack(A, B, q, n, p, w, h, bw, bh); }
    bool hudCells(uint64_t F, uint64_t f, int p, int w, int h, int bw, int bh, uint64_t o) override { T x(t["hudCells"]); return CpuBackend::hudCells(F, f, p, w, h, bw, bh, o); }
    bool camFix(uint64_t F, uint64_t A, uint64_t B, int p, int w, int h, int bw, int bh, const float* H, uint64_t O, int s) override { T x(t["camFix"]); return CpuBackend::camFix(F, A, B, p, w, h, bw, bh, H, O, s); }
    bool conf(uint64_t A, uint64_t B, int p, int w, int h, uint64_t F, int bw, int bh, uint64_t o) override { T x(t["conf"]); return CpuBackend::conf(A, B, p, w, h, F, bw, bh, o); }
    bool smooth(uint64_t F, uint64_t C, int bw, int bh, uint64_t o) override { T x(t["smooth"]); return CpuBackend::smooth(F, C, bw, bh, o); }
    bool occFill(uint64_t F, uint64_t G, uint64_t a, uint64_t b, int bw, int bh, float s) override { T x(t["occFill"]); return CpuBackend::occFill(F, G, a, b, bw, bh, s); }
    bool tiles(uint64_t a, uint64_t b, int c, int d) override { T x(t["tiles"]); return CpuBackend::tiles(a, b, c, d); }
    bool box(uint64_t s, uint64_t p, uint64_t d, int a, int w, int h, int b, int v) override { T x(t["box"]); return CpuBackend::box(s, p, d, a, w, h, b, v); }
    bool ovlSharp(uint64_t a, uint64_t b, uint64_t F, uint64_t L, uint64_t H, uint64_t R, uint64_t f, uint64_t g, int p, int w, int h, int bw, int bh, int l, int d) override { T x(t["ovlSharp"]); return CpuBackend::ovlSharp(a, b, F, L, H, R, f, g, p, w, h, bw, bh, l, d); }
    bool finalq(uint64_t a, uint64_t b, uint64_t o, int p, int w, int h, int f, float x1, float x2, float x3) override { T x(t["final"]); return CpuBackend::finalq(a, b, o, p, w, h, f, x1, x2, x3); }
    bool synth(uint64_t A, uint64_t B, int p, int w, int h, uint64_t fab, uint64_t fba, int bw, int bh, int cut, const ic_sublist& sl, uint64_t accY, uint64_t accUV, int hc, const ic_curpair& cp, uint64_t sa, uint64_t sb, uint64_t bg) override { T x(t["synth"]); return CpuBackend::synth(A, B, p, w, h, fab, fba, bw, bh, cut, sl, accY, accUV, hc, cp, sa, sb, bg); }
};
int main(int c, char** v) {
    if (c < 6) return 2; const int W = atoi(v[2]), H = atoi(v[3]); const double fps = atof(v[4]), out = getenv("OUT") ? atof(getenv("OUT")) : 60; const size_t fb = (size_t)W * H * 3 / 2;
    std::vector<uint8_t> all; { FILE* f = fopen(v[1], "rb"); fseek(f, 0, SEEK_END); all.resize(ftell(f)); rewind(f); fread(all.data(), 1, all.size(), f); fclose(f); } const int n = (int)(all.size() / fb);
    TimedCpu cpu; InterpPipeline e; InterpSettings s; s.srcFps = fps; s.outFps = out; s.interpFps = getenv("INTERP") ? atof(getenv("INTERP")) : fps * std::ceil(1920 / fps); BlurSettings b; b.blur = true; b.amount = 1; b.outFps = (int)out; b.weighting = "equal"; std::string e8;
    int bf = (int)(s.interpFps / out); if (bf % 2 == 0) bf++; blurWeights(b, bf, s.weights, e8); s.continuous = s.hudSharp = s.hq = s.sharp = s.accurate = true; s.dither = getenv("DITHER") != nullptr; s.sampleStep = 0.5f;
    if (getenv("SMART0")) { s.hq = s.sharp = s.accurate = false; s.sampleStep = 1; }
    s.dynamic = true; s.dynFloor = 0.3; s.weightsFor = [b](int k, std::vector<double>& w) { std::string z; if (!blurWeights(b, k, w, z) || w.empty()) w.assign((size_t)k, 1.0 / k); };
    if (!e.init(&cpu, W, H, W, s, 0, nullptr, nullptr)) return 1;
    std::vector<uint8_t> dst(fb); FILE* o = strcmp(v[5], "-") ? fopen(v[5], "wb") : nullptr; FILE* rf = c > 6 ? fopen(v[6], "rb") : nullptr; uint64_t h = 1469598103934665603ull; int k = 0; std::vector<uint8_t> r(fb);
    e.post->outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)dst.data(); };
    e.post->emit = [&](uint64_t, int64_t) { for (uint8_t x : dst) { h ^= x; h *= 1099511628211ull; } if (o) fwrite(dst.data(), 1, fb, o);
        if (rf && fread(r.data(), 1, fb, rf) == fb) { double se = 0; int mx = 0; for (size_t i = 0; i < fb; i++) { const int d = abs((int)dst[i] - r[i]); se += d * d; mx = std::max(mx, d); } printf("frame %d: %.2f dB, most %d\n", k, se ? 10 * log10(65025. * fb / se) : 99., mx); }
        k++; return true; };
    auto t0 = std::chrono::steady_clock::now();
    for (int j = 0; j < n; j++) { uint64_t q = e.acquireFrame(); memcpy((void*)(uintptr_t)q, &all[j * fb], fb); if (!e.pushFrame(q, j)) { printf("push: %s\n", e.err.c_str()); return 1; } }
    if (!e.finish()) return 1; if (o) fclose(o);
    printf("%d -> %d frames, %.2f s, %016llx\n", n, k, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), (unsigned long long)h);
    std::vector<std::pair<double, std::string>> q; for (auto& x : cpu.t) q.push_back({x.second, x.first}); std::sort(q.rbegin(), q.rend()); for (auto& x : q) if (x.first > 0.02) printf("%s %.2f  ", x.second.c_str(), x.first); printf("\n");
}
