// A real clip through the blur engine on the CPU copy of the kernels, exactly as the app sets it up (Smart Blur, Auto config, a stop of the
// quality slider, frame times, the recorded mouse), for looking at what comes out without a GPU. The check for it: test/hud_check.cpp
//   ffmpeg -i clip.mp4 -frames:v 40 -pix_fmt nv12 -f rawvideo in.nv12 ; ffprobe -show_entries packet=pts_time ... | sort -g > in.pts (seconds)
//   g++ -O3 -march=native -std=c++17 -w -Isrc -Isrc/ffnvcodec test/clip_real.cpp -o clip_real -lpthread
//   clip_real in.nv12 in.pts 1920 1080 <header fps, 0 none> <out fps> out.nv12 [quality=2] [interp=] [dedup=1] [thr=] [cursor=file] [t0=s in the recording] [from=] [smart=1] [auto=1]
// The output's first line in <out>.txt per frame: its time (s, from the first frame)
#include "blend.h"
#include "interp_engine.h"
#include <map>
// dump=prefix: what the engine took for the HUD in every output frame, as a picture: grey the frame without its HUD, red whole pixels, orange those
// passing by, blue soft rims, magenta functions of the background, green (its strength: how see-through) a panel, yellow a panel taken as solid
struct Dump : CpuBackend { std::string to; int k = 0;
    bool ovlSharp(uint64_t aY, uint64_t aU, uint64_t F, uint64_t L, uint64_t H, uint64_t R, uint64_t f0, uint64_t f1, int p, int w, int h, int bw, int bh, int lin, int dbg) override {
        if (!to.empty()) { const uint8_t *l = (const uint8_t*)L, *m = (const uint8_t*)H, *r = (const uint8_t*)R; ic_hudreg q; q.R = r; q.F = (const uint8_t*)F; q.m0 = f0 ? ic_ovl_mask((const short*)f0, bw, bh) : 0; q.m1 = f1 ? ic_ovl_mask((const short*)f1, bw, bh) : 0; q.p = p; q.w = w; q.h = h; std::vector<uint8_t> z((size_t)w * h * 3);
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { uint8_t* o = &z[3 * ((size_t)y * w + x)]; const int v = l[y * p + x], hv = m[(size_t)y * w + x], c = r ? r[(y >> 2) * ic_ovl_b4w(w) + (x >> 2)] : 0; o[0] = o[1] = o[2] = (uint8_t)v;
                if (c) { const float* g = ic_hud_tab(&q, c == 255 ? ic_hud_lab(&q, x, y) : c); if (g[0] <= 0) { o[0] = o[1] = (uint8_t)(128 + v / 2); o[2] = 0; } else if (!(g[0] == 1 && g[1] == 0)) o[1] = (uint8_t)std::min(255.f, v + 60 + 80 * (1 - g[0])); }
                if (hv == 255) { o[0] = 255; o[1] = o[2] = (uint8_t)(v / 4); } else if (hv == 200) { o[0] = 255; o[1] = 128; o[2] = 0; } else if (hv >= 128 && hv < 194) { o[0] = o[1] = (uint8_t)(v / 3); o[2] = 255; } else if (hv == 64) { o[0] = o[2] = 255; o[1] = 0; } }
            FILE* f = fopen((to + std::to_string(k) + ".ppm").c_str(), "wb"); fprintf(f, "P6 %d %d 255\n", w, h); fwrite(z.data(), 1, z.size(), f); fclose(f); }
        k++; return CpuBackend::ovlSharp(aY, aU, F, L, H, R, f0, f1, p, w, h, bw, bh, lin, dbg); } };
