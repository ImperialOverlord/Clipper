// export.h - exporting clips: lossless trims, muted tracks, Discord-size MP4 (H.264 + AAC), audio waveforms, library thumbnails.
// Nothing here runs unless an export, the clip editor or the clip library is used (no threads, no DLLs loaded otherwise).
#pragma once
#include "blend.h"
#include "audiodec.h"
#include "audioconv.h"
#include <map>
#include <functional>

// ------------------------------------------------------------------ size presets (Discord's upload limits)
struct SizePreset { const wchar_t* name; const wchar_t* tag; double mb; };
static const SizePreset kSizePresets[] = {
    {L"Original quality", L"", 0},
    {L"Discord (under 10 MB, free)", L"discord", 10},
    {L"Discord Nitro Basic (under 50 MB)", L"discord 50MB", 50},
    {L"Discord server boost (under 100 MB)", L"discord 100MB", 100},
    {L"Discord Nitro (under 500 MB)", L"discord nitro", 500},
    {L"Custom size", L"", 0},                                          // the size from the app's slider (presetMb / presetTag)
};
static const int kNumSizePresets = 6, kCustomPreset = 5;

// peak level (0..1) of a track over the whole clip, `perSec` values a second from t0 (ms) - for the editor's waveform; streams
// block by block (no whole-clip buffer)
static inline bool trackEnvelope(MkvReader& rd, const MkvTrackInfo& t, int64_t t0, int perSec, std::vector<float>& env, std::atomic<bool>* cancel) {
    env.clear(); AudioBlockDec d; if (!d.init(t)) return false;
    std::vector<uint8_t> buf; std::vector<int16_t> pcm; size_t nb = 0;
    for (auto& b : rd.blocks) {
        if (b.track != t.num) continue;
        if (cancel && (++nb & 63) == 0 && *cancel) return false;
        int nch = 0; if (!rd.read(b, buf) || !d.decode(buf, pcm, nch)) continue;
        int64_t frames = (int64_t)pcm.size() / nch; const double at = (double)(b.t - t0) / 1000.0 * d.rate, per = (double)d.rate / perSec;
        for (int64_t i = 0; i < frames; i++) {
            double x = (at + i) / per; if (x < 0) continue; size_t k = (size_t)x;
            if (k >= env.size()) { if (k > (size_t)perSec * 36000) break; env.resize(k + 1, 0.f); }
            int m = 0; for (int c = 0; c < nch; c++) m = std::max(m, std::abs((int)pcm[(size_t)(i * nch + c)]));
            float v = m / 32768.f; if (v > env[k]) env[k] = v;
        }
    }
    return true;
}
// ------------------------------------------------------------------ audio tracks -> PCM on one timeline (trim, mute, mix)
// A clip's sound as one stereo mix, two seconds at a time. Every track runs through from its start, so nothing but the piece in hand is held
// (an hour of three tracks at once took 6 GB), and blocks that follow each other join sample to sample, whatever their times - whole milliseconds -
// say (pieces decoded each on its own stood up to a millisecond apart: a click every two seconds). Louder than full scale: turned down round the
// peaks, not clipped; quieter: untouched.
struct MixFeed {
    struct Trk {
        AudioBlockDec d; std::vector<const MkvBlockRef*> b; size_t i = 0; int64_t at = 0, next = 0, end = 0; double fine = 0; bool have = false, fold = false, over = false; float gain = 1; MonoMixer mono; SincResampler rs;
        std::vector<float> got, out;                                   // got: decoded, from frame `at` on; out: brought to the mix's rate
    };
    MkvReader* rd = nullptr; std::vector<Trk> tr; int64_t t0 = 0, t1 = 0, done = 0, total = 0; size_t skip = 0; int rate = 48000, sec = 2; bool strict = false; AcLimiter lim; std::vector<uint8_t> buf; std::vector<int16_t> pcm; std::vector<float> mix;
    void begin(MkvReader& r, int64_t from, int64_t to) { rd = &r; t0 = from; t1 = to; tr.clear(); done = total = 0; }   // (ms; strict: a block that can't be read ends it)
    bool add(const MkvTrackInfo& t, bool fold, float gain) {
        Trk k; if (!k.d.init(t)) return false; k.fine = t.fineUs / 1000.0; k.fold = fold; k.gain = gain; for (auto& b : rd->blocks) if (b.track == t.num && b.t >= t0 - 2000 && b.t < t1) k.b.push_back(&b);
        std::stable_sort(k.b.begin(), k.b.end(), [](const MkvBlockRef* x, const MkvBlockRef* y) { return x->t < y->t; }); tr.push_back(std::move(k)); return true;
    }
    void start(int r) {                                                // from the beginning (again), at this rate
        rate = r; done = 0; total = std::max<int64_t>(0, std::llround((double)(t1 - t0) * rate / 1000.0)); lim = AcLimiter(); lim.init(rate, 0.98f); lim.from = 1.f; skip = lim.delay();
        for (auto& k : tr) { k.i = 0; k.at = k.next = 0; k.have = k.over = false; k.mono = MonoMixer(); k.got.clear(); k.out.clear(); k.end = std::llround((double)(t1 - t0) * k.d.rate / 1000.0); if (k.d.rate != rate) k.rs.init(k.d.rate, rate, 2); }
    }
    bool take(Trk& k, int64_t n) {                                     // the next n frames of a track at the front of got (nothing there: silence)
        const int64_t R = k.d.rate;
        while (k.i < k.b.size()) {
            const MkvBlockRef& q = *k.b[k.i]; int64_t a = std::llround(((double)(q.t - t0) - k.fine) * R / 1000.0); if (k.have && std::llabs(a - k.next) <= R / 500 + 2) a = k.next;   // contiguous
            if (a >= k.at + n) break;
            k.i++; int nch = 0; if (!rd->read(q, buf) || !k.d.decode(buf, pcm, nch) || nch < 1) { if (strict) return false; continue; }
            const int64_t fr = (int64_t)pcm.size() / nch, lo = std::max<int64_t>(0, k.at - a), hi = std::min(fr, k.end - a); k.have = true; k.next = a + fr; if (hi <= lo) continue;
            if ((int64_t)k.got.size() < (a + hi - k.at) * 2) k.got.resize((size_t)(a + hi - k.at) * 2, 0.f);
            for (int64_t i = lo; i < hi; i++) { float* o = &k.got[(size_t)(a + i - k.at) * 2]; o[0] = pcm[(size_t)(i * nch)] / 32768.f; o[1] = nch > 1 ? pcm[(size_t)(i * nch + 1)] / 32768.f : o[0]; }
        }
        if ((int64_t)k.got.size() < n * 2) k.got.resize((size_t)n * 2, 0.f);
        if (k.fold) k.mono.runF(k.got.data(), n, (int)R); return true;
    }
    static void drop(Trk& k, int64_t n) { k.got.erase(k.got.begin(), k.got.begin() + (ptrdiff_t)n * 2); k.at += n; }
    // the next piece (empty: that was all). False: a block couldn't be read (strict)
    bool next(std::vector<float>& out) {
        out.clear();
        while (out.empty() && done < total) {
            const int64_t n = std::min<int64_t>(sec * rate, total - done); mix.assign((size_t)n * 2, 0.f);
            for (auto& k : tr) {
                if (k.d.rate == rate) { if (!take(k, n)) return false; for (int64_t i = 0; i < n * 2; i++) mix[(size_t)i] += k.gain * k.got[(size_t)i]; drop(k, n); continue; }
                while ((int64_t)k.out.size() < n * 2 && !k.over) {
                    const int64_t w = std::min<int64_t>(k.d.rate, k.end - k.at); if (w > 0) { if (!take(k, w)) return false; k.rs.process(k.got.data(), (size_t)w, k.out); drop(k, w); continue; }
                    const std::vector<float> z((size_t)(SincResampler::HALF + 1) * 2, 0.f); k.rs.process(z.data(), z.size() / 2, k.out); k.over = true;
                }
                const size_t m = std::min(mix.size(), k.out.size()); for (size_t i = 0; i < m; i++) mix[i] += k.gain * k.out[i]; k.out.erase(k.out.begin(), k.out.begin() + (ptrdiff_t)m);
            }
            done += n; const int64_t tail = done >= total ? (int64_t)lim.delay() : 0; out.reserve((size_t)(n + tail) * 2);
            for (int64_t i = 0; i < n + tail; i++) { float l, r; lim.step(i < n ? mix[(size_t)i * 2] : 0.f, i < n ? mix[(size_t)i * 2 + 1] : 0.f, l, r); if (skip) { skip--; continue; } out.push_back(l); out.push_back(r); }
        }
        return true;
    }
};
// ------------------------------------------------------------------ MP4 writer (progressive: samples to a side file, then ftyp + moov
// + mdat, so players and Discord can start playing before the whole file has loaded)
struct Mp4Trk {
    bool video = true; uint32_t timescale = 1000; int w = 0, h = 0, rate = 48000, ch = 2; std::vector<uint8_t> cfg;   // video: avcC, audio: AudioSpecificConfig
    std::vector<uint32_t> sizes, durs, sync; std::vector<uint64_t> offs; uint64_t total = 0; uint32_t avgBitrate = 0;
    char fcc[5] = "";           // sample entry: video "avc1" (default) / "hvc1" / "av01", audio "mp4a" (default) / "pcm " (16-bit PCM: .mkv / .webm only)
    std::vector<int32_t> ctts;  // composition offsets (B-frames), empty: none
    int64_t delay = 0;          // the first frame's composition offset (edit list), track timescale
    VidColor color;             // (a copy: as in the file it came from)
};
// ---- which of a clip's frames each frame of an export shows. Files keep frame times rounded: to whole milliseconds in here, up as well as
// down. "On screen at that moment" taken literally put a 60 fps clip's frames 0, 17, 33, 50 ms under the moments 0, 16.7, 33.3, 50: the second
// was still up at 33.3, the third gone by 50 - one in three shown twice, one in three never, in every clip that didn't come out of Clipper
// itself (which rounds down). The frames have their slots (FrameTimes) and count from half a frame before their moment; what has no slots keeps its times.
struct FramePick {
    FrameTimes ft; std::vector<int64_t> ms, tick; std::vector<int> times; uint32_t num = 60, den = 1; double out = 60, end = 0; int64_t total = 0; size_t at = 0;
    // ms: every frame's time, any order; header: the rate the file says (0 none). maxFps 0: every frame once
    void init(std::vector<int64_t> t, double header, double tA, double tB, double maxFps) {
        std::sort(t.begin(), t.end()); ms = std::move(t); ft.init(ms, header); if (ft.fps <= 0) ft.fps = 30; const size_t n = ms.size(); times.assign(n, 0); tick.assign(n, 0); at = 0; total = 0;
        bl_rate(ft.fps, num, den); std::vector<double> e(n); int64_t last = -1;
        for (size_t i = 0; i < n; i++) { if (ft.vfr) { e[i] = (double)ms[i]; tick[i] = ms[i] - ms[0]; } else { int64_t k = std::llround(ft.at((double)ms[i])); if (k <= last) k = last + 1; last = k; e[i] = ft.t0 + (double)k * 1000 / ft.fps; tick[i] = k * den * 100; } }
        const double T = 1000 / ft.fps; end = n ? std::min(tB, e[n - 1] + T) : tB; out = ft.vfr ? std::max(1., std::round(ft.fps)) : ft.fps; if (ft.vfr) { const double span = n > 1 ? (e[n - 1] - e[0]) / (double)(n - 1) : T; out = std::max(1., std::round(1000 / span)); }
        bl_rate(out, num, den);
        if (maxFps <= 0) { for (size_t i = 0; i < n; i++) times[i] = e[i] + T > tA + .5 && e[i] < tB - 1e-6; return; }
        if (out > maxFps + 1e-6) out = out / 2 > maxFps - .1 && out / 2 <= maxFps ? out / 2 : maxFps; bl_rate(out, num, den);
        const double lead = .5 * std::min(T, 1000 / out); const int64_t N = std::max<int64_t>(1, std::llround((end - tA) * out / 1000)); size_t i = 0;
        for (int64_t k = 0; k < N && n; k++) { const double m = tA + (double)k * 1000 / out + lead; while (i + 1 < n && e[i + 1] <= m + 1e-6) i++; times[i]++; total++; }
    }
    // the next frame the decoder shows, at t ms: its number (-1: not one of them)
    int next(int64_t t) { size_t i = at; while (i < ms.size() && ms[i] < t) i++; if (i >= ms.size() || ms[i] != t) return -1; at = i + 1; return (int)i; }
    // a file's time scale and a frame's time in it (its slot where it has one)
    uint32_t scale() const { return ft.vfr ? 1000u : num * 100u; }
};
// output containers
enum { FMT_MP4 = 0, FMT_MOV = 1, FMT_MKV = 2, FMT_WEBM = 3 };
static inline const wchar_t* fmtExt(int f) { return f == FMT_MOV ? L".mov" : f == FMT_MKV ? L".mkv" : f == FMT_WEBM ? L".webm" : L".mp4"; }
struct Mp4Writer {
    FILE* data = nullptr; std::wstring dataPath; uint64_t pos = 0; Mp4Trk v, a; bool hasAudio = false; int fmt = FMT_MP4;
    ~Mp4Writer() { if (data) { fclose(data); data = nullptr; } }
    bool open(const std::wstring& tmp) {
        dataPath = tmp;
#ifdef _WIN32
        data = _wfopen(tmp.c_str(), L"wb+");
#else
        data = fopen(std::string(tmp.begin(), tmp.end()).c_str(), "wb+");
#endif
        if (data) setvbuf(data, nullptr, _IOFBF, 1 << 20);
        return data != nullptr;
    }
    bool add(Mp4Trk& t, const uint8_t* d, size_t n, uint32_t dur, bool key) {
        if (fwrite(d, 1, n, data) != n) return false;
        t.offs.push_back(pos); t.sizes.push_back((uint32_t)n); t.durs.push_back(dur); if (key && t.video) t.sync.push_back((uint32_t)t.sizes.size());
        pos += n; t.total += n; return true;
    }
    // ---- boxes
    struct BB { std::vector<uint8_t> b;
        void u8(uint32_t x) { b.push_back((uint8_t)x); } void u16(uint32_t x) { u8(x >> 8); u8(x); } void u24(uint32_t x) { u8(x >> 16); u16(x); }
        void u32(uint32_t x) { u16(x >> 16); u16(x); } void u64(uint64_t x) { u32((uint32_t)(x >> 32)); u32((uint32_t)x); }
        void fcc(const char* c) { for (int i = 0; i < 4; i++) u8((uint8_t)c[i]); } void zero(int n) { for (int i = 0; i < n; i++) u8(0); }
        void raw(const std::vector<uint8_t>& x) { b.insert(b.end(), x.begin(), x.end()); }
        void box(const char* t, const BB& body) { u32((uint32_t)body.b.size() + 8); fcc(t); raw(body.b); }
        void full(const char* t, uint32_t verFlags, const BB& body) { u32((uint32_t)body.b.size() + 12); fcc(t); u32(verFlags); raw(body.b); } };
    static void matrix(BB& b) { b.u32(0x00010000); b.u32(0); b.u32(0); b.u32(0); b.u32(0x00010000); b.u32(0); b.u32(0); b.u32(0); b.u32(0x40000000); }
    static uint64_t trkDur(const Mp4Trk& t) { uint64_t d = 0; for (auto x : t.durs) d += x; return d; }
    BB trak(const Mp4Trk& t, uint32_t id, uint64_t chunkBase) {
        const uint64_t dur = trkDur(t), movDur = dur * 1000 / std::max<uint32_t>(1, t.timescale);
        BB tkhd; tkhd.u32(0); tkhd.u32(0); tkhd.u32(id); tkhd.u32(0); tkhd.u32((uint32_t)movDur); tkhd.zero(8); tkhd.u16(0); tkhd.u16(t.video ? 0 : 1);
        tkhd.u16(t.video ? 0 : 0x0100); tkhd.u16(0); matrix(tkhd); tkhd.u32(t.video ? (uint32_t)t.w << 16 : 0); tkhd.u32(t.video ? (uint32_t)t.h << 16 : 0);
        const bool wide = dur > 0xFFFFFFFFull; BB mdhd; if (wide) { mdhd.u64(0); mdhd.u64(0); mdhd.u32(t.timescale); mdhd.u64(dur); } else { mdhd.u32(0); mdhd.u32(0); mdhd.u32(t.timescale); mdhd.u32((uint32_t)dur); } mdhd.u16(0x55C4); mdhd.u16(0);   // (12 minutes at 59.94 don't fit 32 bits)
        BB hdlr; hdlr.u32(0); hdlr.fcc(t.video ? "vide" : "soun"); hdlr.zero(12); { const char* nm = t.video ? "VideoHandler" : "SoundHandler"; for (const char* c = nm; *c; c++) hdlr.u8((uint8_t)*c); hdlr.u8(0); }
        BB xmhd; if (t.video) { xmhd.u16(0); xmhd.zero(6); } else { xmhd.u16(0); xmhd.u16(0); }
        BB url, dref, dinf; dref.u32(1); dref.full("url ", 1, url); dinf.full("dref", 0, dref);
        BB entry;
        if (t.video) {
            entry.zero(6); entry.u16(1); entry.u16(0); entry.u16(0); entry.zero(12); entry.u16((uint32_t)t.w); entry.u16((uint32_t)t.h);
            entry.u32(0x00480000); entry.u32(0x00480000); entry.u32(0); entry.u16(1); entry.zero(32); entry.u16(0x0018); entry.u16(0xFFFF);
            BB cc; cc.raw(t.cfg); entry.box(!strcmp(t.fcc, "hvc1") ? "hvcC" : !strcmp(t.fcc, "av01") ? "av1C" : "avcC", cc);
            if (t.color.prim || t.color.trc || t.color.mat) { BB co; co.fcc("nclx"); co.u16((uint32_t)t.color.prim); co.u16((uint32_t)t.color.trc); co.u16((uint32_t)t.color.mat); co.u8(t.color.range == 2 ? 0x80 : 0); entry.box("colr", co); }
            if (t.color.screen) { BB md; static const int at[8] = {2, 3, 4, 5, 0, 1, 6, 7}; for (int i : at) md.u16((uint32_t)std::lround(t.color.m[i] * 50000)); md.u32((uint32_t)std::llround(t.color.m[8] * 10000)); md.u32((uint32_t)std::llround(t.color.m[9] * 10000)); entry.box("mdcv", md); }
            if (t.color.cll) { BB cl; cl.u16((uint32_t)t.color.cll); cl.u16((uint32_t)t.color.fall); entry.box("clli", cl); }
        } else {
            entry.zero(6); entry.u16(1); entry.zero(8); entry.u16((uint32_t)t.ch); entry.u16(16); entry.u16(0); entry.u16(0); entry.u32((uint32_t)t.rate << 16);
            BB esds; const uint32_t asc = (uint32_t)t.cfg.size();
            esds.u8(3); esds.u8(23 + asc); esds.u16(0); esds.u8(0);                       // ES_Descriptor
            esds.u8(4); esds.u8(15 + asc); esds.u8(0x40); esds.u8(0x15); esds.u24(0); esds.u32(t.avgBitrate); esds.u32(t.avgBitrate);   // DecoderConfig: AAC
            esds.u8(5); esds.u8(asc); esds.raw(t.cfg);                                    // DecoderSpecificInfo: AudioSpecificConfig
            esds.u8(6); esds.u8(1); esds.u8(2);                                           // SLConfig
            entry.full("esds", 0, esds);
        }
        BB stsd; stsd.u32(1); stsd.box(t.video ? (t.fcc[0] ? t.fcc : "avc1") : "mp4a", entry);
        BB stts; { std::vector<std::pair<uint32_t, uint32_t>> runs; for (auto d : t.durs) { if (!runs.empty() && runs.back().second == d) runs.back().first++; else runs.push_back({1, d}); }
                   stts.u32((uint32_t)runs.size()); for (auto& r : runs) { stts.u32(r.first); stts.u32(r.second); } }
        BB stsc; stsc.u32(1); stsc.u32(1); stsc.u32(1); stsc.u32(1);
        BB stsz; stsz.u32(0); stsz.u32((uint32_t)t.sizes.size()); for (auto s : t.sizes) stsz.u32(s);
        BB co64; co64.u32((uint32_t)t.offs.size()); for (auto o : t.offs) co64.u64(chunkBase + o);
        BB stbl; stbl.full("stsd", 0, stsd); stbl.full("stts", 0, stts);
        if (t.video && !t.sync.empty() && t.sync.size() < t.sizes.size()) { BB stss; stss.u32((uint32_t)t.sync.size()); for (auto s : t.sync) stss.u32(s); stbl.full("stss", 0, stss); }
        bool anyC = false; for (auto c : t.ctts) if (c) { anyC = true; break; }
        if (anyC) { std::vector<std::pair<uint32_t, int32_t>> runs; for (auto c : t.ctts) { if (!runs.empty() && runs.back().second == c) runs.back().first++; else runs.push_back({1, c}); }
                    BB ct; ct.u32((uint32_t)runs.size()); for (auto& r : runs) { ct.u32(r.first); ct.u32((uint32_t)r.second); } stbl.full("ctts", 0, ct); }
        stbl.full("stsc", 0, stsc); stbl.full("stsz", 0, stsz); stbl.full("co64", 0, co64);
        BB minf; if (t.video) minf.full("vmhd", 1, xmhd); else minf.full("smhd", 0, xmhd); minf.box("dinf", dinf); minf.box("stbl", stbl);
        BB mdia; mdia.full("mdhd", wide ? 1u << 24 : 0, mdhd); mdia.full("hdlr", 0, hdlr); mdia.box("minf", minf);
        BB tr; tr.full("tkhd", 3, tkhd);
        if (t.delay > 0) { BB el, ed; el.u32(1); el.u32((uint32_t)movDur); el.u32((uint32_t)t.delay); el.u32(0x00010000); ed.full("elst", 0, el); tr.box("edts", ed); }   // skip the B-frame delay
        tr.box("mdia", mdia); return tr;
    }
    BB moov(uint64_t chunkBase) {
        uint64_t md = std::max<uint64_t>(trkDur(v) * 1000 / std::max<uint32_t>(1, v.timescale), hasAudio ? trkDur(a) * 1000 / std::max<uint32_t>(1, a.timescale) : 0);
        BB mvhd; mvhd.u32(0); mvhd.u32(0); mvhd.u32(1000); mvhd.u32((uint32_t)md); mvhd.u32(0x00010000); mvhd.u16(0x0100); mvhd.zero(10); matrix(mvhd); mvhd.zero(24); mvhd.u32(hasAudio ? 3 : 2);
        BB m; m.full("mvhd", 0, mvhd); m.box("trak", trak(v, 1, chunkBase)); if (hasAudio) m.box("trak", trak(a, 2, chunkBase)); return m;
    }
    // the same samples as Matroska / WebM: video track 1, audio track 2 (AAC or 16-bit PCM)
    bool finishMkv(const std::wstring& outPath, std::string& err) {
#ifdef _WIN32
        FILE* o = _wfopen(outPath.c_str(), L"wb");
#else
        FILE* o = fopen(std::string(outPath.begin(), outPath.end()).c_str(), "wb");
#endif
        if (!o) { err = "can't create the output file"; return false; }
        setvbuf(o, nullptr, _IOFBF, 1 << 20);
        EB tracks;
        { EB te, vi; te.u(0xD7, 1); te.u(0x73C5, 0xB1A0ull); te.u(0x83, 1);
          te.s(0x86, !strcmp(v.fcc, "hvc1") ? "V_MPEGH/ISO/HEVC" : !strcmp(v.fcc, "av01") ? "V_AV1" : "V_MPEG4/ISO/AVC"); te.bin(0x63A2, v.cfg);
          te.u(0x9C, 0); te.u(0x88, 1); te.s(0x22B59C, "und"); vi.u(0xB0, (uint64_t)v.w); vi.u(0xBA, (uint64_t)v.h); v.color.toMkv(vi); te.el(0xE0, vi); tracks.el(0xAE, te); }
        const bool pcm = !strcmp(a.fcc, "pcm ");
        if (hasAudio) { EB te, au; te.u(0xD7, 2); te.u(0x73C5, 0xA0D12ull); te.u(0x83, 2); te.s(0x86, pcm ? "A_PCM/INT/LIT" : "A_AAC"); if (!pcm) te.bin(0x63A2, a.cfg);
          te.u(0x9C, 0); te.u(0x88, 1); te.s(0x22B59C, "und"); au.f(0xB5, (double)a.rate); au.u(0x9F, (uint64_t)a.ch); if (pcm) au.u(0x6264, 16); te.el(0xE1, au); tracks.el(0xAE, te); }
        MkvStreamWriter w; bool ok = w.begin(o, tracks, fmt == FMT_WEBM ? "webm" : "matroska");
        std::vector<uint8_t> buf; size_t vi2 = 0, ai = 0, si = 0; uint64_t vd = 0, ad = 0; double endMs = 0;
        const size_t na = hasAudio ? a.sizes.size() : 0;
        auto rdAt = [&](uint64_t off, uint32_t n) { buf.resize(n); MKV_FSEEK(data, (int64_t)off, SEEK_SET); return n == 0 || fread(buf.data(), 1, n, data) == n; };
        while (ok && (vi2 < v.sizes.size() || ai < na)) {
            const bool takeV = ai >= na || (vi2 < v.sizes.size() && v.offs[vi2] < a.offs[ai]);
            if (takeV) {
                const int64_t pts = (int64_t)vd + (vi2 < v.ctts.size() ? v.ctts[vi2] : 0) - v.delay;
                const int64_t ms = (int64_t)std::llround(pts * 1000.0 / std::max<uint32_t>(1, v.timescale));
                while (si < v.sync.size() && v.sync[si] < vi2 + 1) si++;
                const bool key = vi2 == 0 || (si < v.sync.size() && v.sync[si] == vi2 + 1);
                ok = rdAt(v.offs[vi2], v.sizes[vi2]) && w.block(1, std::max<int64_t>(0, ms), key, key, buf.data(), buf.size());
                endMs = std::max(endMs, (pts + (double)v.durs[vi2]) * 1000.0 / std::max<uint32_t>(1, v.timescale));
                vd += v.durs[vi2]; vi2++;
            } else {
                const int64_t ms = (int64_t)std::llround(ad * 1000.0 / std::max<uint32_t>(1, a.timescale));
                ok = rdAt(a.offs[ai], a.sizes[ai]) && w.block(2, ms, true, false, buf.data(), buf.size());
                ad += a.durs[ai]; ai++;
            }
        }
        ok = ok && w.finish(endMs);
        ok = fclose(o) == 0 && ok;
        fclose(data); data = nullptr;
#ifdef _WIN32
        DeleteFileW(dataPath.c_str());
#else
        remove(std::string(dataPath.begin(), dataPath.end()).c_str());
#endif
        if (!ok) err = "write failed (disk full?)";
        return ok;
    }
    bool finish(const std::wstring& outPath, std::string& err) {
        if (!data) { err = "no data"; return false; }
        fflush(data); if (a.sizes.empty()) hasAudio = false;
        if (fmt == FMT_MKV || fmt == FMT_WEBM) return finishMkv(outPath, err);
        BB ftyp;
        if (fmt == FMT_MOV) { ftyp.fcc("qt  "); ftyp.u32(0x200); ftyp.fcc("qt  "); }
        else { ftyp.fcc("isom"); ftyp.u32(512); ftyp.fcc("isom"); ftyp.fcc("iso2"); ftyp.fcc(v.fcc[0] ? v.fcc : "avc1"); ftyp.fcc("mp41"); }
        BB head; head.box("ftyp", ftyp);
        BB mv0 = moov(0); size_t moovSize = mv0.b.size() + 8;
        const uint32_t kFree = 4096;                                             // room for a comment later (mp4_add_comment)
        uint64_t chunkBase = head.b.size() + moovSize + kFree + 16;              // mdat with a 64-bit size: 16-byte header
        BB mv = moov(chunkBase); head.box("moov", mv);
        head.u32(kFree); head.fcc("free"); head.zero(kFree - 8);
        head.u32(1); head.fcc("mdat"); head.u64(pos + 16);
#ifdef _WIN32
        FILE* o = _wfopen(outPath.c_str(), L"wb");
#else
        FILE* o = fopen(std::string(outPath.begin(), outPath.end()).c_str(), "wb");
#endif
        if (!o) { err = "can't create the output file"; return false; }
        bool ok = fwrite(head.b.data(), 1, head.b.size(), o) == head.b.size();
        MKV_FSEEK(data, 0, SEEK_SET); std::vector<uint8_t> buf(1 << 20); uint64_t left = pos;
        while (ok && left) { size_t k = (size_t)std::min<uint64_t>(left, buf.size()); if (fread(buf.data(), 1, k, data) != k || fwrite(buf.data(), 1, k, o) != k) ok = false; left -= k; }
        ok = fclose(o) == 0 && ok;
        fclose(data); data = nullptr;
#ifdef _WIN32
        DeleteFileW(dataPath.c_str());
#else
        remove(std::string(dataPath.begin(), dataPath.end()).c_str());
#endif
        if (!ok) err = "write failed (disk full?)";
        return ok;
    }
};
// avcC from Annex B SPS/PPS
static inline std::vector<uint8_t> mp4_avcc(const uint8_t* p, size_t n) {
    std::vector<uint8_t> sps, pps, o;
    mkv_each_nal(p, n, [&](const uint8_t* q, size_t l) { int t = q[0] & 31; if (t == 7 && sps.empty()) sps.assign(q, q + l); else if (t == 8 && pps.empty()) pps.assign(q, q + l); });
    if (sps.size() < 4 || pps.empty()) return o;
    o = {1, sps[1], sps[2], sps[3], 0xFF, 0xE1, (uint8_t)(sps.size() >> 8), (uint8_t)sps.size()}; o.insert(o.end(), sps.begin(), sps.end());
    o.push_back(1); o.push_back((uint8_t)(pps.size() >> 8)); o.push_back((uint8_t)pps.size()); o.insert(o.end(), pps.begin(), pps.end());
    if (sps[1] == 100 || sps[1] == 110 || sps[1] == 122 || sps[1] == 244) { o.push_back(0xFC | 1); o.push_back(0xF8); o.push_back(0xF8); o.push_back(0); }   // High: 4:2:0, 8-bit
    return o;
}

