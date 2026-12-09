#include "/home/claude/clipper/src/blend.h"
#include <cstdlib>
// 1) Blend math vs. brute-force reference with exact real-valued box weights.
static int test(double src, int W, int H, int frames, int dropAt) {
    FrameBlender b; b.init(W < 640 ? 640 : W, H < 360 ? 360 : H, src, 60.0); W = b.w; H = b.h;
    size_t n = (size_t)W * H * 3 / 2;
    auto pix = [&](int i, size_t p) { return (uint8_t)((i * 37 + p * 13 + (i * i) % 251) & 255); };
    std::vector<std::vector<uint8_t>> outs;
    b.emit = [&](const uint8_t* f, int64_t k) { if ((int64_t)outs.size() != k) return false; outs.emplace_back(f, f + n); return true; };
    std::vector<uint8_t> fb[2] = {std::vector<uint8_t>(n), std::vector<uint8_t>(n)}; int sel = 0;
    for (int i = 0; i < frames; i++) { if (i == dropAt) continue; auto& fr = fb[sel]; sel ^= 1; for (size_t p = 0; p < n; p++) fr[p] = pix(i, p); b.add(fr.data(), i); }
    double r = src / 60.0; int maxErr = 0; size_t K = outs.size();
    for (size_t k = 0; k < K; k++) for (size_t p = 0; p < n; p++) {
        double s = 0, ws = 0;
        for (int i = (int)std::floor(k * r); i < (k + 1) * r; i++) {
            double ov = std::min<double>(i + 1, (k + 1) * r) - std::max<double>(i, k * r); if (ov <= 0) continue;
            int src_i = (i == dropAt) ? i - 1 : i;          // a dropped frame is held from the previous one
            s += ov * pix(src_i, p); ws += ov;
        }
        int ref = (int)std::lround(s / ws); maxErr = std::max(maxErr, std::abs(ref - outs[k][p]));
    }
    printf("  %5.0f fps -> 60: %d source frames -> %zu output frames (expected %d), max error vs exact average: %d/255%s\n",
           src, frames - (dropAt >= 0), K, (int)std::floor(frames / r + 1e-9), maxErr, dropAt >= 0 ? "  [with a dropped frame]" : "");
    return maxErr;
}
int main(int argc, char** argv) {
    if (argc == 1) {
        test(240, 64, 36, 480, -1); test(144, 64, 36, 288, -1); test(120, 64, 36, 240, -1); test(165, 64, 36, 330, -1);
        test(360, 64, 36, 720, -1); test(240, 64, 36, 480, 101);
        return 0;
    }
    // 2) reader + 3) writer: read a Clipper clip, list tracks, remux everything through MkvStreamWriter (audio copied)
    MkvReader rd; std::wstring w; for (char* c = argv[1]; *c; c++) w += (wchar_t)*c;
    if (!rd.open(w.c_str())) { printf("open failed\n"); return 1; }
    for (auto& t : rd.tracks) printf("  track %llu type %llu %s %llux%llu defdur %llu rate %.0f ch %llu priv %zu name '%s'\n",
        (unsigned long long)t.num, (unsigned long long)t.type, t.codec.c_str(), (unsigned long long)t.w, (unsigned long long)t.h,
        (unsigned long long)t.defDur, t.rate, (unsigned long long)t.ch, t.priv.size(), t.name.c_str());
    size_t nv = 0, nk = 0; for (auto& b : rd.blocks) if (b.track == 1) { nv++; nk += b.key; }
    printf("  blocks %zu (video %zu, keyframes %zu)\n", rd.blocks.size(), nv, nk);
    EB tracks;
    for (auto& t : rd.tracks) {
        EB te, sub; te.u(0xD7, t.num); te.u(0x73C5, 1000 + t.num); te.u(0x83, t.type); te.s(0x86, t.codec);
        if (!t.priv.empty()) te.bin(0x63A2, t.priv);
        if (t.type == 1) { te.u(0x23E383, t.defDur); sub.u(0xB0, t.w); sub.u(0xBA, t.h); te.el(0xE0, sub); }
        else { sub.f(0xB5, t.rate); sub.u(0x9F, t.ch); sub.u(0x6264, t.bits ? t.bits : 16); te.el(0xE1, sub); }
        tracks.el(0xAE, te);
    }
    FILE* o = fopen(argv[2], "wb"); MkvStreamWriter mw; mw.begin(o, tracks);
    std::vector<uint8_t> d; int64_t maxT = 0;
    for (auto& b : rd.blocks) { rd.read(b, d); mw.block(b.track, b.t, b.key, b.track == 1 && b.key, d.data(), d.size()); maxT = std::max(maxT, b.t); }
    mw.finish((double)maxT + 16.7); fclose(o);
    printf("  remuxed\n");
}
