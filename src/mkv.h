// mkv.h - tiny Matroska muxer for HEVC + raw PCM audio tracks. No dependencies.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <memory>
#include <algorithm>
#include <random>
#include <functional>
#include "flac.h"
#include "audioconv.h"

#ifdef _WIN32
#define MKV_FSEEK _fseeki64
#define MKV_FTELL _ftelli64
#else
#define MKV_FSEEK fseeko
#define MKV_FTELL ftello
#endif

// ---- encoded data containers (shared between capture threads and the saver) ----
struct VPkt { int64_t idx; bool key; std::vector<uint8_t> d; uint64_t off = 0; uint32_t size = 0; }; // HEVC length-prefixed NALs; idx = PTS frame index, packets kept in decode order. off/size: location in disk ring
struct APkt { int64_t start; std::vector<int16_t> d; uint64_t off = 0; uint32_t bytes = 0;     // interleaved s16le, start = sample index
              int64_t frames(int ch) const { return (int64_t)(d.empty() ? bytes / 2 : d.size()) / ch; } };

// ---- Annex B -> 4-byte length-prefixed NAL units ----
// the next 00 00 01. Only its last byte is looked at first, three bytes at a time: a byte over 1 there rules out all three places
// it could end, and coded video is nearly all such bytes.
static inline size_t mkv_findsc(const uint8_t* p, size_t n, size_t from) {
    for (size_t e = from + 2; e < n;) {
        const uint8_t c = p[e];
        if (c > 1) e += 3;
        else if (c == 0) e++;
        else { if (p[e - 1] == 0 && p[e - 2] == 0) return e - 2; e += 3; }
    }
    return n;
}
template <class F> static inline void mkv_each_nal(const uint8_t* p, size_t n, F f) {
    size_t s = mkv_findsc(p, n, 0);
    while (s < n) {
        size_t b = s + 3, e = mkv_findsc(p, n, b), end = e;
        while (end > b && p[end - 1] == 0) end--;
        if (end > b) f(p + b, end - b);
        s = e;
    }
}
static inline void mkv_annexb_to_len(const uint8_t* p, size_t n, std::vector<uint8_t>& o) {
    // (a 3-byte start code grows by one: at most n / 4 of them)
    o.resize(n + n / 4 + 16); uint8_t* w = o.data();
    mkv_each_nal(p, n, [&](const uint8_t* q, size_t l) {
        w[0] = uint8_t(l >> 24); w[1] = uint8_t(l >> 16); w[2] = uint8_t(l >> 8); w[3] = uint8_t(l);
        memcpy(w + 4, q, l); w += 4 + l;
    });
    o.resize((size_t)(w - o.data()));
}

// ---- build HEVCDecoderConfigurationRecord (hvcC) from Annex B VPS/SPS/PPS ----
static inline std::vector<uint8_t> mkv_build_hvcc(const uint8_t* p, size_t n, int chroma = 1) {
    std::vector<std::vector<uint8_t>> nal[3]; // vps, sps, pps
    mkv_each_nal(p, n, [&](const uint8_t* q, size_t l) {
        if (l < 3) return;
        int t = (q[0] >> 1) & 0x3F;
        if (t >= 32 && t <= 34) nal[t - 32].emplace_back(q, q + l);
    });
    std::vector<uint8_t> o;
    if (nal[1].empty()) return o;
    // unescape SPS rbsp (skip 2-byte NAL header)
    const auto& sps = nal[1][0];
    std::vector<uint8_t> r; int z = 0;
    for (size_t i = 2; i < sps.size() && r.size() < 16; i++) {
        if (z >= 2 && sps[i] == 3) { z = 0; continue; }
        z = sps[i] == 0 ? z + 1 : 0;
        r.push_back(sps[i]);
    }
    if (r.size() < 13) return o;
    int subLayers = ((r[0] >> 1) & 7) + 1, nested = r[0] & 1;
    o.push_back(1);
    o.push_back(r[1]);                                  // profile_space/tier/profile_idc
    o.insert(o.end(), r.begin() + 2, r.begin() + 6);    // compatibility flags
    o.insert(o.end(), r.begin() + 6, r.begin() + 12);   // constraint flags
    o.push_back(r[12]);                                 // level
    o.push_back(0xF0); o.push_back(0x00);               // min_spatial_segmentation
    o.push_back(0xFC);                                  // parallelismType
    o.push_back((uint8_t)(0xFC | (chroma & 3)));        // chroma: 1 = 4:2:0, 3 = 4:4:4
    o.push_back(0xF8); o.push_back(0xF8);               // 8-bit
    o.push_back(0); o.push_back(0);                     // avgFrameRate
    o.push_back(uint8_t((subLayers << 3) | (nested << 2) | 3)); // lengthSizeMinusOne = 3
    uint8_t arrays = 0; for (auto& a : nal) if (!a.empty()) arrays++;
    o.push_back(arrays);
    for (int i = 0; i < 3; i++) {
        if (nal[i].empty()) continue;
        o.push_back(uint8_t(0x80 | (32 + i)));
        o.push_back(uint8_t(nal[i].size() >> 8)); o.push_back(uint8_t(nal[i].size()));
        for (auto& u : nal[i]) {
            o.push_back(uint8_t(u.size() >> 8)); o.push_back(uint8_t(u.size()));
            o.insert(o.end(), u.begin(), u.end());
        }
    }
    return o;
}

