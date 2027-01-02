// The whole blur as the app runs it (src/blend.h, BlendRun: the clip's file in, NVDEC, the kernels, NVENC, the .mkv out) on Windows or Wine, with the
// stand-in driver (test/fake_nvidia.cpp) where there's no NVIDIA card.
//   $CC -Isrc -municode test/blur_e2e.cpp -o blur_e2e.exe -lole32 -lmfuuid ... (as build.sh links the engine)
//   blur_e2e.exe check ; blur_e2e.exe in.mp4 out.mkv [quality=2] [fps=60] [auto=1] [smart=1] [in=] [out=] [chain=360,60,24] [turbo=0] [cancel=frames] [live=1] [rec=.3: a recording runs from 30 to 60 %] [cfg=file]
#include <windows.h>
#include <shlobj.h>
#ifdef MF_STANDIN
#include "mf_standin.h"
#endif
#include "blend.h"
#include "export.h"
#include <map>
static std::atomic<bool> g_no{false};
int wmain(int c, wchar_t** v) {
    if (c == 2 && !wcscmp(v[1], L"check")) { CudaFunctions* cu = nullptr; if (cuda_load_functions(&cu, nullptr) < 0) return 1; cu->cuInit(0); CUcontext x; cu->cuCtxCreate(&x, 0, 0);   // the GPU's kernels against the CPU's, each way of drawing
        for (int k = 0; k < 16; k++) { CudaBackend t; if (!t.load(cu)) { printf("load: %s\n", t.err.c_str()); return 1; } t.split = !(k & 4); printf("plan %d hud %d split %d fast %d: %.1f dB\n", !(k & 1), !(k & 2), t.split, k >> 3, gpuCheck(cu, t, !(k & 1), !(k & 2), k >> 3)); } return 0; }
    std::map<std::string, std::string> o; for (int i = 3; i < c; i++) { std::string s; for (wchar_t* p = v[i]; *p; p++) s += (char)*p; const size_t e = s.find('='); if (e != s.npos) o[s.substr(0, e)] = s.substr(e + 1); }
    auto num = [&](const char* n, double d) { return o.count(n) ? atof(o[n].c_str()) : d; };
    if (num("export", 0) > 0) { std::wstring e; std::string i; const bool ok = exportForSize(v[1], v[2], num("in", 0), num("out", 0), {}, {}, {}, num("export", 0), &g_no, nullptr, e, i); printf("%s: %s%ls\n", ok ? "exported" : "FAILED", i.c_str(), e.c_str()); return !ok; }   // export=MB: the export to a size instead
    std::string text = "- blur v2.2\n[blur]\nblur: true\nblur amount: 1\nblur output fps: 60\nblur weighting: equal\n[interpolation]\ninterpolate: true\ninterpolated fps: 960\n"; if (o.count("cfg")) { text.clear(); if (FILE* f = fopen(o["cfg"].c_str(), "rb")) { char b[4096]; size_t n; while ((n = fread(b, 1, sizeof b, f)) > 0) text.append(b, n); fclose(f); } }
    BlendCfg cfg; cfg.blur = parseBlurConfig(text); if (o.count("fps")) cfg.blur.outFps = bl_fps(num("fps", 60)); cfg.autoConfig = num("auto", 1) > 0; cfg.autoBlur = num("smart", 1) > 0; cfg.dynamicBlur = false; cfg.smartQuality = (int)num("quality", 2); cfg.tIn = num("in", -1); cfg.tOut = num("out", -1);
#ifdef BLEND_HAS_CHAIN
    if (o.count("chain")) { std::string s = o["chain"]; bool first = true; for (size_t i = 0; i < s.size();) { size_t e = s.find(',', i); if (e == s.npos) e = s.size(); BlurSettings b = cfg.blur; b.outFps = bl_fps(atof(s.substr(i, e - i).c_str())); if (first) cfg.blur = b; else cfg.chain.push_back(b); first = false; i = e + 1; } }
    cfg.turbo = num("turbo", 0) > 0;
#endif
    std::atomic<bool> cancel{false}; BlendRun r; r.cancel = &cancel; const int stop = (int)num("cancel", 0); const double rec = num("rec", 2); int calls = 0; double last = -1; bool back = false; const auto t0 = std::chrono::steady_clock::now();
    struct Seen { int64_t k, made; double p; }; std::vector<Seen> seen; std::mutex sm; std::atomic<double> at{0}; std::atomic<int64_t> shownAt{0}; auto us = [&] { return (int64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count(); };   // live=1: the live view, as an app that takes 5 ms to take each picture sees it
    if (num("live", 0) > 0) { g_liveTap.intervalMs = 0; g_liveTap.wanted = [&] { return us() - shownAt > 5000; }; g_liveTap.publish = [&](const uint8_t*, int, int, int, int64_t k) { std::lock_guard<std::mutex> l(sm); shownAt = us(); seen.push_back({k, r.nOut, at}); }; }
    const bool ok = r.run(v[1], v[2], cfg, [&](double p, double sp) { calls++;   /* (sp < 0: still looking the clip over) */ if (sp >= 0) { if (p < last - 1e-6) back = true; last = p; at = p; } g_turboEase = p >= rec && p < rec + .3; if (stop && r.nOut >= stop) cancel = true; });
    printf("%s, %lld frames, %.1f s, progress %d calls to %.2f%s\n", ok ? "done" : "FAILED", (long long)r.nOut, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), calls, last, back ? " (went BACK)" : ""); if (!ok) printf("error: %ls\n", r.err.c_str()); else if (num("say", 1) > 0) printf("%s\n", r.info.c_str());
    if (num("live", 0) > 0) { std::lock_guard<std::mutex> l(sm); const double n = (double)std::max<int64_t>(1, r.nOut);   // the picture goes through the clip in order: how often back, how far its longest leap
        { int64_t was = -1, leap = 0, from = -1, leapAt = 0; int back = 0, cnt = 0; double late = 0; for (auto& q : seen) { if (from < 0) from = q.k; else { if (q.k < was) back++; if (q.k - was > leap) { leap = q.k - was; leapAt = was; } } was = q.k; cnt++; late = q.p; }
            if (cnt) printf("live: %d pictures, frame %lld to %lld of %lld, back %d times, longest leap %lld frames (at %.0f%% of the clip), the last at %.0f%% done\n", cnt, (long long)from, (long long)was, (long long)r.nOut, back, (long long)leap, leapAt / n * 100, late * 100); } }
    return ok ? 0 : 1; }