// a comment in an MP4 / MOV that Mp4Writer made (Explorer: Details > Comments): moov/udta/meta/ilst/(c)cmt, written into the
// free box Mp4Writer leaves after moov, so nothing else in the file moves
static inline bool mp4_add_comment_fp(FILE* f, std::string u) {
    if (u.size() > 3500) u.resize(3500);
    auto rd32 = [&](int64_t at, uint32_t& sz, uint32_t& ty) { uint8_t b[8]; MKV_FSEEK(f, at, SEEK_SET); if (fread(b, 1, 8, f) != 8) return false;
        sz = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3]; ty = ((uint32_t)b[4] << 24) | ((uint32_t)b[5] << 16) | ((uint32_t)b[6] << 8) | b[7]; return true; };
    auto F = [](const char* c) { return ((uint32_t)(uint8_t)c[0] << 24) | ((uint32_t)(uint8_t)c[1] << 16) | ((uint32_t)(uint8_t)c[2] << 8) | (uint8_t)c[3]; };
    bool ok = false; uint32_t s0, t0, s1, t1, s2, t2;
    if (rd32(0, s0, t0) && t0 == F("ftyp") && rd32(s0, s1, t1) && t1 == F("moov") && rd32((int64_t)s0 + s1, s2, t2) && t2 == F("free")) {
        Mp4Writer::BB data, cmt, ilst, hdlr, meta, udta;
        data.u32(1); data.u32(0); for (char c : u) data.u8((uint8_t)c);
        cmt.box("data", data); ilst.box("\xA9" "cmt", cmt);
        hdlr.u32(0); hdlr.fcc("mdir"); hdlr.fcc("appl"); hdlr.u32(0); hdlr.u32(0); hdlr.u8(0);
        meta.full("hdlr", 0, hdlr); meta.box("ilst", ilst); udta.full("meta", 0, meta);
        Mp4Writer::BB box; box.box("udta", udta);
        if (box.b.size() + 8 <= s2) {
            Mp4Writer::BB rest; rest.u32(s2 - (uint32_t)box.b.size()); rest.fcc("free");
            MKV_FSEEK(f, (int64_t)s0 + s1, SEEK_SET); ok = fwrite(box.b.data(), 1, box.b.size(), f) == box.b.size() && fwrite(rest.b.data(), 1, 8, f) == 8;
            Mp4Writer::BB ms; ms.u32(s1 + (uint32_t)box.b.size());
            MKV_FSEEK(f, s0, SEEK_SET); ok = fwrite(ms.b.data(), 1, 4, f) == 4 && ok;
        }
    }
    return ok;
}
#ifdef _WIN32
static inline bool mp4_add_comment(const wchar_t* path, const std::wstring& text) {
    int n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr, nullptr);
    std::string u((size_t)std::max(0, n), '\0'); if (n > 0) WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), &u[0], n, nullptr, nullptr);
    FILE* f = _wfopen(path, L"r+b"); if (!f) return false;
    bool ok = mp4_add_comment_fp(f, u); return fclose(f) == 0 && ok;
}
#endif
// ------------------------------------------------------------------ lossless trim (no re-encode): copies the packets of [tIn, tOut]
// into a new .mkv - instant. Video can only start on a keyframe: it starts at the keyframe at or before tIn (Clipper records one
// every 2 s); the end is exact to the frame. keep[n]: keep audio track number n (absent / true = keep).
static inline bool losslessTrim(const std::wstring& in, const std::wstring& out, double tIn, double tOut, const std::vector<uint64_t>& mute, const std::vector<uint64_t>& mono, const TrackLevels& levels,
                                std::wstring& err, std::string& info, std::atomic<bool>* cancel = nullptr, std::function<void(double)> progress = nullptr, double* actualStart=nullptr) {
    MkvReader rd; if (!rd.open(in.c_str())) { err = L"Couldn't read the clip."; return false; }
    rd.moveEarlier(levels.late);
    const MkvTrackInfo* vt = nullptr; for (auto& t : rd.tracks) if (t.type == 1) { vt = &t; break; }
    if (!vt) { err = L"No video in this file."; return false; }
    std::vector<const MkvBlockRef*> vids; for (auto& b : rd.blocks) if (b.track == vt->num) vids.push_back(&b);
    if (vids.empty()) { err = L"Clip has no frames."; return false; }
    int64_t t0 = INT64_MAX; for (auto* b : vids) t0 = std::min(t0, b->t);
    const int64_t a = t0 + (tIn > 0 ? std::llround(tIn * 1000) : 0), bEnd = tOut > 0 ? t0 + std::llround(tOut * 1000) : INT64_MAX;
    size_t s = 0; for (size_t i = 0; i < vids.size(); i++) { if (vids[i]->key && vids[i]->t <= a) s = i; if (vids[i]->t > a && vids[i]->key) break; }
    size_t e = s; for (size_t i = s; i < vids.size(); i++) if (vids[i]->t < bEnd) e = i;   // the last packet shown before the end (and what it needs, in file order)
    const int64_t shift = vids[s]->t; int64_t vEnd = shift;
    if(actualStart)*actualStart=(shift-t0)/1000.;
    for (size_t i = s; i <= e; i++) vEnd = std::max(vEnd, vids[i]->t);
    const double fdur = vt->defDur ? vt->defDur / 1e6 : 16.7; vEnd += (int64_t)std::llround(fdur);
    auto muted = [&](uint64_t n) { for (auto m : mute) if (m == n) return true; return false; };
    uint64_t maxTn = 0; for (auto& t : rd.tracks) maxTn = std::max(maxTn, t.num);
    std::vector<uint32_t> map((size_t)maxTn + 1, 0);
    EB tracks;
    { EB te, vi; te.u(0xD7, 1); te.u(0x73C5, 0xB1A0ull); te.u(0x83, 1); te.s(0x86, vt->codec); if (!vt->priv.empty()) te.bin(0x63A2, vt->priv);
      te.u(0x9C, 0); te.u(0x88, 1); te.s(0x22B59C, "und"); if (vt->defDur) te.u(0x23E383, vt->defDur);
      vi.u(0xB0, vt->w); vi.u(0xBA, vt->h); vt->color.toMkv(vi); te.el(0xE0, vi); tracks.el(0xAE, te); }
    uint32_t tn = 2; bool first = true; int kept = 0, dropped = 0; std::map<uint64_t, std::unique_ptr<MonoBlock>> monos;
    for (auto& t : rd.tracks) {
        if (t.type != 2) continue;
        if (muted(t.num)) { dropped++; continue; }
        map[t.num] = tn; kept++;
        const bool fold=std::find(mono.begin(),mono.end(),t.num)!=mono.end();
        if (fold || levels.count(t.num)) {
            auto mb=std::make_unique<MonoBlock>();
            if(!mb->init(t,fold,trackLevel(levels,t.num))) {err=L"Cannot adjust this audio format.";return false;}
            monos[t.num]=std::move(mb);
        }
        EB te, au; te.u(0xD7, tn); te.u(0x73C5, 0xA0D10ull + tn); te.u(0x83, 2); te.s(0x86, t.codec); if (!t.priv.empty()) te.bin(0x63A2, t.priv);
        te.u(0x9C, 0); te.u(0x88, first ? 1 : 0); te.s(0x22B59C, "und"); if (!t.name.empty()) te.s(0x536E, t.name);
        au.f(0xB5, t.rate); au.u(0x9F, t.ch ? t.ch : 2); if (t.bits) au.u(0x6264, t.bits); te.el(0xE1, au); tracks.el(0xAE, te); first = false; tn++;
    }
    std::vector<const MkvBlockRef*> auds;
    for (auto& b : rd.blocks) if (b.track < map.size() && map[b.track] && b.t >= shift && b.t < vEnd) auds.push_back(&b);
    std::stable_sort(auds.begin(), auds.end(), [](const MkvBlockRef* x, const MkvBlockRef* y) { return x->t < y->t; });
#ifdef _WIN32
    FILE* f = _wfopen(out.c_str(), L"wb");
#else
    FILE* f = fopen(std::string(out.begin(), out.end()).c_str(), "wb");
#endif
    if (!f) { err = L"Couldn't create the output file."; return false; }
    setvbuf(f, nullptr, _IOFBF, 1 << 20);
    MkvStreamWriter w; bool ok = w.begin(f, tracks);
    std::vector<uint8_t> buf; size_t ai = 0;
    auto audioUpTo = [&](int64_t t) { while (ok && ai < auds.size() && auds[ai]->t < t) { const MkvBlockRef* b = auds[ai++]; ok = rd.read(*b, buf); if (ok) { auto m = monos.find(b->track); if (m != monos.end()) ok=m->second->apply(buf); } ok = ok && w.block(map[b->track], b->t - shift, b->key, false, buf.data(), buf.size()); } };
    for (size_t i = s; i <= e && ok; i++) {
        if (cancel && *cancel) { fclose(f); err = L"cancelled"; return false; }
        if (vids[i]->t < shift) continue;                              // (shown before the keyframe it starts at: made from pictures that aren't in the clip)
        audioUpTo(vids[i]->t);
        ok = ok && rd.read(*vids[i], buf) && w.block(1, vids[i]->t - shift, vids[i]->key, vids[i]->key, buf.data(), buf.size());
        if (progress && ((i - s) & 63) == 0) progress((double)(i - s) / (double)(e - s + 1));
    }
    audioUpTo(INT64_MAX);
    ok = ok && w.finish((double)(vEnd - shift));
    ok = fclose(f) == 0 && ok;
    if (!ok) { err = L"Write failed (disk full?)."; return false; }
    { std::vector<uint8_t> cur; if (vt->defDur && rd.readAtt("clipper-cursor.bin", cur)) { const double r = mkvRate(vt->defDur) / 1000; ptrAttach(out.c_str(), ptrCut(cur, std::llround((double)(shift - t0) * r), std::llround((double)(vEnd - t0) * r))); } }   // (the pointer's data, for the frames that are in it)
    char ib[200]; snprintf(ib, sizeof ib, "trimmed without re-encoding: %.2f - %.2f s (starts at the keyframe %.2f s before the chosen start)%s",
                           (shift - t0) / 1000.0, (vEnd - t0) / 1000.0, std::max(0.0, (a - shift) / 1000.0), dropped ? (", " + std::to_string(dropped) + " audio track(s) muted").c_str() : "");
    info = ib; (void)kept;
    return true;
}