int main(int c, char** v) {
    if (c < 8) return 2; std::map<std::string, std::string> o; for (int i = 8; i < c; i++) { const char* e = strchr(v[i], '='); if (e) o[std::string(v[i], (size_t)(e - v[i]))] = e + 1; }
    auto num = [&](const char* n, double d) { auto it = o.find(n); return it == o.end() ? d : atof(it->second.c_str()); };
    const int W = atoi(v[3]), H = atoi(v[4]); const double header = atof(v[5]), out = atof(v[6]); const size_t fb = (size_t)W * H * 3 / 2;
    std::vector<double> pts; { FILE* f = fopen(v[2], "r"); double x; while (f && fscanf(f, "%lf", &x) == 1) pts.push_back(x); if (f) fclose(f); }
    FILE* fi = fopen(v[1], "rb"); fseeko(fi, 0, SEEK_END); const int n = (int)std::min<int64_t>(ftello(fi) / (int64_t)fb, (int64_t)pts.size()); rewind(fi);
    std::vector<int64_t> ms; for (int i = 0; i < n; i++) ms.push_back(std::llround(pts[i] * 1000)); FrameTimes ft; ft.init(ms, header); if (o.count("fps")) { ft.fps = num("fps", 60); ft.vfr = num("vfr", 0) > 0; }
    const bool ac = num("auto", 1) > 0, sb = num("smart", 1) > 0; BlurSettings b; b.blur = true; b.amount = num("amount", 1); b.outFps = out; b.weighting = "equal"; b.retime = true; b.hudSharp = ac || sb; b.camModel = 1; b.interpolate = ac;
    { char t[32]; snprintf(t, sizeof t, "%.0f", num("interp", gaplessFps(ft.fps, out))); b.interpolatedFps = t; } if (num("dedup", 0) > 0) { b.deduplicate = true; b.dedupRange = (int)num("dedup", 3); b.dedupThreshold = num("thr", .3) / 255; }
    // ana=1: Auto config's own look at the clip decides, as in the app
    if (num("ana", 0) > 0) { AutoAnalysis A; std::vector<int64_t> at; int64_t l = -1; for (int i = 0; i < n; i++) { int64_t q = std::llround((double)(ms[i] - ms[0]) * ft.fps / 1000); if (q <= l) q = l + 1; l = q; at.push_back(q); } A.plan(l + 1, ft.fps, W, H, nullptr); std::vector<uint8_t> y(fb); for (int i = 0; i < n; i++) if (A.wants(at[i])) { fseeko(fi, (off_t)fb * i, SEEK_SET); if (fread(y.data(), 1, fb, fi) != fb) return 1; A.frame(at[i], y.data(), W); } rewind(fi); std::string rep; A.decide(out, b, rep); printf("%s\n", rep.c_str()); }
    BlendCfg cfg; cfg.autoConfig = ac; cfg.autoBlur = sb; cfg.dynamicBlur = false; cfg.noBlocks = sb ? 1 : 0; cfg.smartQuality = (int)num("quality", 2);
    InterpSettings s; double pre = 0; std::wstring er; const int bf = blurSetup(b, cfg, ft.fps, out, false, s, pre, er); if (!bf) { printf("setup failed\n"); return 1; }
    if (num("debug", 0) > 0) s.overlayDebug = true;
    Dump cpu; if (o.count("dump")) cpu.to = o["dump"]; InterpPipeline e; if (!e.init(&cpu, W, H, W, s, pre, nullptr, nullptr)) { printf("init: %s\n", e.err.c_str()); return 1; }
    std::vector<uint8_t> dst(fb); FILE* fo = fopen(v[7], "wb"); FILE* ft2 = fopen((std::string(v[7]) + ".txt").c_str(), "w"); const int from = (int)num("from", 0); int k = 0; double el = 0;
    e.post->outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)dst.data(); }; e.post->emit = [&](uint64_t, int64_t i) { if (k >= from) { fwrite(dst.data(), 1, fb, fo); fprintf(ft2, "%d %.6f\n", (int)i, (double)i / out); } k++; return true; };
    std::vector<int64_t> pos; int64_t last = -1; for (int i = 0; i < n; i++) { const double p = (double)(ms[i] - ms[0]) * ft.fps / 1000; int64_t q = std::llround(p); if (q <= last) q = last + 1; last = q; pos.push_back(q); }
    if (o.count("cursor")) { std::vector<uint8_t> bl; FILE* f = fopen(o["cursor"].c_str(), "rb"); fseek(f, 0, SEEK_END); bl.resize(ftell(f)); rewind(f); fread(bl.data(), 1, bl.size(), f); fclose(f);
        CursorData cd; if (!cd.parse(bl)) { printf("cursor data?\n"); return 1; } const int64_t f0 = std::llround((num("t0", 0) + pts[0]) * ft.fps); std::vector<int64_t> X((size_t)last + 1, 0), Y((size_t)last + 1, 0); size_t q = 0; int64_t x = 0, y = 0;
        for (int64_t i = 0; i <= last; i++) { while (q < cd.samples.size() && cd.samples[q].frame <= f0 + i) { x = cd.samples[q].rx; y = cd.samples[q].ry; q++; } X[i] = x; Y[i] = y; } if (cd.hasRaw) e.setMouse(X, Y); }
    // part=k,lead: only output frames from k on, as a part of the clip in Turbo makes them (turbo.h): the recorded frames from lead before its first shutter
    int first = 0; if (o.count("part")) { const double pk = atof(o["part"].c_str()); const size_t c = o["part"].find(','); const int lead = c == std::string::npos ? 60 : atoi(o["part"].c_str() + c + 1); const int64_t f0 = std::max<int64_t>(0, (int64_t)std::floor(std::max(0., pk - 12) * ft.fps / out - .5 * ft.fps / out) - 1 - lead); while (first + 1 < n && pos[(size_t)first] < f0) first++; e.post->startAt(std::max<int64_t>(0, (int64_t)pk - 12)); fseeko(fi, (off_t)first * (off_t)fb, SEEK_SET); }
    for (int i = first; i < n; i++) { if (ft.vfr) e.exactTau(pos[i], (double)(ms[i] - ms[0]) * ft.fps / 1000); uint64_t h = e.acquireFrame(); if (!h || fread((void*)(uintptr_t)h, 1, fb, fi) != fb) { printf("no frame\n"); return 1; }
        auto t0 = std::chrono::steady_clock::now(); if (!e.pushFrame(h, pos[i])) { printf("push: %s\n", e.err.c_str()); return 1; } el += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }
    auto t0 = std::chrono::steady_clock::now(); if (!e.finish()) { printf("finish: %s\n", e.err.c_str()); return 1; } el += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); fclose(fo); fclose(ft2);
    printf("%.2f fps%s > %g (%.0f, window %d) q%d: %d in, %d out, %.1f s, %.2f s/out, mouse pairs %lld cam %lld\n", ft.fps, ft.vfr ? " vfr" : "", out, s.interpFps, bf, s.quality, n, k, el, el / std::max(1, k), (long long)e.mousePairs(), (long long)e.camDrawn()); { double t = 0; for (double x : g_cpuProf.t) t += x; printf("the engine's own work on the CPU: %.2f ms per frame read\n", 1000 * (el - t) / std::max(1, n)); }
}
