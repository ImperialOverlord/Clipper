// What Clipper makes of a video file: its tracks and frames as the reader sees them, and its pictures as the decoder for AV1 without NVDEC gives them.
//   $CC -Isrc -municode test/av1_check.cpp -o av1_check.exe ... (as build.sh links the engine); CLIPPER_FFMPEG=C:\...\ffmpeg.exe
//   av1_check.exe list <file>            every track, then every block: track time size key hash
//   av1_check.exe pics <file>            time and hash of every picture (NV12)
//   av1_check.exe drag <file>            a playhead dragged at random: every picture it rests on is the right one, those on the way too
//   av1_check.exe scan <file> <out.nv12> the editor's ways in: the whole clip, single pictures here and there, a library thumbnail
#include <windows.h>
#include <shlobj.h>
#include "blend.h"
#include "export.h"
static uint64_t fnv(const uint8_t* p, size_t n, uint64_t h = 1469598103934665603ull) { for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull; return h; }
int wmain(int c, wchar_t** v) {
    setvbuf(stdout, nullptr, _IONBF, 0); if (c < 3) return 2; const std::wstring what = v[1]; MkvReader rd; const bool ok = rd.open(v[2]);
    if (what == L"list") {
        for (auto& t : rd.tracks) printf("track %d type %d %s %dx%d rate %.0f ch %d bits %d priv %d dur %lld\n", (int)t.num, (int)t.type, t.codec.c_str(), (int)t.w, (int)t.h, t.rate, (int)t.ch, (int)t.bits, (int)t.priv.size(), (long long)t.defDur);
        for (auto& t : rd.skippedTracks) printf("skipped %s\n", t.codec.c_str());
        std::vector<uint8_t> b; for (auto& k : rd.blocks) { rd.read(k, b); printf("%d %lld %u %d %016llx\n", (int)k.track, (long long)k.t, k.size, k.key, (unsigned long long)fnv(b.data(), b.size())); }
        return ok ? 0 : 1; }
    if (what == L"pics") {
        const MkvTrackInfo* t = nullptr; for (auto& q : rd.tracks) if (q.type == 1) t = &q; if (!t) return 1;
        std::vector<const MkvBlockRef*> vids; for (auto& b : rd.blocks) if (b.track == t->num) vids.push_back(&b);
        gmf::MfVideoDecoder d; if (!d.init(vidCodec(*t), (int)t->w, (int)t->h, 60)) { printf("%ls\n", d.err.c_str()); return 1; }
        std::vector<uint8_t> ps; int ls = 4; blendParamSets(*t, ps, ls); std::wstring err;
        const bool good = mfDecodeRun(rd, d, vids, 0, vids.size(), ps, ls, [&](const uint8_t* y, const uint8_t* uv, int p, int64_t tm) { const int W = (int)t->w & ~1, H = (int)t->h & ~1; uint64_t h = 1469598103934665603ull;
            for (int r = 0; r < H; r++) h = fnv(y + (size_t)r * p, W, h); for (int r = 0; r < H / 2; r++) h = fnv(uv + (size_t)r * p, W, h); printf("%lld %016llx\n", (long long)tm, (unsigned long long)h); return true; }, nullptr, err);
        if (!good) printf("error: %ls\n", err.c_str()); return good ? 0 : 1; }
    if (what == L"drag") {
        ClipScanner a; if (!a.open(v[2])) return 1; const int n = (int)(a.dur * a.fps); std::vector<uint64_t> full(n); std::vector<SmallFrame> ref(n);
        { gmf::MfVideoDecoder d; if (!d.init(vidCodec(*a.vt), a.W, a.H, a.fps)) return 1; std::vector<uint8_t> ps; int ls = 4; blendParamSets(*a.vt, ps, ls); std::wstring err; int m = 0;
          mfDecodeRun(a.rd, d, a.vids, 0, a.vids.size(), ps, ls, [&](const uint8_t* y, const uint8_t* uv, int p, int64_t tm) { const int i = (int)std::lround((tm - a.t0) / 1000. * a.fps); if (i < 0 || i >= n) return true;
            SmallFrame& f = ref[i]; f.w = a.W & ~1; f.h = a.H & ~1; f.y.resize((size_t)f.w * f.h); f.uv.resize((size_t)f.w * f.h / 2); gmf::nv12Scale(y, uv, p, a.W, a.H, f.y.data(), f.uv.data(), f.w, f.w, f.h); full[i] = fnv(f.y.data(), f.y.size()); m++; return true; },
            nullptr, err); printf("%d of %d frames\n", m, n); if (m != n) return 1; }
        ClipScanner s; s.open(v[2]); srand(5); int at = 0, bad = 0, left = 0, early = 0, kept = 0, rest = 0, budget = 0; double worst = 0;
        auto near_ = [&](const SmallFrame& f, double t) {               // the picture is that moment's (the same, or its half)
            const SmallFrame& r = ref[std::clamp((int)std::lround(t * a.fps), 0, n - 1)]; const int k = r.w / f.w; double e = 0; for (int y = 0; y < f.h; y += 3) for (int x = 0; x < f.w; x += 3) e += std::abs((int)f.y[(size_t)y * f.w + x] - r.y[(size_t)y * k * r.w + x * k]);
            return e / (f.w * f.h / 9.); };
        s.moved = [&] { return budget >= 0 && --budget < 0; };
        for (int i = 0; i < 250; i++) {
            at = rand() % 12 ? std::clamp(at + rand() % 41 - 20, 0, n - 1) : rand() % n; const double t = at / a.fps;
            SmallFrame f; if (const double k = s.passedAt(t, f); k >= 0) { kept++; worst = std::max(worst, near_(f, k)); if (std::fabs(k - t) > .0501 + 1 / a.fps) bad++; }
            s.sharpProv = [&](SmallFrame&& p) { early++; worst = std::max(worst, near_(p, s.sharpProvAt)); };
            budget = rand() % 3 ? rand() % 40 : 1 << 30; SmallFrame o; const bool got = s.sharpAt(t, 1920, o);
            if (got) { rest++; if (fnv(o.y.data(), o.y.size()) != full[at]) { bad++; printf("wrong at %d\n", at); } } else if (s.left) left++; else { bad++; printf("nothing at %d: %ls\n", at, s.err.c_str()); }
            if (s.passed.size() > 80) bad++;
        }
        printf("%d frames: %d rested on, %d left on the way, %d keyframes first, %d kept ones (off by %.1f at most), %d wrong\n", n, rest, left, early, kept, worst, bad); return bad != 0; }
    if (what == L"scan") {
        auto save = [&](FILE* f, const SmallFrame& s) { fwrite(s.y.data(), 1, s.y.size(), f); fwrite(s.uv.data(), 1, s.uv.size(), f); };
        { ClipScanner s; if (!s.open(v[2])) { printf("open: %ls\n", s.err.c_str()); return 1; } printf("%.2f fps, %.2f s\n", s.fps, s.dur); int n = 0;
          const bool good = s.scanFocused(10, 160, [] { return 0.; }, [&](std::vector<std::pair<int, SmallFrame>>&& p, int, int) { n += (int)p.size(); }); printf("strip: %d pictures%ls%ls\n", n, good ? L"" : L", ", s.err.c_str()); }
        ClipScanner s; s.open(v[2]); FILE* f = _wfopen(v[3], L"wb"); const double at[] = {.5, .5 + 1 / s.fps, .52, .9, .2, s.dur - .02, 0};   // forward, on from there, far, back, the last one, the first one
        for (double t : at) { SmallFrame o; LARGE_INTEGER a, b, q; QueryPerformanceFrequency(&q); QueryPerformanceCounter(&a); const bool g = s.sharpAt(t, 4096, o); QueryPerformanceCounter(&b); printf("at %.3f: %s %dx%d, %.0f ms %ls\n", t, g ? "ok" : "NOTHING", o.w, o.h, 1000. * (b.QuadPart - a.QuadPart) / q.QuadPart, s.err.c_str()); if (g) save(f, o); }
        std::atomic<bool> stop{false}; int shown = 0; s.playAt(.1, 4, 640, &stop, [&](long long, SmallFrame&) { shown++; }); printf("played %d\n", shown);
        FrameGrabber g; SmallFrame o; double d = 0, fps = 0; const bool got = g.grab(v[2], .33, 320, o, d, fps); printf("thumbnail: %s %dx%d, %.2f s, %.2f fps\n", got ? "ok" : "NOTHING", o.w, o.h, d, fps); fclose(f); return 0; }
    return 2; }
