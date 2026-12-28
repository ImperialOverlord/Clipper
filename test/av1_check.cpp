// What Clipper makes of a video file: its tracks and frames as the reader sees them, and its pictures as the decoder for AV1 without NVDEC gives them.
//   $CC -Isrc -municode test/av1_check.cpp -o av1_check.exe ... (as build.sh links the engine); CLIPPER_FFMPEG=C:\...\ffmpeg.exe
//   av1_check.exe list <file>            every track, then every block: track time size key hash
//   av1_check.exe pics <file>            time and hash of every picture (NV12)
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
    if (what == L"scan") {
        auto save = [&](FILE* f, const SmallFrame& s) { fwrite(s.y.data(), 1, s.y.size(), f); fwrite(s.uv.data(), 1, s.uv.size(), f); };
        { ClipScanner s; if (!s.open(v[2])) { printf("open: %ls\n", s.err.c_str()); return 1; } printf("%.2f fps, %.2f s\n", s.fps, s.dur); int n = 0;
          const bool good = s.scanFocused(10, 160, [] { return 0.; }, [&](std::vector<std::pair<int, SmallFrame>>&& p, int, int) { n += (int)p.size(); }); printf("strip: %d pictures%ls%ls\n", n, good ? L"" : L", ", s.err.c_str()); }
        ClipScanner s; s.open(v[2]); FILE* f = _wfopen(v[3], L"wb"); const double at[] = {.5, .5 + 1 / s.fps, .52, .9, .2, s.dur - .02, 0};   // forward, on from there, far, back, the last one, the first one
        for (double t : at) { SmallFrame o; LARGE_INTEGER a, b, q; QueryPerformanceFrequency(&q); QueryPerformanceCounter(&a); const bool g = s.sharpAt(t, 4096, o); QueryPerformanceCounter(&b); printf("at %.3f: %s %dx%d, %.0f ms %ls\n", t, g ? "ok" : "NOTHING", o.w, o.h, 1000. * (b.QuadPart - a.QuadPart) / q.QuadPart, s.err.c_str()); if (g) save(f, o); }
        std::atomic<bool> stop{false}; int shown = 0; s.playAt(.1, 4, 640, &stop, [&](long long, SmallFrame&) { shown++; }); printf("played %d\n", shown);
        FrameGrabber g; SmallFrame o; double d = 0, fps = 0; const bool got = g.grab(v[2], .33, 320, o, d, fps); printf("thumbnail: %s %dx%d, %.2f s, %.2f fps\n", got ? "ok" : "NOTHING", o.w, o.h, d, fps); fclose(f); return 0; }
    return 2; }