// ---- EBML writer ----
struct EB {
    std::vector<uint8_t> b;
    void raw(const void* p, size_t n) { auto q = (const uint8_t*)p; b.insert(b.end(), q, q + n); }
    void id(uint32_t v) { int n = v >= 0x1000000 ? 4 : v >= 0x10000 ? 3 : v >= 0x100 ? 2 : 1; for (int i = n - 1; i >= 0; i--) b.push_back(uint8_t(v >> (8 * i))); }
    void vint(uint64_t s) { int n = 1; while (n < 8 && s >= (1ull << (7 * n)) - 1) n++; uint64_t v = s | (1ull << (7 * n)); for (int i = n - 1; i >= 0; i--) b.push_back(uint8_t(v >> (8 * i))); }
    void u(uint32_t i, uint64_t v) { int n = 1; while (n < 8 && (v >> (8 * n))) n++; id(i); vint(n); for (int k = n - 1; k >= 0; k--) b.push_back(uint8_t(v >> (8 * k))); }
    void f(uint32_t i, double v) { uint64_t x; memcpy(&x, &v, 8); id(i); vint(8); for (int k = 7; k >= 0; k--) b.push_back(uint8_t(x >> (8 * k))); }
    void s(uint32_t i, const std::string& v) { id(i); vint(v.size()); raw(v.data(), v.size()); }
    void bin(uint32_t i, const std::vector<uint8_t>& v) { id(i); vint(v.size()); raw(v.data(), v.size()); }
    void el(uint32_t i, const EB& c) { id(i); vint(c.b.size()); raw(c.b.data(), c.b.size()); }
};

struct MkvAudioTrack { std::string name; int rate = 48000, ch = 2; bool flac = true; std::vector<std::shared_ptr<APkt>> pk; };

struct MkvJob {
    int w = 0, h = 0, fps = 60;
    std::vector<uint8_t> hvcc;                  // CodecPrivate: hvcC, or avcC when avc
    bool avc = false;                           // H.264 instead of HEVC
    std::vector<std::shared_ptr<VPkt>> video;   // must start with a keyframe
    std::vector<MkvAudioTrack> audio;
    bool mixAudio = false;
    std::string comment;
    std::vector<uint8_t> cursorBlob;            // exact mouse cursor positions/images (for frame blending); stored as an attachment
    // If set, packet data lives outside RAM (disk ring): load(off, size, dst) must fill dst and return false if unavailable.
    std::function<bool(uint64_t, uint32_t, void*)> load;
};

