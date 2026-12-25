// Low frame rates and things moving on their own: is it a streak, or frames laid over each other? 640x360 at 15 / 24 / 30 / 60 fps, against
// the true blur (128 instants per output frame): a square, a rotating bar, a small projectile, a silhouette crossing a textured wall while
// the camera pans, a still HUD. Per scene: PSNR where the thing passes, ghost (0: none of the two-copies picture in the error, 1: it is
// the two frames laid over each other), PSNR of the HUD and of the background away from the thing. The last column group: plain blending.
//   g++ -O3 -march=native -std=c++17 -w -Isrc -Isrc/ffnvcodec test/lowfps_objects.cpp -o lowfps_objects -lpthread
#include "interp_engine.h"
#include "blend.h"
static const int W = 640, H = 360;
static float hs(int x, int y) { unsigned n = (unsigned)x * 374761393u + (unsigned)y * 668265263u; n = (n ^ (n >> 13)) * 1274126177u; return ((n ^ (n >> 16)) & 0xffffff) / 16777215.f; }
static float noise(double x, double y) { const int x0 = (int)floor(x), y0 = (int)floor(y); float fx = (float)(x - x0), fy = (float)(y - y0); fx = fx * fx * (3 - 2 * fx); fy = fy * fy * (3 - 2 * fy);
    return (hs(x0, y0) * (1 - fx) + hs(x0 + 1, y0) * fx) * (1 - fy) + (hs(x0, y0 + 1) * (1 - fx) + hs(x0 + 1, y0 + 1) * fx) * fy; }