#ifdef _WIN32
#include <mfapi.h>
#include <mftransform.h>
#include <mferror.h>
#include <wmcodecdsp.h>
// ------------------------------------------------------------------ AAC encoder: Windows' own (Media Foundation), loaded only here
struct MfAac {
    HMODULE mf = nullptr; IMFTransform* t = nullptr; bool started = false; int rate = 48000, ch = 2, kbps = 128; int64_t inFrames = 0;
    typedef HRESULT(WINAPI* PStartup)(ULONG, DWORD); typedef HRESULT(WINAPI* PShutdown)(); typedef HRESULT(WINAPI* PType)(IMFMediaType**);
    typedef HRESULT(WINAPI* PSample)(IMFSample**); typedef HRESULT(WINAPI* PBuf)(DWORD, IMFMediaBuffer**);
    PStartup mfStartup = nullptr; PShutdown mfShutdown = nullptr; PType mfType = nullptr; PSample mfSample = nullptr; PBuf mfBuf = nullptr;
    ~MfAac() { if (t) t->Release(); if (started && mfShutdown) mfShutdown(); if (mf) FreeLibrary(mf); }
    bool init(int rate_, int ch_, int kbps_, std::wstring& err) {
        rate = rate_ == 44100 ? 44100 : 48000; ch = ch_; kbps = kbps_ <= 96 ? 96 : kbps_ <= 128 ? 128 : kbps_ <= 160 ? 160 : 192;
        mf = LoadLibraryW(L"mfplat.dll"); if (!mf) { err = L"Windows Media Foundation isn't installed (N edition: install the Media Feature Pack)"; return false; }
        mfStartup = (PStartup)(void*)GetProcAddress(mf, "MFStartup"); mfShutdown = (PShutdown)(void*)GetProcAddress(mf, "MFShutdown");
        mfType = (PType)(void*)GetProcAddress(mf, "MFCreateMediaType"); mfSample = (PSample)(void*)GetProcAddress(mf, "MFCreateSample"); mfBuf = (PBuf)(void*)GetProcAddress(mf, "MFCreateMemoryBuffer");
        if (!mfStartup || !mfShutdown || !mfType || !mfSample || !mfBuf || FAILED(mfStartup(MF_VERSION, MFSTARTUP_LITE))) { err = L"Media Foundation didn't start"; return false; }
        started = true;
        if (FAILED(CoCreateInstance(CLSID_AACMFTEncoder, nullptr, CLSCTX_INPROC_SERVER, IID_IMFTransform, (void**)&t))) { err = L"Windows' AAC encoder isn't available"; return false; }
        IMFMediaType* o = nullptr; IMFMediaType* i = nullptr; bool ok = SUCCEEDED(mfType(&o)) && SUCCEEDED(mfType(&i));
        ok = ok && SUCCEEDED(o->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)) && SUCCEEDED(o->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC)) && SUCCEEDED(o->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16))
                && SUCCEEDED(o->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate)) && SUCCEEDED(o->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, ch)) && SUCCEEDED(o->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kbps * 125))
                && SUCCEEDED(o->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0)) && SUCCEEDED(t->SetOutputType(0, o, 0));
        ok = ok && SUCCEEDED(i->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)) && SUCCEEDED(i->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM)) && SUCCEEDED(i->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16))
                && SUCCEEDED(i->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate)) && SUCCEEDED(i->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, ch))
                && SUCCEEDED(i->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 2 * ch)) && SUCCEEDED(i->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 2 * ch * rate)) && SUCCEEDED(t->SetInputType(0, i, 0));
        if (o) o->Release(); if (i) i->Release();
        if (!ok) { err = L"Windows' AAC encoder refused the format"; return false; }
        t->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0); t->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        return true;
    }
    std::vector<uint8_t> asc() const { int idx = rate == 44100 ? 4 : 3; uint16_t v = (uint16_t)((2 << 11) | (idx << 7) | (ch << 3)); return {(uint8_t)(v >> 8), (uint8_t)v}; }   // AAC-LC
    bool drain(std::vector<std::vector<uint8_t>>& out) {
        MFT_OUTPUT_STREAM_INFO si{}; if (FAILED(t->GetOutputStreamInfo(0, &si))) return false;
        for (;;) {
            IMFSample* s = nullptr; IMFMediaBuffer* b = nullptr;
            if (!(si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
                if (FAILED(mfSample(&s)) || FAILED(mfBuf(std::max<DWORD>(si.cbSize, 8192), &b)) || FAILED(s->AddBuffer(b))) { if (s) s->Release(); if (b) b->Release(); return false; }
            }
            MFT_OUTPUT_DATA_BUFFER db{}; db.pSample = s; DWORD st = 0;
            HRESULT hr = t->ProcessOutput(0, 1, &db, &st);
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) { if (s) s->Release(); if (b) b->Release(); return true; }
            if (FAILED(hr)) { if (s) s->Release(); if (b) b->Release(); return false; }
            IMFSample* got = db.pSample; IMFMediaBuffer* cb = nullptr;
            if (got && SUCCEEDED(got->ConvertToContiguousBuffer(&cb))) { BYTE* p = nullptr; DWORD n = 0; if (SUCCEEDED(cb->Lock(&p, nullptr, &n))) { if (n) out.emplace_back(p, p + n); cb->Unlock(); } cb->Release(); }
            if (db.pEvents) db.pEvents->Release();
            if (got && got != s) got->Release();
            if (s) s->Release(); if (b) b->Release();
        }
    }
    bool encode(const int16_t* pcm, size_t frames, std::vector<std::vector<uint8_t>>& out) {
        size_t done = 0;
        while (done < frames) {
            size_t n = std::min<size_t>(frames - done, 4096); DWORD bytes = (DWORD)(n * ch * 2);
            IMFSample* s = nullptr; IMFMediaBuffer* b = nullptr; BYTE* p = nullptr;
            if (FAILED(mfSample(&s)) || FAILED(mfBuf(bytes, &b)) || FAILED(b->Lock(&p, nullptr, nullptr))) { if (s) s->Release(); if (b) b->Release(); return false; }
            memcpy(p, pcm + done * ch, bytes); b->Unlock(); b->SetCurrentLength(bytes); s->AddBuffer(b);
            s->SetSampleTime(inFrames * 10000000LL / rate); s->SetSampleDuration((LONGLONG)n * 10000000LL / rate);
            HRESULT hr = t->ProcessInput(0, s, 0);
            s->Release(); b->Release();
            if (hr == MF_E_NOTACCEPTING) { if (!drain(out)) return false; continue; }
            if (FAILED(hr)) return false;
            done += n; inFrames += (int64_t)n;
            if (!drain(out)) return false;
        }
        return true;
    }
    bool finish(std::vector<std::vector<uint8_t>>& out) { t->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0); t->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0); return drain(out); }
};

