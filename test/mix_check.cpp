// "Clip mix" (mkv_write with mixAudio): two loud tracks in one; and the mix an export makes, piece by piece (MixFeed). Build: g++ -O2 -std=c++17 -w -Isrc -Isrc/ffnvcodec test/mix_check.cpp -o mix_check -lpthread
#include "blend.h"
#include "audiodec.h"
#include "export.h"
static double tones(const std::vector<int16_t>& x, size_t a, int R) { double tot = 0, sig = 0; for (int i = 0; i < R; i++) tot += (double)x[(a + i) * 2] * x[(a + i) * 2];
    for (double w : {440., 1000.}) { double c = 0, s = 0; for (int i = 0; i < R; i++) { const double p = 2 * M_PI * w * i / R; c += x[(a + i) * 2] * cos(p); s += x[(a + i) * 2] * sin(p); } sig += 2 * (c * c + s * s) / R; } return 10 * log10(sig / std::max(1e-9, tot - sig)); }
int main() {
    int fail = 0;
    for (int loud = 1; loud >= 0; loud--) for (int fl = 0; fl < 2; fl++) {
        MkvJob j; j.w = 64; j.h = 36; j.fps = 60; j.hvcc = {1}; j.mixAudio = true; const int S = 4; std::vector<int> want(48000 * S * 2);
        for (int i = 0; i < 60 * S; i++) { auto v = std::make_shared<VPkt>(); v->idx = 300 + i; v->key = i % 60 == 0; v->d.assign(100, 1); j.video.push_back(v); }
        for (int k = 0; k < 2; k++) { MkvAudioTrack t; t.flac = fl; for (int b = 0; b < 20 * (S + 6); b++) { auto a = std::make_shared<APkt>(); a->start = b * 2400; a->d.resize(4800);
            for (int i = 0; i < 2400; i++) { const int64_t at = a->start + i; const int16_t q = (int16_t)std::lround((loud ? 1 : 0.5) * (k ? 23000 : 26000) * std::sin(2 * M_PI * (k ? 1000 : 440) * at / 48000.)); a->d[i * 2] = a->d[i * 2 + 1] = q; const int64_t o = at - 240000; if (o >= 0 && o < 48000 * S) { want[o * 2] += q; want[o * 2 + 1] += q; } } t.pk.push_back(a); } j.audio.push_back(t); }
        FILE* f = fopen("/tmp/mix_check.mkv", "wb"); if (!mkv_write(j, f)) { printf("write failed\n"); return 2; } fclose(f);
        MkvReader r; r.open(L"/tmp/mix_check.mkv"); AudioBlockDec d; std::vector<int16_t> all, p; std::vector<uint8_t> b; const MkvTrackInfo* t = nullptr; for (auto& q : r.tracks) if (q.type == 2) t = &q; d.init(*t); int ch = 2;
        for (auto& q : r.blocks) if (q.track == t->num) { r.read(q, b); d.decode(b, p, ch); all.insert(all.end(), p.begin(), p.end()); }
        bool len = all.size() == want.size(), same = len; for (size_t i = 0; same && i < all.size(); i++) same = all[i] == want[i];
        const double db = tones(all, 96000, 48000); const bool ok = len && (loud ? db > 45 : same); fail += !ok;
        printf("%s, %s: tones over distortion %.1f dB%s  %s\n", loud ? "two loud tracks" : "two that fit", fl ? "FLAC" : "PCM", db, same ? ", exact sum" : "", ok ? "ok" : "FAIL"); }
    // the mix an export makes, piece by piece (MixFeed): the same samples as the tracks' own, without a step where pieces or blocks meet
    for (int c = 0; c < 6; c++) {
        const int R2 = c == 3 ? 44100 : 48000, S = 21; const bool loud = c == 4, fold = c == 5; const double A = loud ? 0.8 : 0.3; MkvJob j; j.w = 64; j.h = 36; j.fps = 60; j.hvcc = {1}; const double from = c == 0 ? 0 : 1.237;
        for (int i = 0; i < 60 * (S + 3); i++) { auto v = std::make_shared<VPkt>(); v->idx = i; v->key = i % 60 == 0; v->d.assign(100, 1); j.video.push_back(v); }
        const int blk[2] = {c == 1 ? 1152 : 4096, c == 2 ? 441 : 1000}; auto tone = [&](int k, double t) { return A * std::sin(2 * M_PI * (k ? 1000 : 440) * t); };
        for (int k = 0; k < 2; k++) { MkvAudioTrack t; t.rate = k ? R2 : 48000; t.flac = k == 0 || c == 2; for (int64_t s = 0; s < (int64_t)(S + 3) * t.rate; s += blk[k]) { auto a = std::make_shared<APkt>(); a->start = s; a->d.resize((size_t)blk[k] * 2);
            for (int i = 0; i < blk[k]; i++) { const int16_t q = (int16_t)std::lround(32767 * tone(k, (double)(s + i) / t.rate)); a->d[i * 2] = q; a->d[i * 2 + 1] = fold && k ? 0 : q; } t.pk.push_back(a); } j.audio.push_back(t); }
        FILE* f = fopen("/tmp/mix_check.mkv", "wb"); if (!mkv_write(j, f)) { printf("write failed\n"); return 2; } fclose(f);
        MkvReader r; r.open(L"/tmp/mix_check.mkv"); MixFeed m; m.begin(r, (int64_t)std::llround(from * 1000), (int64_t)std::llround(from * 1000) + S * 1000); for (auto& t : r.tracks) if (t.type == 2) m.add(t, fold && t.num == 3, 1.f); m.start(48000);
        std::vector<float> all, x; int pieces = 0; do { m.next(x); all.insert(all.end(), x.begin(), x.end()); pieces++; } while (!x.empty());
        // (each track stands where its first block's time put it - to the millisecond - and there from start to end)
        double worst = 0, over = 0; int at = -1; const size_t N = all.size() / 2; for (float v : all) over = std::max(over, (double)std::fabs(v));
        auto miss = [&](size_t a, size_t n, double o0, double o1) { double w = 0; for (size_t i = a; i < a + n && i < N; i++) { const double t = from + (double)i / 48000; w = std::max(w, std::fabs(all[i * 2] - tone(0, t + o0 / 48000) - tone(1, t + o1 / 48000))); } return w; };
        double b0 = 0, b1 = 0, bw = 9; for (double o0 = -26; o0 <= 26; o0 += 1) for (double o1 = -26; o1 <= 26; o1 += c == 3 ? .25 : 1) { const double w = miss(4800, 400, o0, o1); if (w < bw) { bw = w; b0 = o0; b1 = o1; } }
        if (!loud) for (size_t a = 480; a + 960 < N; a += 480) { const double w = miss(a, 480, b0, b1); if (w > worst) { worst = w; at = (int)(a / 48); } }
        const bool ok = N == (size_t)S * 48000 && (loud ? over <= 0.981 && over > 0.9 : worst < (c == 3 ? 0.02 : fold ? 0.05 : 0.0002)); fail += !ok;
        printf("an export's mix, %s: %zu frames in %d pieces, %s %.5f%s  %s\n", c == 3 ? "44.1 kHz too" : loud ? "too loud" : fold ? "one made mono" : c == 2 ? "small blocks" : c == 1 ? "from 1.237 s" : "from the start", N, pieces - 1, loud ? "loudest" : "furthest off", loud ? over : worst, loud ? "" : (" at " + std::to_string(at) + " ms").c_str(), ok ? "ok" : "FAIL"); }
    remove("/tmp/mix_check.mkv"); printf(fail ? "FAILED\n" : "all ok\n"); return fail;
}