static float wall(double x, double y) { return 40 + 90 * (0.55f * noise(x / 23, y / 23) + 0.3f * noise(x / 9 + 50, y / 9) + 0.15f * noise(x / 4, y / 4 + 90)); }
static float cam; static double T0; // px/s; when the flight starts (frame 3)
static bool hudAt(int x, int y) { return x >= 16 && x < 130 && y >= 316 && y < 344; }
static float thing(int sc, double t, double x, double y, float* a) {   // its colour, how much it covers
    auto box = [&](double cx, double cy, double hw, double hh) { const double d = std::max(fabs(x - cx) - hw, fabs(y - cy) - hh); return (float)std::min(1., std::max(0., 0.5 - d)); };
    *a = 0;
    if (sc == 0) { const double cx = 90 + 900 * (t - T0); *a = box(cx, 150, 24, 24); return 205 + 30 * hs((int)((x - cx + 100) / 5), (int)(y / 5)); }
    if (sc == 1) { const double an = t * 7, u = (x - 320) * cos(an) + (y - 165) * sin(an), v = -(x - 320) * sin(an) + (y - 165) * cos(an); const double d = std::max(fabs(u) - 90, fabs(v) - 9); *a = (float)std::min(1., std::max(0., 0.5 - d)); return 215 + 20 * hs((int)((u + 200) / 8), 3); }
    if (sc == 2) { const double c = t - T0; const double cx = 60 + 1500 * c * 0.7, cy = 230 - 420 * c + 900 * c * c; *a = box(cx, cy, 5, 3); return 240; }
    { const double cx = 520 - 420 * fmod(t, 1.1), cy = 190 + 6 * sin(t * 20); float b = box(cx, cy, 15, 34), h = (float)std::min(1., std::max(0., 0.5 + 11 - hypot(x - cx, y - cy + 46))); *a = std::max(b, h); return 185 + 45 * hs((int)((x - cx + 60) / 6), (int)((y - cy + 100) / 6)); }
}
static void render(int sc, double t, std::vector<float>& o) {
    o.resize(W * H);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        if (hudAt(x, y)) { o[y * W + x] = hs((x - 16) / 3 + 900, (y - 316) / 3) > .5f ? 225 : 30; continue; }
        float a, c = thing(sc, t, x, y, &a), b = wall(x + cam * t + 1000, y + 500); o[y * W + x] = b + a * (c - b); }
}
int main(int argc, char** argv) {
    const char* nm[4] = {"square", "rotating bar", "projectile", "silhouette"}; double tot = 0, totG = 0; int cnt = 0;
    for (int fpsI = getenv("FI")?atoi(getenv("FI")):0; fpsI < (getenv("FI")?atoi(getenv("FI"))+1:4); fpsI++) { const double fps[4] = {15, 24, 30, 60}, src = fps[fpsI];
      for (int sc = getenv("SC")?atoi(getenv("SC")):0; sc < (getenv("SC")?atoi(getenv("SC"))+1:4); sc++) {
        T0 = 3 / src; cam = sc == 3 ? 300 : sc == 0 ? 0 : 60; const double out = src;
        CpuBackend cpu; InterpPipeline e; InterpSettings s; s.srcFps = src; s.outFps = out; s.interpFps = src * std::ceil(1920 / src); BlurSettings b; b.blur = true; b.amount = 1; b.outFps = (int)out; b.weighting = "equal"; std::string er;
        int bf = (int)(s.interpFps / out + .5); if (bf % 2 == 0) bf++; blurWeights(b, bf, s.weights, er); s.continuous = s.hudSharp = s.hq = s.sharp = s.accurate = true; s.sampleStep = .5f;
        s.dynamic = getenv("DYN") != nullptr;   // (the true blur here has the whole shutter)
        s.dynFloor = 0.3; s.weightsFor = [b](int k, std::vector<double>& w) { std::string z; if (!blurWeights(b, k, w, z) || w.empty()) w.assign((size_t)k, 1.0 / k); };
        if (!e.init(&cpu, W, H, W, s, 0, nullptr, nullptr)) return 1;
        const int n = 12; std::vector<std::vector<uint8_t>> in(n), got; std::vector<float> f; std::vector<uint8_t> dst(W * H * 3 / 2);
        for (int j = 0; j < n; j++) { render(sc, j / src, f); in[j].assign(W * H * 3 / 2, 128); for (int i = 0; i < W * H; i++) in[j][i] = (uint8_t)std::min(235.f, std::max(16.f, f[i] + 1.5f * (hs(i, j) - .5f) + .5f)); }
        e.post->outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)dst.data(); }; e.post->emit = [&](uint64_t, int64_t) { got.push_back(dst); return true; };
        for (int j = 0; j < n; j++) { uint64_t h = e.acquireFrame(); memcpy((void*)(uintptr_t)h, in[j].data(), in[j].size()); if (!e.pushFrame(h, j)) return 1; } if (!e.finish()) return 1;
        double so = 0, sh = 0, sb = 0, sn = 0, gg = 0, ge = 0, gn = 0, ne = 0; long long co = 0, ch = 0, cb = 0; std::vector<float> acc(W * H), th(W * H);
        for (int k = 4; k < n - 3 && k < (int)got.size(); k++) {
            std::fill(acc.begin(), acc.end(), 0.f); std::fill(th.begin(), th.end(), 0.f); const int Q = 128; std::vector<float> bg(W * H, 0.f);
            for (int q = 0; q < Q; q++) { const double t = (k + (q + .5) / Q - .5) / src; render(sc, t, f); for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { const int i = y * W + x; acc[i] += f[i] / Q; float a; thing(sc, t, x, y, &a); th[i] = std::max(th[i], a); bg[i] += wall(x + cam * t + 1000, y + 500) / Q; } }
            for (int y = 8; y < H - 8; y++) for (int x = 40; x < W - 40; x++) { const int i = y * W + x; const double d = got[k][i] - acc[i];
                // plain blending of the frames a shutter this long takes in: half the one before, the frame, half the next
                const double nv = .25 * in[k - 1][i] + .5 * in[k][i] + .25 * in[k + 1][i];
                if (hudAt(x, y)) { sh += d * d; ch++; } else if (th[i] > 0 && !hudAt(x, y)) { so += d * d; sn += (nv - acc[i]) * (nv - acc[i]); co++; const double g = nv - acc[i]; gg += g * g; ge += g * d; }
                else if (th[i] == 0) { sb += d * d; cb++; } }
            if (getenv("DUMP") && k == 5) { FILE* o = fopen((std::string(getenv("DUMP")) + "/" + std::to_string((int)src) + "_" + std::to_string(sc) + ".y").c_str(), "wb"); fwrite(got[k].data(), 1, W * H, o); std::vector<uint8_t> z(W * H); for (int i = 0; i < W * H; i++) z[i] = (uint8_t)(acc[i] + .5f); fwrite(z.data(), 1, W * H, o); for (int i = 0; i < W * H; i++) z[i] = (uint8_t)(.25 * in[k - 1][i] + .5 * in[k][i] + .25 * in[k + 1][i] + .5); fwrite(z.data(), 1, W * H, o); fclose(o); }
        }
        auto db = [](double s, long long c) { return 10 * log10(65025. * c / std::max(1e-9, s)); }; const double G = std::max(0., ge / std::max(1e-9, gg)); tot += db(so, co); totG += G; cnt++;
        printf("%2.0f fps %-13s thing %5.1f dB  ghost %.2f  hud %5.1f dB  background %5.1f dB | plain blending %5.1f dB, ghost 1\n", src, nm[sc], db(so, co), G, db(sh, ch), db(sb, cb), db(sn, co)); fflush(stdout);
      } }
    printf("mean: thing %.2f dB, ghost %.3f\n", tot / cnt, totG / cnt);
}