// ------------------------------------------------------------------ transcode to a size: NVDEC (scaled by the decoder) -> NVENC H.264 ->
// MP4 with one AAC track (the kept tracks mixed: players and Discord only play one). Frame-exact trim, fps reduced to <= 60.
struct Transcoder {
    NvSeq seq;
    std::wstring err; std::string info; std::atomic<bool>* cancel = nullptr;
    // inputs
    double tIn = -1, tOut = -1, maxMB = 10; std::vector<uint64_t> mute, mono; TrackLevels levels; int maxFps = 60; double bitScale = 1.0;
    int fmt = FMT_MP4;          // container
    int codec = 0;              // 0 H.264, 1 HEVC, 2 AV1
    bool to4k = false;          // scale up to fit 3840x2160 (YouTube gives 4K uploads a much higher bitrate)
    bool quality = false;       // no size limit: every frame kept at the clip's own fps, about the clip's own bitrate
    int64_t curT = 0, prevT = INT64_MIN, firstTick = 0; FramePick pick;
    // state
    MkvReader rd; const MkvTrackInfo* vt = nullptr; int W = 0, H = 0, ow = 0, oh = 0; double srcFps = 0;
    CudaFunctions* cu = nullptr; CuvidFunctions* cv = nullptr; CUcontext ctx = nullptr; CUvideoparser parser = nullptr; CUvideodecoder dec = nullptr; int surfH = 0;
    HMODULE nvdll = nullptr; NV_ENCODE_API_FUNCTION_LIST nv{}; void* enc = nullptr; CUdeviceptr inBuf = 0; size_t inPitch = 0; NV_ENC_REGISTERED_PTR reg = nullptr; NV_ENC_OUTPUT_PTR bsb = nullptr;
    int64_t tA = 0, tB = INT64_MAX, t0 = 0; double outFps = 60; int64_t nOut = 0; bool failed = false; std::vector<uint8_t> tmp;
    MixFeed feed; std::unique_ptr<MfAac> aenc; std::vector<int16_t> pcmRest; bool audioOver = true;   // the sound: made as the file grows
    Mp4Writer mp4; std::vector<std::vector<uint8_t>> aac; size_t aacPos = 0, aacBase = 0; int aRate = 48000; uint32_t vDur = 100; std::map<int64_t, int64_t> frameTimes;
    std::function<void(double)> progress;
    bool is444 = false; std::vector<uint8_t> uv444;
    ~Transcoder() {
        if (parser && cv) cv->cuvidDestroyVideoParser(parser);
        if (dec && cv) cv->cuvidDestroyDecoder(dec);
        if (enc) { if (reg) nv.nvEncUnregisterResource(enc, reg); if (bsb) nv.nvEncDestroyBitstreamBuffer(enc, bsb); nv.nvEncDestroyEncoder(enc); }
        if (inBuf && cu) cu->cuMemFree(inBuf);
        if (ctx && cu) cu->cuCtxDestroy(ctx);
        if (cv) cuvid_free_functions(&cv);
        if (cu) cuda_free_functions(&cu);
    }
    static int CUDAAPI onSeq(void* u, CUVIDEOFORMAT* f) {
        Transcoder* s = (Transcoder*)u; const int nSurf = NvSeq::count(f, 4);
        if (s->dec) { if (const int n = s->seq.fits(f, nSurf)) return n; s->cv->cuvidDestroyDecoder(s->dec); s->dec = nullptr; }
        s->is444 = f->chroma_format == cudaVideoChromaFormat_444;
        if (f->bit_depth_luma_minus8 || (f->chroma_format != cudaVideoChromaFormat_420 && !s->is444)) { s->err = L"Only 8-bit 4:2:0 and 4:4:4 video can be exported here."; return 0; }
        CUVIDDECODECREATEINFO ci{}; ci.CodecType = f->codec; ci.ChromaFormat = f->chroma_format; ci.OutputFormat = s->is444 ? cudaVideoSurfaceFormat_YUV444 : cudaVideoSurfaceFormat_NV12; ci.DeinterlaceMode = cudaVideoDeinterlaceMode_Weave;
        ci.ulNumOutputSurfaces = 2; ci.ulCreationFlags = cudaVideoCreate_PreferCUVID; ci.ulNumDecodeSurfaces = nSurf;
        ci.ulWidth = f->coded_width; ci.ulHeight = f->coded_height; ci.ulMaxWidth = f->coded_width; ci.ulMaxHeight = f->coded_height;
        ci.display_area.left = (short)f->display_area.left; ci.display_area.top = (short)f->display_area.top; ci.display_area.right = (short)f->display_area.right; ci.display_area.bottom = (short)f->display_area.bottom;
        ci.ulTargetWidth = s->ow; ci.ulTargetHeight = s->oh;                // the decoder scales (hardware)
        if (s->cv->cuvidCreateDecoder(&s->dec, &ci) != CUDA_SUCCESS) { s->err = s->is444 ? kNo444 : L"NVDEC couldn't decode this clip."; return 0; }
        s->surfH = s->oh; return s->seq.made(f, nSurf);
    }
    static int CUDAAPI onDecode(void* u, CUVIDPICPARAMS* p) { Transcoder* s = (Transcoder*)u; return s->dec && s->cv->cuvidDecodePicture(s->dec, p) == CUDA_SUCCESS ? 1 : 0; }
    bool writeAudioUpTo(double sec) {                                   // AAC frames interleaved by time
        const bool pcm = !strcmp(mp4.a.fcc, "pcm ");
        for (;;) {
            while (aacPos < aac.size() && (double)(aacBase + aacPos) * 1024.0 / aRate <= sec) { auto& f = aac[aacPos++]; if (!mp4.add(mp4.a, f.data(), f.size(), pcm ? (uint32_t)(f.size() / 4) : 1024, true)) return false; }
            if (aacPos < aac.size() || audioOver) return true;
            aacBase += aac.size(); aac.clear(); aacPos = 0; moreAudio();
        }
    }
    void moreAudio() {                                                  // the next two seconds of the mix
        std::vector<float> x; feed.next(x); audioOver = x.empty(); std::vector<int16_t> s(x.size()); for (size_t i = 0; i < x.size(); i++) s[i] = (int16_t)std::lround(std::max(-1.f, std::min(1.f, x[i])) * 32767.f);
        if (aenc) { if (!(audioOver ? aenc->finish(aac) : aenc->encode(s.data(), s.size() / 2, aac))) { audioOver = true; info += ", audio cut short (the AAC encoder failed)"; } return; }
        pcmRest.insert(pcmRest.end(), s.begin(), s.end()); size_t at = 0;   // 16-bit PCM, 1024 frames a block
        for (size_t k; (k = std::min<size_t>(2048, pcmRest.size() - at)) != 0 && (k == 2048 || audioOver); at += k) { std::vector<uint8_t> f(k * 2); for (size_t j = 0; j < k; j++) { const int16_t v = pcmRest[at + j]; f[j * 2] = (uint8_t)v; f[j * 2 + 1] = (uint8_t)(v >> 8); } aac.push_back(std::move(f)); }
        pcmRest.erase(pcmRest.begin(), pcmRest.begin() + (ptrdiff_t)at);
    }
    bool encodeFrame(CUdeviceptr src, unsigned pitch) {
        CUDA_MEMCPY2D m{}; m.srcMemoryType = CU_MEMORYTYPE_DEVICE; m.srcDevice = src; m.srcPitch = pitch; m.dstMemoryType = CU_MEMORYTYPE_DEVICE; m.dstDevice = inBuf; m.dstPitch = inPitch; m.WidthInBytes = ow; m.Height = oh;
        if (cu->cuMemcpy2D(&m) != CUDA_SUCCESS) return false;
        if (is444) {                                                    // (its colour through memory: one filtered 4:2:0 plane goes back up)
            uv444.resize((size_t)inPitch * (oh / 2));
            if (!nv444Host(cu, src, pitch, (surfH + 1) & ~1, ow, oh, nullptr, uv444.data(), (int)inPitch) || cu->cuMemcpyHtoD(inBuf + (CUdeviceptr)inPitch * oh, uv444.data(), uv444.size()) != CUDA_SUCCESS) return false;
        } else {
        m.srcDevice = src + (CUdeviceptr)pitch * ((surfH + 1) & ~1); m.dstDevice = inBuf + (CUdeviceptr)inPitch * oh; m.Height = oh / 2;
        if (cu->cuMemcpy2D(&m) != CUDA_SUCCESS) return false; }
        NV_ENC_MAP_INPUT_RESOURCE mp{}; mp.version = NV_ENC_MAP_INPUT_RESOURCE_VER; mp.registeredResource = reg;
        if (nv.nvEncMapInputResource(enc, &mp) != NV_ENC_SUCCESS) return false;
        NV_ENC_PIC_PARAMS pp{}; pp.version = NV_ENC_PIC_PARAMS_VER; pp.inputWidth = ow; pp.inputHeight = oh; pp.inputPitch = (uint32_t)inPitch; pp.inputBuffer = mp.mappedResource;
        pp.bufferFmt = mp.mappedBufferFmt; pp.pictureStruct = NV_ENC_PIC_STRUCT_FRAME; pp.outputBitstream = bsb; pp.inputTimeStamp = (uint64_t)nOut;
        NVENCSTATUS es = nv.nvEncEncodePicture(enc, &pp);
        bool ok = es == NV_ENC_SUCCESS;
        if (ok) ok = collect();
        nv.nvEncUnmapInputResource(enc, mp.mappedResource);
        nOut++; return ok;
    }
    bool collect() {
        NV_ENC_LOCK_BITSTREAM lb{}; lb.version = NV_ENC_LOCK_BITSTREAM_VER; lb.outputBitstream = bsb;
        if (nv.nvEncLockBitstream(enc, &lb) != NV_ENC_SUCCESS) return false;
        if (codec == 2) av1_strip_td((const uint8_t*)lb.bitstreamBufferPtr, lb.bitstreamSizeInBytes, tmp);
        else mkv_annexb_to_len((const uint8_t*)lb.bitstreamBufferPtr, lb.bitstreamSizeInBytes, tmp);
        bool key = lb.pictureType == NV_ENC_PIC_TYPE_IDR || mp4.v.sizes.empty();
        nv.nvEncUnlockBitstream(enc, bsb);
        return addVideo(tmp, key);
    }
    bool addVideo(const std::vector<uint8_t>& d, bool key) {            // one encoded frame -> the file (audio interleaved up to it)
        double tv = (double)mp4.v.sizes.size() / outFps;
        if (quality) {                                                  // the frame's own time: durations follow the clip exactly
            if (!mp4.v.durs.empty() && prevT != INT64_MIN) mp4.v.durs.back() = (uint32_t)std::max<int64_t>(1, curT - prevT);
            if (prevT == INT64_MIN) firstTick = curT; prevT = curT; tv = (double)(curT - firstTick) / mp4.v.timescale;
        }
        return writeAudioUpTo(tv) && mp4.add(mp4.v, d.data(), d.size(), vDur, key);
    }
    static int CUDAAPI onDisplay(void* u, CUVIDPARSERDISPINFO* di) {
        Transcoder* s = (Transcoder*)u; if (!di || !s->dec || s->failed) return 1;
        int64_t t = (int64_t)(di->timestamp / 10000);
        if (t >= s->tB) return 1;
        const int at = s->pick.next(t), n = at < 0 ? 0 : s->pick.times[(size_t)at]; if (n <= 0) return 1;   // (not in the range, or gone before the next output moment)
        CUVIDPROCPARAMS vp{}; vp.progressive_frame = di->progressive_frame; vp.top_field_first = di->top_field_first;
        unsigned long long dptr = 0; unsigned int pitch = 0;
        if (s->cv->cuvidMapVideoFrame(s->dec, di->picture_index, &dptr, &pitch, &vp) != CUDA_SUCCESS) { s->failed = true; s->err = L"NVDEC map failed."; return 0; }
        s->curT = s->pick.tick[(size_t)at]; bool ok = true;               // a slow source: the frame repeats for every moment it covers
        for (int k = 0; k < n && ok; k++) ok = s->encodeFrame((CUdeviceptr)dptr, pitch);
        s->cv->cuvidUnmapVideoFrame(s->dec, dptr);
        if (!ok) { s->failed = true; if (s->err.empty()) s->err = L"NVENC encode failed."; return 0; }
        return 1;
    }
    // the audio for the MP4: the kept tracks mixed -> AAC, or one AAC track copied as it is
    void prepAudio(int aKbps, int mixRate, const MkvTrackInfo* aacCopy) {
        aac.clear(); aacPos = aacBase = 0; pcmRest.clear(); aenc.reset(); audioOver = true; mp4.hasAudio = false; feed.start(mixRate);
        const bool mixed = !feed.tr.empty() && feed.total > 0;
        if (fmt == FMT_WEBM) {                                          // WebM: 16-bit PCM (Windows has no Opus / Vorbis encoder)
            if (mixed) { aRate = mixRate; mp4.a = Mp4Trk(); mp4.a.video = false; strcpy(mp4.a.fcc, "pcm "); mp4.a.timescale = (uint32_t)aRate; mp4.a.rate = aRate; mp4.a.ch = 2; mp4.hasAudio = true; audioOver = false; }
            else if (aacCopy) info += ", audio left out (its AAC can't go in a WebM)";
            return;
        }
        if (mixed) {                                                    // mixed PCM -> AAC
            aenc = std::make_unique<MfAac>(); std::wstring e2;
            if (aenc->init(mixRate, 2, aKbps, e2)) { aRate = aenc->rate; mp4.a = Mp4Trk(); mp4.a.video = false; mp4.a.timescale = (uint32_t)aRate; mp4.a.rate = aRate; mp4.a.ch = 2; mp4.a.cfg = aenc->asc(); mp4.a.avgBitrate = (uint32_t)aenc->kbps * 1000; mp4.hasAudio = true; audioOver = false; }
            else { aenc.reset(); info += ", audio left out (" + std::string(e2.begin(), e2.end()) + ")"; }
        } else if (aacCopy) {                                           // one AAC track: copied as it is
            std::vector<uint8_t> buf;
            for (auto& b : rd.blocks) if (b.track == aacCopy->num && b.t >= tA && b.t < tB) { if (rd.read(b, buf)) aac.push_back(buf); }
            aRate = (int)std::lround(aacCopy->rate > 0 ? aacCopy->rate : 48000.0);
            mp4.a = Mp4Trk(); mp4.a.video = false; mp4.a.timescale = (uint32_t)aRate; mp4.a.rate = aRate; mp4.a.ch = (int)(aacCopy->ch ? aacCopy->ch : 2); mp4.a.cfg = aacCopy->priv; mp4.a.avgBitrate = 160000; mp4.hasAudio = !aac.empty();
        }
    }
    // ---- no NVIDIA GPU: Windows' decoder -> CPU scaling -> the GPU's H.264 encoder through Windows (gpu_mf.h)
    bool runOnceMf(const std::wstring& out, double vBits, int aKbps, int mixRate, const MkvTrackInfo* aacCopy) {
        const int ifps = (int)std::lround(outFps);
        gmf::MemFrameEncoder me;
        // CBR at the budget: Windows' encoders in peak-constrained VBR treat the mean as a ceiling and undershoot badly on easy
        // content (a desktop clip came out at 265 KB of a 10 MB budget, blocky), and there's no second pass like NVENC's
        if (codec == 2) { err = L"AV1 needs an NVIDIA RTX 40-series or newer here (WebM / AV1 file types)."; return false; }
        if (!me.init(codec == 1, ow, oh, (int)pick.num, (int)pick.den, vBits * 0.92 / 1e6, vBits * 0.92 / 1e6, 0, 6, 2 * ifps)) { err = me.err; return false; }
        mp4.v = Mp4Trk(); mp4.v.video = true; mp4.v.w = ow; mp4.v.h = oh; mp4.v.timescale = pick.num * 100; vDur = pick.den * 100;   // avcC: from the first keyframe
        if (codec == 1) strcpy(mp4.v.fcc, "hvc1");
        if (quality) { mp4.v.timescale = pick.scale(); vDur = (uint32_t)std::max(1L, std::lround(pick.scale() / pick.ft.fps)); }
        prepAudio(aKbps, mixRate, aacCopy);
        std::wstring tmpData = out + L".mdat.part";
        if (!mp4.open(tmpData)) { err = L"Couldn't create a temporary file next to the output."; return false; }
        std::vector<const MkvBlockRef*> vids; for (auto& b : rd.blocks) if (b.track == vt->num) vids.push_back(&b);
        size_t s0 = 0; for (size_t i = 0; i < vids.size(); i++) { if (vids[i]->key && vids[i]->t <= tA) s0 = i; if (vids[i]->t > tA && vids[i]->key) break; }
        size_t s1 = s0; while (s1 < vids.size() && vids[s1]->t <= tB + 1000) s1++;
        std::vector<uint8_t> ps; int lenSize = 4; blendParamSets(*vt, ps, lenSize);
        gmf::MfVideoDecoder dec2; if (!dec2.init(vidCodec(*vt), W, H, srcFps)) { err = dec2.err; return false; }
        std::vector<uint8_t> small((size_t)ow * oh * 3 / 2); std::vector<gmf::EncPkt> pk; int64_t lastIdx = -1;
        nOut = 0; failed = false;
        auto put = [&]() -> bool {                                        // finished H.264 frames -> MP4
            for (auto& p : pk) {
                if (p.idx <= lastIdx) { err = L"The GPU's encoder reordered frames (MP4 needs them in order)."; return false; }
                lastIdx = p.idx;
                if (mp4.v.cfg.empty() && p.key) { std::vector<uint8_t> src = me.enc.seqHeader; src.insert(src.end(), p.data.begin(), p.data.end()); mp4.v.cfg = codec == 1 ? mkv_build_hvcc(src.data(), src.size()) : mp4_avcc(src.data(), src.size()); }
                if (mp4.v.cfg.empty()) { err = L"The GPU's encoder gave no SPS/PPS."; return false; }
                mkv_annexb_to_len(p.data.data(), p.data.size(), tmp);
                const bool key = p.key || mp4.v.sizes.empty();
                if (quality) { auto q = frameTimes.find(p.idx); if (q != frameTimes.end()) { curT = q->second; frameTimes.erase(q); } }
                if (!addVideo(tmp, key)) { err = L"Write failed (disk full?)."; return false; }
            }
            pk.clear(); return true;
        };
        auto onFrame = [&](const uint8_t* y, const uint8_t* uv, int pitch, int64_t t) {
            if (t >= tB || failed) return !failed;
            const int at = pick.next(t), n = at < 0 ? 0 : pick.times[(size_t)at]; if (n <= 0) return true;   // (not in the range, or gone before the next output moment)
            const uint8_t *fy = y, *fuv = uv; int fp = pitch;
            if (ow != W || oh != H) { gmf::nv12Scale(y, uv, pitch, W, H, small.data(), small.data() + (size_t)ow * oh, ow, ow, oh); fy = small.data(); fuv = small.data() + (size_t)ow * oh; fp = ow; }
            if (quality) {                                              // every frame once
                frameTimes[nOut] = pick.tick[(size_t)at];
                if (!me.encode(fy, fuv, fp, nOut, pk)) { err = me.err; failed = true; return false; }
                nOut++; if (!put()) { failed = true; return false; }
                return true;
            }
            for (int k = 0; k < n; k++) {
                if (!me.encode(fy, fuv, fp, nOut, pk)) { err = me.err; failed = true; return false; }
                nOut++;
                if (!put()) { failed = true; return false; }
            }
            return true;
        };
        if (!mfDecodeRun(rd, dec2, vids, s0, s1, ps, lenSize, onFrame, cancel, err, [&](size_t i) {
                if (progress && (i & 31) == 0) progress(std::min(1.0, (double)(vids[i]->t - tA) / std::max<double>(1.0, (double)(std::min<int64_t>(tB, vids.back()->t) - tA)))); }) || failed) {
            if (err.empty()) err = L"Decode error."; return false; }
        if (!me.finish(pk)) { err = me.err; return false; }
        if (!put()) return false;
        if (!nOut) { err = L"No frames in that range."; return false; }
        if (!writeAudioUpTo((double)mp4.v.sizes.size() / outFps)) { err = L"Write failed (disk full?)."; return false; }
        mp4.fmt = fmt; std::string e8; if (!mp4.finish(out, e8)) { err = std::wstring(e8.begin(), e8.end()); return false; }
        return true;
    }
    // the export, once: video bitrate (bits/s) given
    bool runOnce(const std::wstring& in, const std::wstring& out, double vBits, int aKbps, int mixRate, const MkvTrackInfo* aacCopy) {
        // NVENC H.264
        if (!nvdll) nvdll = LoadLibraryW(L"nvEncodeAPI64.dll");
        if (!nvdll) { err = L"NVENC not found."; return false; }
        typedef NVENCSTATUS(NVENCAPI * PCreate)(NV_ENCODE_API_FUNCTION_LIST*);
        auto create = (PCreate)(void*)GetProcAddress(nvdll, "NvEncodeAPICreateInstance");
        nv = {}; nv.version = NV_ENCODE_API_FUNCTION_LIST_VER;
        if (!create || create(&nv) != NV_ENC_SUCCESS) { err = L"NVENC load failed."; return false; }
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS op{}; op.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER; op.deviceType = NV_ENC_DEVICE_TYPE_CUDA; op.device = ctx; op.apiVersion = NVENCAPI_VERSION;
        if (nv.nvEncOpenEncodeSessionEx(&op, &enc) != NV_ENC_SUCCESS) { enc = nullptr; err = L"NVENC session failed."; return false; }
        const GUID cg = codec == 2 ? NV_ENC_CODEC_AV1_GUID : codec == 1 ? NV_ENC_CODEC_HEVC_GUID : NV_ENC_CODEC_H264_GUID;
        if (codec == 2) {                                               // AV1: RTX 40-series and newer
            uint32_t n = 0, got = 0; nv.nvEncGetEncodeGUIDCount(enc, &n); std::vector<GUID> gs(n ? n : 1); bool has = false;
            if (n && nv.nvEncGetEncodeGUIDs(enc, gs.data(), n, &got) == NV_ENC_SUCCESS) for (uint32_t i = 0; i < got; i++) if (!memcmp(&gs[i], &NV_ENC_CODEC_AV1_GUID, sizeof(GUID))) has = true;
            if (!has) { err = L"This GPU can't encode AV1 (RTX 40-series or newer needed for WebM / AV1 file types)."; return false; }
        }
        NV_ENC_PRESET_CONFIG pc{}; pc.version = NV_ENC_PRESET_CONFIG_VER; pc.presetCfg.version = NV_ENC_CONFIG_VER;
        const GUID pg = quality ? NV_ENC_PRESET_P3_GUID : NV_ENC_PRESET_P6_GUID;   // full quality has bitrate to spare: the fast preset
        if (nv.nvEncGetEncodePresetConfigEx(enc, cg, pg, NV_ENC_TUNING_INFO_HIGH_QUALITY, &pc) != NV_ENC_SUCCESS) { err = codec == 2 ? L"AV1 encode unsupported." : codec == 1 ? L"HEVC encode unsupported." : L"H.264 encode unsupported."; return false; }
        NV_ENC_CONFIG cfg = pc.presetCfg; cfg.version = NV_ENC_CONFIG_VER;
        cfg.profileGUID = codec == 2 ? NV_ENC_AV1_PROFILE_MAIN_GUID : codec == 1 ? NV_ENC_HEVC_PROFILE_MAIN_GUID : NV_ENC_H264_PROFILE_HIGH_GUID;
        const int ifps = std::max(1, (int)std::lround(outFps));
        cfg.gopLength = 2 * ifps; cfg.frameIntervalP = 1;
        cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR;
        if (quality) { cfg.rcParams.averageBitRate = (uint32_t)std::min(vBits, 4e9); cfg.rcParams.maxBitRate = (uint32_t)std::min(vBits * 2, 4e9); }
        else { cfg.rcParams.averageBitRate = (uint32_t)(vBits * 0.92); cfg.rcParams.maxBitRate = (uint32_t)vBits; }
        cfg.rcParams.vbvBufferSize = cfg.rcParams.maxBitRate; cfg.rcParams.vbvInitialDelay = cfg.rcParams.maxBitRate; cfg.rcParams.multiPass = quality ? NV_ENC_MULTI_PASS_DISABLED : NV_ENC_TWO_PASS_QUARTER_RESOLUTION; cfg.rcParams.enableLookahead = 0;
        if (codec == 2) {
            auto& a = cfg.encodeCodecConfig.av1Config;
            a.level = NV_ENC_LEVEL_AV1_AUTOSELECT; a.tier = NV_ENC_TIER_AV1_0; a.idrPeriod = cfg.gopLength; a.repeatSeqHdr = 1; a.outputAnnexBFormat = 0;
            a.chromaFormatIDC = 1; a.inputPixelBitDepthMinus8 = 0; a.pixelBitDepthMinus8 = 0; a.colorRange = 0; a.chromaSamplePosition = 0;
            a.colorPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709; a.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709; a.matrixCoefficients = NV_ENC_VUI_MATRIX_COEFFS_BT709;
        } else if (codec == 1) {
            auto& h = cfg.encodeCodecConfig.hevcConfig;
            h.idrPeriod = cfg.gopLength; h.repeatSPSPPS = 1; h.chromaFormatIDC = 1; h.pixelBitDepthMinus8 = 0; h.level = NV_ENC_LEVEL_AUTOSELECT; h.tier = NV_ENC_TIER_HEVC_HIGH;
            auto& vui = h.hevcVUIParameters;
            vui.videoSignalTypePresentFlag = 1; vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED; vui.colourDescriptionPresentFlag = 1;
            vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709; vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709; vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
        } else {
        auto& h = cfg.encodeCodecConfig.h264Config;
        h.idrPeriod = cfg.gopLength; h.repeatSPSPPS = 1; h.chromaFormatIDC = 1; h.level = NV_ENC_LEVEL_AUTOSELECT;
        h.h264VUIParameters.videoSignalTypePresentFlag = 1; h.h264VUIParameters.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED; h.h264VUIParameters.colourDescriptionPresentFlag = 1;
        h.h264VUIParameters.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709; h.h264VUIParameters.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709; h.h264VUIParameters.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
        }
        NV_ENC_INITIALIZE_PARAMS ip{}; ip.version = NV_ENC_INITIALIZE_PARAMS_VER; ip.encodeGUID = cg; ip.presetGUID = pg; ip.tuningInfo = NV_ENC_TUNING_INFO_HIGH_QUALITY;
        ip.encodeWidth = ow; ip.encodeHeight = oh; ip.darWidth = ow; ip.darHeight = oh; ip.maxEncodeWidth = ow; ip.maxEncodeHeight = oh; ip.frameRateNum = pick.num; ip.frameRateDen = pick.den; ip.enablePTD = 1; ip.encodeConfig = &cfg;
        if (nv.nvEncInitializeEncoder(enc, &ip) != NV_ENC_SUCCESS) { err = codec == 2 ? L"NVENC AV1 init failed." : codec == 1 ? L"NVENC HEVC init failed." : L"NVENC H.264 init failed."; return false; }
        if (cu->cuMemAllocPitch(&inBuf, &inPitch, (size_t)ow, (size_t)oh * 3 / 2, 16) != CUDA_SUCCESS) { err = L"Out of GPU memory."; return false; }
        NV_ENC_REGISTER_RESOURCE rr{}; rr.version = NV_ENC_REGISTER_RESOURCE_VER; rr.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR; rr.width = ow; rr.height = oh; rr.pitch = (uint32_t)inPitch;
        rr.resourceToRegister = (void*)(uintptr_t)inBuf; rr.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12; rr.bufferUsage = NV_ENC_INPUT_IMAGE;
        if (nv.nvEncRegisterResource(enc, &rr) != NV_ENC_SUCCESS) { err = L"NVENC couldn't use GPU frames."; return false; }
        reg = rr.registeredResource;
        NV_ENC_CREATE_BITSTREAM_BUFFER cbb{}; cbb.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
        if (nv.nvEncCreateBitstreamBuffer(enc, &cbb) != NV_ENC_SUCCESS) { err = L"NVENC bitstream buffer failed."; return false; }
        bsb = cbb.bitstreamBuffer;
        uint8_t sbuf[2048]; uint32_t ssz = 0; NV_ENC_SEQUENCE_PARAM_PAYLOAD sp{}; sp.version = NV_ENC_SEQUENCE_PARAM_PAYLOAD_VER; sp.inBufferSize = sizeof sbuf; sp.spsppsBuffer = sbuf; sp.outSPSPPSPayloadSize = &ssz;
        if (nv.nvEncGetSequenceParams(enc, &sp) != NV_ENC_SUCCESS) { err = L"NVENC sequence params failed."; return false; }
        // MP4 tracks
        mp4.v = Mp4Trk(); mp4.v.video = true; mp4.v.w = ow; mp4.v.h = oh; mp4.v.timescale = pick.num * 100; vDur = pick.den * 100;
        mp4.v.cfg = codec == 2 ? av1_build_av1c(sbuf, ssz) : codec == 1 ? mkv_build_hvcc(sbuf, ssz) : mp4_avcc(sbuf, ssz);
        if (codec) strcpy(mp4.v.fcc, codec == 2 ? "av01" : "hvc1");
        if (quality) { mp4.v.timescale = pick.scale(); vDur = (uint32_t)std::max(1L, std::lround(pick.scale() / pick.ft.fps)); }
        if (mp4.v.cfg.empty()) { err = L"NVENC gave no sequence header."; return false; }
        prepAudio(aKbps, mixRate, aacCopy);
        // decode + encode
        std::wstring tmpData = out + L".mdat.part";
        if (!mp4.open(tmpData)) { err = L"Couldn't create a temporary file next to the output."; return false; }
        std::vector<const MkvBlockRef*> vids; for (auto& b : rd.blocks) if (b.track == vt->num) vids.push_back(&b);
        size_t s0 = 0; for (size_t i = 0; i < vids.size(); i++) { if (vids[i]->key && vids[i]->t <= tA) s0 = i; if (vids[i]->t > tA && vids[i]->key) break; }
        std::vector<uint8_t> ps; int lenSize = 4; blendParamSets(*vt, ps, lenSize);
        CUVIDPARSERPARAMS pp{}; pp.CodecType = cuvidCodec(*vt); pp.ulMaxNumDecodeSurfaces = 1; pp.ulMaxDisplayDelay = 2;
        pp.pUserData = this; pp.pfnSequenceCallback = onSeq; pp.pfnDecodePicture = onDecode; pp.pfnDisplayPicture = onDisplay;
        if (cv->cuvidCreateVideoParser(&parser, &pp) != CUDA_SUCCESS) { err = L"NVDEC parser failed."; return false; }
        std::vector<uint8_t> pk, ab; nOut = 0; failed = false;
        for (size_t i = s0; i < vids.size(); i++) {
            if (cancel && *cancel) { err = L"cancelled"; return false; }
            if (vids[i]->t > tB + 1000) break;
            if (!rd.read(*vids[i], pk)) { err = L"Read error."; return false; }
            lenToAnnexB(pk, lenSize, i == s0 ? &ps : nullptr, ab);
            CUVIDSOURCEDATAPACKET sp2{}; sp2.flags = CUVID_PKT_TIMESTAMP; sp2.payload = ab.data(); sp2.payload_size = (unsigned long)ab.size(); sp2.timestamp = (CUvideotimestamp)vids[i]->t * 10000;
            if (cv->cuvidParseVideoData(parser, &sp2) != CUDA_SUCCESS || failed) { if (err.empty()) err = L"Decode error."; return false; }
            if (progress && (i & 31) == 0) progress(std::min(1.0, (double)(vids[i]->t - tA) / std::max<double>(1.0, (double)(std::min<int64_t>(tB, vids.back()->t) - tA))));
        }
        CUVIDSOURCEDATAPACKET eos{}; eos.flags = CUVID_PKT_ENDOFSTREAM; cv->cuvidParseVideoData(parser, &eos);
        if (failed) return false;
        if (!nOut) { err = L"No frames in that range."; return false; }
        if (!writeAudioUpTo((double)mp4.v.sizes.size() / outFps)) { err = L"Write failed (disk full?)."; return false; }
        mp4.fmt = fmt; std::string e8; if (!mp4.finish(out, e8)) { err = std::wstring(e8.begin(), e8.end()); return false; }
        return true;
    }
    // in -> out in another container, the video copied as it is (no re-encode). Audio: the tracks mixed into one AAC track
    // (MP4 / MOV) or 16-bit PCM (WebM); an AAC track is copied. B-frames: composition offsets + an edit list.
    bool remux(const std::wstring& in, const std::wstring& out) {
        if (!rd.open(in.c_str())) { err = L"Couldn't read the clip."; return false; }
        for (auto& t : rd.tracks) if (t.type == 1) { vt = &t; break; }
        if (!vt) { err = L"No video in this file."; return false; }
        const char* fc = vt->codec == "V_MPEG4/ISO/AVC" ? "avc1" : vt->codec == "V_MPEGH/ISO/HEVC" ? "hvc1" : vt->codec == "V_AV1" ? "av01" : nullptr;
        if (!fc || vt->priv.empty()) { err = L"This video codec can't be copied into that file type."; return false; }
        if (fmt == FMT_WEBM && strcmp(fc, "av01")) { err = L"WebM needs AV1 video."; return false; }
        std::vector<const MkvBlockRef*> vids; for (auto& b : rd.blocks) if (b.track == vt->num) vids.push_back(&b);
        if (vids.size() < 2) { err = L"Clip has no frames."; return false; }
        std::vector<int64_t> pts; for (auto* b : vids) pts.push_back(b->t);
        std::vector<int64_t> srt = pts; std::sort(srt.begin(), srt.end()); const int64_t ms0 = srt.front(), ms1 = srt.back();
        // (on its slots where it has them: whole milliseconds in the new file made editors take a 60 fps clip for one without a frame rate)
        pick.init(pts, mkvRate(vt->defDur), (double)ms0, 1e18, 0); { std::map<int64_t, int64_t> to; for (size_t i = 0; i < srt.size(); i++) to[srt[i]] = pick.tick[i]; if (to.size() == srt.size()) { for (auto& t : pts) t = to[t]; srt = pick.tick; } else { pick.ft.vfr = true; for (auto& t : pts) t -= ms0; for (auto& t : srt) t -= ms0; } }
        const double ts = pick.scale(); const int64_t t0v = srt.front(); int64_t delay = 0; for (size_t i = 0; i < pts.size(); i++) delay = std::max(delay, srt[i] - pts[i]);
        const double fdur = (double)(srt.back() - t0v) / (srt.size() - 1), fd = pick.ft.vfr ? fdur : pick.den * 100.0;   // (the last one's length)
        tA = ms0; tB = ms1 + (int64_t)std::llround(1000 / pick.ft.fps);
        // audio: everything in the file (mute / mono were applied before this), mixed
        const MkvTrackInfo* aacCopy = nullptr; int skipped = 0; feed.begin(rd, tA, tB); auto& tr = feed.tr;
        for (auto& t : rd.tracks) {
            if (t.type != 2) continue;
            if (audioDecodable(t)) feed.add(t, false, 1.f);
            else if (t.codec == "A_AAC" && !aacCopy) aacCopy = &t; else skipped++;
        }
        const int mixRate = !tr.empty() && tr[0].d.rate == 44100 ? 44100 : 48000; if (!tr.empty()) aacCopy = nullptr;
        prepAudio(192, mixRate, aacCopy);
        mp4.v = Mp4Trk(); mp4.v.video = true; mp4.v.w = (int)vt->w; mp4.v.h = (int)vt->h; mp4.v.timescale = pick.scale(); strcpy(mp4.v.fcc, fc); mp4.v.cfg = vt->priv; mp4.v.delay = delay; mp4.v.color = vt->color;
        if (!mp4.open(out + L".mdat.part")) { err = L"Couldn't create a temporary file next to the output."; return false; }
        std::vector<uint8_t> pk;
        for (size_t i = 0; i < vids.size(); i++) {
            if (cancel && *cancel) { err = L"cancelled"; return false; }
            if (!rd.read(*vids[i], pk)) { err = L"Read error."; return false; }
            const int64_t dts = srt[i] - delay;
            const uint32_t d = i + 1 < srt.size() ? (uint32_t)(srt[i + 1] - srt[i]) : (uint32_t)std::max(1LL, std::llround(fd));
            mp4.v.ctts.push_back((int32_t)(pts[i] - dts));
            if (!writeAudioUpTo(std::max<int64_t>(0, dts - t0v) / ts) || !mp4.add(mp4.v, pk.data(), pk.size(), d, vids[i]->key)) { err = L"Write failed (disk full?)."; return false; }
            if (progress && (i & 63) == 0) progress((double)i / vids.size());
        }
        if (!writeAudioUpTo(1e18)) { err = L"Write failed (disk full?)."; return false; }
        mp4.fmt = fmt; std::string e8; if (!mp4.finish(out, e8)) { err = std::wstring(e8.begin(), e8.end()); return false; }
        const char* fn = fmt == FMT_MOV ? "MOV" : fmt == FMT_MKV ? "MKV" : fmt == FMT_WEBM ? "WebM" : "MP4";
        char ib[200]; snprintf(ib, sizeof ib, "%s, video copied as it is (%s %ux%u)%s", fn, !strcmp(fc, "av01") ? "AV1" : !strcmp(fc, "hvc1") ? "HEVC" : "H.264", (unsigned)vt->w, (unsigned)vt->h,
                               !mp4.hasAudio ? ", no audio" : !strcmp(mp4.a.fcc, "pcm ") ? ", PCM audio" : tr.size() > 1 ? (", AAC 192 kbps (" + std::to_string(tr.size()) + " tracks mixed)").c_str() : ", AAC audio");
        info = ib + info; if (skipped) info += ", " + std::to_string(skipped) + " audio track(s) in other formats left out";
        return true;
    }
    void resetEncoder() {
        if (parser) { cv->cuvidDestroyVideoParser(parser); parser = nullptr; }
        if (dec) { cv->cuvidDestroyDecoder(dec); dec = nullptr; }
        if (enc) { if (reg) nv.nvEncUnregisterResource(enc, reg); reg = nullptr; if (bsb) nv.nvEncDestroyBitstreamBuffer(enc, bsb); bsb = nullptr; nv.nvEncDestroyEncoder(enc); enc = nullptr; }
        if (inBuf) { cu->cuMemFree(inBuf); inBuf = 0; }
        mp4 = Mp4Writer();
    }
    // in -> out (.mp4) under maxMB (0: no size limit - quality-capped bitrate)
    bool run(const std::wstring& in, const std::wstring& out) {
        if (!rd.open(in.c_str())) { err = L"Couldn't read the clip."; return false; }
        rd.moveEarlier(levels.late);
        for (auto& t : rd.tracks) if (t.type == 1 && vidCodec(t) >= 0) { vt = &t; break; }
        if (!vt) { err = L"Only H.264 / HEVC / AV1 video can be exported."; return false; }
        if (!vidSetup(*vt)) { err = L"Missing video codec setup in this file."; return false; } W = (int)vt->w; H = (int)vt->h;
        int64_t tEnd = INT64_MIN; t0 = INT64_MAX; size_t nv2 = 0;
        for (auto& b : rd.blocks) if (b.track == vt->num) { t0 = std::min(t0, b.t); tEnd = std::max(tEnd, b.t); nv2++; }
        if (nv2 < 2) { err = L"Clip has no frames."; return false; }
        { std::vector<int64_t> t; t.reserve(nv2); for (auto& b : rd.blocks) if (b.track == vt->num) t.push_back(b.t); FrameTimes f; f.init(std::move(t), mkvRate(vt->defDur)); srcFps = f.fps > 0 ? f.fps : 30; }
        tA = t0 + (tIn > 0 ? std::llround(tIn * 1000) : 0); tB = tOut > 0 ? std::min<int64_t>(t0 + std::llround(tOut * 1000), tEnd + (int64_t)(1000 / srcFps) + 1) : tEnd + (int64_t)(1000 / srcFps) + 1;
        const double dur = (tB - tA) / 1000.0; if (dur <= 0.02) { err = L"The range is empty."; return false; }
        { std::vector<int64_t> t; t.reserve(nv2); for (auto& b : rd.blocks) if (b.track == vt->num) t.push_back(b.t); pick.init(std::move(t), mkvRate(vt->defDur), (double)tA, (double)tB, quality ? 0 : maxFps); outFps = pick.out; }
        // audio: the kept tracks, mixed into one
        auto muted = [&](uint64_t n) { for (auto m : mute) if (m == n) return true; return false; };
        const MkvTrackInfo* aacCopy = nullptr; int keptN = 0, skipped = 0; feed.begin(rd, tA, tB); auto& tr = feed.tr;
        for (auto& t : rd.tracks) {
            if (t.type != 2 || muted(t.num)) continue;
            keptN++;
            if (audioDecodable(t)) feed.add(t, std::find(mono.begin(), mono.end(), t.num) != mono.end(), levels.count(t.num) ? trackLevel(levels, t.num) / 100.f : 1.f);   // (made mono in the editor; its level there)
            else if (t.codec == "A_AAC" && !aacCopy) aacCopy = &t; else skipped++;
        }
        const int mixRate = !tr.empty() && tr[0].d.rate == 44100 ? 44100 : 48000; if (!tr.empty()) aacCopy = nullptr;
        int aKbps = tr.empty() && !aacCopy ? 0 : (maxMB > 0 && maxMB <= 10 ? 96 : maxMB > 0 && maxMB <= 50 ? 128 : 192);
        if (fmt == FMT_WEBM) aKbps = tr.empty() ? 0 : mixRate * 32 / 1000;   // 16-bit stereo PCM
        // video budget and size: bits/s from the limit (5% margin, container ~1%), then the largest size that still gets
        // enough bits per pixel to look clean (0.06 for H.264 on gameplay; blurred motion compresses better than that)
        double vBits;
        if (maxMB > 0) vBits = (maxMB * 1e6 * 8.0 * 0.94 - aKbps * 1000.0 * dur) / dur;
        else if (quality) {                                             // about the clip's own bitrate (+20% for the second encode)
            uint64_t bytes = 0; for (auto& b : rd.blocks) if (b.track == vt->num && b.t >= tA && b.t < tB) bytes += b.size;
            vBits = std::max(2e6, bytes * 8.0 / dur * 1.2);
        } else vBits = 1e12;
        vBits *= bitScale;
        double k4 = 0;                                                  // 4K: the picture scaled up to fit 3840x2160, framing unchanged
        if (to4k) { k4 = std::min(3840.0 / W, 2160.0 / H); if (k4 <= 1.0) { k4 = 0; info += ", already 4K or bigger - not scaled"; } }
        if (k4 > 0) { ow = (int)std::lround(W * k4) & ~1; oh = (int)std::lround(H * k4) & ~1; }
        else if (quality) { ow = W & ~1; oh = H & ~1; }
        else {
            const double scales[] = {1.0, 5.0 / 6.0, 0.75, 2.0 / 3.0, 0.5, 1.0 / 3.0, 0.25};
            double sc = 0.25;
            for (double s2 : scales) { double px = (W * s2) * (H * s2) * outFps; if (vBits / px >= 0.06 || s2 == 0.25) { sc = s2; break; } }
            ow = std::max(16, (int)std::lround(W * sc)) & ~1; oh = std::max(16, (int)std::lround(H * sc)) & ~1;
        }
        if (!quality) vBits = std::min(vBits, (double)ow * oh * outFps * 0.25);   // more than ~0.25 bit per pixel looks no better
        vBits = std::max(vBits, 150000.0);
        if (!nvReads(*vt)) { if (!runOnceMf(out, vBits, aKbps, mixRate, aacCopy)) return false; }   // AMD / Intel
        else {
        if (cuda_load_functions(&cu, nullptr) < 0 || cuvid_load_functions(&cv, nullptr) < 0) { err = L"NVIDIA driver components not found."; return false; }
        CUdevice dev = 0;
        if (cu->cuInit(0) != CUDA_SUCCESS || cu->cuDeviceGet(&dev, 0) != CUDA_SUCCESS || cu->cuCtxCreate(&ctx, 0x04, dev) != CUDA_SUCCESS) { err = L"No CUDA device."; return false; }
        if (!runOnce(in, out, vBits, aKbps, mixRate, aacCopy)) {
            if (err == L"cancelled" || codec == 2 || (ow <= W && oh <= H)) return false;
            // the GPU decoder wouldn't scale up: Windows' decoder + CPU scaling instead
            std::wstring e1 = err; err.clear(); resetEncoder(); prevT = INT64_MIN; frameTimes.clear(); pick.at = 0;
            if (!runOnceMf(out, vBits, aKbps, mixRate, aacCopy)) { err = e1 + L" / " + err; return false; }
            info += ", scaled on the CPU (slow: the GPU decoder wouldn't scale up)";
        }
        }
        char ib[300];
        const char* cn = codec == 2 ? "AV1" : codec == 1 ? "HEVC" : "H.264";
        const char* fn = fmt == FMT_MOV ? "MOV" : fmt == FMT_MKV ? "MKV" : fmt == FMT_WEBM ? "WebM" : "MP4";
        const std::string an = !strcmp(mp4.a.fcc, "pcm ") ? ", PCM audio" : ", AAC " + std::to_string(aKbps) + " kbps";
        snprintf(ib, sizeof ib, "%s %s %dx%d %s fps, %.1f Mbps video%s, %.2f s", fn, cn, ow, oh, bl_fpsText(outFps).c_str(), vBits / 1e6,
                 mp4.hasAudio ? (an + (tr.size() > 1 ? " (" + std::to_string(tr.size()) + " tracks mixed)" : std::string())).c_str() : ", no audio", dur);
        info = ib + info; if (skipped) info += ", " + std::to_string(skipped) + " audio track(s) in other formats left out";
        if (keptN == 0) info += ", all audio muted";
        return true;
    }
};
// the whole size-targeted export: retries with a lower bitrate if the result came out over the limit
static inline bool exportForSize(const std::wstring& in, const std::wstring& out, double tIn, double tOut, const std::vector<uint64_t>& mute, const std::vector<uint64_t>& mono, const TrackLevels& levels, double maxMB,
                                 std::atomic<bool>* cancel, std::function<void(double)> progress, std::wstring& err, std::string& info, int fmt = FMT_MP4, int codec = 0, bool to4k = false) {
    double scale = 1.0;
    for (int attempt = 0; attempt < 3; attempt++) {
        Transcoder t; t.tIn = tIn; t.tOut = tOut; t.mute = mute; t.mono = mono; t.levels=levels; t.maxMB = maxMB; t.cancel = cancel; t.progress = progress; t.bitScale = scale;
        t.fmt = fmt; t.codec = codec; t.to4k = to4k;
        if (!t.run(in, out)) { err = t.err; DeleteFileW(out.c_str()); return false; }
        WIN32_FILE_ATTRIBUTE_DATA fa{}; uint64_t size = GetFileAttributesExW(out.c_str(), GetFileExInfoStandard, &fa) ? ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow : 0;
        char sb[64]; snprintf(sb, sizeof sb, ", %.1f MB", size / 1e6);
        info = t.info + sb;
        if (maxMB <= 0 || size <= (uint64_t)(maxMB * 1e6 * 0.99)) return true;
        scale *= maxMB * 1e6 * 0.93 / (double)size;                     // over: shrink the bitrate by what it missed by
        info += " (over the limit - trying again smaller)";
    }
    err = L"Couldn't get it under the size limit - trim it shorter."; DeleteFileW(out.c_str()); return false;
}
// re-encoded at full quality (no size limit): every frame at the clip's fps, about the clip's bitrate - for 4K, or a file type
// whose codec the clip doesn't have (WebM / AV1)
static inline bool exportQuality(const std::wstring& in, const std::wstring& out, double tIn, double tOut, const std::vector<uint64_t>& mute, const std::vector<uint64_t>& mono, const TrackLevels& levels,
                                 int fmt, int codec, bool to4k, std::atomic<bool>* cancel, std::function<void(double)> progress, std::wstring& err, std::string& info) {
    Transcoder t; t.tIn = tIn; t.tOut = tOut; t.mute = mute; t.mono = mono; t.levels=levels; t.maxMB = 0; t.quality = true; t.cancel = cancel; t.progress = progress;
    t.fmt = fmt; t.codec = codec; t.to4k = to4k;
    if (!t.run(in, out)) { err = t.err; DeleteFileW(out.c_str()); return false; }
    info = t.info; return true;
}
// another container, nothing re-encoded but the audio (MP4 / MOV: AAC, WebM: PCM)
static inline bool remuxFile(const std::wstring& in, const std::wstring& out, int fmt, std::atomic<bool>* cancel, std::function<void(double)> progress, std::wstring& err, std::string& info) {
    Transcoder t; t.fmt = fmt; t.cancel = cancel; t.progress = progress;
    if (!t.remux(in, out)) { err = t.err; DeleteFileW(out.c_str()); return false; }
    info = t.info; return true;
}
// the video codec a file has: 0 H.264, 1 HEVC, 2 AV1, -1 other / unreadable
static inline int fileVideoCodec(const std::wstring& path) {
    MkvReader r; if (!r.open(path.c_str())) return -1;
    for (auto& t : r.tracks) if (t.type == 1) return t.codec == "V_MPEG4/ISO/AVC" ? 0 : t.codec == "V_MPEGH/ISO/HEVC" ? 1 : t.codec == "V_AV1" ? 2 : -1;
    return -1;
}