// Writes the clip. Returns true on success. Memory use is one packet / one audio frame regardless of clip length.
static inline bool mkv_write(const MkvJob& j, FILE* fp) {
    if (j.video.empty() || !j.video.front()->key || j.fps <= 0 || !fp) return false;
    const int64_t v0 = j.video.front()->idx; // first packet is the keyframe (decode order)
    int64_t v1 = v0 + 1;
    for (auto& v : j.video) v1 = std::max(v1, v->idx + 1); // frame range [v0, v1)
    const int fps = j.fps;
    std::mt19937_64 rng{std::random_device{}()};
    auto uid = [&] { uint64_t x; do x = rng() >> 8; while (!x); return x; };

    // t = presentation time (ms), st = interleave/sort time (decode time for video, so B-frames stay in decode order)
    struct Blk { int64_t t, st; uint32_t track; bool key; const VPkt* v; int64_t ai; };
    std::vector<Blk> blk; blk.reserve(j.video.size() * 2);
    {
        std::vector<int64_t> pts; pts.reserve(j.video.size());
        for (auto& v : j.video) pts.push_back(v->idx);
        std::sort(pts.begin(), pts.end());
        // A picture from before the clip's first keyframe refers to frames that aren't in the clip (an encoder with open groups puts
        // them right after it): it would show as a grey or smeared first moment, at a time before the clip. And no two pictures
        // share a time: players drop one of them or stall.
        int64_t prevPts = INT64_MIN; std::vector<int64_t> twice; for (int64_t t : pts) { if (t == prevPts) twice.push_back(t); prevPts = t; }
        std::vector<char> shown(twice.size(), 0);
        for (size_t k = 0; k < j.video.size(); k++) {
            if (j.video[k]->idx < v0) continue;
            if (!twice.empty()) { const auto it = std::lower_bound(twice.begin(), twice.end(), j.video[k]->idx); if (it != twice.end() && *it == j.video[k]->idx && shown[(size_t)(it - twice.begin())]++) continue; }
            // (1.48: rounded, not cut down - above 500 fps a cut-down millisecond put a frame nearer its neighbour's number
            // than its own when it was read back; rounded, every frame up to 1000 fps keeps its own exact number)
            blk.push_back({((j.video[k]->idx - v0) * 1000 + fps / 2) / fps, ((pts[k] - v0) * 1000 + fps / 2) / fps, 1, j.video[k]->key, j.video[k].get(), 0});
        }
    }
    struct AState { int64_t s0 = 0, total = 0, step = 4096; size_t ci = 0, cachedIdx = SIZE_MAX; std::vector<int16_t> cache, pcm; std::vector<uint8_t> out; std::vector<uint8_t> priv; };
    const bool mix = j.mixAudio && j.audio.size() > 1;
    const size_t outputs = mix ? 1 : j.audio.size();
    if (mix) for (const auto& t : j.audio)
        if (t.rate != 48000 || t.ch != 2) return false; // Recorder's normalized format
    AcLimiter lim; lim.init(48000, 32767.f); std::vector<int> sum; int64_t mixAt = 0; size_t skipMix = lim.delay();
    std::vector<AState> as(j.audio.size());
    for (size_t a = 0; a < outputs; a++) {
        const auto& t = j.audio[a]; auto& st = as[a];
        st.s0 = v0 * t.rate / fps; if (a == 0) mixAt = st.s0; st.total = v1 * t.rate / fps - st.s0;
        st.step = t.flac ? 4096 : std::max(1, t.rate / 20);
        if (t.flac) st.priv = flac_header(t.rate, t.ch, (uint64_t)st.total);
        for (int64_t s = 0, k = 0; s < st.total; s += st.step, k++) { int64_t tm = (s * 1000 + t.rate / 2) / t.rate; blk.push_back({tm, tm, uint32_t(2 + a), true, nullptr, k}); }
    }
    std::stable_sort(blk.begin(), blk.end(), [](const Blk& x, const Blk& y) { return x.st < y.st; });

    // gather samples [from, from+n) of track a (requests are monotonic), gaps stay silent
    auto gather = [&](size_t a, int64_t from, int n) -> bool {
        const auto& t = j.audio[a]; auto& st = as[a];
        st.pcm.assign((size_t)n * t.ch, 0);
        for (size_t i = st.ci; i < t.pk.size(); i++) {
            const auto& c = t.pk[i];
            int64_t b = c->start, e = b + c->frames(t.ch);
            if (e <= from) { if (i == st.ci) st.ci++; continue; }
            if (b >= from + n) break;
            const int16_t* src = c->d.data();
            if (c->d.empty()) {
                if (!j.load) return false;
                if (st.cachedIdx != i) { st.cache.resize(c->bytes / 2); if (!j.load(c->off, c->bytes, st.cache.data())) return false; st.cachedIdx = i; }
                src = st.cache.data();
            }
            int64_t cb = std::max(b, from), ce = std::min(e, from + n);
            memcpy(&st.pcm[(size_t)(cb - from) * t.ch], src + (cb - b) * t.ch, (size_t)(ce - cb) * t.ch * 2);
        }
        return true;
    };

    // EBML header
    EB hd, e;
    e.u(0x4286, 1); e.u(0x42F7, 1); e.u(0x42F2, 4); e.u(0x42F3, 8); e.s(0x4282, "matroska"); e.u(0x4287, 4); e.u(0x4285, 2);
    hd.el(0x1A45DFA3, e);
    // Segment with 8-byte size placeholder
    hd.id(0x18538067); size_t segSizeOff = hd.b.size();
    for (int i = 0; i < 8; i++) hd.b.push_back(i ? 0 : 1);
    int64_t base = MKV_FTELL(fp);
    if (fwrite(hd.b.data(), 1, hd.b.size(), fp) != hd.b.size()) return false;
    const int64_t segData = base + (int64_t)hd.b.size();
    // Reserve 128 bytes for SeekHead (Void)
    const int64_t seekPos = MKV_FTELL(fp);
    { uint8_t v[128] = {0xEC, 0xFE}; fwrite(v, 1, 128, fp); }

    // Info
    const int64_t infoPos = MKV_FTELL(fp) - segData;
    { EB i, o; i.u(0x2AD7B1, 1000000); i.s(0x4D80, "Clipper"); i.s(0x5741, "Clipper");
      i.f(0x4489, double(v1 - v0) * 1000.0 / fps); o.el(0x1549A966, i); fwrite(o.b.data(), 1, o.b.size(), fp); }

    // Tracks
    const int64_t tracksPos = MKV_FTELL(fp) - segData;
    { EB tr, o;
      { EB te, vi, co;
        te.u(0xD7, 1); te.u(0x73C5, uid()); te.u(0x83, 1); te.s(0x86, j.avc ? "V_MPEG4/ISO/AVC" : "V_MPEGH/ISO/HEVC");
        te.bin(0x63A2, j.hvcc); te.u(0x9C, 0); te.u(0x88, 1); te.s(0x22B59C, "und");
        te.u(0x23E383, 1000000000ull / fps);
        vi.u(0xB0, j.w); vi.u(0xBA, j.h);
        co.u(0x55B1, 1); co.u(0x55B9, 1); co.u(0x55BA, 1); co.u(0x55BB, 1);
        vi.el(0x55B0, co); te.el(0xE0, vi); tr.el(0xAE, te); }
      for (size_t a = 0; a < outputs; a++) {
        const auto& t = j.audio[a];
        EB te, au;
        te.u(0xD7, 2 + a); te.u(0x73C5, uid()); te.u(0x83, 2); te.s(0x86, t.flac ? "A_FLAC" : "A_PCM/INT/LIT");
        if (t.flac) te.bin(0x63A2, as[a].priv);
        te.u(0x9C, 0); te.u(0x88, a == 0 ? 1 : 0); te.s(0x22B59C, "und");
        if (mix) te.s(0x536E, "Clip mix"); else if (!t.name.empty()) te.s(0x536E, t.name);
        au.f(0xB5, t.rate); au.u(0x9F, t.ch); au.u(0x6264, 16);
        te.el(0xE1, au); tr.el(0xAE, te);
      }
      o.el(0x1654AE6B, tr); fwrite(o.b.data(), 1, o.b.size(), fp); }

    // Clusters (streamed straight to the file; size patched afterwards)
    std::vector<std::pair<int64_t, int64_t>> cues; // time, cluster pos
    std::vector<uint8_t> scratch;
    int64_t clT = -1, clSizePos = 0;
    auto endCluster = [&]() -> bool {
        if (clT < 0) return true;
        int64_t endp = MKV_FTELL(fp); uint64_t sz = (uint64_t)(endp - clSizePos - 8);
        uint8_t v[8]; v[0] = 1; for (int i = 1; i < 8; i++) v[i] = uint8_t(sz >> (8 * (7 - i)));
        if (MKV_FSEEK(fp, clSizePos, SEEK_SET) != 0) return false; fwrite(v, 1, 8, fp); if (MKV_FSEEK(fp, endp, SEEK_SET) != 0) return false;
        clT = -1; return !ferror(fp);
    };
    for (auto& b : blk) {
        bool vkey = b.track == 1 && b.key;
        if (clT < 0 || vkey || b.st - clT > 30000) {
            if (!endCluster()) return false;
            clT = b.t;
            int64_t pos = MKV_FTELL(fp);
            if (vkey) cues.push_back({b.t, pos - segData});
            EB o; o.id(0x1F43B675); clSizePos = pos + (int64_t)o.b.size();
            for (int i = 0; i < 8; i++) o.b.push_back(0);
            o.u(0xE7, (uint64_t)clT);
            fwrite(o.b.data(), 1, o.b.size(), fp);
        }
        const uint8_t* data; size_t n;
        if (b.track == 1) {
            if (!b.v->d.empty()) { data = b.v->d.data(); n = b.v->d.size(); }
            else {                                           // fetch from the disk buffer
                if (!j.load) return false;
                scratch.resize(b.v->size);
                if (!j.load(b.v->off, b.v->size, scratch.data())) return false;
                data = scratch.data(); n = scratch.size();
            }
        } else {                                             // audio: gather + encode this frame now
            size_t a = b.track - 2; const auto& t = j.audio[a]; auto& st = as[a];
            int64_t s = b.ai * st.step; int cnt = (int)std::min<int64_t>(st.step, st.total - s);
            if (!mix) { if (!gather(a, st.s0 + s, cnt)) return false; }
            else {                                           // every track summed, then the limiter (it looks 5 ms ahead: that much more is read)
                const int64_t upTo = st.s0 + s + cnt + (int64_t)lim.delay(); const int more = (int)(upTo - mixAt);
                sum.assign((size_t)more * 2, 0);
                for (size_t k = 0; k < as.size(); ++k) {
                    if (!gather(k, mixAt, more)) return false;
                    for (size_t i = 0; i < sum.size(); i++) sum[i] += as[k].pcm[i];
                }
                mixAt = upTo; st.pcm.clear();
                for (int i = 0; i < more; i++) {
                    float l, r; lim.step((float)sum[(size_t)i * 2], (float)sum[(size_t)i * 2 + 1], l, r);
                    if (skipMix > 0) { skipMix--; continue; }
                    st.pcm.push_back((int16_t)std::max(-32768.f, std::min(32767.f, std::rint(l)))); st.pcm.push_back((int16_t)std::max(-32768.f, std::min(32767.f, std::rint(r))));
                }
            }
            if (t.flac) { flac_frame(st.out, st.pcm.data(), cnt, t.ch, (uint32_t)b.ai, t.rate); data = st.out.data(); n = st.out.size(); }
            else { data = (const uint8_t*)st.pcm.data(); n = st.pcm.size() * 2; }
        }
        EB tn, h; tn.vint(b.track);
        h.id(0xA3); h.vint(tn.b.size() + 3 + n); h.raw(tn.b.data(), tn.b.size());
        int16_t rel = int16_t(b.t - clT);
        h.b.push_back(uint8_t(rel >> 8)); h.b.push_back(uint8_t(rel)); h.b.push_back(b.key ? 0x80 : 0x00);
        fwrite(h.b.data(), 1, h.b.size(), fp);
        if (fwrite(data, 1, n, fp) != n) return false;
    }
    if (!endCluster()) return false;

    // Attachments: cursor data for Clipper's frame blending (media players ignore attachments)
    if (!j.cursorBlob.empty()) {
        EB af, at, o;
        af.s(0x466E, "clipper-cursor.bin"); af.s(0x4660, "application/x-clipper-cursor"); af.bin(0x465C, j.cursorBlob); af.u(0x46AE, uid());
        at.el(0x61A7, af); o.el(0x1941A469, at);
        if (fwrite(o.b.data(), 1, o.b.size(), fp) != o.b.size()) return false;
    }
    // Cues
    int64_t tagsPos = -1;
    if (!j.comment.empty()) {
        tagsPos = MKV_FTELL(fp) - segData;
        EB tg, t, tgt, st, o; tgt.u(0x68CA, 50); t.el(0x63C0, tgt);
        st.s(0x45A3, "COMMENT"); st.s(0x4487, j.comment.c_str()); t.el(0x67C8, st);
        tg.el(0x7373, t); o.el(0x1254C367, tg);
        if (fwrite(o.b.data(),1,o.b.size(),fp)!=o.b.size()) return false;
    }
    const int64_t cuesPos = MKV_FTELL(fp) - segData;
    { EB c, o;
      for (auto& q : cues) { EB cp, tp; cp.u(0xB3, q.first); tp.u(0xF7, 1); tp.u(0xF1, q.second); cp.el(0xB7, tp); c.el(0xBB, cp); }
      o.el(0x1C53BB6B, c); fwrite(o.b.data(), 1, o.b.size(), fp); }

    const int64_t end = MKV_FTELL(fp); if (end < segData || ferror(fp)) return false;
    // patch Segment size
    { uint64_t sz = end - segData; uint8_t v[8]; v[0] = 1; for (int i = 1; i < 8; i++) v[i] = uint8_t(sz >> (8 * (7 - i)));
      if (MKV_FSEEK(fp, base + segSizeOff, SEEK_SET) != 0) return false; fwrite(v, 1, 8, fp); }
    // SeekHead into reserved space
    { EB sh, o;
      auto seek = [&](uint32_t idv, int64_t pos) { EB s, idb; idb.id(idv); s.bin(0x53AB, idb.b); s.u(0x53AC, pos); sh.el(0x4DBB, s); };
      seek(0x1549A966, infoPos); seek(0x1654AE6B, tracksPos); seek(0x1C53BB6B, cuesPos); if (tagsPos >= 0) seek(0x1254C367, tagsPos);
      o.el(0x114D9B74, sh);
      size_t rem = 128 - o.b.size(); o.b.push_back(0xEC); o.b.push_back(uint8_t(0x80 | (rem - 2))); o.b.resize(128, 0);
      if (MKV_FSEEK(fp, seekPos, SEEK_SET) != 0) return false; fwrite(o.b.data(), 1, 128, fp); }
    if (MKV_FSEEK(fp, end, SEEK_SET) != 0) return false;
    return !ferror(fp);
}