// ------------------------------------------------------------------ one picture of a clip (library thumbnails): the keyframe nearest
// to `at` (0..1 of the clip), decoded at most maxW wide. One CUDA context for many files.
struct FrameGrabber {
    CudaFunctions* cu = nullptr; CuvidFunctions* cv = nullptr; CUcontext ctx = nullptr; bool ready = false;
    ~FrameGrabber() { if (ctx && cu) cu->cuCtxDestroy(ctx); if (cv) cuvid_free_functions(&cv); if (cu) cuda_free_functions(&cu); }
    bool init() {
        if (ready) return true;
        if (cuda_load_functions(&cu, nullptr) < 0 || cuvid_load_functions(&cv, nullptr) < 0) return false;
        CUdevice dev = 0; if (cu->cuInit(0) != CUDA_SUCCESS || cu->cuDeviceGet(&dev, 0) != CUDA_SUCCESS || cu->cuCtxCreate(&ctx, 0x04, dev) != CUDA_SUCCESS) return false;
        cu->cuCtxPopCurrent(nullptr); ready = true; return true;
    }
    struct One { NvSeq seq; FrameGrabber* g; CUvideodecoder dec = nullptr; int tw = 0, th = 0, surfH = 0; SmallFrame* out; bool got = false, is444 = false; };
    static int CUDAAPI onSeq(void* u, CUVIDEOFORMAT* f) {
        One* o = (One*)u; const int nSurf = NvSeq::count(f, 2); if (o->dec) { if (const int n = o->seq.fits(f, nSurf)) return n; o->g->cv->cuvidDestroyDecoder(o->dec); o->dec = nullptr; }
        o->is444 = f->chroma_format == cudaVideoChromaFormat_444;
        if (f->bit_depth_luma_minus8 || (f->chroma_format != cudaVideoChromaFormat_420 && !o->is444)) return 0;
        int dw = f->display_area.right - f->display_area.left, dh = f->display_area.bottom - f->display_area.top;
        o->th = std::max(16, (int)std::lround((double)dh * o->tw / std::max(1, dw))) & ~1;
        CUVIDDECODECREATEINFO ci{}; ci.CodecType = f->codec; ci.ChromaFormat = f->chroma_format; ci.OutputFormat = o->is444 ? cudaVideoSurfaceFormat_YUV444 : cudaVideoSurfaceFormat_NV12; ci.DeinterlaceMode = cudaVideoDeinterlaceMode_Weave;
        ci.ulNumOutputSurfaces = 1; ci.ulCreationFlags = cudaVideoCreate_PreferCUVID; ci.ulNumDecodeSurfaces = nSurf;
        ci.ulWidth = f->coded_width; ci.ulHeight = f->coded_height; ci.ulMaxWidth = f->coded_width; ci.ulMaxHeight = f->coded_height;
        ci.display_area.left = (short)f->display_area.left; ci.display_area.top = (short)f->display_area.top; ci.display_area.right = (short)f->display_area.right; ci.display_area.bottom = (short)f->display_area.bottom;
        ci.ulTargetWidth = o->tw; ci.ulTargetHeight = o->th;
        if (o->g->cv->cuvidCreateDecoder(&o->dec, &ci) != CUDA_SUCCESS) return 0;
        o->surfH = o->th; return o->seq.made(f, nSurf);
    }
    static int CUDAAPI onDecode(void* u, CUVIDPICPARAMS* p) { One* o = (One*)u; return o->dec && o->g->cv->cuvidDecodePicture(o->dec, p) == CUDA_SUCCESS ? 1 : 0; }
    static int CUDAAPI onDisplay(void* u, CUVIDPARSERDISPINFO* di) {
        One* o = (One*)u; if (!di || !o->dec || o->got) return 1;
        CUVIDPROCPARAMS vp{}; vp.progressive_frame = di->progressive_frame; unsigned long long dptr = 0; unsigned int pitch = 0;
        if (o->g->cv->cuvidMapVideoFrame(o->dec, di->picture_index, &dptr, &pitch, &vp) != CUDA_SUCCESS) return 1;
        SmallFrame& f = *o->out; f.w = o->tw; f.h = o->th; f.y.resize((size_t)f.w * f.h); f.uv.resize((size_t)f.w * f.h / 2);
        CUDA_MEMCPY2D m{}; m.srcMemoryType = CU_MEMORYTYPE_DEVICE; m.srcDevice = (CUdeviceptr)dptr; m.srcPitch = pitch; m.dstMemoryType = CU_MEMORYTYPE_HOST; m.dstHost = f.y.data(); m.dstPitch = f.w; m.WidthInBytes = f.w; m.Height = f.h;
        bool ok = o->g->cu->cuMemcpy2D(&m) == CUDA_SUCCESS;
        if (o->is444) ok = ok && nv444Host(o->g->cu, dptr, pitch, (o->surfH + 1) & ~1, f.w, f.h, nullptr, f.uv.data(), f.w);
        else {
        m.srcDevice = (CUdeviceptr)(dptr + (unsigned long long)pitch * ((o->surfH + 1) & ~1)); m.dstHost = f.uv.data(); m.Height = f.h / 2;
        ok = ok && o->g->cu->cuMemcpy2D(&m) == CUDA_SUCCESS; }
        o->g->cv->cuvidUnmapVideoFrame(o->dec, dptr); o->got = ok; return 1;
    }
    // also returns the clip's length (s) and frame rate
    bool grab(const std::wstring& path, double at, int maxW, SmallFrame& out, double& dur, double& fps) {
        if (!cudaUsable()) return grabMf(path, at, maxW, out, dur, fps);
        MkvReader rd; if (!rd.open(path.c_str())) return false;
        const MkvTrackInfo* vt = nullptr; for (auto& t : rd.tracks) if (t.type == 1 && vidCodec(t) >= 0) { vt = &t; break; }
        if (!vt || !vidSetup(*vt)) return false;
        if (!nvReads(*vt)) return grabMf(path, at, maxW, out, dur, fps);
        if (!init()) return false;
        std::vector<const MkvBlockRef*> vids; int64_t t0 = INT64_MAX, t1 = INT64_MIN;
        for (auto& b : rd.blocks) if (b.track == vt->num) { vids.push_back(&b); t0 = std::min(t0, b.t); t1 = std::max(t1, b.t); }
        if (vids.empty()) return false;
        fps = vt->defDur ? 1e9 / (double)vt->defDur : (vids.size() > 1 ? (vids.size() - 1) * 1000.0 / std::max<int64_t>(1, t1 - t0) : 30);
        dur = (t1 - t0) / 1000.0 + 1.0 / std::max(1.0, fps);
        int64_t want = t0 + (int64_t)((t1 - t0) * at); size_t k = 0; int64_t bd = INT64_MAX;
        for (size_t i = 0; i < vids.size(); i++) if (vids[i]->key && std::llabs(vids[i]->t - want) < bd) { bd = std::llabs(vids[i]->t - want); k = i; }
        cu->cuCtxPushCurrent(ctx);
        One o; o.g = this; o.tw = std::max(16, std::min((int)vt->w, maxW)) & ~1; o.out = &out;
        std::vector<uint8_t> ps, pk, ab; int lenSize = 4; blendParamSets(*vt, ps, lenSize);
        CUVIDPARSERPARAMS pp{}; pp.CodecType = cuvidCodec(*vt); pp.ulMaxNumDecodeSurfaces = 1; pp.ulMaxDisplayDelay = 0;
        pp.pUserData = &o; pp.pfnSequenceCallback = onSeq; pp.pfnDecodePicture = onDecode; pp.pfnDisplayPicture = onDisplay;
        CUvideoparser pr = nullptr; bool ok = cv->cuvidCreateVideoParser(&pr, &pp) == CUDA_SUCCESS;
        if (ok && rd.read(*vids[k], pk)) {
            lenToAnnexB(pk, lenSize, &ps, ab);
            CUVIDSOURCEDATAPACKET sp{}; sp.flags = CUVID_PKT_TIMESTAMP; sp.payload = ab.data(); sp.payload_size = (unsigned long)ab.size(); sp.timestamp = (CUvideotimestamp)vids[k]->t * 10000;
            cv->cuvidParseVideoData(pr, &sp);
            CUVIDSOURCEDATAPACKET eos{}; eos.flags = CUVID_PKT_ENDOFSTREAM; cv->cuvidParseVideoData(pr, &eos);
        }
        if (pr) cv->cuvidDestroyVideoParser(pr);
        if (o.dec) cv->cuvidDestroyDecoder(o.dec);
        cu->cuCtxPopCurrent(nullptr);
        return o.got;
    }
    // no NVIDIA GPU: the keyframe nearest to `at` through Windows' decoder, scaled on the CPU
    bool grabMf(const std::wstring& path, double at, int maxW, SmallFrame& out, double& dur, double& fps) {
        MkvReader rd; if (!rd.open(path.c_str())) return false;
        const MkvTrackInfo* vt = nullptr; for (auto& t : rd.tracks) if (t.type == 1 && vidCodec(t) >= 0) { vt = &t; break; }
        if (!vt || vt->w < 16 || vt->h < 16) return false;
        if (!vidSetup(*vt)) return false;
        std::vector<const MkvBlockRef*> vids; int64_t t0 = INT64_MAX, t1 = INT64_MIN;
        for (auto& b : rd.blocks) if (b.track == vt->num) { vids.push_back(&b); t0 = std::min(t0, b.t); t1 = std::max(t1, b.t); }
        if (vids.empty()) return false;
        fps = vt->defDur ? 1e9 / (double)vt->defDur : (vids.size() > 1 ? (vids.size() - 1) * 1000.0 / std::max<int64_t>(1, t1 - t0) : 30);
        dur = (t1 - t0) / 1000.0 + 1.0 / std::max(1.0, fps);
        int64_t want = t0 + (int64_t)((t1 - t0) * at); size_t k = 0; int64_t bd = INT64_MAX;
        for (size_t i = 0; i < vids.size(); i++) if (vids[i]->key && std::llabs(vids[i]->t - want) < bd) { bd = std::llabs(vids[i]->t - want); k = i; }
        const int W = (int)vt->w & ~1, H = (int)vt->h & ~1;
        gmf::MfVideoDecoder d; if (!d.init(vidCodec(*vt), (int)vt->w, (int)vt->h, fps)) return false;
        std::vector<uint8_t> ps; int lenSize = 4; blendParamSets(*vt, ps, lenSize);
        const int tw = std::max(16, std::min(W, maxW)) & ~1, th = std::max(16, (int)std::lround((double)H * tw / std::max(1, W))) & ~1;
        bool got = false; std::wstring e;
        auto onFrame = [&](const uint8_t* y, const uint8_t* uv, int pitch, int64_t) {
            out.w = tw; out.h = th; out.y.resize((size_t)tw * th); out.uv.resize((size_t)tw * th / 2);
            gmf::nv12Scale(y, uv, pitch, W, H, out.y.data(), out.uv.data(), tw, tw, th);
            got = true; return false;                                    // one is enough
        };
        mfDecodeRun(rd, d, vids, k, k + 1, ps, lenSize, onFrame, nullptr, e);
        return got;
    }
};
#endif

// one audio track as 16-bit PCM laid out on the video's timeline: emit(samples or nullptr for silence, frames), exactly `total`
// frames in all, from sample `shift` of the track on (shift > 0: the track is moved earlier by that many samples).
// Matroska stores block times rounded to whole ms: placing each block at its rounded time made sub-ms overlaps and gaps at every
// block (clicks ~12x a second). Blocks follow each other exactly unless the time says otherwise by more than the rounding.
template <class F> static inline bool trackPcmStream(MkvReader& rd, const MkvTrackInfo& t, int ch, int rate, int64_t t0, int64_t total, int64_t shift, F&& emit) {
    AudioBlockDec d; if (!d.init(t)) return false;
    std::vector<uint8_t> buf; std::vector<int16_t> pcm; int64_t pos = 0;
    auto pad = [&](int64_t upto) { upto = std::min(upto, total); while (pos < upto) { int64_t k = std::min<int64_t>(upto - pos, 4096); if (!emit((const int16_t*)nullptr, k)) return false; pos += k; } return true; };
    const int64_t late = t0 + (int64_t)std::ceil((double)(total + shift) * 1000.0 / rate) + 1000;
    for (auto& b : rd.blocks) {
        if (b.track != t.num || b.t < t0 - 3000 || b.t > late) continue;   // (no block is that long)
        int nch = 0; if (!rd.read(b, buf) || !d.decode(buf, pcm, nch) || nch != ch) continue;
        int64_t at = std::llround((double)(b.t - t0) * rate / 1000.0) - shift, fr = (int64_t)pcm.size() / ch, off = 0;
        const int64_t tol = rate / 500 + 2;                            // 2 ms
        if (pos > 0 && at >= pos - tol && at <= pos + tol) at = pos;   // contiguous
        if (at < pos) { off = pos - at; if (off >= fr) continue; }      // before the video's first frame / real overlap: drop
        else if (!pad(at)) return false;                               // a real gap: silence
        int64_t k = std::min<int64_t>(fr - off, total - pos); if (k <= 0) break;
        if (!emit((const int16_t*)(pcm.data() + off * ch), k)) return false; pos += k;
    }
    return pad(total);
}
// Mic inputs recorded together (e.g. a raw mic and the same mic through processing that adds latency) hear the same sound at
// different times. Lag of each input against the first one, in seconds (positive: later), or NAN where it can't be told:
// 1) 1 kHz loudness envelopes (smoothed over 15 ms), normalised cross-correlation over +-500 ms on the 20 s where both are loudest together;
// 2) refined to the sample on the waveforms (+-5 ms around it, the loudest 2 s), if they correlate clearly - processing can
//    change the waveform (then the 1 ms envelope result stays).
struct SyncTrack { const MkvTrackInfo* t; int ch, rate; std::vector<float> env; double lag = 0; bool ok = false; double score = 0; double other = 0; bool exact = false; };   // other: the best score somewhere else entirely; exact: found on the waveforms
static inline void findInputLags(MkvReader& rd, std::vector<SyncTrack>& v, int64_t t0, double lenMs) {
    for (auto& s : v) if (s.env.empty()) {                              // envelopes: mean |x| per ms
        const int64_t tot = (int64_t)std::llround(lenMs * s.rate / 1000.0), per = std::max(1, s.rate / 1000);
        s.env.assign((size_t)(tot / per + 1), 0.f); int64_t p = 0;
        trackPcmStream(rd, *s.t, s.ch, s.rate, t0, tot, 0, [&](const int16_t* x, int64_t n) {
            for (int64_t i = 0; i < n; i++, p++) { float a = 0; if (x) { int m = 0; for (int c = 0; c < s.ch; c++) m += x[i * s.ch + c]; a = std::fabs((float)m / s.ch); } s.env[(size_t)(p / per)] += a / per; }
            return true; });
        // smoothed over 15 ms (a 1 ms curve still carries the voice's pitch wiggle, which processing changes) and square-rooted
        // (a compressor / gate on one mic changes loud vs quiet, not when things happen); timing stays at 1 ms steps
        std::vector<float> sm(s.env.size(), 0.f); double run = 0; const int H = 7;
        for (int i = 0; i < (int)s.env.size() + H; i++) {
            if (i < (int)s.env.size()) run += s.env[(size_t)i];
            if (i - 2 * H - 1 >= 0) run -= s.env[(size_t)(i - 2 * H - 1)];
            const int c = i - H; if (c >= 0 && c < (int)s.env.size()) sm[(size_t)c] = (float)std::sqrt(std::max(0.0, run / (2 * H + 1)));
        }
        s.env.swap(sm);
    }
    if (v.size() < 2) return;
    SyncTrack& r = v[0]; r.ok = true; r.lag = 0;
    const int L = 500;
    for (size_t k = 1; k < v.size(); k++) {
        SyncTrack& s = v[k];
        const int n = (int)std::min(r.env.size(), s.env.size()); if (n < 2 * L + 1000) continue;   // under ~2 s: leave it
        const int W = std::min(20000, n - 2 * L);
        // the 20 s where both are loudest together
        double acc = 0, best = -1; int w0 = L;
        for (int i = L; i < L + W; i++) acc += (double)r.env[(size_t)i] * s.env[(size_t)i];
        for (int i = L; ; i++) { if (acc > best) { best = acc; w0 = i; } if (i + W >= n - L) break; acc += (double)r.env[(size_t)(i + W)] * s.env[(size_t)(i + W)] - (double)r.env[(size_t)i] * s.env[(size_t)i]; }
        if (best <= 0) continue;
        double mr = 0, ms = 0; for (int i = w0; i < w0 + W; i++) { mr += r.env[(size_t)i]; ms += s.env[(size_t)i]; } mr /= W; ms /= W;
        double er = 0; for (int i = w0; i < w0 + W; i++) er += (r.env[(size_t)i] - mr) * (r.env[(size_t)i] - mr);
        double bc = -2; int bl = 0; std::vector<float> all((size_t)(2 * L + 1), 0.f);
        for (int lag = -L; lag <= L; lag++) {
            double c = 0, es = 0;
            for (int i = w0; i < w0 + W; i++) { const double a = r.env[(size_t)i] - mr, b = s.env[(size_t)(i + lag)] - ms; c += a * b; es += b * b; }
            c = er > 0 && es > 0 ? c / std::sqrt(er * es) : 0;
            all[(size_t)(lag + L)] = (float)c; if (c > bc) { bc = c; bl = lag; }
        }
        s.score = bc; for (int lag = -L; lag <= L; lag++) if (std::abs(lag - bl) > 80) s.other = std::max(s.other, (double)all[(size_t)(lag + L)]);
        if (bc < 0.25 || bl == -L || bl == L) continue;                // no clear match (or past +-500 ms): left as it is
        s.ok = true; s.lag = bl / 1000.0;
        if (s.rate != r.rate) continue;
        // the loudest 2 s of the reference inside that window -> sample-exact
        int f0 = w0; { double a2 = 0, b2 = -1; const int F = std::min(2000, W); for (int i = w0; i < w0 + F; i++) a2 += r.env[(size_t)i];
            for (int i = w0; ; i++) { if (a2 > b2) { b2 = a2; f0 = i; } if (i + F >= w0 + W) break; a2 += r.env[(size_t)(i + F)] - r.env[(size_t)i]; } }
        const int rate = r.rate, F = rate * 2, R = rate / 200 + 2;    // +-5 ms
        const int64_t a0 = (int64_t)f0 * rate / 1000, sc = (int64_t)bl * rate / 1000;
        std::vector<float> rx((size_t)F, 0.f), sx((size_t)(F + 2 * R), 0.f);
        auto grab = [&](SyncTrack& q, int64_t from, std::vector<float>& out) {
            const int64_t tot = (int64_t)std::llround(lenMs * q.rate / 1000.0); int64_t p = 0;
            trackPcmStream(rd, *q.t, q.ch, q.rate, t0, tot, 0, [&](const int16_t* x, int64_t nn) {
                for (int64_t i = 0; i < nn; i++, p++) { const int64_t j = p - from; if (j < 0) continue; if (j >= (int64_t)out.size()) return false;
                    float m = 0; if (x) for (int c = 0; c < q.ch; c++) m += x[i * q.ch + c]; out[(size_t)j] = m / q.ch; }
                return true; });
        };
        if (a0 + sc - R < 0) continue;
        grab(r, a0, rx); grab(s, a0 + sc - R, sx);
        double e1 = 0; for (float x : rx) e1 += (double)x * x;
        double fb = -2; int fl = 0;
        for (int d = 0; d <= 2 * R; d++) {
            double c = 0, e2 = 0; for (int i = 0; i < F; i++) { c += (double)rx[(size_t)i] * sx[(size_t)(i + d)]; e2 += (double)sx[(size_t)(i + d)] * sx[(size_t)(i + d)]; }
            c = e1 > 0 && e2 > 0 ? c / std::sqrt(e1 * e2) : 0; if (c > fb) { fb = c; fl = d; }
        }
        if (fb >= 0.3 && fl > 0 && fl < 2 * R) { s.lag = (double)(sc - R + fl) / rate; s.exact = true; }
    }
}
// The Sync button: which mic tracks hear the same voice as another, later (us; 0: nothing to offer). Told only when it's certain: up to six
// stretches of 21 s spread over the whole clip, start and end included, each compared on its own (findInputLags). They have to look alike clearly
// (two people talking don't), at one place and nowhere else (a beat does), and agree with each other: a delay that grows from the start to the
// end is two clocks drifting apart, which no fixed amount puts right - drift: that was it
static inline std::map<uint64_t, int> micLags(MkvReader& rd, const std::vector<uint64_t>& mics, const std::function<bool()>& stop = nullptr, bool* drift = nullptr) {
    std::map<uint64_t, int> out; if (drift) *drift = false;
    int64_t t0 = INT64_MAX, t1 = INT64_MIN; uint64_t vn = 0; for (auto& t : rd.tracks) if (t.type == 1) { vn = t.num; break; }
    for (auto& b : rd.blocks) if (b.track == vn) { t0 = std::min(t0, b.t); t1 = std::max(t1, b.t); }
    std::vector<SyncTrack> all;
    for (auto& t : rd.tracks) if (t.type == 2 && std::find(mics.begin(), mics.end(), t.num) != mics.end()) { AudioBlockDec d; if (!audioDecodable(t) || !d.init(t)) continue; const int ch = d.flac ? d.fd.ch : d.chs; if (ch >= 1 && ch <= 8 && d.rate > 0) all.push_back({&t, ch, d.rate, {}, 0, false}); }
    if (all.size() < 2 || all.size() > 6 || t1 - t0 < 3000) return out;
    const double len = (double)(t1 - t0), piece = std::min(len, 21000.0); const int n = std::max(1, std::min(6, (int)std::ceil(len / 30000)));
    struct Seen { double at, lag, score; bool exact; }; std::map<std::pair<size_t, size_t>, std::vector<Seen>> seen; std::map<std::pair<size_t, size_t>, int> unlike;
    for (int k = 0; k < n; k++) {
        const int64_t from = t0 + (int64_t)(n > 1 ? (len - piece) * k / (n - 1) : 0); std::vector<SyncTrack> env = all;
        for (size_t r = 0; r + 1 < all.size(); r++) {
            if (stop && stop()) return {};
            std::vector<SyncTrack> v(env.begin() + (ptrdiff_t)r, env.end()); findInputLags(rd, v, from, piece);
            for (size_t j = 1; j < v.size(); j++) {
                const SyncTrack& s = v[j]; float loud = 0; for (float e : s.env) loud = std::max(loud, e); float loudR = 0; for (float e : v[0].env) loudR = std::max(loudR, e);
                if (loud < 8 || loudR < 8) continue;          // (under about -54 dB all along: one of them has nothing to say here, which tells nothing)
                if (s.ok && s.score >= .6 && s.other < .8 * s.score) seen[{r, r + j}].push_back({(double)(from - t0), s.lag, s.score, s.exact}); else unlike[{r, r + j}]++;
            }
            for (size_t j = 0; j < v.size(); j++) env[r + j].env = std::move(v[j].env);
        }
    }
    for (auto& q : seen) {
        auto& s = q.second; if (s.size() <= (size_t)unlike[q.first] || (n > 1 && s.size() < 2)) continue;
        std::vector<double> l; for (auto& x : s) l.push_back(x.lag); std::sort(l.begin(), l.end()); const double med = l[l.size() / 2]; size_t near_ = 0, exact = 0; double sum = 0;
        for (auto& x : s) if (std::fabs(x.lag - med) <= .0025) { near_++; if (x.exact) { exact++; sum += x.lag; } }
        if (near_ < s.size()) {                                        // not all the same: growing steadily is drift, a stray one among many is a stray
            double mx = 0, ml = 0, xx = 0, xy = 0, yy = 0; for (auto& x : s) { mx += x.at; ml += x.lag; } mx /= s.size(); ml /= s.size(); for (auto& x : s) { xx += (x.at - mx) * (x.at - mx); xy += (x.at - mx) * (x.lag - ml); yy += (x.lag - ml) * (x.lag - ml); }
            if (s.size() >= 3 && xx > 0 && yy > 0 && xy * xy > .8 * xx * yy) { if (drift) *drift = true; continue; }
            if (near_ * 4 < s.size() * 3) continue;
        } else if (s.size() >= 3 && l.back() - l.front() > .0012) { double a = s.front().lag, b = s.back().lag; bool up = true, dn = true; for (size_t i = 1; i < s.size(); i++) { up = up && s[i].lag >= s[i - 1].lag; dn = dn && s[i].lag <= s[i - 1].lag; } if ((up || dn) && a != b && s.back().at > s.front().at) { if (drift) *drift = true; continue; } }
        const double lag = exact * 2 > near_ ? sum / exact : med; if (std::fabs(lag) < (exact * 2 > near_ ? .0008 : .004)) continue;   // (together already, as far as can be told)
        const uint64_t who = all[lag > 0 ? q.first.second : q.first.first].t->num; int& o = out[who]; o = std::max(o, (int)std::llround(std::fabs(lag) * 1e6));
    }
    return out;
}
#ifdef _WIN32
// ------------------------------------------------------------------ device-named WAVs next to a clip (for Resolve & co.)
// Editors show audio tracks inside a video file under the video's name. Resolve shows a WAV's own name, and its iXML track
// names, on the timeline - so each audio track is also saved as "<clip> (N <device>).wav": same start and length as the
// video (drop them in together and they line up), the track's own rate and channels, 16-bit PCM, with the device name in
// iXML too. Dates copied from the clip. Returns how many were written; skips tracks it can't read (and existing files).
static inline std::wstring wavSafeName(const std::wstring& n) {
    std::wstring o; for (wchar_t c : n) o.push_back(wcschr(L"\\/:*?\"<>|", c) || c < 32 ? L'_' : c);
    while (!o.empty() && (o.back() == L' ' || o.back() == L'.')) o.pop_back();
    return o.size() > 80 ? o.substr(0, 80) : o;
}
// list (optional): every track's WAV (made now or before) with its device name, in track order
// a clip's video frame rate and length in seconds (0 when it isn't a readable .mkv)
static inline void clipFpsLen(const std::wstring& clip, double& fps, double& sec) {
    fps = sec = 0; MkvReader rd; if (!rd.open(clip.c_str())) return;
    uint64_t vnum = 0; double fdur = 0; for (auto& t : rd.tracks) if (t.type == 1) { vnum = t.num; fdur = t.defDur ? t.defDur / 1e6 : 0; break; }
    int64_t t0 = INT64_MAX, t1 = INT64_MIN, n = 0; for (auto& b : rd.blocks) if (b.track == vnum) { t0 = std::min(t0, b.t); t1 = std::max(t1, b.t); n++; }
    if (n < 2) return;
    fps = fdur > 0 ? 1000.0 / fdur : (n - 1) * 1000.0 / (double)(t1 - t0);
    sec = ((double)(t1 - t0) + 1000.0 / fps) / 1000.0;
}
// inputs: device names (UTF-8) of mic inputs; their tracks are lined up with the earliest of them (the outputs aren't touched).
// syncInfo: what was moved, for the status line
static inline int writeTrackWavs(const std::wstring& clip, std::wstring& err, bool overwrite = false, std::vector<std::pair<std::wstring, std::wstring>>* list = nullptr,
                                 const std::vector<std::string>* inputs = nullptr, std::wstring* syncInfo = nullptr, const std::wstring& outRoot = L"",
                                 double cutFrom = 0, double cutLen = 0) {   // cutLen > 0: only [cutFrom, cutFrom + cutLen) s of the clip (a trimmed timeline clip)
    MkvReader rd; if (!rd.open(clip.c_str())) { err = L"can't read the clip"; return 0; }
    int64_t t0 = INT64_MAX, t1 = INT64_MIN; uint64_t vnum = 0; double fdur = 0;
    for (auto& t : rd.tracks) if (t.type == 1) { vnum = t.num; fdur = t.defDur ? t.defDur / 1e6 : 0; break; }
    for (auto& b : rd.blocks) if (b.track == vnum) { t0 = std::min(t0, b.t); t1 = std::max(t1, b.t); }
    if (t0 == INT64_MAX) { err = L"no video"; return 0; }
    if (fdur <= 0) fdur = 1000.0 / 60.0;
    const double lenMs = (double)(t1 - t0) + fdur;
    std::wstring base = clip; { size_t sl = base.find_last_of(L"\\/"), dot = base.find_last_of(L'.'); if (dot != std::wstring::npos && (sl == std::wstring::npos || dot > sl)) base = base.substr(0, dot); }
    // they go into an "Audio tracks" folder next to the clip (the video folder stays clean); ones an earlier version put right
    // next to the clip are moved there
    std::wstring dir, stem = base; { size_t sl = base.find_last_of(L"\\/"); if (sl != std::wstring::npos) { dir = base.substr(0, sl + 1); stem = base.substr(sl + 1); } }
    // outRoot set (To DaVinci): <outRoot>\<clip name>\, made only when needed and cleaned up by Clipper; else "Audio tracks" next to the clip
    const bool tempOut = !outRoot.empty();
    const std::wstring sub = tempOut ? outRoot + L"\\" + stem : dir + L"Audio tracks";
    WIN32_FILE_ATTRIBUTE_DATA fa{}; const bool haveTimes = GetFileAttributesExW(clip.c_str(), GetFileExInfoStandard, &fa) != 0;
    std::map<uint64_t, int64_t> shiftOf;                                 // track -> samples moved earlier
    if (inputs && inputs->size() >= 1) {
        std::vector<SyncTrack> st;
        for (auto& t : rd.tracks) if (t.type == 2 && !t.name.empty() && std::find(inputs->begin(), inputs->end(), t.name) != inputs->end()) {
            AudioBlockDec d; if (!d.init(t)) continue; const int ch = d.flac ? d.fd.ch : d.chs; if (ch < 1 || ch > 8) continue;
            st.push_back({&t, ch, d.rate, {}, 0, false});
        }
        if (st.size() >= 2) {
            findInputLags(rd, st, t0, lenMs);
            double mn = 0; for (auto& q : st) if (q.ok) mn = std::min(mn, q.lag);
            for (auto& q : st) if (q.ok) {
                const int64_t sh = std::llround((q.lag - mn) * q.rate); if (sh <= 0) continue;
                shiftOf[q.t->num] = sh;
                if (syncInfo) { std::wstring nm; { int k = MultiByteToWideChar(CP_UTF8, 0, q.t->name.c_str(), (int)q.t->name.size(), nullptr, 0); nm.resize((size_t)k); if (k) MultiByteToWideChar(CP_UTF8, 0, q.t->name.c_str(), (int)q.t->name.size(), &nm[0], k); }
                                *syncInfo += (syncInfo->empty() ? L"" : L", ") + nm + L" moved " + std::to_wstring((long long)std::llround(sh * 1000.0 / q.rate)) + L" ms earlier"; }
            }
            if (syncInfo) for (size_t k = 1; k < st.size(); k++) if (!st[k].ok) {
                std::wstring nm; { int kk = MultiByteToWideChar(CP_UTF8, 0, st[k].t->name.c_str(), (int)st[k].t->name.size(), nullptr, 0); nm.resize((size_t)kk); if (kk) MultiByteToWideChar(CP_UTF8, 0, st[k].t->name.c_str(), (int)st[k].t->name.size(), &nm[0], kk); }
                wchar_t sc[32]; swprintf(sc, 32, L"%.2f", st[k].score);
                *syncInfo += (syncInfo->empty() ? L"" : L", ") + nm + L" not matched to " + [&] { std::wstring w; int kk = MultiByteToWideChar(CP_UTF8, 0, st[0].t->name.c_str(), (int)st[0].t->name.size(), nullptr, 0); w.resize((size_t)kk); if (kk) MultiByteToWideChar(CP_UTF8, 0, st[0].t->name.c_str(), (int)st[0].t->name.size(), &w[0], kk); return w; }() + L" (match " + sc + L", needs 0.25 - too little sound in common?), left as recorded"; }
        }
    }
    int n = 0, idx = 0;
    for (auto& t : rd.tracks) {
        if (t.type != 2) continue;
        idx++;
        const int64_t shift = shiftOf.count(t.num) ? shiftOf[t.num] : 0;
        AudioBlockDec d; if (!d.init(t)) continue;
        std::wstring dev; { int k = MultiByteToWideChar(CP_UTF8, 0, t.name.c_str(), (int)t.name.size(), nullptr, 0); dev.resize((size_t)k); if (k) MultiByteToWideChar(CP_UTF8, 0, t.name.c_str(), (int)t.name.size(), &dev[0], k); }
        if (dev.empty()) dev = L"Track " + std::to_wstring(idx);
        // "(N device)": square brackets read as image-sequence frame numbers in Resolve
        const bool cut = cutLen > 0 && (cutFrom > 0.0005 || std::fabs(cutLen * 1000.0 - lenMs) > 2.0);
        std::wstring cutTag; if (cut) { wchar_t ct[64]; swprintf(ct, 64, L" cut %.3fs-%.3fs", cutFrom, cutFrom + cutLen); cutTag = ct; }
        const std::wstring leaf = stem + L" (" + std::to_wstring(idx) + L" " + wavSafeName(dev) + L")" + cutTag + L".wav", out = sub + L"\\" + leaf, old = dir + leaf;
        if (tempOut) SHCreateDirectoryExW(nullptr, sub.c_str(), nullptr); else CreateDirectoryW(sub.c_str(), nullptr);
        if (!tempOut) { const std::wstring br = stem + L" [" + std::to_wstring(idx) + L" " + wavSafeName(dev) + L"].wav";   // earlier names (ours): gone
          DeleteFileW((sub + L"\\" + br).c_str()); DeleteFileW((dir + br).c_str()); }
        if (!tempOut && !shift && GetFileAttributesW(old.c_str()) != INVALID_FILE_ATTRIBUTES && GetFileAttributesW(out.c_str()) == INVALID_FILE_ATTRIBUTES) { if (MoveFileExW(old.c_str(), out.c_str(), 0)) n++; if (list) list->push_back({out, dev}); continue; }
        if (!overwrite && !shift && GetFileAttributesW(out.c_str()) != INVALID_FILE_ATTRIBUTES) { if (list) list->push_back({out, dev}); continue; }
        const int rate = d.rate, ch = d.flac ? d.fd.ch : d.chs;
        if (ch < 1 || ch > 8) continue;
        const int64_t total = cut ? (int64_t)std::llround(cutLen * rate) : (int64_t)std::llround(lenMs * rate / 1000.0);
        const int64_t from = cut ? (int64_t)std::llround(cutFrom * rate) : 0;
        std::string ix = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><BWFXML><IXML_VERSION>1.5</IXML_VERSION><TRACK_LIST><TRACK_COUNT>" + std::to_string(ch) + "</TRACK_COUNT>";
        std::string nm8; { std::string s0 = t.name.empty() ? "Track " + std::to_string(idx) : t.name; for (char c : s0) { if (c == '<') nm8 += "&lt;"; else if (c == '>') nm8 += "&gt;"; else if (c == '&') nm8 += "&amp;"; else nm8 += c; } }
        for (int c = 0; c < ch; c++) ix += "<TRACK><CHANNEL_INDEX>" + std::to_string(c + 1) + "</CHANNEL_INDEX><INTERLEAVE_INDEX>" + std::to_string(c + 1) + "</INTERLEAVE_INDEX><NAME>" + nm8 + (ch == 2 ? (c ? " R" : " L") : "") + "</NAME></TRACK>";
        ix += "</TRACK_LIST></BWFXML>"; if (ix.size() & 1) ix.push_back(' ');
        const std::wstring part = out + L".part";
        FILE* f = _wfopen(part.c_str(), L"wb"); if (!f) { err = tempOut ? L"can't write to " + sub : L"can't write next to the clip"; continue; }
        setvbuf(f, nullptr, _IOFBF, 1 << 20);
        auto u32 = [&](uint32_t v) { fwrite(&v, 4, 1, f); }; auto u16 = [&](uint16_t v) { fwrite(&v, 2, 1, f); };
        const uint64_t dataBytes = (uint64_t)total * ch * 2; if (dataBytes > 0xF0000000ull) { fclose(f); DeleteFileW(part.c_str()); continue; }
        fwrite("RIFF", 1, 4, f); u32((uint32_t)(4 + 8 + 16 + 8 + ix.size() + 8 + dataBytes)); fwrite("WAVE", 1, 4, f);
        fwrite("fmt ", 1, 4, f); u32(16); u16(1); u16((uint16_t)ch); u32((uint32_t)rate); u32((uint32_t)(rate * ch * 2)); u16((uint16_t)(ch * 2)); u16(16);
        fwrite("iXML", 1, 4, f); u32((uint32_t)ix.size()); fwrite(ix.data(), 1, ix.size(), f);
        fwrite("data", 1, 4, f); u32((uint32_t)dataBytes);
        std::vector<int16_t> zero(4096 * ch, 0);
        bool ok = trackPcmStream(rd, t, ch, rate, t0, total, shift + from, [&](const int16_t* x, int64_t k) {   // the end is padded with silence
            return fwrite(x ? x : zero.data(), 2, (size_t)(k * ch), f) == (size_t)(k * ch); });
        ok = fclose(f) == 0 && ok;
        if (!ok || !MoveFileExW(part.c_str(), out.c_str(), MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(part.c_str()); err = L"write failed (disk full?)"; continue; }
        if (haveTimes) { HANDLE h = CreateFileW(out.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
                         if (h != INVALID_HANDLE_VALUE) { SetFileTime(h, &fa.ftCreationTime, nullptr, &fa.ftLastWriteTime); CloseHandle(h); } }
        if (list) list->push_back({out, dev});
        n++;
    }
    return n;
}
#endif