// ---- a comment inside a finished Clipper .mkv (Windows Explorer shows it under Properties > Details > Comments). Appends a Tags
// element (COMMENT) at the end, grows the Segment and adds it to the SeekHead in the 128 bytes every Clipper writer reserves at the
// start. Only for files laid out like that (EBML header, Segment with an 8-byte size, SeekHead / Void first): anything else is
// left alone. utf8: the text.
static inline bool mkv_add_comment_fp(FILE* fp, const std::string& utf8) {
    if (!fp) return false;
    bool ok = false;
    do {
        uint8_t h[64]; if (fread(h, 1, sizeof h, fp) != sizeof h) break;
        auto vlen = [](uint8_t b) { int n = 1; while (n <= 8 && !(b & (0x80 >> (n - 1)))) n++; return n; };
        if (!(h[0] == 0x1A && h[1] == 0x45 && h[2] == 0xDF && h[3] == 0xA3)) break;
        int n = vlen(h[4]); if (n > 8) break;
        uint64_t esz = h[4] & (0xFF >> n); for (int i = 1; i < n; i++) esz = (esz << 8) | h[4 + i];
        const int64_t segOff = 4 + n + (int64_t)esz;                       // Segment ID
        uint8_t s[12]; MKV_FSEEK(fp, segOff, SEEK_SET); if (fread(s, 1, 12, fp) != 12) break;
        if (!(s[0] == 0x18 && s[1] == 0x53 && s[2] == 0x80 && s[3] == 0x67 && s[4] == 0x01)) break;   // 8-byte size
        const int64_t segSizeOff = segOff + 4, segData = segOff + 12;
        uint8_t sh[128]; MKV_FSEEK(fp, segData, SEEK_SET); if (fread(sh, 1, 128, fp) != 128) break;
        // existing seeks (SeekHead 0x114D9B74 at the start of the 128 bytes; a bare Void: none yet)
        std::vector<std::pair<std::vector<uint8_t>, uint64_t>> seeks;
        if (sh[0] == 0x11 && sh[1] == 0x4D && sh[2] == 0x9B && sh[3] == 0x74) {
            int m = vlen(sh[4]); uint64_t len = sh[4] & (0xFF >> m); for (int i = 1; i < m; i++) len = (len << 8) | sh[4 + i];
            size_t p = 4 + m, e = std::min<size_t>(128, p + (size_t)len);
            while (p + 3 < e && sh[p] == 0x4D && sh[p + 1] == 0xBB) {   // Seek
                int m2 = vlen(sh[p + 2]); uint64_t l2 = sh[p + 2] & (0xFF >> m2); for (int i = 1; i < m2; i++) l2 = (l2 << 8) | sh[p + 2 + i];
                size_t q = p + 2 + m2, qe = std::min<size_t>(e, q + (size_t)l2); std::vector<uint8_t> id; uint64_t pos = 0;
                while (q + 2 < qe) {
                    const bool isId = sh[q] == 0x53 && sh[q + 1] == 0xAB, isPos = sh[q] == 0x53 && sh[q + 1] == 0xAC;
                    int m3 = vlen(sh[q + 2]); uint64_t l3 = sh[q + 2] & (0xFF >> m3); for (int i = 1; i < m3; i++) l3 = (l3 << 8) | sh[q + 2 + i];
                    size_t d = q + 2 + m3; if (d + l3 > qe) break;
                    if (isId) id.assign(sh + d, sh + d + l3); else if (isPos) { pos = 0; for (size_t i = 0; i < l3; i++) pos = (pos << 8) | sh[d + i]; }
                    q = d + (size_t)l3;
                }
                if (!id.empty() && !(id.size() == 4 && id[0] == 0x12 && id[1] == 0x54 && id[2] == 0xC3 && id[3] == 0x67)) seeks.push_back({id, pos});   // (an older Tags entry is replaced)
                p = qe;
            }
        } else if (sh[0] != 0xEC) break;
        // the Tags element, at the end
        MKV_FSEEK(fp, 0, SEEK_END); const int64_t end = MKV_FTELL(fp);
        std::string txt = utf8.size() > 60000 ? utf8.substr(0, 60000) : utf8;
        EB tg, t, tgt, st, o; tgt.u(0x68CA, 50); t.el(0x63C0, tgt); st.s(0x45A3, "COMMENT"); st.s(0x4487, txt.c_str()); t.el(0x67C8, st); tg.el(0x7373, t); o.el(0x1254C367, tg);
        if (fwrite(o.b.data(), 1, o.b.size(), fp) != o.b.size()) break;
        const int64_t newEnd = MKV_FTELL(fp);
        { uint64_t sz = (uint64_t)(newEnd - segData); uint8_t v[8]; v[0] = 1; for (int i = 1; i < 8; i++) v[i] = uint8_t(sz >> (8 * (7 - i)));
          MKV_FSEEK(fp, segSizeOff, SEEK_SET); fwrite(v, 1, 8, fp); }
        { EB shb, oo; std::vector<uint8_t> tid = {0x12, 0x54, 0xC3, 0x67}; seeks.push_back({tid, (uint64_t)(end - segData)});
          for (auto& k : seeks) { EB sk; sk.bin(0x53AB, k.first); sk.u(0x53AC, k.second); shb.el(0x4DBB, sk); }
          oo.el(0x114D9B74, shb);
          if (oo.b.size() + 2 > 128) break;                            // no room (never with Clipper's own files)
          size_t rem = 128 - oo.b.size(); oo.b.push_back(0xEC); oo.b.push_back(uint8_t(0x80 | (rem - 2))); oo.b.resize(128, 0);
          MKV_FSEEK(fp, segData, SEEK_SET); fwrite(oo.b.data(), 1, 128, fp); }
        ok = !ferror(fp);
    } while (0);
    return ok;
}
#ifdef _WIN32
static inline bool mkv_add_comment(const wchar_t* path, const std::wstring& text) {
    int n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr, nullptr);
    std::string u((size_t)std::max(0, n), '\0'); if (n > 0) WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), &u[0], n, nullptr, nullptr);
    FILE* fp = _wfopen(path, L"r+b"); if (!fp) return false;
    bool ok = mkv_add_comment_fp(fp, u); fclose(fp); return ok;
}
#endif
