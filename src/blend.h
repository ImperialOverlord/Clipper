// blend.h - "Frame blend clips": high-fps HEVC clip -> 60 fps by averaging frames (box filter, no interpolation),
// like Blur / Teknos / Resolve frame blending. NVDEC decode -> CPU blend -> NVENC encode. Audio is copied untouched.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <functional>
#include <chrono>
#include <sstream>
#include <string>
#include <vector>
#include <deque>
#include <memory>
#include <atomic>
#include <algorithm>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <map>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#include "mkv.h"
#include "interp_core.h"
#include "interp_engine.h"

// ------------------------------------------------------------------ minimal Matroska reader (block index + on-demand reads)
// a video's colours as its file states them (HDR: BT.2020, PQ or HLG, the mastering screen's, the brightest pixel): what's copied without being made
// anew keeps them, whichever kind of file it goes to. The picture itself carries most of it too; players differ in which of the two they believe
struct VidColor {
    int prim = 0, trc = 0, mat = 0, range = 0, cll = 0, fall = 0; bool screen = false; double m[10] = {0};   // range 1 limited, 2 full; m: red, green, blue, white (x, y each), brightest, darkest (cd/m2)
    bool any() const { return prim || trc || mat || range || cll || screen; }
    void mkv(uint32_t id, double f, uint64_t u) {                       // an element inside Matroska's Colour
        if (id == 0x55B1) mat = (int)u; else if (id == 0x55B9) range = (int)u; else if (id == 0x55BA) trc = (int)u; else if (id == 0x55BB) prim = (int)u; else if (id == 0x55BC) cll = (int)u; else if (id == 0x55BD) fall = (int)u;
        else if (id >= 0x55D1 && id <= 0x55DA) { m[id - 0x55D1] = f; screen = true; } }
    void toMkv(EB& vi) const {
        if (!any()) return; EB c, d; if (mat) c.u(0x55B1, (uint64_t)mat); if (range) c.u(0x55B9, (uint64_t)range); if (trc) c.u(0x55BA, (uint64_t)trc); if (prim) c.u(0x55BB, (uint64_t)prim); if (cll) { c.u(0x55BC, (uint64_t)cll); c.u(0x55BD, (uint64_t)fall); }
        if (screen) { for (int i = 0; i < 10; i++) d.f(0x55D1 + i, m[i]); c.el(0x55D0, d); } vi.el(0x55B0, c); }
    void mp4(const char* box, const uint8_t* p, size_t n) {
        auto b2 = [&](size_t i) { return (int)p[i] << 8 | p[i + 1]; }; auto b4 = [&](size_t i) { return (double)((uint32_t)p[i] << 24 | (uint32_t)p[i + 1] << 16 | (uint32_t)p[i + 2] << 8 | p[i + 3]); };
        if (!strcmp(box, "colr") && n >= 10 && (!memcmp(p, "nclx", 4) || !memcmp(p, "nclc", 4))) { prim = b2(4); trc = b2(6); mat = b2(8); range = p[3] == 'x' && n >= 11 && (p[10] & 0x80) ? 2 : 1; }
        else if (!strcmp(box, "clli") && n >= 4) { cll = b2(0); fall = b2(2); }
        else if (!strcmp(box, "mdcv") && n >= 24) { static const int at[8] = {8, 10, 0, 2, 4, 6, 12, 14}; for (int i = 0; i < 8; i++) m[i] = b2((size_t)at[i]) * .00002; m[8] = b4(16) * .0001; m[9] = b4(20) * .0001; screen = true; } }   // (green, blue, red there)
};
struct MkvTrackInfo {
    uint64_t num = 0, type = 0, w = 0, h = 0, defDur = 0, ch = 0, bits = 0;
    double rate = 0; std::string codec, name; std::vector<uint8_t> priv; VidColor color; int fineUs = 0;   // (moveEarlier: what a whole millisecond left over)
};
struct MkvBlockRef { uint32_t track; int64_t t; bool key; int64_t off; uint32_t size; };

// The AudioSpecificConfig in an "esds" box's descriptors: ES (3) > DecoderConfig (4) > DecoderSpecificInfo (5), walked by their lengths - looking for the
// byte 5 took one out of the bit rate for it now and then (154117 bits a second is 00 02 5A 05), and the file's sound couldn't be opened
static bool esdsConfig(const uint8_t* p, size_t n, std::vector<uint8_t>& out) {
    size_t q = 0; for (int depth = 0; depth < 8 && q < n; depth++) {
        const int tag = p[q++]; size_t len = 0; for (int b = 0; b < 4; b++) { if (q >= n) return false; const uint8_t v = p[q++]; len = len << 7 | (v & 0x7F); if (!(v & 0x80)) break; }
        if (len > n - q) len = n - q;
        if (tag == 5) { if (!len || len >= 64) return false; out.assign(p + q, p + q + len); return true; }
        if (tag == 3) { if (len < 3) return false; const int f = p[q + 2]; size_t skip = 3 + (f & 0x80 ? 2 : 0); if (f & 0x40) { if (q + skip >= n) return false; skip += 1 + p[q + skip]; } if (f & 0x20) skip += 2; q += skip; }
        else if (tag == 4) { if (len < 13) return false; q += 13; }
        else q += len; }
    return false;
}
struct MkvReader {
    FILE* f = nullptr; int64_t fsize = 0; uint64_t timescale = 1000000; double duration = 0;   // (duration: as the file says, in its own units)
    std::vector<MkvTrackInfo> tracks; std::vector<MkvBlockRef> blocks;
    struct Att { std::string name; int64_t off = 0; uint64_t size = 0; }; std::vector<Att> atts;
    ~MkvReader() { if (f) fclose(f); }
    bool rd(void* p, size_t n) { return fread(p, 1, n, f) == n; }
    bool readId(uint32_t& id, int64_t& pos) {
        uint8_t b; if (!rd(&b, 1)) return false;
        int len = b & 0x80 ? 1 : b & 0x40 ? 2 : b & 0x20 ? 3 : b & 0x10 ? 4 : 0;
        if (!len) return false;
        id = b; for (int i = 1; i < len; i++) { if (!rd(&b, 1)) return false; id = (id << 8) | b; }
        pos += len; return true;
    }
    bool readSize(uint64_t& v, bool& unknown, int64_t& pos) {
        uint8_t b; if (!rd(&b, 1)) return false;
        int len = 1; while (len <= 8 && !(b & (0x80 >> (len - 1)))) len++;
        if (len > 8) return false;
        v = b & (0xFF >> len); bool allOnes = v == (uint64_t)(0xFF >> len);
        for (int i = 1; i < len; i++) { if (!rd(&b, 1)) return false; v = (v << 8) | b; allOnes = allOnes && b == 0xFF; }
        unknown = allOnes; pos += len; return true;
    }
    uint64_t uval(uint64_t n) { uint64_t v = 0; uint8_t b; for (uint64_t i = 0; i < n && i < 8; i++) { if (!rd(&b, 1)) return 0; v = (v << 8) | b; } return v; }
    double fval(uint64_t n) {
        if (n == 4) { uint32_t x = (uint32_t)uval(4); float fl; memcpy(&fl, &x, 4); return fl; }
        if (n == 8) { uint64_t x = uval(8); double d; memcpy(&d, &x, 8); return d; }
        return 0;
    }
    std::string sval(uint64_t n) { std::string s(n, 0); if (n && !rd(&s[0], n)) return {}; while (!s.empty() && !s.back()) s.pop_back(); return s; }
    // ctx: 0 top, 1 segment, 2 info, 3 tracks, 4 trackentry, 5 video, 6 audio, 7 cluster, 8 blockgroup, 9 attachments, 10 attachedfile
    bool parse(int64_t pos, int64_t end, int ctx, MkvTrackInfo* tr, int64_t& clusterT) {
        while (pos < end) {
            MKV_FSEEK(f, pos, SEEK_SET);
            uint32_t id; uint64_t sz; bool unk;
            int64_t p = pos;
            if (!readId(id, p) || !readSize(sz, unk, p)) return pos > 0;
            int64_t dataEnd = unk ? end : std::min<int64_t>(end, p + (int64_t)sz);
            bool master = false; int sub = -1;
            switch (ctx) {
            case 0: if (id == 0x18538067) { master = true; sub = 1; } break;
            case 1:
                if (id == 0x1549A966) { master = true; sub = 2; }
                else if (id == 0x1654AE6B) { master = true; sub = 3; }
                else if (id == 0x1F43B675 && !unk) clusters.push_back({p, dataEnd});      // (read after the rest, several at a time: see readClusters)
                else if (id == 0x1F43B675) { readClusters(); master = true; sub = 7; clusterT = 0; }
                else if (id == 0x1941A469) { master = true; sub = 9; }
                break;
            case 9: if (id == 0x61A7) { atts.emplace_back(); master = true; sub = 10; } break;
            case 10:
                if (id == 0x466E && !atts.empty() && sz < 4096) atts.back().name = sval(sz);
                else if (id == 0x465C && !atts.empty()) { atts.back().off = p; atts.back().size = sz; }
                break;
            case 2: if (id == 0x2AD7B1) timescale = uval(sz); else if (id == 0x4489) duration = fval(sz); break;
            case 3: if (id == 0xAE) { tracks.emplace_back(); parse(p, dataEnd, 4, &tracks.back(), clusterT); } break;
            case 4:
                if (id == 0xD7) tr->num = uval(sz); else if (id == 0x83) tr->type = uval(sz);
                else if (id == 0x86 && sz < 256) tr->codec = sval(sz); else if (id == 0x536E && sz < 4096) tr->name = sval(sz);
                else if (id == 0x23E383) tr->defDur = uval(sz);
                else if (id == 0x63A2 && sz < (16u << 20)) { tr->priv.resize(sz); if (sz) rd(tr->priv.data(), sz); }
                else if (id == 0xE0) { master = true; sub = 5; } else if (id == 0xE1) { master = true; sub = 6; }
                break;
            case 5: if (id == 0xB0) tr->w = uval(sz); else if (id == 0xBA) tr->h = uval(sz); else if (id == 0x55B0) { master = true; sub = 11; } break;
            case 11: if (id == 0x55D0) { master = true; sub = 11; } else if (id >= 0x55D1 && id <= 0x55DA) tr->color.mkv((uint32_t)id, fval(sz), 0); else if (sz <= 8) tr->color.mkv((uint32_t)id, 0, uval(sz)); break;
            case 6: if (id == 0xB5) tr->rate = fval(sz); else if (id == 0x9F) tr->ch = uval(sz); else if (id == 0x6264) tr->bits = uval(sz); break;
            case 7:
                if (id == 0xE7) clusterT = (int64_t)uval(sz);
                else if (id == 0xA3) addBlock(p, sz, clusterT, true, true);
                else if (id == 0xA0) { master = true; sub = 8; }
                break;
            case 8:
                if (id == 0xA1) addBlock(p, sz, clusterT, false, true);
                else if (id == 0xFB && !blocks.empty()) blocks.back().key = false;      // ReferenceBlock => not a keyframe
                break;
            }
            if (master && sub >= 0) parse(p, dataEnd, sub, tr, clusterT);
            if (unk && ctx == 1 && id == 0x1F43B675) return true;   // unknown-size cluster: give up on the rest (not produced by Clipper)
            pos = dataEnd;
        }
        return true;
    }
    void addBlock(int64_t p, uint64_t sz, int64_t clusterT, bool simple, bool) {
        int64_t q = p; uint64_t tn; bool unk;
        if ((int64_t)sz > fsize - p || !readSize(tn, unk, q)) return;   // (cut off by the end of the file: not there)
        uint8_t h[3]; if (!rd(h, 3)) return;
        int16_t rel = (int16_t)((h[0] << 8) | h[1]);
        if (h[2] & 0x06) return;                                   // laced blocks not supported (Clipper never laces)
        int64_t hdr = (q - p) + 3;
        if ((int64_t)sz < hdr) return;
        MkvBlockRef b; b.track = (uint32_t)tn; b.key = simple ? (h[2] & 0x80) != 0 : true;
        b.t = (int64_t)(((clusterT + rel) * (double)timescale) / 1e6 + 0.5);
        b.off = p + hdr; b.size = (uint32_t)(sz - hdr);
        blocks.push_back(b);
    }
    // ---- MP4 / MOV (ISO base media): read into the same track / block lists as Matroska. Video H.264 / HEVC / AV1 (codec ids as in
    // Matroska, CodecPrivate = avcC / hvcC / av1C), audio AAC / AC-3 / Opus / FLAC / raw PCM. Fragmented files too. Block times in ms, presentation order (dts + ctts), with
    // the edit list's start offset applied. Samples are referenced in place (no copying).
    bool isMp4 = false; uint64_t mvTimescale = 1000;
    struct Mp4Trk { uint32_t id = 0; uint32_t ts = 0; std::string hdlr; MkvTrackInfo info; bool ok = false; int pcmBytes = 0;
                    std::vector<uint32_t> sttsN, sttsD, cttsN, stscFirst, stscPer, sizes; std::vector<int32_t> cttsO; std::vector<uint64_t> chunks;
                    std::vector<uint32_t> sync; uint32_t fixedSize = 0, nSamples = 0; int64_t editShift = 0, emptyEditMs = 0;
                    uint32_t xDur = 0, xSize = 0, xFlags = 0;          // (trex: what a fragment's samples are unless it says otherwise)
                    struct Frag { uint64_t off; uint32_t size, dur; int64_t dts; int32_t cto; bool key; }; std::vector<Frag> frags; int64_t fragEnd = 0; };
    // the fragment being read: a recording in pieces, as OBS writes one until it's stopped (and leaves it after a crash or a power cut)
    struct { int64_t moof = 0; uint64_t base = 0, next = 0; uint32_t dur = 0, size = 0, flags = 0; Mp4Trk* k = nullptr; bool first = true; } fr_;
    uint32_t be32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
    uint64_t be64(const uint8_t* p) { return ((uint64_t)be32(p) << 32) | be32(p + 4); }
    bool readBox(int64_t pos, int64_t end, uint32_t& type, int64_t& hdr, int64_t& size) {
        if (pos + 8 > end) return false;
        uint8_t b[16]; MKV_FSEEK(f, pos, SEEK_SET); if (!rd(b, 8)) return false;
        uint64_t sz = be32(b); type = be32(b + 4); hdr = 8;
        if (sz == 1) { if (!rd(b + 8, 8)) return false; sz = be64(b + 8); hdr = 16; }
        else if (sz == 0) sz = (uint64_t)(end - pos);
        if (sz < (uint64_t)hdr || pos + (int64_t)sz > end) return false;
        size = (int64_t)sz; return true;
    }
    bool loadBox(int64_t pos, int64_t n, std::vector<uint8_t>& out) {   // a leaf box's payload (tables), capped
        if (n < 0 || n > (256 << 20)) return false;
        out.resize((size_t)n); MKV_FSEEK(f, pos, SEEK_SET); return n == 0 || rd(out.data(), (size_t)n);
    }
    static uint32_t fcc(const char* c) { return ((uint32_t)c[0] << 24) | ((uint32_t)c[1] << 16) | ((uint32_t)c[2] << 8) | (uint32_t)c[3]; }
    void mp4Walk(int64_t pos, int64_t end, std::vector<Mp4Trk>& trs, int depth) {
        if (depth > 12) return;
        while (pos < end) {
            uint32_t t; int64_t hdr, size; if (!readBox(pos, end, t, hdr, size)) return;
            int64_t body = pos + hdr, blen = size - hdr; std::vector<uint8_t> d;
            if (t == fcc("moof")) { fr_.moof = pos; fr_.first = true; mp4Walk(body, body + blen, trs, depth + 1); }
            else if (t == fcc("traf")) { fr_.k = nullptr; mp4Walk(body, body + blen, trs, depth + 1); fr_.k = nullptr; fr_.first = false; }
            else if (t == fcc("trex") && loadBox(body, std::min<int64_t>(blen, 24), d) && d.size() >= 24) {
                for (auto& k : trs) if (k.id == be32(&d[4])) { k.xDur = be32(&d[12]); k.xSize = be32(&d[16]); k.xFlags = be32(&d[20]); } }
            else if (t == fcc("tfhd") && loadBox(body, std::min<int64_t>(blen, 40), d) && d.size() >= 8) mp4Tfhd(d, trs);
            else if (t == fcc("tfdt") && fr_.k && loadBox(body, std::min<int64_t>(blen, 12), d) && d.size() >= 8) fr_.k->fragEnd = d[0] == 1 && d.size() >= 12 ? (int64_t)be64(&d[4]) : be32(&d[4]);
            else if (t == fcc("trun") && fr_.k && loadBox(body, blen, d) && d.size() >= 8) mp4Trun(d);
            else if (t == fcc("moov") || t == fcc("mvex") || t == fcc("mdia") || t == fcc("minf") || t == fcc("stbl") || t == fcc("edts")) mp4Walk(body, body + blen, trs, depth + 1);
            else if (t == fcc("trak")) { trs.emplace_back(); mp4Walk(body, body + blen, trs, depth + 1); }
            else if (t == fcc("mvhd") && loadBox(body, std::min<int64_t>(blen, 32), d) && d.size() >= 20) mvTimescale = d[0] == 1 ? be32(&d[20]) : be32(&d[12]);
            else if (!trs.empty()) {
                Mp4Trk& k = trs.back();
                if (t == fcc("tkhd") && loadBox(body, std::min<int64_t>(blen, 32), d) && d.size() >= 24) k.id = d[0] == 1 ? be32(&d[20]) : be32(&d[12]);
                else if (t == fcc("mdhd") && loadBox(body, std::min<int64_t>(blen, 32), d) && d.size() >= 24) k.ts = d[0] == 1 ? be32(&d[20]) : be32(&d[12]);
                else if (t == fcc("hdlr") && k.hdlr.empty() && loadBox(body, std::min<int64_t>(blen, 12), d) && d.size() >= 12) k.hdlr.assign((const char*)&d[8], 4);   // the media handler (MOV adds a data handler inside minf: ignored)
                else if (t == fcc("elst") && loadBox(body, blen, d) && d.size() >= 8) {
                    uint32_t n = be32(&d[4]); size_t q = 8; int v = d[0];
                    for (uint32_t e = 0; e < n && q + (v == 1 ? 20 : 12) <= d.size(); e++) {
                        int64_t dur = v == 1 ? (int64_t)be64(&d[q]) : be32(&d[q]); int64_t mt = v == 1 ? (int64_t)be64(&d[q + 8]) : (int32_t)be32(&d[q + 4]);
                        q += v == 1 ? 20 : 12;
                        if (mt == -1) { k.emptyEditMs += mvTimescale ? dur * 1000 / (int64_t)mvTimescale : 0; continue; }
                        k.editShift = mt; break;
                    }
                }
                else if (t == fcc("stsd") && loadBox(body, std::min<int64_t>(blen, 1 << 20), d) && d.size() >= 16) mp4Stsd(k, d);
                else if (t == fcc("stts") && loadBox(body, blen, d) && d.size() >= 8) { uint32_t n = be32(&d[4]); for (uint32_t e = 0; e < n && 8 + 8 * (size_t)e + 8 <= d.size(); e++) { k.sttsN.push_back(be32(&d[8 + 8 * e])); k.sttsD.push_back(be32(&d[12 + 8 * e])); } }
                else if (t == fcc("ctts") && loadBox(body, blen, d) && d.size() >= 8) { uint32_t n = be32(&d[4]); for (uint32_t e = 0; e < n && 8 + 8 * (size_t)e + 8 <= d.size(); e++) { k.cttsN.push_back(be32(&d[8 + 8 * e])); k.cttsO.push_back((int32_t)be32(&d[12 + 8 * e])); } }
                else if (t == fcc("stsc") && loadBox(body, blen, d) && d.size() >= 8) { uint32_t n = be32(&d[4]); for (uint32_t e = 0; e < n && 8 + 12 * (size_t)e + 12 <= d.size(); e++) { k.stscFirst.push_back(be32(&d[8 + 12 * e])); k.stscPer.push_back(be32(&d[12 + 12 * e])); } }
                else if (t == fcc("stsz") && loadBox(body, blen, d) && d.size() >= 12) { k.fixedSize = be32(&d[4]); k.nSamples = be32(&d[8]);
                    if (!k.fixedSize) for (uint32_t e = 0; e < k.nSamples && 12 + 4 * (size_t)e + 4 <= d.size(); e++) k.sizes.push_back(be32(&d[12 + 4 * e])); }
                else if (t == fcc("stco") && loadBox(body, blen, d) && d.size() >= 8) { uint32_t n = be32(&d[4]); for (uint32_t e = 0; e < n && 8 + 4 * (size_t)e + 4 <= d.size(); e++) k.chunks.push_back(be32(&d[8 + 4 * e])); }
                else if (t == fcc("co64") && loadBox(body, blen, d) && d.size() >= 8) { uint32_t n = be32(&d[4]); for (uint32_t e = 0; e < n && 8 + 8 * (size_t)e + 8 <= d.size(); e++) k.chunks.push_back(be64(&d[8 + 8 * e])); }
                else if (t == fcc("stss") && loadBox(body, blen, d) && d.size() >= 8) { uint32_t n = be32(&d[4]); for (uint32_t e = 0; e < n && 8 + 4 * (size_t)e + 4 <= d.size(); e++) k.sync.push_back(be32(&d[8 + 4 * e])); }
            }
            pos += size;
        }
    }
    void mp4Tfhd(const std::vector<uint8_t>& d, std::vector<Mp4Trk>& trs) {
        const uint32_t fl = be32(&d[0]) & 0xFFFFFF, id = be32(&d[4]); size_t q = 8; fr_.k = nullptr;
        for (auto& k : trs) if (k.id == id) fr_.k = &k;
        if (!fr_.k) return;
        fr_.dur = fr_.k->xDur; fr_.size = fr_.k->xSize; fr_.flags = fr_.k->xFlags;
        fr_.base = fl & 0x20000 || fr_.first ? (uint64_t)fr_.moof : fr_.next;
        auto u32 = [&](uint32_t& v) { if (q + 4 <= d.size()) v = be32(&d[q]); q += 4; };
        if (fl & 1) { if (q + 8 <= d.size()) fr_.base = be64(&d[q]); q += 8; }
        if (fl & 2) q += 4; if (fl & 8) u32(fr_.dur); if (fl & 0x10) u32(fr_.size); if (fl & 0x20) u32(fr_.flags);
        fr_.next = fr_.base;
    }
    void mp4Trun(const std::vector<uint8_t>& d) {
        Mp4Trk& k = *fr_.k; const uint32_t fl = be32(&d[0]) & 0xFFFFFF, n = be32(&d[4]); size_t q = 8; uint64_t at = fr_.next; uint32_t firstFlags = 0; bool hasFirst = false;
        if (fl & 1) { if (q + 4 > d.size()) return; at = fr_.base + (int64_t)(int32_t)be32(&d[q]); q += 4; }
        if (fl & 4) { if (q + 4 > d.size()) return; firstFlags = be32(&d[q]); hasFirst = true; q += 4; }
        const size_t each = 4 * (size_t)(!!(fl & 0x100) + !!(fl & 0x200) + !!(fl & 0x400) + !!(fl & 0x800));
        if (each ? n > (d.size() - q) / each : n > (1u << 24)) return;
        for (uint32_t i = 0; i < n; i++) {
            typename Mp4Trk::Frag f{at, fr_.size, fr_.dur, k.fragEnd, 0, true}; uint32_t s = i == 0 && hasFirst ? firstFlags : fr_.flags;
            if (fl & 0x100) { f.dur = be32(&d[q]); q += 4; } if (fl & 0x200) { f.size = be32(&d[q]); q += 4; }
            if (fl & 0x400) { s = be32(&d[q]); q += 4; } if (fl & 0x800) { f.cto = (int32_t)be32(&d[q]); q += 4; }
            f.key = !(s & 0x10000); at += f.size; k.fragEnd += f.dur;
            // raw PCM: a sample is one audio frame, a run of them one block
            if (k.pcmBytes && i && !k.frags.empty() && k.frags.back().size + f.size <= (1u << 20)) { k.frags.back().size += f.size; k.frags.back().dur += f.dur; }
            else k.frags.push_back(f);
        }
        fr_.next = at;
    }
    void mp4Stsd(Mp4Trk& k, const std::vector<uint8_t>& d) {          // first sample description
        if (d.size() < 16) return;
        size_t e = 8; uint32_t esz = be32(&d[e]), et = be32(&d[e + 4]); if (esz < 16 || e + esz > d.size()) return;
        auto child = [&](size_t from, uint32_t want, size_t& off, size_t& len) -> bool {
            for (size_t q = from; q + 8 <= e + esz;) { uint32_t cs = be32(&d[q]), ct = be32(&d[q + 4]); if (cs < 8 || q + cs > e + esz) return false;
                if (ct == want) { off = q + 8; len = cs - 8; return true; } q += cs; }
            return false; };
        size_t off, len;
        if (k.hdlr == "vide") {
            if (e + 8 + 78 > d.size()) return;
            k.info.type = 1; k.info.w = (d[e + 32] << 8) | d[e + 33]; k.info.h = (d[e + 34] << 8) | d[e + 35];
            if ((et == fcc("avc1") || et == fcc("avc3")) && child(e + 86, fcc("avcC"), off, len)) { k.info.codec = "V_MPEG4/ISO/AVC"; k.info.priv.assign(d.begin() + off, d.begin() + off + len); k.ok = true; }
            else if ((et == fcc("hvc1") || et == fcc("hev1")) && child(e + 86, fcc("hvcC"), off, len)) { k.info.codec = "V_MPEGH/ISO/HEVC"; k.info.priv.assign(d.begin() + off, d.begin() + off + len); k.ok = true; }
            else if (et == fcc("av01") && child(e + 86, fcc("av1C"), off, len)) { k.info.codec = "V_AV1"; k.info.priv.assign(d.begin() + off, d.begin() + off + len); k.ok = true; }
            else k.info.codec = std::string("unsupported:") + std::string((const char*)&d[e + 4], 4);
            for (const char* b : {"colr", "mdcv", "clli"}) if (child(e + 86, fcc(b), off, len)) k.info.color.mp4(b, d.data() + off, len);
        } else if (k.hdlr == "soun") {
            if (e + 8 + 28 > d.size()) return;
            k.info.type = 2; int ver = (d[e + 16] << 8) | d[e + 17];
            k.info.ch = (d[e + 24] << 8) | d[e + 25]; k.info.bits = (d[e + 26] << 8) | d[e + 27]; k.info.rate = be32(&d[e + 32]) / 65536.0;
            size_t kids = e + 36 + (ver == 1 ? 16 : ver == 2 ? 36 : 0);
            if (ver == 2 && e + 8 + 64 <= d.size()) { uint64_t r = be64(&d[e + 40]); double rr; memcpy(&rr, &r, 8); k.info.rate = rr; k.info.ch = be32(&d[e + 48]); }
            if (et == fcc("mp4a")) {
                size_t eo, el; bool found = child(kids, fcc("esds"), eo, el);
                if (!found) { size_t wo, wl; if (child(kids, fcc("wave"), wo, wl)) { for (size_t q = wo; q + 8 <= wo + wl;) { uint32_t cs = be32(&d[q]), ct = be32(&d[q + 4]); if (cs < 8) break; if (ct == fcc("esds")) { eo = q + 8; el = cs - 8; found = true; break; } q += cs; } } }
                std::vector<uint8_t> asc; if (found && el > 4 && esdsConfig(&d[eo + 4], el - 4, asc)) { k.info.codec = "A_AAC"; k.info.priv = asc; k.ok = true; }
            } else if (et == fcc("ac-3")) { k.info.codec = "A_AC3"; k.ok = true; }
            else if (et == fcc("Opus") && child(kids, fcc("dOps"), off, len) && len >= 11) {   // dOps -> Matroska's OpusHead (the numbers the other way round)
                const uint8_t* q = &d[off]; std::vector<uint8_t>& o = k.info.priv; const char* m = "OpusHead"; o.assign(m, m + 8);
                o.insert(o.end(), {1, q[1], q[3], q[2], q[7], q[6], q[5], q[4], q[9], q[8], q[10]}); o.insert(o.end(), q + 11, q + len);
                k.info.codec = "A_OPUS"; k.info.rate = 48000; k.info.ch = q[1]; k.info.bits = 0; k.ok = true; }
            else if (et == fcc("fLaC") && child(kids, fcc("dfLa"), off, len) && len > 8) {
                const char* m = "fLaC"; k.info.priv.assign(m, m + 4); k.info.priv.insert(k.info.priv.end(), d.begin() + off + 4, d.begin() + off + len); k.info.codec = "A_FLAC"; k.ok = true; }
            else if ((et == fcc("ipcm") || et == fcc("fpcm")) && child(kids, fcc("pcmC"), off, len) && len >= 6) {
                const bool le = d[off + 4] & 1; k.info.bits = d[off + 5]; const uint64_t by = k.info.bits / 8;
                if (et == fcc("fpcm") ? le && (by == 4 || by == 8) : by >= 2 && by <= 4) {
                    k.info.codec = et == fcc("fpcm") ? "A_PCM/FLOAT/IEEE" : le ? "A_PCM/INT/LIT" : "A_PCM/INT/BIG"; k.pcmBytes = (int)((k.info.ch ? k.info.ch : 2) * by); k.ok = true; } }
            else if (et == fcc("sowt") || et == fcc("twos") || et == fcc("in24") || et == fcc("in32")) {
                k.info.codec = et == fcc("sowt") ? "A_PCM/INT/LIT" : "A_PCM/INT/BIG";
                if (et == fcc("in24")) k.info.bits = 24; else if (et == fcc("in32")) k.info.bits = 32; else if (!k.info.bits) k.info.bits = 16;
                for (size_t q = kids; q + 10 <= e + esz; q++) if (be32(&d[q]) == fcc("enda")) { if (((d[q + 4] << 8) | d[q + 5]) & 1) k.info.codec = "A_PCM/INT/LIT"; break; }   // little-endian flag (QuickTime)
                k.pcmBytes = (int)(k.info.ch ? k.info.ch : 2) * (k.info.bits / 8); k.ok = k.pcmBytes > 0;
            }
            if (!k.ok) k.info.codec = std::string("unsupported:") + std::string((const char*)&d[e + 4], 4);
        }
    }
    bool openMp4() {
        std::vector<Mp4Trk> trs; mp4Walk(0, fsize, trs, 0);
        uint64_t tn = 0;
        for (auto& k : trs) {
            if (!k.ok || !k.ts || (k.chunks.empty() && k.frags.empty()) || (k.hdlr != "vide" && k.hdlr != "soun")) continue;
            k.info.num = ++tn; size_t first = blocks.size();
            if (const uint32_t ch = k.info.ch ? (uint32_t)k.info.ch : 2, z = k.fixedSize ? k.fixedSize : k.xSize; k.pcmBytes && z > 1 && z % ch == 0 && z / ch <= 8 && (int)z != k.pcmBytes) { k.pcmBytes = (int)z; k.info.bits = z / ch * 8; }   // (what the samples really are: some writers put another depth in the description)
            // sample -> chunk / offset (stsc), sizes (stsz), times (stts / ctts)
            std::vector<uint64_t> off; std::vector<uint32_t> szs; std::vector<uint32_t> perChunk(k.chunks.size(), 0);
            for (size_t e = 0; e < k.stscFirst.size(); e++) {
                uint32_t a = k.stscFirst[e], z = e + 1 < k.stscFirst.size() ? k.stscFirst[e + 1] : (uint32_t)k.chunks.size() + 1;
                for (uint32_t c = a; c < z && c >= 1 && c <= k.chunks.size(); c++) perChunk[c - 1] = k.stscPer[e];
            }
            if (k.pcmBytes) {                                          // raw PCM: one block per chunk (a sample is one audio frame)
                for (size_t c = 0; c < k.chunks.size(); c++) { off.push_back(k.chunks[c]); szs.push_back(perChunk[c] * (uint32_t)k.pcmBytes); }
            } else {
                uint32_t si = 0;
                for (size_t c = 0; c < k.chunks.size() && si < k.nSamples; c++) {
                    uint64_t o = k.chunks[c];
                    for (uint32_t j = 0; j < perChunk[c] && si < k.nSamples; j++, si++) {
                        uint32_t z = k.fixedSize ? k.fixedSize : (si < k.sizes.size() ? k.sizes[si] : 0);
                        off.push_back(o); szs.push_back(z); o += z;
                    }
                }
            }
            if (off.empty() && k.frags.empty()) continue;
            // times (in the track's timescale): dts from stts, + ctts, - edit start; PCM: per chunk from its first sample
            std::vector<int64_t> dts; int64_t tcur = 0;
            for (size_t e = 0; e < k.sttsN.size(); e++) for (uint32_t j = 0; j < k.sttsN[e]; j++) { dts.push_back(tcur); tcur += k.sttsD[e]; if (dts.size() > (size_t)k.nSamples + 1 && !k.pcmBytes) break; }
            size_t ci = 0; uint32_t cl = 0; uint32_t sampleAtChunk = 0;
            for (size_t i = 0; i < off.size(); i++) {
                int64_t t;
                if (k.pcmBytes) { t = sampleAtChunk < dts.size() ? dts[sampleAtChunk] : (int64_t)sampleAtChunk; sampleAtChunk += perChunk[i]; }
                else {
                    t = i < dts.size() ? dts[i] : (dts.empty() ? 0 : dts.back());
                    if (!k.cttsN.empty()) { while (ci < k.cttsN.size() && cl >= k.cttsN[ci]) { ci++; cl = 0; } if (ci < k.cttsN.size()) { t += k.cttsO[ci]; cl++; } }
                }
                t -= k.editShift;
                MkvBlockRef b; b.track = (uint32_t)k.info.num; b.off = (int64_t)off[i]; b.size = szs[i];
                b.t = (int64_t)std::floor((double)t * 1000.0 / k.ts + 0.5) + k.emptyEditMs;
                b.key = k.sync.empty() || std::binary_search(k.sync.begin(), k.sync.end(), (uint32_t)(i + 1));
                if (b.off + (int64_t)b.size <= fsize) blocks.push_back(b);
            }
            bool even = !k.frags.empty() && off.empty();
            for (auto& s : k.frags) {                                  // recorded in pieces
                MkvBlockRef b; b.track = (uint32_t)k.info.num; b.off = (int64_t)s.off; b.size = s.size; b.key = s.key || k.hdlr != "vide";
                b.t = (int64_t)std::floor((double)(s.dts + s.cto - k.editShift) * 1000.0 / k.ts + 0.5) + k.emptyEditMs;
                if (s.size && b.off >= 0 && b.off + (int64_t)b.size <= fsize) blocks.push_back(b);   // (the last piece can be cut off)
                even = even && (s.dur == k.frags[0].dur || &s == &k.frags.back());
            }
            if (k.hdlr == "vide" && even && k.frags[0].dur) k.info.defDur = (uint64_t)((double)k.frags[0].dur * 1e9 / k.ts + 0.5);
            if (k.hdlr == "vide" && k.sttsN.size() == 1 && k.sttsD[0]) k.info.defDur = (uint64_t)((double)k.sttsD[0] * 1e9 / k.ts + 0.5);   // constant frame rate
            if (blocks.size() > first) tracks.push_back(k.info);
        }
        for (auto& k : trs) if (!k.ok && (k.hdlr == "vide" || k.hdlr == "soun")) { MkvTrackInfo u = k.info; u.num = 0; u.type = k.hdlr == "vide" ? 1 : 2; skippedTracks.push_back(u); }
        return !tracks.empty();
    }
    std::vector<MkvTrackInfo> skippedTracks;                           // tracks in a format this reader can't use (reported, not blended)
    bool open(const wchar_t* path) {
#ifdef _WIN32
        f = _wfopen(path, L"rb");
#else
        { std::string s; for (const wchar_t* c = path; *c; c++) s += (char)*c; f = fopen(s.c_str(), "rb"); }
#endif
        if (!f) return false;
        MKV_FSEEK(f, 0, SEEK_END); fsize = MKV_FTELL(f);
        uint8_t h[8] = {0}; MKV_FSEEK(f, 0, SEEK_SET); if (fsize >= 8) rd(h, 8);
        uint32_t t4 = be32(h + 4);
        if (t4 == fcc("ftyp") || t4 == fcc("moov") || t4 == fcc("mdat") || t4 == fcc("free") || t4 == fcc("wide") || t4 == fcc("skip")) { isMp4 = true; return openMp4(); }
        int64_t ct = 0;
        filePath = path;
        const bool ok = parse(0, fsize, 0, nullptr, ct); readClusters();
        return ok && !tracks.empty();
    }
    // tracks taken earlier than the file has them (us; TrackLevels::late): their blocks get their new times and places here, so everything that
    // reads the clip hears them there, copied or decoded. Block times are whole milliseconds; what's left is in fineUs, for who mixes samples
    void moveEarlier(const std::map<uint64_t, int>& late) {
        std::vector<MkvBlockRef> mv, rest;
        for (auto& t : tracks) { auto q = late.find(t.num); if (t.type != 2 || q == late.end()) continue; const int ms = (int)std::lround(q->second / 1000.0); t.fineUs = q->second - ms * 1000;
            rest.clear(); mv.clear(); for (auto& b : blocks) (b.track == t.num ? mv : rest).push_back(b);
            size_t k = 0; blocks.clear(); for (auto& b : rest) { while (k < mv.size() && mv[k].t - ms <= b.t) { blocks.push_back(mv[k++]); blocks.back().t -= ms; } blocks.push_back(b); }
            for (; k < mv.size(); k++) { blocks.push_back(mv[k]); blocks.back().t -= ms; } }
    }
    // Where every frame is: a few bytes read in each of them, tens of thousands in a clip at 360 fps, all over the file. One after the
    // other that's a disk's answer time each; the clusters don't depend on each other, so up to 8 are read side by side (each with
    // its own file handle) and put together in order.
    std::vector<std::pair<int64_t, int64_t>> clusters; std::wstring filePath;
    void readClusters() {
        const size_t n = clusters.size(), nt = std::min<size_t>(8, n / 4);
        std::vector<std::vector<MkvBlockRef>> got(n); std::atomic<size_t> next{0};
        auto work = [&](MkvReader& r) { for (size_t i; (i = next++) < n;) { r.blocks.clear(); int64_t ct = 0; r.parse(clusters[i].first, clusters[i].second, 7, nullptr, ct); got[i] = std::move(r.blocks); } };
        std::vector<std::thread> th;
        for (size_t t = 1; t < nt; t++) th.emplace_back([&] { MkvReader r; r.timescale = timescale; if (r.reopen(filePath.c_str(), fsize)) work(r); });
        { std::vector<MkvBlockRef> have = std::move(blocks); blocks.clear(); work(*this); blocks = std::move(have); }
        for (auto& t : th) t.join();
        size_t all = blocks.size(); for (auto& g : got) all += g.size(); blocks.reserve(all);
        for (auto& g : got) blocks.insert(blocks.end(), g.begin(), g.end());
        clusters.clear();
    }
    bool reopen(const wchar_t* path, int64_t size) {                   // the same file again, for reading only its clusters
#ifdef _WIN32
        f = _wfopen(path, L"rb");
#else
        { std::string s; for (const wchar_t* c = path; *c; c++) s += (char)*c; f = fopen(s.c_str(), "rb"); }
#endif
        fsize = size; return f != nullptr;
    }
    bool readAtt(const std::string& name, std::vector<uint8_t>& out) {
        for (auto& a : atts) if (a.name == name && a.size < (64u << 20)) {
            out.resize((size_t)a.size);
            return MKV_FSEEK(f, a.off, SEEK_SET) == 0 && (a.size == 0 || rd(out.data(), (size_t)a.size));
        }
        return false;
    }
    bool read(const MkvBlockRef& b, std::vector<uint8_t>& out) {
        out.resize(b.size);
        return MKV_FSEEK(f, b.off, SEEK_SET) == 0 && (b.size == 0 || rd(out.data(), b.size));
    }
};

// ------------------------------------------------------------------ cursor data stored in clips ("clipper-cursor.bin")
// little-endian: "CLCU" v1 | srcW srcH encW encH dstX dstY dstW dstH | nShapes | shapes: id w h, w*h BGRA (straight), w*h invert |
//                nSamples | samples: frame (int64, relative to clip start) x y shape vis [v2: raw mouse x y (int64 running totals)]
//                [v3: flags, live pointer x y per sample] [v4: nPath | path: position (int64, millionths of a frame) x y - the live
//                pointer at every mouse report (shape top-left, source pixels), so its path between frames is known]
struct CursorData {
    struct Shape { int id = 0, w = 0, h = 0; std::vector<uint8_t> bgra, inv; };
    struct Sample { int64_t frame; int x, y, shape, vis; int64_t rx = 0, ry = 0; int lx = INT32_MIN, ly = 0; };
    struct PathPt { int64_t pos; int x, y; };                          // pos: millionths of a source frame
    std::vector<PathPt> path;   // rx ry: raw mouse counts so far (v2+); lx ly: the live pointer (GetCursorPos, shape top-left) when the frame was taken (v3)
    int srcW = 0, srcH = 0, encW = 0, encH = 0, dstX = 0, dstY = 0, dstW = 0, dstH = 0; bool hasRaw = false, hasLive = false;
    std::vector<Shape> shapes; std::vector<Sample> samples;
    static void put32(std::vector<uint8_t>& b, int32_t v) { for (int i = 0; i < 4; i++) b.push_back(uint8_t((uint32_t)v >> (8 * i))); }
    static void put64(std::vector<uint8_t>& b, int64_t v) { for (int i = 0; i < 8; i++) b.push_back(uint8_t((uint64_t)v >> (8 * i))); }
    std::vector<uint8_t> serialize() const {
        const int ver = !path.empty() && hasLive ? 4 : hasLive ? 3 : hasRaw ? 2 : 1;
        std::vector<uint8_t> b = {'C', 'L', 'C', 'U'}; put32(b, ver);
        for (int v : {srcW, srcH, encW, encH, dstX, dstY, dstW, dstH}) put32(b, v);
        put32(b, (int)shapes.size());
        for (auto& s : shapes) { put32(b, s.id); put32(b, s.w); put32(b, s.h); b.insert(b.end(), s.bgra.begin(), s.bgra.end()); b.insert(b.end(), s.inv.begin(), s.inv.end()); }
        put32(b, (int)samples.size());
        if (ver >= 3) put32(b, hasRaw ? 1 : 0);
        for (auto& s : samples) { put64(b, s.frame); put32(b, s.x); put32(b, s.y); put32(b, s.shape); put32(b, s.vis); if (ver >= 2) { put64(b, s.rx); put64(b, s.ry); } if (ver >= 3) { put32(b, s.lx); put32(b, s.ly); } }
        if (ver >= 4) { put32(b, (int)path.size()); for (auto& q : path) { put64(b, q.pos); put32(b, q.x); put32(b, q.y); } }
        return b;
    }
    bool parse(const std::vector<uint8_t>& b) {
        size_t p = 0;
        auto g32 = [&](int32_t& v) { if (p + 4 > b.size()) return false; uint32_t x = 0; for (int i = 0; i < 4; i++) x |= (uint32_t)b[p + i] << (8 * i); v = (int32_t)x; p += 4; return true; };
        auto g64 = [&](int64_t& v) { if (p + 8 > b.size()) return false; uint64_t x = 0; for (int i = 0; i < 8; i++) x |= (uint64_t)b[p + i] << (8 * i); v = (int64_t)x; p += 8; return true; };
        if (b.size() < 8 || memcmp(b.data(), "CLCU", 4)) return false; p = 4;
        int32_t ver; if (!g32(ver) || ver < 1 || ver > 4) return false; hasRaw = ver >= 2; hasLive = ver >= 3;
        int32_t* f[8] = {&srcW, &srcH, &encW, &encH, &dstX, &dstY, &dstW, &dstH}; for (auto q : f) if (!g32(*q)) return false;
        int32_t ns; if (!g32(ns) || ns < 0 || ns > 4096) return false;
        for (int i = 0; i < ns; i++) {
            Shape s; if (!g32(s.id) || !g32(s.w) || !g32(s.h) || s.w <= 0 || s.h <= 0 || s.w > 1024 || s.h > 1024) return false;
            size_t n = (size_t)s.w * s.h; if (p + n * 5 > b.size()) return false;
            s.bgra.assign(b.begin() + p, b.begin() + p + n * 4); p += n * 4; s.inv.assign(b.begin() + p, b.begin() + p + n); p += n;
            shapes.push_back(std::move(s));
        }
        int32_t nsm; if (!g32(nsm) || nsm < 0) return false;
        if (ver >= 3) { int32_t fl; if (!g32(fl)) return false; hasRaw = (fl & 1) != 0; }
        for (int i = 0; i < nsm; i++) { Sample s; if (!g64(s.frame) || !g32(s.x) || !g32(s.y) || !g32(s.shape) || !g32(s.vis)) return false;
            if (ver >= 2 && (!g64(s.rx) || !g64(s.ry))) return false; if (ver >= 3 && (!g32(s.lx) || !g32(s.ly))) return false; samples.push_back(s); }
        if (ver >= 4) { int32_t np; if (g32(np) && np > 0) for (int i = 0; i < np; i++) { PathPt q; if (!g64(q.pos) || !g32(q.x) || !g32(q.y)) break; path.push_back(q); } }
        return srcW > 0 && srcH > 0 && dstW > 0 && dstH > 0;
    }
    // sprite for the interpolation kernels at video scale: premultiplied Y U V (BT.709 limited), alpha, invert
    std::vector<uint8_t> sprite(const Shape& s, int& sw, int& sh) const {
        double sx = (double)dstW / srcW, sy = (double)dstH / srcH;
        sw = std::max(1, (int)std::ceil(s.w * sx)); sh = std::max(1, (int)std::ceil(s.h * sy));
        std::vector<uint8_t> o((size_t)sw * sh * 5, 0);
        for (int y = 0; y < sh; y++) for (int x = 0; x < sw; x++) {
            double u = (x + 0.5) / sx - 0.5, v = (y + 0.5) / sy - 0.5;     // bilinear, premultiplied
            int x0 = (int)std::floor(u), y0 = (int)std::floor(v); double fx = u - x0, fy = v - y0;
            double R = 0, G = 0, B = 0, A = 0, I = 0;
            for (int k = 0; k < 4; k++) {
                int xx = x0 + (k & 1), yy = y0 + (k >> 1); double wgt = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
                if (xx < 0 || yy < 0 || xx >= s.w || yy >= s.h) continue;
                const uint8_t* q = &s.bgra[4 * ((size_t)yy * s.w + xx)]; double a = q[3] / 255.0;
                B += wgt * q[0] * a; G += wgt * q[1] * a; R += wgt * q[2] * a; A += wgt * a; I += wgt * s.inv[(size_t)yy * s.w + xx] / 255.0;
            }
            uint8_t* d = &o[5 * ((size_t)y * sw + x)];
            double Yv = 16 * A + 0.183 * R + 0.614 * G + 0.062 * B, Uv = 128 * A - 0.101 * R - 0.339 * G + 0.439 * B, Vv = 128 * A + 0.439 * R - 0.399 * G - 0.040 * B;
            auto c8 = [](double z) { return (uint8_t)std::min(255.0, std::max(0.0, std::round(z))); };
            d[0] = c8(Yv); d[1] = c8(Uv); d[2] = c8(Vv); d[3] = c8(A * 255); d[4] = c8(I * 255);
        }
        return o;
    }
};

#include "pointer.h"

// ------------------------------------------------------------------ streaming Matroska writer (clusters patched in place)
struct MkvStreamWriter {
    FILE* fp = nullptr; int64_t base = 0, segData = 0, seekPos = 0, durPos = 0, infoPos = 0, tracksPos = 0, clT = 0, clSizePos = 0; bool inCl = false;
    std::vector<std::pair<int64_t, int64_t>> cues;
    bool begin(FILE* f, const EB& tracksBody, const char* docType = "matroska") {
        fp = f;
        EB hd, e;
        e.u(0x4286, 1); e.u(0x42F7, 1); e.u(0x42F2, 4); e.u(0x42F3, 8); e.s(0x4282, docType); e.u(0x4287, 4); e.u(0x4285, 2);
        hd.el(0x1A45DFA3, e);
        hd.id(0x18538067); size_t segSizeOff = hd.b.size();
        for (int i = 0; i < 8; i++) hd.b.push_back(i ? 0 : 1);
        base = MKV_FTELL(fp); segSizeOffAbs = base + (int64_t)segSizeOff;
        if (fwrite(hd.b.data(), 1, hd.b.size(), fp) != hd.b.size()) return false;
        segData = base + (int64_t)hd.b.size();
        seekPos = MKV_FTELL(fp);
        { uint8_t v[128] = {0xEC, 0xFE}; fwrite(v, 1, 128, fp); }
        infoPos = MKV_FTELL(fp) - segData;
        { EB i, o; i.u(0x2AD7B1, 1000000); i.s(0x4D80, "Clipper"); i.s(0x5741, "Clipper (frame blend)"); i.f(0x4489, 0.0);
          o.el(0x1549A966, i); durPos = MKV_FTELL(fp) + (int64_t)o.b.size() - 8; fwrite(o.b.data(), 1, o.b.size(), fp); }
        tracksPos = MKV_FTELL(fp) - segData;
        { EB o; o.el(0x1654AE6B, tracksBody); fwrite(o.b.data(), 1, o.b.size(), fp); }
        return !ferror(fp);
    }
    int64_t segSizeOffAbs = 0;
    bool endCluster() {
        if (!inCl) return true;
        int64_t endp = MKV_FTELL(fp); uint64_t sz = (uint64_t)(endp - clSizePos - 8);
        uint8_t v[8]; v[0] = 1; for (int i = 1; i < 8; i++) v[i] = uint8_t(sz >> (8 * (7 - i)));
        if (MKV_FSEEK(fp, clSizePos, SEEK_SET) != 0) return false; fwrite(v, 1, 8, fp); if (MKV_FSEEK(fp, endp, SEEK_SET) != 0) return false;
        inCl = false; return !ferror(fp);
    }
    // (t can be a little under the cluster's: pictures shown before the one they were stored after)
    bool block(uint32_t track, int64_t t, bool key, bool videoKey, const uint8_t* d, size_t n) {
        t = std::max<int64_t>(0, t);
        if (!inCl || videoKey || t - clT > 30000 || t < clT - 30000) {
            if (!endCluster()) return false;
            clT = t; inCl = true;
            int64_t pos = MKV_FTELL(fp);
            if (videoKey) cues.push_back({t, pos - segData});
            EB o; o.id(0x1F43B675); clSizePos = pos + (int64_t)o.b.size();
            for (int i = 0; i < 8; i++) o.b.push_back(0);
            o.u(0xE7, (uint64_t)clT);
            fwrite(o.b.data(), 1, o.b.size(), fp);
        }
        EB tn, h; tn.vint(track);
        h.id(0xA3); h.vint(tn.b.size() + 3 + n); h.raw(tn.b.data(), tn.b.size());
        int16_t rel = int16_t(t - clT);
        h.b.push_back(uint8_t(rel >> 8)); h.b.push_back(uint8_t(rel)); h.b.push_back(key ? 0x80 : 0x00);
        fwrite(h.b.data(), 1, h.b.size(), fp);
        return fwrite(d, 1, n, fp) == n;
    }
    bool finish(double durMs) {
        if (!endCluster()) return false;
        const int64_t cuesPos = MKV_FTELL(fp) - segData;
        { EB c, o;
          for (auto& q : cues) { EB cp, tp; cp.u(0xB3, q.first); tp.u(0xF7, 1); tp.u(0xF1, q.second); cp.el(0xB7, tp); c.el(0xBB, cp); }
          o.el(0x1C53BB6B, c); fwrite(o.b.data(), 1, o.b.size(), fp); }
        const int64_t end = MKV_FTELL(fp);
        { uint64_t sz = end - segData; uint8_t v[8]; v[0] = 1; for (int i = 1; i < 8; i++) v[i] = uint8_t(sz >> (8 * (7 - i)));
          if (MKV_FSEEK(fp, segSizeOffAbs, SEEK_SET) != 0) return false; fwrite(v, 1, 8, fp); }
        { uint64_t x; memcpy(&x, &durMs, 8); uint8_t v[8]; for (int i = 0; i < 8; i++) v[i] = uint8_t(x >> (8 * (7 - i)));
          if (MKV_FSEEK(fp, durPos, SEEK_SET) != 0) return false; fwrite(v, 1, 8, fp); }
        { EB sh, o;
          auto seek = [&](uint32_t idv, int64_t pos) { EB s, idb; idb.id(idv); s.bin(0x53AB, idb.b); s.u(0x53AC, pos); sh.el(0x4DBB, s); };
          seek(0x1549A966, infoPos); seek(0x1654AE6B, tracksPos); seek(0x1C53BB6B, cuesPos);
          o.el(0x114D9B74, sh);
          size_t rem = 128 - o.b.size(); o.b.push_back(0xEC); o.b.push_back(uint8_t(0x80 | (rem - 2))); o.b.resize(128, 0);
          if (MKV_FSEEK(fp, seekPos, SEEK_SET) != 0) return false; fwrite(o.b.data(), 1, 128, fp); }
        if (MKV_FSEEK(fp, end, SEEK_SET) != 0) return false;
        return !ferror(fp);
    }
};

// ------------------------------------------------------------------ tiny persistent worker pool (splits each frame into slices)
struct SlicePool {
    std::vector<std::thread> th; std::mutex m; std::condition_variable cv, dn;
    std::function<void(int, int)> job; int n = 1, gen = 0, left = 0; bool quit = false;
    void start(int threads) {
        n = std::max(1, threads);
        for (int i = 1; i < n; i++) th.emplace_back([this, i] {
#ifdef _WIN32
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
            int seen = 0;
            for (;;) {
                std::unique_lock<std::mutex> l(m);
                cv.wait(l, [&] { return quit || gen != seen; });
                if (quit) return;
                seen = gen; auto j = job; l.unlock();
                j(i, n);
                l.lock(); if (--left == 0) dn.notify_one();
            }
        });
    }
    void run(std::function<void(int, int)> f) {                // f(slice, slices); slice 0 runs on the caller
        if (n == 1) { f(0, 1); return; }
        { std::lock_guard<std::mutex> l(m); job = f; left = n - 1; gen++; }
        cv.notify_all();
        f(0, n);
        std::unique_lock<std::mutex> l(m); dn.wait(l, [&] { return left == 0; });
    }
    ~SlicePool() { { std::lock_guard<std::mutex> l(m); quit = true; } cv.notify_all(); for (auto& t : th) t.join(); }
};

// ------------------------------------------------------------------ frame blender (box filter over each 1/outFps window)
// Source frame i covers [i, i+1) in source-frame units, output frame k covers [k*r, (k+1)*r) with r = srcFps/outFps.
// Integer weights (sum exactly 1024 per output frame) give an exact, Blur-style average with fractional edge frames.
struct FrameBlender {
    int w = 0, h = 0; double r = 4; size_t n = 0;               // n = NV12 bytes per frame
    int64_t nextSrc = 0, outDone = 0;                           // next expected source index, outputs emitted
    std::vector<uint32_t> acc[2]; int accW[2] = {0, 0};
    const uint8_t* last = nullptr; std::vector<uint8_t> outBuf;   // last: caller keeps the previous frame alive until the next add()
    std::function<bool(const uint8_t*, int64_t)> emit;          // (NV12 frame, output index)
    std::unique_ptr<SlicePool> pool;
    void forSlices(std::function<void(size_t, size_t)> f) {     // parallel over [0, n)
        if (!pool) { f(0, n); return; }
        pool->run([&](int i, int k) { size_t a = n * i / k & ~(size_t)63, b = i + 1 == k ? n : (n * (i + 1) / k & ~(size_t)63); f(a, b); });
    }
    void init(int W, int H, double srcFps, double outFps) {
        unsigned hc = std::thread::hardware_concurrency();
        int threads = (int)std::min(4u, std::max(1u, hc / 2));
#ifdef BLEND_FORCE_THREADS
        threads = BLEND_FORCE_THREADS;
#endif
        if (threads > 1 && (size_t)W * H >= 640 * 360) { pool.reset(new SlicePool()); pool->start(threads); }
        w = W; h = H; r = srcFps / outFps; n = (size_t)W * H * 3 / 2;
        for (auto& a : acc) a.assign(n, 0);
        outBuf.resize(n); nextSrc = 0; outDone = 0; accW[0] = accW[1] = 0;
    }
    int cum(int64_t k, double x) const {                        // cumulative weight of output k up to source position x
        double v = (x - k * r) / r; v = std::min(1.0, std::max(0.0, v)); return (int)std::lround(v * 1024);
    }
    bool addOne(const uint8_t* fr, int64_t i) {
        int64_t k0 = (int64_t)std::floor(i / r), k1 = (int64_t)std::floor((i + 1) / r - 1e-9);
        for (int64_t k = std::max(k0, outDone); k <= k1; k++) {
            int wt = cum(k, (double)(i + 1)) - cum(k, (double)i);
            int slot = (int)(k - outDone); if (slot > 1) break;
            if (wt > 0) {
                uint32_t* a = acc[slot].data(); uint32_t w32 = (uint32_t)wt;
                forSlices([&](size_t s0, size_t s1) { for (size_t p = s0; p < s1; p++) a[p] += (uint32_t)fr[p] * w32; });
                accW[slot] += wt;
            }
        }
        // output frame outDone is complete once source position passes its end
        while ((double)(i + 1) >= (outDone + 1) * r - 1e-9) {
            const uint32_t* a = acc[0].data(); uint8_t* o = outBuf.data();
            if (accW[0] == 1024) forSlices([&](size_t s0, size_t s1) { for (size_t p = s0; p < s1; p++) o[p] = (uint8_t)((a[p] + 512) >> 10); });
            else if (accW[0] > 0) { uint32_t ww = (uint32_t)accW[0]; for (size_t p = 0; p < n; p++) o[p] = (uint8_t)((a[p] + ww / 2) / ww); }
            else memcpy(o, fr, n);
            if (!emit(outBuf.data(), outDone)) return false;
            std::swap(acc[0], acc[1]);
            { uint32_t* z = acc[1].data(); forSlices([&](size_t s0, size_t s1) { memset(z + s0, 0, (s1 - s0) * 4); }); }
            accW[0] = accW[1]; accW[1] = 0; outDone++;
        }
        return true;
    }
    // Feed a decoded frame with its source index (display order). Missing indices (dropped frames) repeat the last frame.
    // The previous frame's buffer must stay valid until the next call (callers alternate two buffers).
    bool add(const uint8_t* fr, int64_t i) {
        if (i < nextSrc) return true;                           // duplicate / out of order: ignore
        if (last) for (int64_t g = nextSrc; g < i && g < nextSrc + 1000; g++) if (!addOne(last, g)) return false;
        if (!addOne(fr, i)) return false;
        last = fr; nextSrc = i + 1;
        return true;
    }
};


// ------------------------------------------------------------------ remux: video track of `vidFile` + every audio track of `audFile`
// Audio blocks are copied byte-for-byte (FLAC/PCM, names, default flag), so the output keeps the original tracks exactly.
[[maybe_unused]] static bool mkv_remux_av(const wchar_t* vidFile, const wchar_t* audFile, FILE* out, std::string& err, double* outDurMs = nullptr) {
    MkvReader v, a;
    if (!v.open(vidFile)) { err = "can't read the blended video"; return false; }
    if (!a.open(audFile)) { err = "can't read the original clip"; return false; }
    const MkvTrackInfo* vt = nullptr;
    for (auto& t : v.tracks) if (t.type == 1) { vt = &t; break; }
    if (!vt) { err = "blended file has no video"; return false; }
    std::vector<const MkvBlockRef*> vids, auds;
    for (auto& b : v.blocks) if (b.track == vt->num) vids.push_back(&b);
    if (vids.empty()) { err = "blended file has no frames"; return false; }
    uint64_t maxTn = 0; for (auto& t : a.tracks) maxTn = std::max(maxTn, t.num);
    std::vector<uint32_t> map((size_t)maxTn + 1, 0);
    EB tracks;
    { EB te, vi; te.u(0xD7, 1); te.u(0x73C5, 0xB1A0ull); te.u(0x83, 1); te.s(0x86, vt->codec);
      if (!vt->priv.empty()) te.bin(0x63A2, vt->priv);
      te.u(0x9C, 0); te.u(0x88, 1); te.s(0x22B59C, "und");
      if (vt->defDur) te.u(0x23E383, vt->defDur);
      vi.u(0xB0, vt->w); vi.u(0xBA, vt->h); te.el(0xE0, vi); tracks.el(0xAE, te); }
    uint32_t tn = 2; bool first = true;
    for (auto& t : a.tracks) {
        if (t.type != 2) continue;
        map[t.num] = tn;
        EB te, au; te.u(0xD7, tn); te.u(0x73C5, 0xA0D10ull + tn); te.u(0x83, 2); te.s(0x86, t.codec);
        if (!t.priv.empty()) te.bin(0x63A2, t.priv);
        te.u(0x9C, 0); te.u(0x88, first ? 1 : 0); te.s(0x22B59C, "und"); if (!t.name.empty()) te.s(0x536E, t.name);
        au.f(0xB5, t.rate); au.u(0x9F, t.ch ? t.ch : 2); if (t.bits) au.u(0x6264, t.bits);
        te.el(0xE1, au); tracks.el(0xAE, te); first = false; tn++;
    }
    for (auto& b : a.blocks) if (b.track < map.size() && map[b.track]) auds.push_back(&b);
    std::stable_sort(auds.begin(), auds.end(), [](const MkvBlockRef* x, const MkvBlockRef* y) { return x->t < y->t; });
    MkvStreamWriter w;
    if (!w.begin(out, tracks)) { err = "write failed"; return false; }
    std::vector<uint8_t> buf; size_t ai = 0; int64_t maxT = 0;
    auto audioUpTo = [&](int64_t t) -> bool {
        while (ai < auds.size() && auds[ai]->t < t) {
            const MkvBlockRef* b = auds[ai++];
            if (!a.read(*b, buf) || !w.block(map[b->track], b->t, b->key, false, buf.data(), buf.size())) return false;
            maxT = std::max(maxT, b->t);
        }
        return true;
    };
    for (auto* b : vids) {
        if (!audioUpTo(b->t) || !v.read(*b, buf) || !w.block(1, b->t, b->key, b->key, buf.data(), buf.size())) { err = "write failed (disk full?)"; return false; }
        maxT = std::max(maxT, b->t);
    }
    if (!audioUpTo(INT64_MAX)) { err = "write failed (disk full?)"; return false; }
    double dur = (double)maxT + (vt->defDur ? vt->defDur / 1e6 : 16.7);
    if (outDurMs) *outDurMs = dur;
    if (!w.finish(dur)) { err = "write failed"; return false; }
    return true;
}


// ------------------------------------------------------------------ Blur-compatible settings (f0e/blur ".blur-config.cfg" format)
struct BlurSettings {
    bool blur = true; double amount = 1.0; double outFps = 60; std::string weighting = "equal"; double gamma = 1.0;
    double gStd = 1.0, gMean = 2.0, gB0 = 0, gB1 = 2; bool triangleReverse = false;
    bool filters = false; double brightness = 1, saturation = 1, contrast = 1;
    int quality = 16;
    bool interpolate = false; std::string interpolatedFps; bool deduplicate = false;
    bool advanced = false; int dedupRange = 2; double dedupThreshold = 0.001;   // advanced values only count when "advanced: true"
    int advRange = 2; double advThreshold = 0.001;
    bool preInterpolate = false; std::string preInterpolatedFps = "360", interpMethod = "svp";
    bool overlayDebug = false;                       // clipper debug overlay: paint pixels treated as UI magenta
    int camModel = 1;                                // clipper camera model: auto (default: 60 fps-ish sources) | on | off
    bool dragLock = true;                            // clipper drag lock: on (default) | off
    bool pathDebug = false;                          // clipper pixel debug view: tint each pixel by how it was drawn (off by default)
    bool gpu = true;                                 // Blur's "gpu": false = Clipper's CPU engine on AMD / Intel (NVIDIA always uses CUDA)
    bool retime = true;                              // clipper frame timing: motion (default) | even
    bool hudSharp = false;                           // clipper hud: sharp (UI from the nearest real frame) | blend (default)
    int linearLight = 0;                             // blend as light: 0 stored values (Blur; keeps perceived brightness), 1 balanced, 2 full
    // encoder (from quality / custom ffmpeg filters)
    bool cbr = false; int bitrateMbps = 0, maxrateMbps = 0, cq = -1, preset = 5;
    std::vector<std::string> notes;                              // things we parsed but can't do
};
static inline std::string bl_trim(std::string s) { while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back(); size_t i = 0; while (i < s.size() && isspace((unsigned char)s[i])) i++; return s.substr(i); }
static inline std::string bl_lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }
static inline bool bl_bool(const std::string& v) { std::string l = bl_lower(v); return l == "true" || l == "1" || l == "yes" || l == "on"; }
static inline double bl_num(const std::string& v, double d) { char* e = nullptr; double x = strtod(v.c_str(), &e); return e && e != v.c_str() ? x : d; }
// a frame rate as video has them: 59.94 is 60000 / 1001 (typed as 59.94, it's meant exactly so)
static inline double bl_fps(double f) { const double r = std::round(f); if (std::fabs(f - r) < 1e-3) return r; const double n = r * 1000 / 1001; return r >= 24 && std::fabs(f - n) < 0.006 ? n : f; }
static inline void bl_rate(double f, uint32_t& num, uint32_t& den) { const double r = std::round(f); if (std::fabs(f - r) < 1e-9) { num = (uint32_t)r; den = 1; } else if (std::fabs(f - r * 1000 / 1001) < 1e-6) { num = (uint32_t)(r * 1000); den = 1001; } else { num = (uint32_t)std::lround(f * 1000); den = 1000; } }
static inline std::string bl_fpsText(double f) { char t[32]; snprintf(t, sizeof t, "%.2f", f); std::string s = t; while (s.back() == '0') s.pop_back(); if (s.back() == '.') s.pop_back(); return s; }
// ---- when each frame of a clip is shown. Most clips have one frame rate, whatever their header says, with frames missing here and there:
// then every frame has its slot, and a gap stays a gap. A clip whose frames come at any moment (phones, screen recorders, web videos) has
// no slots: rounded to the nearest, a frame lands up to half a frame early or late and the motion stutters in the blur. Those keep their
// exact times (InterpEngine::exactTau).
struct FrameTimes {
    double fps = 0, t0 = 0; bool vfr = false;
    static double fit(const std::vector<int64_t>& t, double f) {     // the share of frames that lie on f's slots (times are whole milliseconds)
        size_t best = 0; const double tol = 0.12 + 0.55 * f / 1000;      // (rounded down, or all up, they're half a millisecond off on average: a 360 fps clip passed for 360.12)
        for (double off : {0., .5, -.5}) { size_t n = 0; for (int64_t x : t) { const double p = ((double)(x - t[0]) + off) * f / 1000; n += std::fabs(p - std::round(p)) <= tol; } best = std::max(best, n); if (best == t.size() || f < 200) break; }
        return t.empty() ? 0 : (double)best / (double)t.size(); }
    static bool tells(double f) { return 0.55 * f / 1000 < 0.3; }     // (past ~500 fps a millisecond is a good part of a slot: anything fits)
    void init(std::vector<int64_t> t, double header) {               // t: every frame's time (ms), any order; header: what the file says (0: nothing)
        std::sort(t.begin(), t.end()); t.erase(std::unique(t.begin(), t.end()), t.end()); fps = header; t0 = t.empty() ? 0 : (double)t[0]; vfr = false; if (t.size() < 3) { if (fps <= 0) fps = t.size() == 2 ? 1000.0 / (double)(t[1] - t[0]) : 0; return; }
        const double span = (double)(t.back() - t[0]); std::vector<int64_t> d; for (size_t i = 1; i < t.size(); i++) d.push_back(t[i] - t[i - 1]);
        if (header > 0 && (!tells(header) || fit(t, header) >= 0.97) && (double)(t.size() - 1) * 1000 / span >= 0.4 * header) {
            if (tells(header)) for (int m = 5; m > 1; m--) if (fit(t, header / m) >= 0.97) { fps = header / m; break; }   // (a 30 fps game in a file that says 60)
            return; }
        // the rate its frames keep: the usual step (or the quicker ones': every second frame may be missing), then sharpened by how many such
        // steps the whole clip holds
        std::vector<int64_t> q = d; std::sort(q.begin(), q.end());
        for (double at : {0.5, 0.2, 0.05}) { const double med = (double)std::max<int64_t>(1, q[(size_t)(at * (double)(q.size() - 1))]);
            double sum = 0, cnt = 0; for (int64_t x : d) if (std::fabs((double)x - med) <= std::max(1.0, 0.1 * med)) { sum += (double)x; cnt++; }
            double f = 1000 * cnt / sum; for (int k = 0; k < 4; k++) { double n = 0; for (int64_t x : d) n += std::max(1.0, std::round((double)x * f / 1000)); f = n * 1000 / span; }
            if (!tells(f)) { fps = header > 0 ? header : std::round(f); return; }
            for (double c : {std::round(f), std::round(f) * 1000 / 1001, f}) if (std::fabs(c - f) <= 0.004 * f && fit(t, c) >= 0.97) { fps = c; return; } }
        // no slots: numbered at the pace of its quicker frames (so hardly two fall together), each with its own time
        vfr = true; fps = std::min(1000.0, std::max(1000.0 * (double)(t.size() - 1) / span, 1000.0 / (double)std::max<int64_t>(1, q[q.size() / 5])));
    }
    double at(double ms) const { return (ms - t0) * fps / 1000; }    // in slots
};
static inline int bl_mbps(const std::string& v) {                      // "300M", "50000k", "8000000"
    double x = bl_num(v, 0); char u = v.empty() ? 0 : (char)tolower((unsigned char)v.back());
    if (u == 'm') return (int)std::lround(x); if (u == 'k') return (int)std::lround(x / 1000); if (u == 'g') return (int)std::lround(x * 1000);
    return (int)std::lround(x / 1e6);
}
static inline BlurSettings parseBlurConfig(const std::string& text) {
    BlurSettings s; std::string boundStr; double advStd = 1.0, advMean = 2.0;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t e = text.find('\n', pos); if (e == std::string::npos) e = text.size();
        std::string line = bl_trim(text.substr(pos, e - pos)); pos = e + 1;
        if (line.empty() || line[0] == '-' || line[0] == '#' || line[0] == '[') continue;
        size_t c = line.find(':'); if (c == std::string::npos) continue;
        std::string k = bl_lower(bl_trim(line.substr(0, c))), v = bl_trim(line.substr(c + 1));
        if (k == "blur") s.blur = bl_bool(v);
        else if (k == "blur amount") s.amount = bl_num(v, 1);
        else if (k == "blur output fps") s.outFps = std::max(1.0, bl_fps(bl_num(v, 60)));
        else if (k == "blur weighting") s.weighting = bl_lower(v);
        else if (k == "blur gamma") s.gamma = bl_num(v, 1);
        else if (k == "blur weighting gaussian std dev") advStd = bl_num(v, 1);
        else if (k == "blur weighting gaussian mean") advMean = bl_num(v, 2);
        else if (k == "blur weighting gaussian bound" || k == "blur weighting bound") boundStr = v;
        else if (k == "blur weighting triangle reverse") s.triangleReverse = bl_bool(v);
        else if (k == "filters") s.filters = bl_bool(v);
        else if (k == "brightness") s.brightness = bl_num(v, 1);
        else if (k == "saturation") s.saturation = bl_num(v, 1);
        else if (k == "contrast") s.contrast = bl_num(v, 1);
        else if (k == "quality") s.quality = (int)bl_num(v, 16);
        else if (k == "interpolate") s.interpolate = bl_bool(v);
        else if (k == "interpolated fps") s.interpolatedFps = v;
        else if (k == "deduplicate") s.deduplicate = bl_bool(v);
        else if (k == "advanced") s.advanced = bl_bool(v);
        else if (k == "pre-interpolate") s.preInterpolate = bl_bool(v);
        else if (k == "clipper debug overlay" || k == "debug overlay") s.overlayDebug = bl_bool(v);
        else if (k == "clipper camera model" || k == "camera model") { std::string l = bl_lower(v); s.camModel = (l == "off" || l == "false" || l == "no") ? 0 : (l == "on" || l == "true" || l == "yes") ? 2 : 1; }
        else if (k == "gpu") s.gpu = bl_bool(v);
        else if (k == "clipper drag lock" || k == "drag lock") { std::string l = bl_lower(v); s.dragLock = !(l == "off" || l == "false" || l == "no"); }
        else if (k == "clipper pixel debug view" || k == "pixel debug view") { std::string l = bl_lower(v); s.pathDebug = (l == "on" || l == "true" || l == "yes"); }
        else if (k == "clipper frame timing" || k == "frame timing") { std::string l = bl_lower(v); s.retime = !(l == "even" || l == "off" || l == "false" || l == "no"); }
        else if (k == "clipper hud" || k == "hud") { std::string l = bl_lower(v); s.hudSharp = !(l == "blend" || l == "blended" || l == "mix"); }
        else if (k == "linear light" || k == "blend as light" || k == "clipper blend as light") { std::string l = bl_lower(v); s.linearLight = l == "full" || l == "2" ? 2 : (bl_bool(v) || l == "balanced" || l == "1" ? 1 : 0); }
        else if (k == "pre-interpolated fps") s.preInterpolatedFps = v;
        else if (k == "interpolation method" || k == "interpolation program (svp/rife/rife-ncnn)") s.interpMethod = bl_lower(v);
        else if (k == "deduplicate range") s.advRange = (int)bl_num(v, 2);
        else if (k == "deduplicate threshold") s.advThreshold = bl_num(v, 0.001);
        else if (k == "timescale" && bl_bool(v)) s.notes.push_back("timescale");
        else if (k == "custom ffmpeg filters" || k == "ffmpeg override") {
            // pick out encoder settings we can honour with NVENC HEVC
            std::vector<std::string> t; std::string cur;
            for (char ch : v) { if (isspace((unsigned char)ch)) { if (!cur.empty()) t.push_back(cur), cur.clear(); } else cur += ch; }
            if (!cur.empty()) t.push_back(cur);
            for (size_t i = 0; i + 1 < t.size(); i++) {
                std::string o = bl_lower(t[i]), a = bl_lower(t[i + 1]);
                if (o == "-b:v") s.bitrateMbps = bl_mbps(a);
                else if (o == "-maxrate") s.maxrateMbps = bl_mbps(a);
                else if (o == "-rc") s.cbr = a.find("cbr") != std::string::npos;
                else if (o == "-cq" || o == "-qp" || o == "-crf" || o == "-global_quality") s.cq = (int)bl_num(a, -1);
                else if (o == "-preset") {
                    if (a.size() == 2 && a[0] == 'p' && isdigit((unsigned char)a[1])) s.preset = a[1] - '0';
                    else if (a == "slow" || a == "hq" || a == "slower" || a == "veryslow") s.preset = 6;
                    else if (a == "medium" || a == "default") s.preset = 4;
                    else if (a == "fast" || a == "faster" || a == "veryfast" || a == "hp" || a == "ll" || a == "llhp") s.preset = 2;
                }
            }
        }
    }
    // Blur reads the gaussian's std dev, mean and bound only with "advanced: true" (config_blur.cpp); otherwise 1, 2, [0,2]
    // whatever the file says - a config with leftover advanced values gave other weights here than in Blur
    if (!s.advanced) boundStr.clear();
    else { s.gStd = advStd; s.gMean = advMean; }
    if (!boundStr.empty()) {                                           // "[0,2]"
        std::string b = boundStr; for (auto& ch : b) if (ch == '[' || ch == ']' || ch == ',') ch = ' ';
        char* e = nullptr; double x0 = strtod(b.c_str(), &e); double x1 = strtod(e, nullptr); s.gB0 = x0; s.gB1 = x1;
    }
    s.preset = std::min(7, std::max(1, s.preset));
    if (s.advanced) { s.dedupRange = s.advRange; s.dedupThreshold = s.advThreshold; }
    if (!(s.dedupThreshold >= 0)) s.dedupThreshold = 0.001;
    if (s.dedupRange == 0) s.deduplicate = false;                    // Blur: range 0 turns deduplication off
    return s;
}

// ------------------------------------------------------------------ how much each frame in the shutter's time counts
// A weighting is a curve over the n frames of the window, looked at frame by frame and scaled so that they add up to 1:
//   equal       a shutter that is open or shut               ascending, descending   a ramp up to the newest frame, or down from the oldest
//   pyramid     a ramp up to the middle and down again       vegas                   the trapezoid rule: with an even number the two ends count half
//   gaussian    the bell curve exp(-(x - mean)^2 / 2 sigma^2), x going from one bound to the other; _reverse: its mirror image; _sym: about the middle
//   "1, 2, 3"   a list of whole numbers, each holding for its share of the window
struct ShutterCurve {
    enum Shape { Flat, Up, Down, Peak, Trapezoid, Bell, List } shape = Flat;
    bool mirrored = false; double mean = 0, sigma = 1, from = 0, to = 0; std::vector<double> list;

    static bool pick(const BlurSettings& s, ShutterCurve& c) {        // false: no such weighting
        static const struct { const char* name; Shape shape; } known[] = {{"equal", Flat}, {"ascending", Up}, {"descending", Down}, {"triangle", Up}, {"pyramid", Peak},
            {"pyramid_sym", Peak}, {"vegas", Trapezoid}, {"gaussian", Bell}, {"gaussian_reverse", Bell}, {"gaussian_sym", Bell}};
        c.sigma = s.gStd; c.mean = s.gMean; c.from = s.gB0; c.to = s.gB1;
        for (const auto& k : known) if (s.weighting == k.name) {
            c.shape = k.shape;
            if (s.weighting == "triangle" && s.triangleReverse) c.shape = Down;
            c.mirrored = s.weighting == "gaussian_reverse";
            if (s.weighting == "gaussian_sym") { c.to = std::max(std::fabs(s.gB0), std::fabs(s.gB1)); c.from = -c.to; c.mean = 0; }
            return true;
        }
        c.shape = List; std::istringstream in(s.weighting); std::string part;
        while (std::getline(in, part, ',')) {
            part = bl_trim(part); if (part.empty()) continue;
            char* end = nullptr; const long v = std::strtol(part.c_str(), &end, 10); if (*end) return false;
            c.list.push_back((double)v);
        }
        return !c.list.empty();
    }
    double at(int i, int n) const {                                   // frame i of n, the oldest first; not scaled yet
        const int left = i, right = n - 1 - i;                          // how many lie on either side
        auto along = [&](double a, double b) { return right + left ? a + left * (b - a) / (n - 1) : a; };
        switch (shape) {
        case Up: return left + 1;
        case Down: return right + 1;
        case Peak: return std::min(left, right) + 1;
        case Trapezoid: return n % 2 == 0 && left && right ? 2 : 1;
        case Bell: { const double off = along(from, to) - mean; return std::exp(-(off * off) / (2 * sigma * sigma)); }
        case List: return list[(size_t)along(0, (double)list.size() - 0.1)];   // (a little short of the end: the last one holds too, and there is none after it)
        default: return 1;
        }
    }
    std::vector<double> over(int n) const {
        std::vector<double> w; double low = 0, sum = 0;
        for (int i = 0; i < n; i++) { w.push_back(at(i, n)); low = std::min(low, w.back()); }
        if (low < 0) for (double& x : w) x = x - low + 1;               // (a frame can't count less than nothing: the lowest becomes 1)
        for (double x : w) sum += x;
        for (double& x : w) x /= sum;
        if (mirrored) std::reverse(w.begin(), w.end());
        return w;
    }
};
static inline bool blurWeights(const BlurSettings& s, int n, std::vector<double>& out, std::string& err) {
    ShutterCurve c;
    if (!ShutterCurve::pick(s, c)) { err = "invalid blur weighting '" + s.weighting + "'"; return false; }
    std::vector<double> w = c.over(n);
    for (double x : w) if (!std::isfinite(x)) { err = "Invalid blur weights or zero sum"; return false; }
    out.swap(w); return true;
}

// ------------------------------------------------------------------ Blur-style blender: centred weighted window + ChangeFPS frame pick
// Output frame k = weighted average of source frames [c-r, c+r] (clamped to the clip), c = floor(k * srcFps / outFps).
struct BlurBlender {
    int w = 0, h = 0; size_t n = 0; double F = 60, outFps = 60; int r = 0; std::vector<double> wts; std::vector<uint32_t> wq;
    BlurSettings st; bool gammaMode = false; float gLut[256]; std::vector<float> facc;
    std::deque<std::pair<int64_t, std::vector<uint8_t>>> ring; std::vector<std::vector<uint8_t>> spare;
    int64_t nextOut = 0, lastIdx = -1; bool ended = false;
    std::vector<uint32_t> acc; std::vector<uint8_t> outBuf;
    std::unique_ptr<SlicePool> pool;
    std::function<bool(const uint8_t*, int64_t)> emit;
    void forSlices(size_t total, std::function<void(size_t, size_t)> f) {
        if (!pool) { f(0, total); return; }
        pool->run([&](int i, int k) { size_t a = total * i / k & ~(size_t)63, b = i + 1 == k ? total : (total * (i + 1) / k & ~(size_t)63); f(a, b); });
    }
    bool init(int W, int H, double srcFps, const BlurSettings& s, std::string& err) {
        w = W; h = H; n = (size_t)W * H * 3 / 2; F = srcFps; st = s; outFps = s.outFps;
        int bf = 1;
        if (s.blur && s.amount > 0) {
            int gap = (int)(F / outFps); bf = (int)(gap * s.amount);
            if (bf < 1) bf = 1;
            if (bf % 2 == 0) bf += 1;
        }
        if (!blurWeights(s, bf, wts, err)) return false;
        r = bf / 2;
        // integer weights summing to exactly 65536
        wq.assign(bf, 0); double cum = 0; uint32_t prev = 0;
        for (int i = 0; i < bf; i++) { cum += wts[i]; uint32_t c = (uint32_t)std::lround(cum * 65536); if (i == bf - 1) c = 65536; wq[i] = c - prev; prev = c; }
        gammaMode = std::fabs(s.gamma - 1.0) > 1e-6;
        if (gammaMode) { for (int i = 0; i < 256; i++) gLut[i] = (float)std::pow(i / 255.0, s.gamma); facc.assign((size_t)W * H * 3, 0.f); }
        acc.assign(n, 0); outBuf.resize(n);
        unsigned hc = std::thread::hardware_concurrency();
        int threads = (int)std::min(4u, std::max(1u, hc / 2));
#ifdef BLEND_FORCE_THREADS
        threads = BLEND_FORCE_THREADS;
#endif
        if (threads > 1 && (size_t)W * H >= 640 * 360) { pool.reset(new SlicePool()); pool->start(threads); }
        return true;
    }
    const uint8_t* frameAt(int64_t i) {                              // clamped to the clip (Blur pads with first/last frame)
        if (i < ring.front().first) i = ring.front().first;
        if (i > lastIdx) i = lastIdx;
        return ring[(size_t)(i - ring.front().first)].second.data();
    }
    void filtersAndOut() {
        if (!(st.filters && (st.brightness != 1 || st.contrast != 1 || st.saturation != 1))) return;
        double b = st.brightness - 1, c = st.contrast, sa = st.saturation; uint8_t ly[256], lc[256];
        for (int i = 0; i < 256; i++) {
            double y = ((i - 16) / 219.0) * c + b; ly[i] = (uint8_t)std::min(255.0, std::max(0.0, std::round(y * 219 + 16)));
            double u = (i - 128) * sa + 128; lc[i] = (uint8_t)std::min(255.0, std::max(0.0, std::round(u)));
        }
        size_t ys = (size_t)w * h; uint8_t* o = outBuf.data();
        for (size_t p = 0; p < ys; p++) o[p] = ly[o[p]];
        for (size_t p = ys; p < n; p++) o[p] = lc[o[p]];
    }
    bool emitOne(int64_t k) {
        int64_t c = (int64_t)std::floor(k * F / outFps);
        if (!gammaMode) {
            uint32_t* a = acc.data();
            forSlices(n, [&](size_t s0, size_t s1) { memset(a + s0, 0, (s1 - s0) * 4); });
            for (int j = -r; j <= r; j++) {
                const uint8_t* f = frameAt(c + j); uint32_t wt = wq[j + r];
                if (!wt) continue;
                forSlices(n, [&](size_t s0, size_t s1) { for (size_t p = s0; p < s1; p++) a[p] += (uint32_t)f[p] * wt; });
            }
            uint8_t* o = outBuf.data();
            forSlices(n, [&](size_t s0, size_t s1) { for (size_t p = s0; p < s1; p++) o[p] = (uint8_t)((a[p] + 32768) >> 16); });
        } else {                                                     // "blur gamma": blend in gamma-adjusted RGB like Blur
            float* fa = facc.data(); size_t np = (size_t)w * h;
            std::fill(facc.begin(), facc.end(), 0.f);
            for (int j = -r; j <= r; j++) {
                const uint8_t* f = frameAt(c + j); float wt = (float)wts[j + r];
                const uint8_t* uv = f + np;
                forSlices((size_t)h, [&](size_t y0, size_t y1) {
                    for (size_t y = y0; y < y1; y++) for (int x = 0; x < w; x++) {
                        int Y = f[y * w + x] - 16, U = uv[(y / 2) * w + (x & ~1)] - 128, V = uv[(y / 2) * w + (x & ~1) + 1] - 128;
                        int R = (int)std::lround(1.164 * Y + 1.793 * V), G = (int)std::lround(1.164 * Y - 0.213 * U - 0.533 * V), B = (int)std::lround(1.164 * Y + 2.112 * U);
                        float* d = fa + (y * w + x) * 3;
                        d[0] += wt * gLut[std::min(255, std::max(0, R))]; d[1] += wt * gLut[std::min(255, std::max(0, G))]; d[2] += wt * gLut[std::min(255, std::max(0, B))];
                    }
                });
            }
            uint8_t* o = outBuf.data(); uint8_t* ouv = o + np; float ig = (float)(1.0 / st.gamma);
            forSlices((size_t)h / 2, [&](size_t y0, size_t y1) {
                for (size_t yy = y0; yy < y1; yy++) for (int xx = 0; xx < w / 2; xx++) {
                    double su = 0, sv = 0;
                    for (int dy = 0; dy < 2; dy++) for (int dx = 0; dx < 2; dx++) {
                        size_t y = yy * 2 + dy, x = xx * 2 + dx; float* d = fa + (y * w + x) * 3;
                        double R = 255 * std::pow(std::max(0.f, d[0]), ig), G = 255 * std::pow(std::max(0.f, d[1]), ig), B = 255 * std::pow(std::max(0.f, d[2]), ig);
                        o[y * w + x] = (uint8_t)std::min(255.0, std::max(0.0, std::round(16 + 0.183 * R + 0.614 * G + 0.062 * B)));
                        su += 128 - 0.101 * R - 0.339 * G + 0.439 * B; sv += 128 + 0.439 * R - 0.399 * G - 0.040 * B;
                    }
                    ouv[yy * w + xx * 2] = (uint8_t)std::min(255.0, std::max(0.0, std::round(su / 4)));
                    ouv[yy * w + xx * 2 + 1] = (uint8_t)std::min(255.0, std::max(0.0, std::round(sv / 4)));
                }
            });
        }
        filtersAndOut();
        return emit(outBuf.data(), k);
    }
    bool pump() {                                                     // emit every output whose window is fully available
        for (;;) {
            int64_t c = (int64_t)std::floor(nextOut * F / outFps);
            if (ended) { if ((double)nextOut >= std::floor((lastIdx + 1) * outFps / F)) return true; }
            else if (c + r > lastIdx) return true;
            if (!emitOne(nextOut)) return false;
            nextOut++;
            int64_t need = (int64_t)std::floor(nextOut * F / outFps) - r;   // oldest frame still needed
            while (ring.size() > 1 && ring.front().first < need) { spare.push_back(std::move(ring.front().second)); ring.pop_front(); }
        }
    }
    void push(const uint8_t* fr, int64_t i) {
        std::vector<uint8_t> v; if (!spare.empty()) { v = std::move(spare.back()); spare.pop_back(); }
        v.resize(n); memcpy(v.data(), fr, n); ring.emplace_back(i, std::move(v)); lastIdx = i;
    }
    bool add(const uint8_t* fr, int64_t i) {                          // frames in display order; gaps repeat the previous frame
        if (i <= lastIdx) return true;
        if (lastIdx >= 0) for (int64_t g = lastIdx + 1; g < i && g < lastIdx + 1000; g++) { std::vector<uint8_t> prev = ring.back().second; push(prev.data(), g); if (!pump()) return false; }
        push(fr, i);
        return pump();
    }
    bool finish() { if (lastIdx < 0) return true; ended = true; return pump(); }
};

#include "audiodec.h"
#ifdef _WIN32
// ------------------------------------------------------------------ GPU pipeline: NVDEC (CUDA) decode -> blend -> NVENC encode
#define FFNV_LOG_FUNC(logctx, msg, ...)
#define FFNV_DEBUG_LOG_FUNC(logctx, msg, ...)
#include "ffnvcodec/dynlink_loader.h"
#include "gpu_mf.h"
// CUDA (NVIDIA) present and working: the NVDEC / CUDA / NVENC paths. Otherwise (AMD, Intel) Media Foundation + the CPU engine.
static inline bool cudaUsable() {
    static int ok = -1; static std::mutex m; std::lock_guard<std::mutex> l(m);
#ifdef CLIPPER_DEV
    if (getenv("CLIPPER_NOCUDA")) return false;                    // (tests: as on a PC without an NVIDIA card)
#endif
    if (ok < 0) { CudaFunctions* cu = nullptr; CuvidFunctions* cv = nullptr; ok = 0;
        if (cuda_load_functions(&cu, nullptr) >= 0 && cuvid_load_functions(&cv, nullptr) >= 0) { CUdevice d = 0; int n = 0;
            if (cu->cuInit(0) == CUDA_SUCCESS && cu->cuDeviceGetCount(&n) == CUDA_SUCCESS && n > 0 && cu->cuDeviceGet(&d, 0) == CUDA_SUCCESS) ok = 1; }
        if (cv) cuvid_free_functions(&cv); if (cu) cuda_free_functions(&cu); }
    return ok == 1;
}

// ---- AMD Radeon: the same GPU kernels through the HIP runtime that ships with the AMD driver (amdhip64_*.dll) - no ROCm / SDK.
// The HIP driver API mirrors CUDA's (same arguments, 0 = success), so CudaBackend runs on it through a CudaFunctions table of HIP
// functions. Code objects for every Radeon generation HIP runs on (gen_hip.py) are embedded below; the driver picks this GPU's.
// Never tried on a Radeon: they aren't in the program (20 MB; blurring there runs on the CPU) unless CLIPPER_AMD is defined.
#if defined(_WIN32) && defined(__clang__)                 // (build.sh / clang)
#ifdef CLIPPER_AMD
__asm__(".section .rdata,\"dr\"\n.balign 16\n.globl kHipFb\nkHipFb:\n.incbin \"kernels.hipfb\"\n.globl kHipFbEnd\nkHipFbEnd:\n.byte 0\n.text\n");
extern "C" const unsigned char kHipFb[], kHipFbEnd[];
#endif
// The kernels ready-made for each NVIDIA generation (gen_ptx.py): nothing to compile on the user's PC
#define CLIPPER_CUBIN 1
#define CUBIN(n, file) __asm__(".section .rdata,\"dr\"\n.balign 64\n.globl kCubin" #n "\nkCubin" #n ":\n.incbin \"" file "\"\n.globl kCubinEnd" #n "\nkCubinEnd" #n ":\n.byte 0\n.text\n"); extern "C" const unsigned char kCubin##n[], kCubinEnd##n[];
CUBIN(61, "kernels_sm61.z") CUBIN(75, "kernels_sm75.z") CUBIN(86, "kernels_sm86.z") CUBIN(89, "kernels_sm89.z") CUBIN(120, "kernels_sm120.z") CUBIN(0, "kernels_ptx.z")
#undef CUBIN
#endif
struct HipRt {
    HMODULE dll = nullptr; bool ok = false; int dev = 0; std::string name; size_t mem = 0; std::string why;   // why: not usable (for the summary)
    CudaFunctions fn{};
    typedef int (*PInit)(unsigned); typedef int (*PCount)(int*); typedef int (*PSet)(int); typedef int (*PGet)(int*, int); typedef int (*PMem)(size_t*, int);
    typedef int (*PName)(char*, int, int); typedef int (*PHostMalloc3)(void**, size_t, unsigned); typedef int (*PHostMalloc2)(void**, size_t); typedef int (*PHostFree)(void*);
    typedef int (*PElapsed)(float*, void*, void*);
    PSet setDev = nullptr; PHostMalloc3 hostMalloc3 = nullptr; PHostMalloc2 hostMalloc2 = nullptr; PHostFree hostFree = nullptr; PElapsed elapsed = nullptr;
    bool use() { return ok && setDev && setDev(dev) == 0; }           // per thread: this GPU for HIP calls on the calling thread
};
static HipRt& hipRt() {
    static HipRt R; static std::once_flag once;
    std::call_once(once, [] {
        for (const wchar_t* n : {L"amdhip64_7.dll", L"amdhip64_6.dll", L"amdhip64.dll"}) if ((R.dll = LoadLibraryW(n))) break;
        if (!R.dll) { R.why = "no AMD HIP runtime (update the AMD driver)"; return; }
        auto f = [](const char* n) { return (void*)GetProcAddress(R.dll, n); };
        auto init = (HipRt::PInit)f("hipInit"); auto count = (HipRt::PCount)f("hipGetDeviceCount"); auto get = (HipRt::PGet)f("hipDeviceGet");
        auto mem = (HipRt::PMem)f("hipDeviceTotalMem"); auto name = (HipRt::PName)f("hipDeviceGetName");
        R.setDev = (HipRt::PSet)f("hipSetDevice"); R.hostMalloc3 = (HipRt::PHostMalloc3)f("hipHostMalloc"); R.hostMalloc2 = (HipRt::PHostMalloc2)f("hipMallocHost");
        R.hostFree = (HipRt::PHostFree)f("hipHostFree"); R.elapsed = (HipRt::PElapsed)f("hipEventElapsedTime");
        CudaFunctions& c = R.fn;
#define HIPF(m, n) c.m = (decltype(c.m))f(n)
        HIPF(cuMemAlloc, "hipMalloc"); HIPF(cuMemFree, "hipFree"); HIPF(cuMemsetD8Async, "hipMemsetD8Async");
        HIPF(cuMemcpyDtoDAsync, "hipMemcpyDtoDAsync"); HIPF(cuMemcpyDtoHAsync, "hipMemcpyDtoHAsync"); HIPF(cuMemcpyHtoDAsync, "hipMemcpyHtoDAsync");
        HIPF(cuModuleLoadData, "hipModuleLoadData"); HIPF(cuModuleGetFunction, "hipModuleGetFunction"); HIPF(cuModuleGetGlobal, "hipModuleGetGlobal"); HIPF(cuModuleUnload, "hipModuleUnload");
        HIPF(cuStreamCreate, "hipStreamCreateWithFlags"); HIPF(cuStreamDestroy, "hipStreamDestroy"); HIPF(cuStreamSynchronize, "hipStreamSynchronize");
        HIPF(cuEventCreate, "hipEventCreateWithFlags"); HIPF(cuEventDestroy, "hipEventDestroy"); HIPF(cuEventRecord, "hipEventRecord");
        HIPF(cuEventSynchronize, "hipEventSynchronize"); HIPF(cuEventQuery, "hipEventQuery"); HIPF(cuLaunchKernel, "hipModuleLaunchKernel");
#undef HIPF
        if (!init || !count || !get || !R.setDev || !c.cuMemAlloc || !c.cuMemFree || !c.cuMemsetD8Async || !c.cuMemcpyDtoDAsync || !c.cuMemcpyDtoHAsync || !c.cuMemcpyHtoDAsync || !c.cuModuleLoadData
            || !c.cuModuleGetFunction || !c.cuModuleGetGlobal || !c.cuModuleUnload || !c.cuStreamCreate || !c.cuStreamDestroy || !c.cuStreamSynchronize || !c.cuEventCreate
            || !c.cuEventDestroy || !c.cuEventRecord || !c.cuEventSynchronize || !c.cuEventQuery || !c.cuLaunchKernel) { R.why = "the AMD HIP runtime is incomplete (update the AMD driver)"; return; }
        int n = 0;
        if (init(0) != 0 || count(&n) != 0 || n <= 0) { R.why = "no GPU the AMD HIP runtime can use"; return; }
        size_t best = 0; int bi = -1;                                   // several AMD GPUs (iGPU + card): the one with the most memory
        for (int i = 0; i < n; i++) { int d = 0; size_t m = 0; if (get(&d, i) != 0) continue; if (mem) mem(&m, d); if (bi < 0 || m > best) { best = m; bi = i; } }
        if (bi < 0) { R.why = "no GPU the AMD HIP runtime can use"; return; }
        R.dev = bi; R.mem = best;
        if (name) { char b[256] = {}; int d = 0; if (get(&d, bi) == 0 && name(b, (int)sizeof b - 1, d) == 0) R.name = b; }
        R.ok = true;
    });
    return R;
}
#include "unpack.h"
#include "clrt.h"                                                      // AMD and Intel: the same kernels through OpenCL
static HipRt::PHostMalloc3 g_hipHostMalloc3 = nullptr; static HipRt::PHostMalloc2 g_hipHostMalloc2 = nullptr;
// Host -> GPU copies, CUDA's guarantee on HIP: CUDA has read an ordinary host buffer by the time cuMemcpyHtoDAsync returns, so the
// caller may change or free it right away (the backend does: the sub-frame list is rewritten for the next frame, the sharp-detail
// switch is a local). HIP doesn't promise that. So the data is first copied into a slot of our own that stays untouched until an
// event says the GPU copy is done - the same behaviour as CUDA, and still asynchronous.
struct HipUpRing {
    struct Slot { std::vector<uint8_t> buf; CUevent ev = nullptr; bool used = false; };
    std::mutex m; Slot slots[128]; int next = 0;
};
static HipUpRing g_hipUp;
static tcuMemcpyHtoDAsync_v2* hipH2DRaw() { HipRt& R = hipRt(); static tcuMemcpyHtoDAsync_v2* raw = nullptr; static std::once_flag o;
    std::call_once(o, [&] { if (R.dll) raw = (tcuMemcpyHtoDAsync_v2*)(void*)GetProcAddress(R.dll, "hipMemcpyHtoDAsync"); }); return raw; }
static CUresult CUDAAPI hipH2DWrap(CUdeviceptr dst, const void* src, size_t n, CUstream st) {
    HipRt& R = hipRt(); tcuMemcpyHtoDAsync_v2* raw = hipH2DRaw();
    if (!raw) return (CUresult)1;
    if (n > (256u << 10)) {                                            // big (rare here): wait for this copy instead of keeping a copy of it
        CUresult r = raw(dst, src, n, st); return r != CUDA_SUCCESS ? r : R.fn.cuStreamSynchronize(st);
    }
    std::lock_guard<std::mutex> l(g_hipUp.m);
    HipUpRing::Slot& sl = g_hipUp.slots[g_hipUp.next]; g_hipUp.next = (g_hipUp.next + 1) % 128;
    if (sl.used && sl.ev && R.fn.cuEventSynchronize(sl.ev) != CUDA_SUCCESS) return (CUresult)1;   // this slot's previous copy has finished
    if (!sl.ev && R.fn.cuEventCreate(&sl.ev, 2 /*disable timing*/) != CUDA_SUCCESS) { sl.ev = nullptr; }
    sl.buf.assign((const uint8_t*)src, (const uint8_t*)src + n);
    CUresult r = raw(dst, sl.buf.data(), n, st);
    if (r != CUDA_SUCCESS) return r;
    if (sl.ev && R.fn.cuEventRecord(sl.ev, st) == CUDA_SUCCESS) sl.used = true;
    else { sl.used = false; if (R.fn.cuStreamSynchronize(st) != CUDA_SUCCESS) return (CUresult)1; }   // no event: wait for the copy itself
    return CUDA_SUCCESS;
}
static CUresult CUDAAPI hipAllocHostWrap(void** p, size_t n) { return (CUresult)(g_hipHostMalloc3 ? g_hipHostMalloc3(p, n, 0) : g_hipHostMalloc2 ? g_hipHostMalloc2(p, n) : 1); }
static CUresult CUDAAPI hipFreeHostWrap(void* p) { HipRt& R = hipRt(); return (CUresult)(R.hostFree ? R.hostFree(p) : 1); }
static CUresult CUDAAPI hipElapsedWrap(float* ms, CUevent a, CUevent b) { HipRt& R = hipRt(); return (CUresult)(R.elapsed ? R.elapsed(ms, a, b) : 1); }

// ------------------------------------------------------------------ preview (Trim & preview window): the blurred frames and the
// original frame at each output moment, rendered to memory at a small size (no file, no encoder)
// A decoded 4:4:4 picture (NVDEC: three planes, each `rows` high) brought to NV12 in memory. y / uv: where it goes (either may be null)
static inline bool nv444Host(CudaFunctions* cu, unsigned long long dev, unsigned pitch, int rows, int w, int h, uint8_t* y, uint8_t* uv, int dp) {
    static thread_local std::vector<uint8_t> t; t.resize((size_t)w * h * 2);
    CUDA_MEMCPY2D m{}; m.srcMemoryType = CU_MEMORYTYPE_DEVICE; m.srcPitch = pitch; m.dstMemoryType = CU_MEMORYTYPE_HOST; m.WidthInBytes = w; m.Height = h;
    if (y) { m.srcDevice = (CUdeviceptr)dev; m.dstHost = y; m.dstPitch = dp; if (cu->cuMemcpy2D(&m) != CUDA_SUCCESS) return false; }
    if (!uv) return true;
    for (int c = 0; c < 2; c++) { m.srcDevice = (CUdeviceptr)(dev + (unsigned long long)pitch * rows * (c + 1)); m.dstHost = t.data() + (size_t)w * h * c; m.dstPitch = w; if (cu->cuMemcpy2D(&m) != CUDA_SUCCESS) return false; }
    for (int j = 0; j < h / 2; j++) for (int i = 0; i < w / 2; i++) for (int c = 0; c < 2; c++) uv[(size_t)j * dp + 2 * i + c] = ic_c444(t.data() + (size_t)w * h * c, w, w, h, i, j);
    return true;
}
#endif   // _WIN32 (what follows builds anywhere: the tests use it as it is)
struct SmallFrame { int w = 0, h = 0; std::vector<uint8_t> y, uv; };   // y: w*h, uv: (w/2)*(h/2) interleaved U,V
// NV12 (pitch) -> SmallFrame, box filter of s x s
static inline void nv12Small(const uint8_t* Y, const uint8_t* UV, int pitch, int W, int H, int s, SmallFrame& o) {
    s = std::max(1, s); o.w = (W / s) & ~1; o.h = (H / s) & ~1; if (o.w < 2 || o.h < 2) { o.w = o.h = 0; return; }
    o.y.resize((size_t)o.w * o.h); o.uv.resize((size_t)o.w * o.h / 2);
    for (int y = 0; y < o.h; y++) for (int x = 0; x < o.w; x++) {
        unsigned t = 0; for (int yy = 0; yy < s; yy++) { const uint8_t* r = Y + (size_t)(y * s + yy) * pitch + x * s; for (int xx = 0; xx < s; xx++) t += r[xx]; }
        o.y[(size_t)y * o.w + x] = (uint8_t)((t + s * s / 2) / (s * s));
    }
    const int cw = o.w / 2, ch = o.h / 2;                              // chroma: s x s chroma samples per small chroma sample
    for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) for (int c = 0; c < 2; c++) {
        unsigned t = 0; int n = 0;
        for (int yy = 0; yy < s; yy++) { int sy = y * s + yy; if (sy >= H / 2) break; const uint8_t* r = UV + (size_t)sy * pitch;
            for (int xx = 0; xx < s; xx++) { int sx = x * s + xx; if (sx >= W / 2) break; t += r[2 * sx + c]; n++; } }
        o.uv[(size_t)y * o.w + 2 * x + c] = (uint8_t)(n ? (t + n / 2) / n : 128);
    }
}
struct PreviewSink {
    int maxW = 640;                                                  // small frames at most this wide
    std::vector<SmallFrame> blurred, orig;                           // per output frame of the range, same count
    double outFps = 60, t0 = 0;                                      // the first frame's time in the clip (s)
    std::string info;
};
struct BlendCfg {
    BlurSettings blur; std::wstring customBase; std::wstring suffix = L" (blur)";
    bool fps = false;                                                // first-person game: camera model always on
    bool autoBlur = false;                                           // best quality, slow (also: sharp detail - bicubic luma)
    bool dynamicBlur = true;                                         // per output frame exposure (InterpEngine::dynAmount)
    int smartQuality = 2;                                            // Smart Blur Quality: 0 Fast, 1 Middle, 2 Perfect (ICQual)
    int noBlocks = 1;                                                // "Never show blocks": 0 off, 1 auto, 2 on
    int camMode = 1; bool dragLock = true, evenTiming = true, hudSharp = true, linLight = false;   // the app's Clipper switches (they replace the config's clipper keys)
    bool autoConfig = false;                                         // blur amount, interpolated fps, dedup from the clip (AutoAnalysis)
    bool pathDebug = false;                                          // tint every pixel by how it was drawn (ic_path_tint)
    bool av1 = false;                                                // AV1 output when the GPU can (RTX 40+), else HEVC
    double tIn = -1, tOut = -1;                                      // trim (s from the clip's start; < 0: from the start / to the end)
    std::vector<uint64_t> mute;                                      // audio track numbers left out of the output
    TrackLevels levels;
    std::vector<uint64_t> mono;                                      // audio track numbers made mono in the output
    bool safeDecode = false;                                         // NVIDIA: decode with Windows' decoder instead of NVDEC's library (after that crashed, see blurproc.h)
    int careful = 0;                                                 // after the driver stopped a blur: 1 one kernel at a time, 2 also the plainest kernels only (blurproc.h)
    PreviewSink* preview = nullptr;                                  // render to memory instead of a file (tIn..tOut)
    std::vector<BlurSettings> chain;                                 // configs run after `blur` (up to 2 more), each on what comes out of the one before; the last one's output settings are the file's
    std::vector<std::string> names;                                  // what the configs are called, for the file's comment
    bool turbo = false;                                              // use as much of the PC as it safely can
}; // output: "<name><suffix>.mkv"
#define BLEND_HAS_CHAIN 1
#ifdef _WIN32

// ---- AV1 in Matroska: CodecPrivate is av1C (4 bytes + the sequence header OBU); blocks are temporal units of OBUs with sizes,
// temporal delimiters left out
struct Av1Bits { const uint8_t* p; size_t n, pos = 0; bool bad = false;
    uint32_t f(int k) { uint32_t v = 0; for (int i = 0; i < k; i++) { if (pos >= n * 8) { bad = true; return 0; } v = (v << 1) | ((p[pos >> 3] >> (7 - (pos & 7))) & 1); pos++; } return v; }
    uint32_t uvlc() { int lz = 0; while (!f(1)) { if (bad || ++lz > 31) { bad = true; return 0; } } return lz ? f(lz) + ((1u << lz) - 1) : 0; } };
static inline bool av1_obu(const uint8_t* p, size_t n, size_t& pos, int& type, size_t& hdr, size_t& len) {   // next OBU at pos
    if (pos >= n) return false; size_t q = pos; uint8_t h = p[q++]; type = (h >> 3) & 15; bool ext = (h >> 2) & 1, hasSize = (h >> 1) & 1;
    if (ext) { if (q >= n) return false; q++; }
    uint64_t sz = 0;
    if (hasSize) { for (int i = 0; i < 8; i++) { if (q >= n) return false; uint8_t b = p[q++]; sz |= (uint64_t)(b & 0x7F) << (7 * i); if (!(b & 0x80)) break; } }
    else sz = n - q;
    if (q + sz > n) return false;
    hdr = q - pos; len = hdr + (size_t)sz; return true;
}
static inline void av1_strip_td(const uint8_t* p, size_t n, std::vector<uint8_t>& o) {
    o.clear(); size_t pos = 0, hdr, len; int type;
    while (av1_obu(p, n, pos, type, hdr, len)) { if (type != 2 && type != 15) o.insert(o.end(), p + pos, p + pos + len); pos += len; }   // 2: temporal delimiter, 15: padding
    if (o.empty()) o.assign(p, p + n);
}
static inline std::vector<uint8_t> av1_build_av1c(const uint8_t* p, size_t n) {
    size_t pos = 0, hdr, len; int type; const uint8_t* sh = nullptr; size_t shLen = 0, shHdr = 0;
    while (av1_obu(p, n, pos, type, hdr, len)) { if (type == 1) { sh = p + pos; shLen = len; shHdr = hdr; break; } pos += len; }
    uint8_t profile = 0, level = 8, tier = 0;                          // defaults: Main, level 4.0
    if (sh) {
        Av1Bits b{sh + shHdr, shLen - shHdr};
        profile = (uint8_t)b.f(3); b.f(1); bool reduced = b.f(1);
        if (reduced) level = (uint8_t)b.f(5);
        else {
            bool timing = b.f(1), dmi = false; int bdl = 0;
            if (timing) { b.f(32); b.f(32); if (b.f(1)) b.uvlc(); dmi = b.f(1); if (dmi) { bdl = (int)b.f(5) + 1; b.f(32); b.f(5); b.f(5); } }
            bool idd = b.f(1); int ops = (int)b.f(5) + 1;
            for (int i = 0; i < ops && !b.bad; i++) {
                b.f(12); uint8_t lv = (uint8_t)b.f(5), tr = lv > 7 ? (uint8_t)b.f(1) : 0;
                if (i == 0) { level = lv; tier = tr; }
                if (dmi && b.f(1)) { b.f(bdl); b.f(bdl); b.f(1); }
                if (idd && b.f(1)) b.f(4);
            }
        }
        if (b.bad) { profile = 0; level = 8; tier = 0; }
    }
    std::vector<uint8_t> c = {0x81, (uint8_t)((profile << 5) | (level & 31)), (uint8_t)((tier << 7) | (0 << 6) | (0 << 5) | (0 << 4) | (1 << 3) | (1 << 2) | 0), 0};   // 8-bit 4:2:0
    if (sh) c.insert(c.end(), sh, sh + shLen);
    return c;
}

#include "unpack.h"
#ifndef CLIPPER_CUBIN
#include "kernels_ptx.h"
#endif

// ------------------------------------------------------------------ CUDA backend for the interpolation engine (kernels from kernels.cu)
// where blending time goes (seconds the CPU spent waiting on each engine)
struct BlendTimes { double gpu = 0, enc = 0, total = 0; };
struct ScopedTime { double& d; std::chrono::steady_clock::time_point s = std::chrono::steady_clock::now();
                    ~ScopedTime() { d += std::chrono::duration<double>(std::chrono::steady_clock::now() - s).count(); } };
// The kernels on this NVIDIA GPU: the ready-made code for its generation, or - a GPU there's none for, or a driver that won't take
// it - compiled from PTX by the driver (up to a minute the first time; it keeps the result).
// (null: none for this one)
inline bool g_kernelsPtx = false;                                      // the driver compiles them itself (BlendCfg::careful)
#ifdef CLIPPER_CUBIN
// opened once, and kept: every part of a Turbo blur loads the same, and nothing says the driver doesn't look at it later
static inline const std::vector<uint8_t>& kernelCode(int sm) {
    static std::mutex m; static std::map<int, std::vector<uint8_t>> open; std::lock_guard<std::mutex> l(m); std::vector<uint8_t>& o = open[sm];
    #define K(n) if (o.empty() && sm == n) o = unpack(kCubin##n, kCubinEnd##n - kCubin##n);
    K(0) K(61) K(75) K(86) K(89) K(120)
    #undef K
    return o;
}
#endif
static inline const unsigned char* readyKernels(CudaFunctions* cu) {
#ifdef CLIPPER_CUBIN
    CUdevice dev = 0; int major = 0, minor = 0;
    if (!g_kernelsPtx && !getenv("CLIPPER_PTX") && cu->cuDeviceGetAttribute && cu->cuDeviceGet(&dev, 0) == CUDA_SUCCESS &&
        cu->cuDeviceGetAttribute(&major, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR, dev) == CUDA_SUCCESS && cu->cuDeviceGetAttribute(&minor, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR, dev) == CUDA_SUCCESS) {
        const int sm = major * 10 + minor;              // (code for x.y runs on every x.z with z >= y)
        const int is = sm == 61 || sm == 75 || sm == 89 || sm == 120 ? sm : major == 8 && sm >= 86 && sm != 87 ? 86 : 0;
        if (is && !kernelCode(is).empty()) return kernelCode(is).data();
    }
#endif
    return nullptr;
}
static inline bool tooOld(CudaFunctions* cu) {                          // before compute 5.2 (the GTX 900 series): the kernels need that much
    CUdevice dev = 0; int major = 0, minor = 0; return cu->cuDeviceGetAttribute && cu->cuDeviceGet(&dev, 0) == CUDA_SUCCESS &&
        cu->cuDeviceGetAttribute(&major, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR, dev) == CUDA_SUCCESS && cu->cuDeviceGetAttribute(&minor, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR, dev) == CUDA_SUCCESS && major * 10 + minor < 52;
}
static inline CUresult loadKernels(CudaFunctions* cu, CUmodule* mod, bool* ptx = nullptr) {
    if (const unsigned char* k = readyKernels(cu)) { const CUresult r = cu->cuModuleLoadData(mod, k); if (r == CUDA_SUCCESS && *mod) return r; *mod = nullptr; if ((int)r == 2) return r; }   // (2: no memory left - compiling them takes more)
    if (ptx) *ptx = true;
#ifdef CLIPPER_CUBIN
    const auto& k = kernelCode(0); return k.empty() ? (CUresult)200 /*CUDA_ERROR_INVALID_IMAGE*/ : cu->cuModuleLoadData(mod, k.data());
#else
    return cu->cuModuleLoadData(mod, kKernelsPtx);
#endif
}
// The big blending kernels exist twice: as compiled, and held to fewer registers (more of the picture in flight at once, more
// memory traffic). Which is faster depends on the GPU, so the first launches take turns, timed, and the faster one stays.
struct KernelRace { int pick = -1, turn = 0, n[2] = {}; double ms[2] = {}; };
// What the GPU was given last and what it said, in plain memory another process can read (blurproc.h): when the driver takes the whole
// process down - it does that by itself after a fault on the card, with no word about it - this still tells which kernel it was. step: every
// kernel is waited for before the next, so the name is the right one; otherwise the card can be a few kernels behind.
struct GpuTrace {
    std::atomic<uint32_t> launches; std::atomic<int> error, step, picture; char kernel[24], failed[24], stage[24];
    static void put(char (&d)[24], const char* s) { size_t i = 0; for (; s && s[i] && i < 23; i++) d[i] = s[i]; d[i] = 0; }
};
inline GpuTrace g_gpuTraceHere{}; inline GpuTrace* g_gpuTrace = &g_gpuTraceHere;
// a call that isn't a launch: after a fault or a driver reset every one of them fails, and the first to say so is as often a copy or a wait
// as a kernel. Noted too, so that it isn't taken for something else ("out of memory"): only 2 (CUDA_ERROR_OUT_OF_MEMORY) is that
static inline bool gpuSaid(CUresult r, const char* what) {
    GpuTrace& t = *g_gpuTrace; if (r != CUDA_SUCCESS && (int)r != 2 && !t.error) { GpuTrace::put(t.failed, what); t.error = (int)r; }
    return r == CUDA_SUCCESS;
}
struct GpuStage { char was[24]; GpuStage(const char* s) { memcpy(was, g_gpuTrace->stage, sizeof was); GpuTrace::put(g_gpuTrace->stage, s); } ~GpuStage() { memcpy(g_gpuTrace->stage, was, sizeof was); } };   // what the CPU is at
inline KernelRace g_kernelRace[4];                       // (for as long as Clipper runs: every later blur starts decided)
struct CudaBackend : ICBackend {
    CUfunction fRace[4][2] = {};                         // [k_synth_fast, k_synth, k_draw, k_plan][as compiled, fewer registers]
    std::map<CUfunction, const char*> fName; std::map<std::string, double> took;   // GPU seconds per kernel (harvest)
    CudaFunctions* cu = nullptr; CUmodule mod = nullptr; CUdeviceptr sharpPtr = 0; int sharpSet = -1;   // ic_g_sharp in the module
    CUfunction fMeC = nullptr, fC444 = nullptr, fCamVote = nullptr, fBoxW = nullptr, fRefineL = nullptr, fSmall = nullptr, fSmallEnd = nullptr, fObjL = nullptr, fObj = nullptr, fObj2 = nullptr, fObjEnd = nullptr;
    // the block searches shared out over many threads (k_small, k_obj): the list, the blocks' bests, their rows. Off: one thread a block (no room for it, or the GPU check says so)
    static const int kShare = 8192, kShareObj = 4096; bool split = true, ptx = false; CUdeviceptr shareBuf = 0; long long nShared = 0, nBox = 0; const char* noShare = nullptr;
    uint64_t shared(size_t off) const { return (uint64_t)shareBuf + off; }   // 0: the list, 4 (kShare + 1): the bests, + 12 kShare: the rows
    bool shareReady(size_t bests) {
        if (!split || !fRefineL || !fSmall || !fSmallEnd || !fObjL || !fObj || !fObj2 || !fObjEnd) { if (split) noShare = "searches one thread a block (kernels missing)"; return false; }
        if (!shareBuf && cu->cuMemAlloc(&shareBuf, 4 * (size_t)(kShare + 1) + 12 * (size_t)kShare + 12 * (size_t)IC_SHARE * kShareObj + kPad) != CUDA_SUCCESS) { shareBuf = 0; split = false; noShare = "searches one thread a block (no GPU memory for more)"; return false; }
        nShared++;
        return zero(shared(0), 4) && zero(shared(4 * (kShare + 1)), bests, 0xff);
    }
    std::string fallbacks() const { std::string s = noShare ? noShare : ""; auto off = [&](bool on, const char* t) { if (on) s += (s.empty() ? "" : "; ") + std::string(t); }; off(!fBoxW, "streak copies a byte at a time"); off(!side, "one queue for decoding and blending"); off(!evEl, "no GPU timers"); return s; }
    CUfunction fDown = nullptr, fMe = nullptr, fMed = nullptr, fSynth = nullptr, fFinal = nullptr, fDiff = nullptr, fBg = nullptr, fTiles = nullptr, fTrkD = nullptr, fTrkM = nullptr, fTrkT = nullptr, fOccFill = nullptr, fDragSad = nullptr, fDragMask = nullptr, fWideClean = nullptr, fDragExt = nullptr, fCamFix = nullptr, fBlkTex = nullptr, fMid = nullptr, fLiteSoft = nullptr, fTurnS = nullptr, fTurnP = nullptr, fTiny = nullptr, fThing = nullptr, fThingF = nullptr, fConf = nullptr, fSmooth = nullptr, fCalm = nullptr, fRefine = nullptr, fOvlC = nullptr, fOvlM = nullptr, fOvlX = nullptr, fOvlFill = nullptr, fOvlCommit = nullptr, fBox = nullptr, fSynthF = nullptr, fOvlScat = nullptr, fBox2 = nullptr, fOvlSharp = nullptr, fOvlHold = nullptr, fHudCell = nullptr, fHudEdge = nullptr, fHudLine = nullptr, fHudBack = nullptr, fHudCells = nullptr, fHudVec = nullptr, fHudPlate = nullptr, fHudSee = nullptr, fHudHid = nullptr, fHudFill = nullptr, fLiteVote = nullptr, fLiteWide = nullptr, fLiteMask = nullptr, fLiteL = nullptr, fLite = nullptr, fLiteOwn = nullptr, fLiteSpread = nullptr, fLiteDone = nullptr, fStrip = nullptr, fFix[12] = {}, fPlan = nullptr, fDraw = nullptr, fDrawCam = nullptr, fGrad = nullptr, fOwn = nullptr, fPlanFill = nullptr;
    CUdeviceptr diffBuf = 0; size_t diffCap = 0; std::vector<unsigned> diffHost;
    // sub-frame lists go through device memory (a by-value kernel argument this big would be copied by every thread)
    static const int kSlRing = 16; CUdeviceptr slRing = 0; int slNext = 0; CUdeviceptr doneBuf = 0, listBuf = 0, listBuf2 = 0, listBuf3 = 0;   // per quad: done by the lean kernel; the ones that weren't (how many, then their numbers)
    long long leanStat[5] = {}; long long synthN = 0; uint8_t* statHost = nullptr; CUevent statEv = nullptr; bool statPending = false;
    typedef CUresult (CUDAAPI* PAllocHost)(void**, size_t); typedef CUresult (CUDAAPI* PFreeHost)(void*); PAllocHost allocHost = nullptr; PFreeHost freeHost = nullptr;
    std::string err;
    bool amd = false;                                    // running on the AMD HIP runtime (hipRt) instead of CUDA
    bool open = false;                                   // on OpenCL (clRt): AMD and Intel
    // the kernels through OpenCL: all there, as on CUDA (minus the builds with fewer registers, which are a matter of NVIDIA's compiler)
    bool loadCl() {
        ClRt& R = clRt(); if (!R.ok) { err = R.why; return false; }
        open = true; evEl = clc::evTime; allocHost = clc::hostNew; freeHost = clc::hostEnd;
        if (!load(&R.fn)) { if (!R.why.empty()) err = R.why; return false; }
        return true;
    }
    bool load(CudaFunctions* c, bool hip = false) {
        cu = c; amd = hip;
#ifdef CLIPPER_AMD
        CUresult r = hip ? cu->cuModuleLoadData(&mod, (const void*)kHipFb) : tooOld(cu) ? (CUresult)209 : loadKernels(cu, &mod, &ptx);
#else
        if (hip) { err = "this build has no AMD GPU kernels"; return false; }
        CUresult r = open ? cu->cuModuleLoadData(&mod, nullptr) : tooOld(cu) ? (CUresult)209 : loadKernels(cu, &mod, &ptx);
#endif
        if (r != CUDA_SUCCESS) { err = hip ? "the GPU kernels don't load on this Radeon (error " + std::to_string((int)r) + ": an older generation, or update the AMD driver)"
                                           : (int)r == 2 ? std::string("Out of GPU memory.") : (int)r == 209 /*no code for this GPU*/ ? std::string("Blurring needs a GTX 900 series card or newer.") : "GPU kernels failed to load (error " + std::to_string((int)r) + ") - update your NVIDIA driver"; return false; }
        auto get = [&](CUfunction& f, const char* n) { if (cu->cuModuleGetFunction(&f, mod, n) != CUDA_SUCCESS) return false; fName[f] = n; return true; };
        if (cu->cuStreamCreate(&side, CU_STREAM_NON_BLOCKING) != CUDA_SUCCESS) side = nullptr;
        if (hip) { HipRt& R = hipRt(); g_hipHostMalloc3 = R.hostMalloc3; g_hipHostMalloc2 = R.hostMalloc2;
                   cu->cuMemcpyHtoDAsync = hipH2DWrap;                     // host buffers may change right after the call (see hipH2DWrap)
                   evEl = R.elapsed ? hipElapsedWrap : nullptr; allocHost = (R.hostMalloc3 || R.hostMalloc2) && R.hostFree ? hipAllocHostWrap : nullptr; freeHost = R.hostFree ? hipFreeHostWrap : nullptr; }
        else if (HMODULE nm = open ? nullptr : GetModuleHandleW(L"nvcuda.dll")) { evEl = (PEvEl)(void*)GetProcAddress(nm, "cuEventElapsedTime");
            allocHost = (PAllocHost)(void*)GetProcAddress(nm, "cuMemAllocHost_v2"); freeHost = (PFreeHost)(void*)GetProcAddress(nm, "cuMemFreeHost"); }
        get(fMid, "k_mid"); get(fMeC, "k_me_c"); get(fTurnS, "k_turn_scan"); get(fTurnP, "k_turn_pick"); get(fTiny, "k_tiny"); get(fThing, "k_thing_scan"); get(fThingF, "k_thing_fine"); if (!hip) { get(fLiteVote, "k_lite_vote"); get(fLiteWide, "k_lite_wide"); get(fLiteMask, "k_lite_mask"); get(fLiteL, "k_lite_l"); get(fLiteSoft, "k_lite_soft"); get(fLite, "k_lite"); get(fLiteOwn, "k_lite_own"); get(fLiteSpread, "k_lite_spread"); get(fLiteDone, "k_lite_done"); get(fStrip, "k_strip"); get(fC444, "k_c444"); get(fBoxW, "k_boxw"); get(fRefineL, "k_refine_l"); get(fSmall, "k_small"); get(fSmallEnd, "k_small_end"); get(fObjL, "k_obj_l"); get(fObj, "k_obj"); get(fObj2, "k_obj2"); get(fObjEnd, "k_obj_end"); }
        if (!get(fDown, "k_down") || !get(fMe, "k_me") || !get(fMed, "k_median") || !get(fSynth, "k_synth") || !get(fFinal, "k_final") || !get(fDiff, "k_rowdiff") || !get(fBg, "k_bg") || !get(fTiles, "k_tiles") || !get(fTrkD, "k_trk_desc") || !get(fTrkM, "k_trk_match") || !get(fTrkT, "k_trk_tile") || !get(fOccFill, "k_occfill") || !get(fDragSad, "k_drag_sad") || !get(fDragMask, "k_drag_mask") || !get(fWideClean, "k_wide_clean") || !get(fDragExt, "k_drag_ext") || !get(fCamFix, "k_cam_fix") || !get(fBlkTex, "k_blk_tex") || !get(fConf, "k_conf") || !get(fSmooth, "k_smooth") || !get(fCalm, "k_calm") || !get(fRefine, "k_refine") || !get(fOvlC, "k_ovl_count") || !get(fHudCell, "k_hud_cell") || !get(fHudEdge, "k_hud_edge") || !get(fHudLine, "k_hud_line") || !get(fHudBack, "k_hud_back") || !get(fHudCells, "k_hud_cells") || !get(fHudVec, "k_hud_vec") || !get(fHudHid, "k_hud_hid") || !get(fHudFill, "k_hud_fill") || !get(fHudPlate, "k_hud_plate") || !get(fHudSee, "k_hud_see") || !get(fOvlM, "k_ovl_mask") || !get(fOvlX, "k_ovl_ctx") || !get(fOvlFill, "k_ovl_fill") || !get(fOvlCommit, "k_ovl_commit") || !get(fBox, "k_box") || !get(fSynthF, "k_synth_fast") || !get(fOvlScat, "k_ovl_scatter") || !get(fBox2, "k_box2") || !get(fOvlSharp, "k_ovl_sharp") || !get(fOvlHold, "k_ovl_hold") || !get(fPlan, "k_plan") || !get(fPlanFill, "k_plan_fill") || !get(fDraw, "k_draw") || !get(fDrawCam, "k_draw_cam") || !get(fCamVote, "k_cam_vote") || !get(fGrad, "k_blk_grad") || !get(fOwn, "k_own")) { err = "GPU kernels missing"; return false; }
        static const char* const ef[12] = {"k_ef_0", "k_ef_1", "k_ef_2", "k_ef_3", "k_ef_4", "k_ef_5", "k_ef_6", "k_ef_7", "k_ef_8", "k_ef_9", "k_ef_10", "k_ef_11"};
        for (int k = 0; k < 12; k++) if (ef[k] && !get(fFix[k], ef[k])) { err = "GPU kernels missing"; return false; }
        { size_t sz = 0; if (cu->cuModuleGetGlobal(&sharpPtr, &sz, mod, "ic_g_sharp") != CUDA_SUCCESS || sz != sizeof(int)) sharpPtr = 0; }   // sharp detail switch (0 at load)
        if (!hip && !open && evEl) { static const char* const lo[4] = {"k_synth_fast_lo", "k_synth_lo", "k_draw_lo", "k_plan_lo"}; const CUfunction as[4] = {fSynthF, fSynth, fDraw, fPlan};
            for (int k = 0; k < 4; k++) if (get(fRace[k][1], lo[k])) { fRace[k][0] = as[k]; fName[fRace[k][1]] = fName[as[k]]; } }
        return true;
    }
    CUstream mq = nullptr;                               // everything else (Turbo: a queue of its own for each part of the clip, so the parts' work can overlap; else the context's)
    CUstream side = nullptr;                             // decoder input + dedup check: doesn't wait for the blending queue
    double waitGpu = 0;                                  // seconds spent waiting for GPU work
    ~CudaBackend() { harvest(true); for (auto e : fEv) if (e) { cu->cuEventSynchronize(e); cu->cuEventDestroy(e); } for (auto h : fHost) if (h && freeHost) freeHost(h); for (auto e : evPool) cu->cuEventDestroy(e); if (statEv) cu->cuEventDestroy(statEv); if (statHost && freeHost) freeHost(statHost); if (side) cu->cuStreamDestroy(side); if (slRing) cu->cuMemFree(slRing); if (doneBuf) cu->cuMemFree(doneBuf); if (viewBuf) cu->cuMemFree(viewBuf); if (listBuf) cu->cuMemFree(listBuf); if (listBuf2) cu->cuMemFree(listBuf2); if (listBuf3) cu->cuMemFree(listBuf3); if (siftBuf) cu->cuMemFree(siftBuf); if (shareBuf) cu->cuMemFree(shareBuf); if (diffBuf) cu->cuMemFree(diffBuf); if (mod) cu->cuModuleUnload(mod); }
    // GPU time per stage (timed with GPU events around each launch, collected as they complete: no waiting), shown after a blend
    typedef CUresult (CUDAAPI* PEvEl)(float*, CUevent, CUevent); PEvEl evEl = nullptr;
    struct TEv { CUevent a, b; const char* cat; int race; double k; }; unsigned tick = 1; std::deque<TEv> tq; std::vector<CUevent> evPool;
    CUevent getEv() { if (!evPool.empty()) { CUevent e = evPool.back(); evPool.pop_back(); return e; } CUevent e = nullptr; return cu->cuEventCreate(&e, 0) == CUDA_SUCCESS ? e : nullptr; }
    void harvest(bool all) {
        while (!tq.empty()) {
            TEv& t = tq.front();
            if (all) cu->cuEventSynchronize(t.b); else if (cu->cuEventQuery(t.b) != CUDA_SUCCESS) break;
            float ms = 0;
            if (evEl && evEl(&ms, t.a, t.b) == CUDA_SUCCESS) {
                took[t.cat ? t.cat : "?"] += ms * 0.001 * t.k;
                if (t.race >= 0) { KernelRace& r = g_kernelRace[t.race >> 1]; if (r.pick < 0) { r.n[t.race & 1]++; r.ms[t.race & 1] += ms;
                    if (r.n[0] >= 32 && r.n[1] >= 32) r.pick = r.ms[1] / r.n[1] < r.ms[0] / r.n[0]; } }
            }
            evPool.push_back(t.a); evPool.push_back(t.b); tq.pop_front();       // reused (creating events per launch costs CPU time)
        }
    }
    template <class L> bool given(const char* name, bool lo, CUstream st, const L& start) {   // one launch, noted in the trace
        GpuTrace& t = *g_gpuTrace; GpuTrace::put(t.kernel, name); if (lo) { size_t n = strlen(t.kernel); if (n < 20) memcpy(t.kernel + n, "_lo", 4); } t.launches++;
        CUresult r = start(); if (r == CUDA_SUCCESS && t.step) r = cu->cuStreamSynchronize(st);
        if (r != CUDA_SUCCESS && !t.error) { GpuTrace::put(t.failed, t.kernel); t.error = (int)r; }
        return r == CUDA_SUCCESS;
    }
    bool launch(CUfunction f, int nx, int ny, void** args) {
        unsigned gx = (unsigned)((nx + 15) / 16), gy = (unsigned)((ny + 15) / 16);
        CUevent e0 = nullptr, e1 = nullptr;
        // one launch in eight is timed (picked at random, so every kind gets its share), the race's all: two events round every launch
        // kept the CPU busy and held the GPU back between kernels
        int race = -1; bool lo = false; const char* cat = fName[f];
        for (int k = 0; k < 4; k++) if (fRace[k][1] && f == fRace[k][0]) { KernelRace& r = g_kernelRace[k];
            if (r.pick >= 0) f = fRace[k][lo = r.pick != 0];
            else { const int t = r.turn++ & 3, w = t == 1 || t == 2; f = fRace[k][lo = w != 0]; if (r.turn > 8) race = 2 * k + w; } }   // (A B B A: neither always goes first)
        tick = tick * 1664525u + 1013904223u; const bool timed = race >= 0 || (tick >> 29) == 0;
        if (evEl && timed) { if (tq.size() > 64) harvest(false); e0 = getEv(); if (e0) cu->cuEventRecord(e0, mq); }
        const bool ok = given(cat, lo, mq, [&] { return cu->cuLaunchKernel(f, gx ? gx : 1, gy ? gy : 1, 1, 16, 16, 1, 0, mq, args, nullptr); });
        if (e0) { e1 = getEv(); if (e1) { cu->cuEventRecord(e1, mq); tq.push_back({e0, e1, cat, race, race >= 0 ? 1. : 8.}); } else evPool.push_back(e0); }
        return ok;
    }
    bool alloc(uint64_t& h, size_t bytes) override {
        CUdeviceptr d = 0; if (!gpuSaid(cu->cuMemAlloc(&d, bytes + kPad), "memory")) return false; h = d;
        // Every buffer starts at zero, as the CPU engine's do (calloc): the engine expects fresh ones to be empty, and memory that's been
        // used before in this process still has what was in it
        // (finished before returning: a buffer can be written next on the side queue, e.g. a decoded frame - a clear still waiting
        // behind the blending queue would wipe it afterwards)
        if (!gpuSaid(cu->cuMemsetD8Async(d, 0, bytes + kPad, mq), "clear") || !gpuSaid(cu->cuStreamSynchronize(mq), "wait")) { cu->cuMemFree(d); h = 0; return false; }
        return true;
    }
    void release(uint64_t h) override { if (h) cu->cuMemFree((CUdeviceptr)h); }
    bool copy(uint64_t dst, uint64_t src, size_t bytes) override { return gpuSaid(cu->cuMemcpyDtoDAsync((CUdeviceptr)dst, (CUdeviceptr)src, bytes, mq), "copy"); }
    bool zero(uint64_t h, size_t bytes, int to = 0) override { return gpuSaid(cu->cuMemsetD8Async((CUdeviceptr)h, (unsigned char)to, bytes, mq), "clear"); }
    // field readback for frame timing: pinned host slots, copied on the main queue right after the field, read when needed
    std::vector<uint8_t*> fHost; std::vector<CUevent> fEv; std::vector<size_t> fSize;
    bool fieldCopy(int slot, uint64_t fab, size_t bytes) override {
        if ((int)fHost.size() <= slot) { fHost.resize(slot + 1, nullptr); fEv.resize(slot + 1, nullptr); fSize.resize(slot + 1, 0); }
        if (!allocHost) return false;
        if (fEv[slot] && !gpuSaid(cu->cuEventSynchronize(fEv[slot]), "wait")) return false;
        if (fSize[slot] < bytes) { if (fHost[slot] && freeHost) freeHost(fHost[slot]); fHost[slot] = nullptr; if (allocHost((void**)&fHost[slot], bytes) != CUDA_SUCCESS) { fHost[slot] = nullptr; fSize[slot] = 0; return false; } fSize[slot] = bytes; }
        if (!fEv[slot] && cu->cuEventCreate(&fEv[slot], CU_EVENT_DISABLE_TIMING) != CUDA_SUCCESS) { fEv[slot] = nullptr; return false; }
        return cu->cuMemcpyDtoHAsync(fHost[slot], (CUdeviceptr)fab, bytes, mq) == CUDA_SUCCESS && cu->cuEventRecord(fEv[slot], mq) == CUDA_SUCCESS;
    }
    bool fieldReady(int slot) override { return slot >= 0 && slot < (int)fEv.size() && fEv[slot] && cu->cuEventQuery(fEv[slot]) == CUDA_SUCCESS; }
    bool fieldRead(int slot, void* dst, size_t bytes) override {
        if (slot < 0 || slot >= (int)fHost.size() || !fHost[slot] || fSize[slot] < bytes) return false;
        if (!gpuSaid(cu->cuEventSynchronize(fEv[slot]), "wait")) return false;
        memcpy(dst, fHost[slot], bytes); return true;
    }
    // a kernel with a list (interp_sift.h): what's to be done is found first, then done by threads that all have some. One picture after another shares the list
    CUdeviceptr siftBuf = 0; size_t siftCap = 0; bool sift = true;
    bool siftRoom(int w, int h) {
        const size_t need = ((size_t)w * h + 1) * 4; if (need <= siftCap) return true; if (siftBuf) { cu->cuStreamSynchronize(mq); cu->cuMemFree(siftBuf); } siftBuf = 0; siftCap = 0;
        if (cu->cuMemAlloc(&siftBuf, need) == CUDA_SUCCESS) siftCap = need; else siftBuf = 0; return siftBuf != 0; }
    template <int N> bool sifted(CUfunction f, int nx, int ny, int w, int h, void* (&a)[N]) {
        void* b[N + 2]; for (int i = 0; i < N; i++) b[i] = a[i]; int go = 0; uint64_t l = 0; b[N] = &l; b[N + 1] = &go;
        if (!sift || !siftRoom(w, h)) return launch(f, nx, ny, b);
        l = (uint64_t)siftBuf; go = 1; if (cu->cuMemsetD8Async(siftBuf, 0, 4, mq) != CUDA_SUCCESS || !launch(f, nx, ny, b)) return false;
        go = 2; return launch(f, 512, 128, b);
    }
    template <int N> bool whole(CUfunction f, int nx, int ny, void* (&a)[N]) { void* b[N + 2]; for (int i = 0; i < N; i++) b[i] = a[i]; int go = 0; uint64_t l = 0; b[N] = &l; b[N + 1] = &go; return launch(f, nx, ny, b); }
    bool ovlHold(uint64_t N, const ic_hold& q, int p, int w, int h, int bw, int bh, uint64_t H) override {
        void* a[] = {&N, (void*)&q, &p, &w, &h, &bw, &bh, &H}; return sifted(fOvlHold, (w + 7) / 8, h, w, h, a);
    }
    bool ovlSharp(uint64_t accY, uint64_t accUV, uint64_t F, uint64_t L, uint64_t H, uint64_t R, uint64_t f0, uint64_t f1, int p, int w, int h, int bw, int bh, int lin, int dbg) override {
        void* a[] = {&accY, &accUV, &F, &L, &H, &R, &f0, &f1, &p, &w, &h, &bw, &bh, &lin, &dbg}; return sifted(fOvlSharp, (w + 7) / 8, h / 2, w, h, a);
    }
    bool strip(uint64_t S, uint64_t D, int p, int w, int h, int vert, int k) override {
        void* a[] = {&S, &D, &p, &w, &h, &vert, &k}; return launch(fStrip, ((vert ? w : w >> k) + 3) / 4, vert ? (h >> k) + (h / 2 >> k) : h + h / 2, a);
    }
    bool hudSee(uint64_t S, uint64_t V, uint64_t f0, uint64_t f1, uint64_t R, int p, int w, int h, int bw, int bh) override {
        void* a[] = {&S, &f0, &f1, &R, &p, &w, &h, &bw, &bh, &V}; return sifted(fHudSee, (w + 3) / 4, h, w, h, a);
    }
    bool hudVec(uint64_t S, uint64_t O, uint64_t f, uint64_t V, int sg, int p, int w, int h, int bw, int bh, uint64_t out) override {
        void* a[] = {&S, &O, &f, &V, &sg, &p, &w, &h, &bw, &bh, &out}; return sifted(fHudVec, bw, bh, w, h, a);
    }
    bool hudPlate(uint64_t S, uint64_t D, uint64_t V, uint64_t O0, uint64_t O1, uint64_t V0, uint64_t V1, uint64_t R, int how, int p, int w, int h, int bw, int bh) override {
        void* a[] = {&S, &D, &V, &O0, &O1, &V0, &V1, &R, &how, &p, &w, &h, &bw, &bh}; void* n[] = {&S, &V, &D, &R, &p, &w, &h, &bw, &bh}; void* l[] = {&D, &p, &h, &bw, &bh};
        return (!(how & 10) || launch(fHudHid, bw, bh, n)) && (!(how & 2) || launch(fHudFill, bw, bh, l)) && sifted(fHudPlate, (w + 7) / 8, h / 2, w, h, a);
    }
    bool hudBack(uint64_t A, uint64_t B, uint64_t fq, uint64_t fn, int p, int w, int h, int bw, int bh) override {
        void* a[] = {&A, &B, &fq, &fn, &p, &w, &h, &bw, &bh}; return sifted(fHudBack, (w + 7) / 8, h, w, h, a);
    }
    bool hudCells(uint64_t F, uint64_t fab, int p, int w, int h, int bw, int bh, uint64_t out) override {
        void* a[] = {&F, &fab, &p, &w, &h, &bw, &bh, &out}; return launch(fHudCells, ic_ovl_b4w(w), ic_ovl_b4h(h), a);
    }
    bool box(uint64_t src, uint64_t prev, uint64_t dst, int p, int w, int h, int b, int vert) override {
        if (fBoxW) { nBox++; void* a[] = {&src, &prev, &dst, &p, &w, &h, &b, &vert}; return launch(fBoxW, (w + 3) / 4, h + h / 2, a); }
        if (prev) { void* a[] = {&src, &prev, &dst, &p, &w, &h, &b, &vert}; return launch(fBox2, w, h + h / 2, a); }
        void* a[] = {&src, &dst, &p, &w, &h, &b, &vert}; return launch(fBox, w, h + h / 2, a);
    }
    bool down(uint64_t src, int sp, int sw, int sh, uint64_t dst, int dp, int dw, int dh) override {
        void* a[] = {&src, &sp, &sw, &sh, &dst, &dp, &dw, &dh}; return launch(fDown, dw, dh, a);
    }
    bool me(uint64_t A, uint64_t B, int p, int w, int h, uint64_t par, int pbw, int pbh, uint64_t out, int bw, int bh, int R, int lambda,
            uint64_t tf, int tbw, int tbh, int ls, float ts, int still, uint64_t ovl, uint64_t turn, int back) override {
        if (!par && !ovl && (R & 255) == 8 && fMeC && bw * bh <= 8192 && shareReady(4)) { uint64_t rows = shared(4 * (kShare + 1) + 12 * (size_t)kShare); bool ok = true;   // (the coarsest level)
            for (int go = 1; go <= (R >> 8 & 1 ? 4 : 2) && ok; go++) { void* c[] = {&A, &B, &p, &w, &h, &out, &bw, &bh, &R, &lambda, &tf, &tbw, &tbh, &ls, &ts, &turn, &back, &rows, &go}; ok = launch(fMeC, bw * bh, go == 1 ? 17 : go == 3 ? 2 * IC_WIDE_R / IC_WIDE_STEP + 1 : 1, c); } return ok; }
        void* a[] = {&A, &B, &p, &w, &h, &par, &pbw, &pbh, &out, &bw, &bh, &R, &lambda, &tf, &tbw, &tbh, &ls, &ts, &still, &ovl, &turn, &back}; return R >> 9 & 1 ? sifted(fMe, bw, bh, w, h, a) : whole(fMe, bw, bh, a);
    }
    // (on the queue the frames arrive by: waiting for it holds nothing up)
    bool view(uint64_t A, uint64_t B, int p, int W, int H, bool useSide, float* S, uint8_t* small) override {
        if (!fTurnS || !fTurnP || !fTiny) return false; CUstream st = useSide && side ? side : mq; int w = IC_PIC_W, h = ic_small_h(W, H), nw = 128, no = 0; const size_t one = (size_t)w * h, sb = (IC_TURN_BYTES + 63) & ~63, all = sb + 2 * one;
        if (!viewBuf && cu->cuMemAlloc(&viewBuf, sb + 3 * (size_t)w * 128 + 4 * IC_THING_MAX) != CUDA_SUCCESS) { viewBuf = 0; return false; }
        uint64_t V = viewBuf, a = V + sb, b = a + one; auto go = [&](CUfunction f, const char* n, int nx, int ny, void** q) { return given(n, false, st, [&] { return cu->cuLaunchKernel(f, (unsigned)((nx + 15) / 16), (unsigned)((ny + 15) / 16), 1, 16, 16, 1, 0, st, q, nullptr); }); };
        void *a0[] = {&A, &p, &W, &H, &a, &w, &h}, *a1[] = {&B, &p, &W, &H, &b, &w, &h}; if (!gpuSaid(cu->cuMemsetD8Async(V, 0, sb, st), "clear") || !go(fTiny, "k_tiny", w, h, a0) || !go(fTiny, "k_tiny", w, h, a1)) return false;
        for (int r = 0; r <= IC_TURN_ROUNDS; r++) { int n = r ? IC_TURN_NR : IC_TURN_N; void *q[] = {&a, &b, &w, &h, &V, &r, &n, &nw}, *z[] = {&V, &r, &W, &H, &no}; if (!go(fTurnS, "k_turn_scan", r ? n : nw, r ? 1 : (n + nw - 1) / nw, q) || !go(fTurnP, "k_turn_pick", 1, 1, z)) return false; }
        viewHost.resize(all); { ScopedTime t{waitGpu}; if (!gpuSaid(cu->cuMemcpyDtoHAsync(viewHost.data(), V, all, st), "copy") || !gpuSaid(cu->cuStreamSynchronize(st), "wait")) return false; }
        memcpy(S, viewHost.data(), 4 * IC_TURN_FL); memcpy(small, viewHost.data() + sb, 2 * one); return true;
    }
    bool thing(const uint32_t* L, int n, uint64_t FA, uint64_t FB, int p, const uint8_t*, const uint8_t* WB, int W, int H, bool useSide, float* S) override {   // (its picture B: the one view() has just made)
        if (!fThing || !fThingF || !viewBuf) return false; CUstream st = useSide && side ? side : mq; int w = IC_PIC_W, h = ic_small_h(W, H), nw = 128, yes = 1; const size_t one = (size_t)w * h, sb = (IC_TURN_BYTES + 63) & ~63; uint64_t V = viewBuf, b = V + sb + one, m = b + one, l = (V + sb + 3 * (size_t)w * 128 + 3) & ~3ull;
        auto go = [&](CUfunction f, const char* q, int nx, int ny, void** a) { return given(q, false, st, [&] { return cu->cuLaunchKernel(f, (unsigned)((nx + 15) / 16), (unsigned)((ny + 15) / 16), 1, 16, 16, 1, 0, st, a, nullptr); }); };
        if (!gpuSaid(cu->cuMemsetD8Async(V, 0, sb, st), "clear") || !gpuSaid(cu->cuMemcpyHtoDAsync(V, S, 16, st), "copy") || !gpuSaid(cu->cuMemcpyHtoDAsync(V + 124, S + 31, 4, st), "copy") || !gpuSaid(cu->cuMemcpyHtoDAsync(m, WB, one, st), "copy") || !gpuSaid(cu->cuMemcpyHtoDAsync(l, L, 4 * (size_t)n, st), "copy")) return false;
        for (int r = 0; r <= IC_TURN_ROUNDS; r++) { int k = r ? IC_THING_NR : IC_THING_N; void *q[] = {&l, &n, &b, &m, &w, &h, &V, &r, &k, &nw}, *z[] = {&V, &r, &W, &H, &yes}; if (!go(fThing, "k_thing_scan", r ? k : nw, r ? 1 : (k + nw - 1) / nw, q) || !go(fTurnP, "k_turn_pick", 1, 1, z)) return false; }
        for (int r = IC_TURN_ROUNDS + 1; r <= IC_TURN_ROUNDS + IC_THING_FINE; r++) { void *q[] = {&l, &n, &FA, &FB, &p, &W, &H, &w, &h, &V, &r}, *z[] = {&V, &r, &W, &H, &yes}; if (!go(fThingF, "k_thing_fine", IC_THING_NR, 1, q) || !go(fTurnP, "k_turn_pick", 1, 1, z)) return false; }
        ScopedTime t{waitGpu}; return gpuSaid(cu->cuMemcpyDtoHAsync(S, V, 4 * IC_TURN_FL, st), "copy") && gpuSaid(cu->cuStreamSynchronize(st), "wait");
    }
    CUdeviceptr viewBuf = 0; std::vector<uint8_t> viewHost;
    bool median(uint64_t in, uint64_t out, int bw, int bh) override { void* a[] = {&in, &out, &bw, &bh}; return launch(fMed, bw, bh, a); }
    bool edgeFix(uint64_t A, uint64_t B, int p, int w, int h, uint64_t in, uint64_t out, int bw, int bh, int mode, const int* vp, uint64_t other) override {
        if (mode == 9 && other && (vp[0] & 255)) { int cap = std::min(kShareObj, (bw * bh + 127) / 128 * 128); if (shareReady(24 * (size_t)cap)) { int R = vp[0], far_ = R & 255, s0 = 0, s1 = 1;
            uint64_t l = shared(0), b = shared(4 * (kShare + 1)), rows = b + 12 * (uint64_t)kShare;
            void *a0[] = {&A, &B, &p, &w, &h, &in, &out, &bw, &bh, &other, &l, &cap, &R}, *a1[] = {&A, &B, &p, &w, &h, &in, &bw, &bh, &other, &l, &cap, &rows, &far_}, *a3[] = {&A, &B, &p, &w, &h, &in, &bw, &bh, &other, &l, &cap, &rows, &b, &s0}, *a4[] = {&A, &B, &p, &w, &h, &in, &bw, &bh, &other, &l, &cap, &rows, &b, &s1}, *a2[] = {&A, &B, &p, &w, &h, &in, &out, &bw, &bh, &other, &l, &cap, &rows, &b};
            return launch(fObjL, bw, bh, a0) && launch(fObj, IC_OBJ_D + 1, cap, a1) && launch(fObj2, 21, cap, a3) && launch(fObj2, 27, cap, a4) && launch(fObjEnd, 128, cap / 128, a2); } }
        int v0 = vp[0], v1 = vp[1], v2 = vp[2], v3 = vp[3], v4 = mode >= 2 ? vp[4] : 0, v5 = mode >= 2 ? vp[5] : 0; void* a[] = {&A, &B, &p, &w, &h, &in, &out, &bw, &bh, &mode, &v0, &v1, &v2, &v3, &other, &v4, &v5}; return launch(fFix[mode < 12 && fFix[mode] ? mode : 0], bw, bh, a); }
    bool refine(uint64_t A, uint64_t B, int p, int w, int h, uint64_t f, uint64_t out, uint64_t tiles, int sg, int bw, int bh, uint64_t ovl, int col) override {
        int cap = std::min(kShare, (bw * bh + 127) / 128 * 128); if (shareReady(8 * (size_t)cap)) {
            uint64_t l = shared(0), b = shared(4 * (kShare + 1)); int st = 0;
            void *a0[] = {&A, &B, &p, &w, &h, &f, &out, &tiles, &sg, &bw, &bh, &ovl, &col, &l, &cap}, *a1[] = {&A, &B, &p, &w, &h, &f, &out, &bw, &bh, &l, &cap, &b, &st};
            if (!launch(fRefineL, bw, bh, a0) || !launch(fSmall, IC_SHARE, cap, a1)) return false;
            st = 1; return launch(fSmall, IC_SHARE, cap, a1) && launch(fSmallEnd, 128, cap / 128, a1); }
        void* a[] = {&A, &B, &p, &w, &h, &f, &out, &tiles, &sg, &bw, &bh, &ovl, &col}; return launch(fRefine, bw, bh, a);
    }
    bool overlay(uint64_t A, uint64_t B, int p, int w, int h, uint64_t fab, int bw, int bh, uint64_t C) override {
        const int tw = ic_ovl_tw(w), th = ic_ovl_th(h), w8 = (w + 7) / 8; const short* f = (const short*)(uintptr_t)fab; ic_u8* c = (ic_u8*)(uintptr_t)C;
        void *a0[] = {&fab, &bw, &bh, &C, &w, &h, &A, &B, &p}, *ac[] = {&fab, &bw, &bh, &w, &h}, *a1[] = {&A, &B, &p, &w, &h, &fab, &bw, &bh, &C}, *al[] = {&B, &p, &w, &h, &C}, *a2[] = {&C, &fab, &bw, &bh, &w, &h}, *a3[] = {&C, &fab, &bw, &bh, &w, &h, &A, &B, &p};
        return launch(fHudCell, tw, th, ac) && launch(fOvlX, bw, bh, a0) && sifted(fOvlC, w8, h, w, h, a1) && sifted(fHudEdge, w8, h, w, h, a1) && sifted(fHudLine, w8, h, w, h, al) && sifted(fOvlM, w8, h, w, h, a2) && sifted(fOvlFill, w8, h, w, h, a3) && sifted(fOvlCommit, w8, h, w, h, a2) &&
            copy((uint64_t)(uintptr_t)ic_ovl_mask(f, bw, bh), C + (uint64_t)w * h, (size_t)w * h) && zero((uint64_t)(uintptr_t)ic_ovl_flags(f, bw, bh, w, h), (size_t)tw * th) && zero((uint64_t)(uintptr_t)ic_ovl_pflags(c, w, h), (size_t)tw * th) && launch(fOvlScat, w8, h, a2);
    }
    bool dragSad(uint64_t A, uint64_t B, int p, int w, int h, const int* c, int n, uint64_t out, int bw, int bh) override {
        int cc[6] = {0, 0, 0, 0, 0, 0}; for (int i = 0; i < 2 * n && i < 6; i++) cc[i] = c[i];
        void* a[] = {&A, &B, &p, &w, &h, &bw, &bh, &cc[0], &cc[1], &cc[2], &cc[3], &cc[4], &cc[5], &n, &out}; return launch(fDragSad, bw, bh, a);
    }
    bool dragMask(uint64_t A, uint64_t B, int p, int w, int h, uint64_t R, int bw, int dx, int dy, uint64_t M, int bx0, int by0, int bx1, int by1, uint64_t ext) override {
        if (!A || !B) return false;
        void* e[] = {&A, &B, &p, &w, &h, &dx, &dy, &bx0, &by0, &bx1, &by1, &ext};
        void* a[] = {&A, &B, &p, &w, &h, &R, &bw, &dx, &dy, &M, &bx0, &by0, &bx1, &by1, &ext};
        return launch(fDragExt, w > h ? w : h, 2, e) && launch(fDragMask, w, h, a);
    }
    bool wideClean(uint64_t in, uint64_t out, int bw, int bh, uint64_t tf, int tbw, int tbh, int ls, float ts, int R, uint64_t A, uint64_t B, int p, int w, int h) override {
        void* a[] = {&in, &out, &bw, &bh, &tf, &tbw, &tbh, &ls, &ts, &R, &A, &B, &p, &w, &h}; return launch(fWideClean, bw, bh, a);
    }
    bool smooth(uint64_t F, uint64_t C, int bw, int bh, uint64_t out) override {
        void* a[] = {&F, &C, &bw, &bh, &out}; return launch(fSmooth, bw, bh, a);
    }
    bool calm(uint64_t fab, uint64_t fba, uint64_t cA, uint64_t cB, int bw, int bh, uint64_t out) override {
        void* a[] = {&fab, &fba, &cA, &cB, &bw, &bh, &out}; return launch(fCalm, bw, bh, a);
    }
    bool conf(uint64_t A, uint64_t B, int p, int w, int h, uint64_t F, int bw, int bh, uint64_t out) override {
        void* a[] = {&A, &B, &p, &w, &h, &F, &bw, &bh, &out}; return launch(fConf, bw, bh, a);
    }
    bool midAt(uint64_t A, uint64_t M, int p, int w, int h, uint64_t F, int bw, int bh, float z0, uint64_t out) override { if (!fMid) return false; void* a[] = {&A, &M, &p, &w, &h, &F, &bw, &bh, &z0, &out}; return launch(fMid, bw / 2, bh, a); }
    bool blkTex(uint64_t A, int p, int w, int h, int bw, int bh, uint64_t out) override {
        void* a[] = {&A, &p, &w, &h, &bw, &bh, &out}; return launch(fBlkTex, bw, bh, a);
    }
    bool blkGrad(uint64_t A, int p, int w, int h, int bw, int bh, uint64_t out) override { void* a[] = {&A, &p, &w, &h, &bw, &bh, &out}; return launch(fGrad, bw, bh, a); }
    bool own(uint64_t A, uint64_t B, int p, int w, int h, uint64_t fab, uint64_t fba, int bw, int bh, int gx, int gy, uint64_t map) override {
        const size_t nb = (size_t)bw * bh; if (cu->cuMemsetD8Async((CUdeviceptr)(map + 4 * nb), 0, nb, mq) != CUDA_SUCCESS) return false;
        for (int step = 0; step < 3; step++) for (int side = 0; side < 2; side++) {
            uint64_t P0 = side ? B : A, P1 = side ? A : B, f = side ? fba : fab, o = side ? fab : fba; int x = side ? -gx : gx, y = side ? -gy : gy, si = side, st = step;
            void* a[] = {&P0, &P1, &p, &w, &h, &f, &o, &bw, &bh, &x, &y, &map, &si, &st}; if (!launch(fOwn, bw, bh, a)) return false; }
        return true;
    }
    bool camFix(uint64_t F, uint64_t A, uint64_t B, int p, int w, int h, int bw, int bh, const float* Hm, uint64_t OM, int strict) override {
        float hm[9]; memcpy(hm, Hm, sizeof hm);
        void* a[] = {&F, &A, &B, &p, &w, &h, &bw, &bh, &hm[0], &hm[1], &hm[2], &hm[3], &hm[4], &hm[5], &hm[6], &hm[7], &hm[8], &OM, &strict};
        return launch(fCamFix, bw, bh, a);
    }
    bool upload(uint64_t dst, const void* src, size_t bytes) override { return gpuSaid(cu->cuMemcpyHtoDAsync((CUdeviceptr)dst, src, bytes, mq), "upload"); }
    bool occFill(uint64_t F, uint64_t G, uint64_t T, uint64_t TG, int bw, int bh, float sc) override {
        void* a[] = {&F, &G, &T, &TG, &bw, &bh, &sc}; return launch(fOccFill, bw, bh, a);
    }
    bool tiles(uint64_t fab, uint64_t fba, int bw, int bh) override {
        void* a[] = {&fab, &fba, &bw, &bh}; return launch(fTiles, ic_tiles_w(bw), (bh + IC_TILE - 1) / IC_TILE, a);
    }
    bool track(uint64_t A, uint64_t B, int p, int w, int h, uint64_t F, int bw, int bh, uint64_t t0, uint64_t t1, uint64_t t2, bool on) override {
        uint64_t T = F + (uint64_t)bw * bh * 4, none = 0; int fw = 1, back = -1;
        if (on) {
            int cap = std::min(kShare, 4096); uint64_t la = 0, lb = 0; if (shareReady(4)) { la = shared(0); lb = shared(4 * (kShare + 1)); if (!zero(lb, 4)) return false; }
            void* a[] = {&A, &B, &p, &w, &h, &T, &fw, &t0, &bw, &bh, &la, &cap}; void* b[] = {&B, &A, &p, &w, &h, &T, &back, &t1, &bw, &bh, &lb, &cap}; void* m[] = {&A, &B, &p, &w, &h, &T, &t0, &t1, &t2, &bw, &bh, &la, &lb, &cap};
            if (!launch(fTrkD, bw, bh, a) || !launch(fTrkD, bw, bh, b) || !launch(fTrkM, bw, bh, m)) return false;
        }
        void* g[] = {on ? &t2 : &none, &t0, &T, &bw, &bh}; return launch(fTrkT, ic_tiles_w(bw), (bh + IC_TILE - 1) / IC_TILE, g);
    }
    bool hasLite() const override { return fLite && fLiteL && fStrip && fLiteOwn && fLiteVote && fLiteMask && fLiteSpread && fLiteDone; }
    bool synth(uint64_t A, uint64_t B, int p, int w, int h, uint64_t fab, uint64_t fba, int bw, int bh, int cut, const ic_sublist& sl, uint64_t accY, uint64_t accUV,
               int hasCur, const ic_curpair& cp, uint64_t spA, uint64_t spB, uint64_t bg) override {
        if (sl.sharp != sharpSet && sharpPtr) { int v = sl.sharp; if (cu->cuMemcpyHtoDAsync(sharpPtr, &v, sizeof v, mq) != CUDA_SUCCESS) return false; sharpSet = sl.sharp; }   // ic_g_sharp, stream-ordered
        if (!slRing && cu->cuMemAlloc(&slRing, sizeof(ic_sublist) * kSlRing) != CUDA_SUCCESS) { slRing = 0; return false; }
        uint64_t slp = (uint64_t)slRing + sizeof(ic_sublist) * (size_t)slNext; slNext = (slNext + 1) % kSlRing;
        if (cu->cuMemcpyHtoDAsync((CUdeviceptr)slp, &sl, sizeof(ic_sublist), mq) != CUDA_SUCCESS) return false;   // stream-ordered
        ic_curpair cp2 = cp;
        if (!doneBuf) { if (cu->cuMemAlloc(&doneBuf, (size_t)(w / 2) * (h / 2) + 16) != CUDA_SUCCESS) { doneBuf = 0; return false; } cu->cuMemsetD8Async(doneBuf, 0, (size_t)(w / 2) * (h / 2) + 16, mq); }
        uint64_t dn = (uint64_t)doneBuf;
        const size_t nq0 = (size_t)(w / 2) * (h / 2);
        if (!listBuf && cu->cuMemAlloc(&listBuf, (nq0 + 1) * 4) != CUDA_SUCCESS) { listBuf = 0; return false; }
        if (cu->cuMemsetD8Async(listBuf, 0, 4, mq) != CUDA_SUCCESS) return false;                 // (none left over yet)
        uint64_t ls = (uint64_t)listBuf, pl = sl.plan; bool ok = true;
        const uint64_t L = sl.lite == ~0ull ? 0 : sl.lite; uint64_t l2 = 0;                     // Fast's way of drawing: the pair's two layers (once), then the picture from them (interp_lite.h)
        if (sl.liteNew) { int k = 0; void* o[] = {&A, &B, &p, &w, &h, &fab, &fba, &bw, &bh, &slp, (void*)&L, &k}; void* s[] = {&w, &h, &bw, &bh, &slp, (void*)&L}; void* v[] = {&bw, &bh, &slp, (void*)&L}; void* d[] = {&bw, &bh, &slp, (void*)&L}; void* m[] = {&A, &B, &p, &w, &h, (void*)&L, &bw, &bh, &slp};
            for (; ok && k < IC_LT_PASS; k++) ok = k ? sifted(fLiteOwn, bw, bh, w, h, o) : whole(fLiteOwn, bw, bh, o);
            ok = ok && launch(fLiteVote, bw, bh, v) && launch(fLiteSpread, bw, bh, s) && launch(fLiteDone, bw, bh, d) && sifted(fLiteMask, w / 2, h / 2, w, h, m);
            int go = 0; uint64_t sb = sift && siftRoom(w, h) ? (uint64_t)siftBuf : 0; void* c[] = {&A, &B, &p, &w, &h, (void*)&L, &bw, &bh, &slp, &sb, &go};   // (the same quads again: interp_lite.h, ic_lite_clean_quad)
            for (int i = 0; ok && i < IC_LT_CLEAN; i++) { go = sb ? 3 + i : -1 - i; ok = launch(fLiteMask, sb ? 512 : w / 2, sb ? 128 : h / 2, c); } }
        uint64_t none = 0; void* l[] = {&A, &B, &p, &w, &h, (void*)&L, &bw, &bh, &cut, &slp, &accY, &accUV, &hasCur, &cp2, &dn, &ls, &l2, &none};
        if (sl.lite && !sl.plan) {                               // (where one motion is all there is first, which is most of it; then, packed, the rest)
            uint64_t sf = 0, few = 0; int dir = sl.wide - 1; void* l1[] = {&A, &B, &p, &w, &h, (void*)&L, &bw, &bh, &cut, &slp, &accY, &accUV, &hasCur, &cp2, &dn, &ls, &l2, &sf, &few}; void* lf[] = {&A, &B, &p, &w, &h, &bw, &bh, &slp, &accY, &accUV, &sf};
            if (sift && fLiteSoft && siftRoom(w, h)) { if (!listBuf2 && cu->cuMemAlloc(&listBuf2, (nq0 + 1) * 4) != CUDA_SUCCESS) listBuf2 = 0; if (listBuf2 && (cu->cuMemsetD8Async(listBuf2, 0, 4, mq) != CUDA_SUCCESS || cu->cuMemsetD8Async(siftBuf, 0, 4, mq) != CUDA_SUCCESS)) return false; if (listBuf2) { l2 = (uint64_t)listBuf2; sf = (uint64_t)siftBuf; } }
            if (l2 && sl.wide && fLiteWide) {                    // (long smears a few quads at a time, before all of it)
                if (!listBuf3 && cu->cuMemAlloc(&listBuf3, (nq0 + 1) * 4) != CUDA_SUCCESS) listBuf3 = 0; if (listBuf3) { if (cu->cuMemsetD8Async(listBuf3, 0, 4, mq) != CUDA_SUCCESS) return false; few = (uint64_t)listBuf3;
                    void* lw[] = {&A, &B, &p, &w, &h, (void*)&L, &bw, &bh, &cut, &slp, &accY, &accUV, &hasCur, &cp2, &dn, &dir, &few}; ok = ok && launch(fLiteWide, dir ? w / 2 : (w / 2 + 3) / 4, dir ? (h / 2 + 3) / 4 : h / 2, lw); } }
            ok = ok && launch(fLite, w / 2, h / 2, l1) && (!l2 || (launch(fLiteL, w / 2, h / 2, l1) && launch(fLiteSoft, 512, 128, lf))); }
        else if (sl.plan) {                                    // Smart Blur: the pair's plan (once), the turn's quads, the plain ones ...
            uint64_t some = 0; void* ap[] = {&A, &B, &p, &w, &h, &fab, &fba, &bw, &bh, &slp, &hasCur, &cp2, &pl, &some}; void* aq[] = {&w, &h, &pl, &ls};
            void* ad[] = {&A, &B, &p, &w, &h, &fab, &fba, &bw, &bh, &cut, &slp, &accY, &accUV, &hasCur, &cp2, &dn, &ls, &pl, &l2};
            if (sl.lite) { if (!listBuf2 && cu->cuMemAlloc(&listBuf2, (nq0 + 1) * 4) != CUDA_SUCCESS) { listBuf2 = 0; return false; } if (cu->cuMemsetD8Async(listBuf2, 0, 4, mq) != CUDA_SUCCESS) return false; l2 = (uint64_t)listBuf2; }
            if (sl.planNew && sl.camB) { void* av[] = {&A, &B, &p, &w, &h, &fab, &fba, &bw, &bh, &slp}; ok = ok && launch(fCamVote, (w / 2 + 1) / 2, (h / 2 + 1) / 2, av); }
            if (ok && sl.planNew) {                                // (every other quad, what lies plainly between them, and the rest)
                ok = launch(fPlan, (w / 2 + 1) / 2, (h / 2 + 1) / 2, ap) && launch(fPlanFill, w / 2, h / 2, aq); some = ls;
                ok = ok && launch(fPlan, w / 2, h / 2, ap) && gpuSaid(cu->cuMemsetD8Async(listBuf, 0, 4, mq), "list"); }
            if (ok && sl.cam && !cut) ok = launch(fDrawCam, w / 2, h / 2, ad);
            ok = ok && launch(fDraw, w / 2, h / 2, ad); if (sl.lite) ok = ok && launch(fLiteL, w / 2, h / 2, l);
        } else {
            void* af[] = {&A, &B, &p, &w, &h, &fab, &fba, &bw, &bh, &cut, &slp, &accY, &accUV, &hasCur, &cp2, &dn, &ls};
            ok = launch(fSynthF, w / 2, h / 2, af);
        }
        void* a[] = {&A, &B, &p, &w, &h, &fab, &fba, &bw, &bh, &cut, &slp, &accY, &accUV, &hasCur, &cp2, &spA, &spB, &bg, &ls};
        ok = ok && launch(fSynth, w / 2, h / 2, a);            // ... and the full kernel for what's on the list
        if (ok && (++synthN % 64) == 1 && allocHost) {       // which path quads take (a sample of launches), copied without waiting: shown after the blend
            size_t nq = (size_t)(w / 2) * (h / 2);
            if (statPending && cu->cuEventQuery(statEv) == CUDA_SUCCESS) {   // the previous sample's copy has landed
                for (size_t i = 0; i < nq; i += 7) { int r = statHost[i]; leanStat[r < 5 ? r : 0]++; } statPending = false; }
            if (!statHost && allocHost((void**)&statHost, nq) != CUDA_SUCCESS) statHost = nullptr;
            if (!statEv && cu->cuEventCreate(&statEv, CU_EVENT_DISABLE_TIMING) != CUDA_SUCCESS) statEv = nullptr;
            if (statHost && statEv && !statPending && cu->cuMemcpyDtoHAsync(statHost, doneBuf, nq, mq) == CUDA_SUCCESS && cu->cuEventRecord(statEv, mq) == CUDA_SUCCESS) statPending = true;
        }
        return ok;
    }
    bool bgUpdate(uint64_t F, uint64_t bg, int p, int w, int h, const ic_rect2& ex) override {
        ic_rect2 ex2 = ex; void* a[] = {&F, &bg, &p, &w, &h, &ex2}; return launch(fBg, w / 2, h / 2, a);
    }
    // full colour planes U, V -> the frame's NV12 chroma, on stream st
    bool c444(uint64_t U, uint64_t V, int sp, int w, int h, uint64_t uv, int dp, CUstream st) {
        if (!fC444) return false; void* a[] = {&U, &V, &sp, &w, &h, &uv, &dp};
        return given("k_c444", false, st, [&] { return cu->cuLaunchKernel(fC444, (unsigned)((w / 2 + 15) / 16), (unsigned)((h / 2 + 15) / 16), 1, 16, 16, 1, 0, st, a, nullptr); });
    }
    bool finalq(uint64_t accY, uint64_t accUV, uint64_t out, int p, int w, int h, int filt, float b, float c, float s) override {
        void* a[] = {&accY, &accUV, &out, &p, &w, &h, &filt, &b, &c, &s}; return launch(fFinal, w / 2, h / 2, a);
    }
    uint64_t fence() override {
        CUevent e = nullptr;
        if (cu->cuEventCreate(&e, CU_EVENT_DISABLE_TIMING) != CUDA_SUCCESS) return 0;
        if (cu->cuEventRecord(e, mq) != CUDA_SUCCESS) { cu->cuEventDestroy(e); return 0; }
        return (uint64_t)(uintptr_t)e;
    }
    void waitFence(uint64_t f) override { CUevent e = (CUevent)(uintptr_t)f; { ScopedTime t{waitGpu}; cu->cuEventSynchronize(e); } cu->cuEventDestroy(e); }
    bool meanDiff(uint64_t A, uint64_t B, int p, int w, int h, const ic_rect2& ex, double& mean, bool useSide) override {
        CUstream st = useSide && side ? side : mq;
        int rows = (h + 3) / 4;
        const size_t words=(size_t)rows*2;
        if (diffCap < words) { if (diffBuf) cu->cuMemFree(diffBuf); diffBuf = 0; if (cu->cuMemAlloc(&diffBuf, words * 4) != CUDA_SUCCESS) return false; diffCap = words; }
        uint64_t out = diffBuf;
        ic_rect2 ex2 = ex;
        void* a[] = {&A, &B, &p, &w, &h, &ex2, &out};
        if (!given("k_rowdiff", false, st, [&] { return cu->cuLaunchKernel(fDiff, (unsigned)((rows + 127) / 128), 1, 1, 128, 1, 1, 0, st, a, nullptr); })) return false;
        diffHost.resize(words);
        { ScopedTime t{waitGpu};
          if (!gpuSaid(cu->cuMemcpyDtoHAsync(diffHost.data(), diffBuf, (amd ? words/2 : words)*4, st), "copy") || !gpuSaid(cu->cuStreamSynchronize(st), "wait")) return false; }   // waits for this queue only
        uint64_t sum=0; SceneDelta delta;
        for(int i=0;i<rows;i++){sum+=diffHost[i];if(!amd)delta.add((int)diffHost[i+rows],(w+1)/2); /* bundled legacy HIP reports absolute errors only */}
        mean=(double)sum/((double)rows*((w+1)/2));
        sceneJump=delta.boundary(rows,(w+1)/2,mean);
        return true;
    }
};

#endif   // _WIN32
static double parseInterpFps(const std::string& v, double srcFps) {     // "1920" or "8x"
    std::string t = bl_trim(v);
    if (!t.empty() && (t.back() == 'x' || t.back() == 'X')) return srcFps * bl_num(t.substr(0, t.size() - 1), 1);
    return bl_num(t, srcFps);
}

// the interpolated rate for a gap-free blur of src fps to out fps: a multiple of both (whole steps per output frame, real
// frames on steps), at least 32 steps per output frame, at most 64 per frame pair
static double gaplessFps(double src, double out) {
    auto gcdll = [](long long a, long long b) { while (b) { long long t = a % b; a = b; b = t; } return a; };
    long long o = std::max(1LL, std::llround(out)), s = std::llround(src), L = o;
    if (std::fabs(src - (double)s) < 0.01 && s > 0) { long long gc = gcdll(s, o); if (s / gc <= 1000000 / o) L = s / gc * o; }
    const double kmax = 64.0 * src; double ifps = 0;
    for (long long m = 1; (double)(m * L) <= kmax + 1e-6; m++) { double c = (double)(m * L); if (c <= src + 0.5) continue; ifps = c; if (c / out >= 32.0 - 1e-9) break; }
    if (ifps <= 0) {                                               // the source and output rates share no small multiple: output multiples
        long long m = (long long)std::ceil(std::max(32.0, 2.0 * src / out)); ifps = (double)(m * o);
    }
    return ifps;
}
// ------------------------------------------------------------------ Auto config: blur amount, interpolated fps (and the settings
// that follow from them) worked out from the clip itself, before blending.
//
// Sampling: windows of 4 consecutive frames (3 frame steps), spread evenly over the clip (3 per second, 24..72), plus up to 12
// at the fastest raw-mouse moments when the clip has mouse data (the fast turns are what the settings must cope with, and an
// even spread can miss a 0.2 s flick). For each step: the mean frame difference (exactly as deduplication measures it), and a
// motion estimate at quarter size (block search over a 3-level pyramid, +-256 px of reach, sub-pixel by parabola fit).
//
// What is decided, and why:
//  * Blur amount (the exposure as a share of the output frame time). An output frame's streak covers amount * V / out px of a
//    motion of V px/s, the step to the next frame's streak is V / out, so (1 - amount) * V / out px are left uncovered between
//    them: that gap is what reads as stutter/strobing. It's invisible below about 1 px per 1000 px of picture width. So the
//    smallest amount that closes the gap for the clip's fast motion (the 97th percentile of the steps, the middle of the fastest
//    mouse turns, the pointer's fast moves: a gap in a fast moment costs far more than a slightly longer streak in a slow one) -
//    more blur than that only costs sharpness: amount = 1 - g * out / Vfast, kept within 0.5 (half the frame time, the
//    film look; below it even moderate pans strobe) .. 1 (the full frame time: streaks touch).
//  * Interpolation. Without it the output averages real frames, which are V / src px apart: already gap-free if that's under g
//    (very high frame-rate recordings of slow content), and then real frames are exact - no interpolation, no artifacts.
//    Otherwise on, at the lowest rate that gives the blur window >= 32 steps per output frame (the exposure lands within 3% of
//    the chosen amount; the weighting curve is resolved finely), is a multiple of the output fps (whole steps per output frame,
//    as Blur needs) and of the source fps (real frames sit exactly on steps), and keeps <= 64 steps per frame pair (one blending
//    pass per pair; Clipper's sampler is continuous between steps, so finer steps add cost, not smoothness).
//  * Deduplication. A recording faster than the game repeats frames; a repeat is a step whose difference is tiny while the
//    steps around it move. If >= 3% of moving steps are repeats it's turned on, its range covers the longest run seen (and
//    the run the repeat share implies), its threshold sits between the repeats' and the real steps' differences.
//  * Pre-interpolation off: Clipper's single motion-compensated stage is continuous already; a second one only stacks errors.
// The output fps, weighting, HUD, encoder and the rest stay as the Blur config says.
struct AutoAnalysis {
    static const int WIN = 4;
    int W = 0, H = 0; double src = 60; int64_t nFrames = 0;
    std::vector<int> want; std::vector<char> winMouse; int64_t lastWanted = -1;
    struct Pyr { int w[3] = {0, 0, 0}, h[3] = {0, 0, 0}; std::vector<uint8_t> l[3]; };
    struct PairStat { int win; bool mouse; double md, v, mov, stat; int tex; };
    std::vector<PairStat> pairs;
    std::vector<double> cursorSteps;                                // the recorded pointer's movement per frame (px), when it's in the clip
    int curWin = -1; int64_t lastIdx = -1; std::vector<uint8_t> prevFull; Pyr prevP, curP; int64_t seen = 0;

    // keys: the clip's keyframes (frame numbers from its first frame). With enough of them the windows sit right behind
    // keyframes, spread over the clip as evenly: reaching one then takes a handful of decoded frames instead of all before it.
    std::vector<int64_t> keys;
    void plan(int64_t n, double srcFps, int w, int h, const std::vector<double>* mouseSpeed) {
        nFrames = n; src = srcFps; W = w; H = h; want.assign((size_t)std::max<int64_t>(n, 0), -1); winMouse.clear();
        if (n < WIN) return;
        double dur = n / srcFps; int nEven = (int)std::lround(dur * 3); nEven = std::max(24, std::min(72, nEven)); nEven = (int)std::min<int64_t>(nEven, n / WIN);
        auto add = [&](int64_t s, bool m) {
            s = std::max<int64_t>(0, std::min<int64_t>(s, n - WIN));
            for (int k = 0; k < WIN; k++) if (want[(size_t)(s + k)] >= 0) return false;
            int id = (int)winMouse.size(); winMouse.push_back(m ? 1 : 0);
            for (int k = 0; k < WIN; k++) want[(size_t)(s + k)] = id;
            lastWanted = std::max(lastWanted, s + WIN - 1); return true;
        };
        // (each window at its keyframe, or a little on when several share one: 24 windows at least, as without keyframes)
        const size_t nk = keys.size(); const int per = nk ? (int)((24 + nk - 1) / nk) : 0;
        if (nk >= 4 && per <= 4) {
            const size_t use = std::min<size_t>(nk, (size_t)std::max(24, nEven) / per);
            for (size_t i = 0; i < use; i++) { const int64_t k = keys[use > 1 ? i * (nk - 1) / (use - 1) : 0]; for (int q = 0; q < per; q++) add(k + q * 2 * WIN, false); }
        } else
        for (int i = 0; i < nEven; i++) add(nEven > 1 ? (int64_t)std::llround((double)i * (n - WIN) / (nEven - 1)) : 0, false);
        if (mouseSpeed && !mouseSpeed->empty()) {                      // the fastest turns: top 12, at least 2 windows apart
            std::vector<int64_t> idx; for (int64_t f = 1; f < (int64_t)mouseSpeed->size() && f < n; f++) if ((*mouseSpeed)[(size_t)f] > 0) idx.push_back(f);
            std::sort(idx.begin(), idx.end(), [&](int64_t a, int64_t b) { return (*mouseSpeed)[(size_t)a] > (*mouseSpeed)[(size_t)b]; });
            std::vector<int64_t> got;
            for (int64_t f : idx) { if ((int)got.size() >= 12) break;
                bool apart = true; for (int64_t g : got) if (std::llabs(g - f) < 2 * WIN) apart = false;
                if (apart && add(f - 1, true)) got.push_back(f); }
        }
    }
    bool wants(int64_t idx) const { return idx >= 0 && idx < (int64_t)want.size() && want[(size_t)idx] >= 0; }
    bool done() const { return lastIdx >= lastWanted; }

    // quarter size (4x4 box), then two 2x2 halvings
    void pyramid(const uint8_t* Y, int pitch, Pyr& p) const {
        p.w[0] = W / 4; p.h[0] = H / 4; p.l[0].resize((size_t)p.w[0] * p.h[0]);
        for (int y = 0; y < p.h[0]; y++) for (int x = 0; x < p.w[0]; x++) {
            unsigned s = 0; for (int yy = 0; yy < 4; yy++) { const uint8_t* r = Y + (size_t)(4 * y + yy) * pitch + 4 * x; s += r[0] + r[1] + r[2] + r[3]; }
            p.l[0][(size_t)y * p.w[0] + x] = (uint8_t)((s + 8) >> 4);
        }
        for (int l = 1; l < 3; l++) {
            p.w[l] = p.w[l - 1] / 2; p.h[l] = p.h[l - 1] / 2; p.l[l].resize((size_t)p.w[l] * p.h[l]); const uint8_t* s = p.l[l - 1].data(); int sw = p.w[l - 1];
            for (int y = 0; y < p.h[l]; y++) for (int x = 0; x < p.w[l]; x++)
                p.l[l][(size_t)y * p.w[l] + x] = (uint8_t)((s[(size_t)(2 * y) * sw + 2 * x] + s[(size_t)(2 * y) * sw + 2 * x + 1] + s[(size_t)(2 * y + 1) * sw + 2 * x] + s[(size_t)(2 * y + 1) * sw + 2 * x + 1] + 2) >> 2);
        }
    }
    // stop: once the sum has reached this the caller doesn't take it anyway (what comes back is then just at least that)
    static int sad(const std::vector<uint8_t>& A, const std::vector<uint8_t>& B, int w, int h, int x0, int y0, int n, int dx, int dy, int stop = INT32_MAX) {
        int s = 0;
        if (x0 + n <= w && y0 + n <= h && x0 + dx >= 0 && y0 + dy >= 0 && x0 + dx + n <= w && y0 + dy + n <= h) {   // inside both pictures
            const uint8_t* a = &A[(size_t)y0 * w + x0]; const uint8_t* b = &B[(size_t)(y0 + dy) * w + x0 + dx];
#if defined(__SSE2__)
            if (n == 8) {
                for (int y = 0; y < 8; y += 2, a += 2 * w, b += 2 * w) {
                    const __m128i p = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i*)a), _mm_loadl_epi64((const __m128i*)(a + w)));
                    const __m128i q = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i*)b), _mm_loadl_epi64((const __m128i*)(b + w)));
                    const __m128i d = _mm_sad_epu8(p, q); s += _mm_cvtsi128_si32(d) + _mm_extract_epi16(d, 4);
                    if (s >= stop) return s;
                }
                return s;
            }
            if (n == 4) {
                auto four = [w](const uint8_t* p) { int r[4]; for (int y = 0; y < 4; y++) memcpy(&r[y], p + (size_t)y * w, 4); return _mm_loadu_si128((const __m128i*)r); };
                const __m128i d = _mm_sad_epu8(four(a), four(b)); return _mm_cvtsi128_si32(d) + _mm_extract_epi16(d, 4);
            }
#endif
            for (int y = 0; y < n; y++, a += w, b += w) { for (int x = 0; x < n; x++) s += std::abs((int)a[x] - (int)b[x]); if (s >= stop) return s; }
            return s;
        }
        for (int y = 0; y < n; y++) { int ya = std::min(h - 1, y0 + y), yb = std::max(0, std::min(h - 1, y0 + y + dy));
            for (int x = 0; x < n; x++) { int xa = std::min(w - 1, x0 + x), xb = std::max(0, std::min(w - 1, x0 + x + dx)); s += std::abs((int)A[(size_t)ya * w + xa] - (int)B[(size_t)yb * w + xb]); } }
        return s;
    }
    // motion A -> B per 8x8 block of the quarter-size level (32x32 px of the picture), in picture pixels
    void motion(const Pyr& A, const Pyr& B, std::vector<float>& vx, std::vector<float>& vy, std::vector<int>& tex, std::vector<float>& err, int& gw, int& gh) const {
        const int cw = A.w[2] / 4, ch = A.h[2] / 4;                    // coarse grid: 4x4 at 1/16 = 16x16 at quarter size
        std::vector<int> cx((size_t)std::max(1, cw * ch)), cy((size_t)std::max(1, cw * ch));
        rowsOf(ch, [&](int by) { for (int bx = 0; bx < cw; bx++) {
            int best = INT32_MAX, bdx = 0, bdy = 0;
            for (int dy = -16; dy <= 16; dy++) for (int dx = -16; dx <= 16; dx++) {
                if (2 * (std::abs(dx) + std::abs(dy)) >= best) continue;   // (its distance alone costs more)
                int s = sad(A.l[2], B.l[2], A.w[2], A.h[2], 4 * bx, 4 * by, 4, dx, dy) + 2 * (std::abs(dx) + std::abs(dy));
                if (s < best) { best = s; bdx = dx; bdy = dy; }
            }
            int bdx1 = 2 * bdx, bdy1 = 2 * bdy; best = INT32_MAX; int rx = bdx1, ry = bdy1;   // 1/8: refine +-2
            for (int dy = -2; dy <= 2; dy++) for (int dx = -2; dx <= 2; dx++) {
                int s = sad(A.l[1], B.l[1], A.w[1], A.h[1], 8 * bx, 8 * by, 8, bdx1 + dx, bdy1 + dy, best); if (s < best) { best = s; rx = bdx1 + dx; ry = bdy1 + dy; } }
            cx[(size_t)by * cw + bx] = 2 * rx; cy[(size_t)by * cw + bx] = 2 * ry;   // in quarter-size pixels
        } });
        gw = A.w[0] / 8; gh = A.h[0] / 8; size_t nb = (size_t)std::max(0, gw * gh);
        vx.assign(nb, 0); vy.assign(nb, 0); tex.assign(nb, 0); err.assign(nb, 0);
        const std::vector<uint8_t>& a = A.l[0]; const std::vector<uint8_t>& b = B.l[0]; const int w = A.w[0], h = A.h[0];
        rowsOf(gh, [&](int by) { for (int bx = 0; bx < gw; bx++) {
            int lo = 255, hi = 0; for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) { int v = a[(size_t)(8 * by + y) * w + 8 * bx + x]; lo = std::min(lo, v); hi = std::max(hi, v); }
            tex[(size_t)by * gw + bx] = hi - lo;
            // candidates: the coarse motions of the 3x3 coarse blocks around (motion edges), then +-2 around the best
            int best = INT32_MAX, bdx = 0, bdy = 0, pcx = std::min(cw - 1, bx / 2), pcy = std::min(ch - 1, by / 2);
            for (int oy = -1; oy <= 1; oy++) for (int ox = -1; ox <= 1; ox++) {
                int qx = pcx + ox, qy = pcy + oy; if (qx < 0 || qy < 0 || qx >= cw || qy >= ch) continue;
                int dx = cx[(size_t)qy * cw + qx], dy = cy[(size_t)qy * cw + qx], s = sad(a, b, w, h, 8 * bx, 8 * by, 8, dx, dy, best);
                if (s < best) { best = s; bdx = dx; bdy = dy; }
            }
            int cdx = bdx, cdy = bdy;
            for (int dy = -2; dy <= 2; dy++) for (int dx = -2; dx <= 2; dx++) { if (!dx && !dy) continue;
                int s = sad(a, b, w, h, 8 * bx, 8 * by, 8, cdx + dx, cdy + dy, best); if (s < best) { best = s; bdx = cdx + dx; bdy = cdy + dy; } }
            // sub-pixel: parabola through the neighbours
            auto para = [](double m, double c, double p) { double d = m - 2 * c + p; return d > 1e-9 ? std::max(-0.5, std::min(0.5, (m - p) / (2 * d))) : 0.0; };
            double sx = para(sad(a, b, w, h, 8 * bx, 8 * by, 8, bdx - 1, bdy), best, sad(a, b, w, h, 8 * bx, 8 * by, 8, bdx + 1, bdy));
            double sy = para(sad(a, b, w, h, 8 * bx, 8 * by, 8, bdx, bdy - 1), best, sad(a, b, w, h, 8 * bx, 8 * by, 8, bdx, bdy + 1));
            vx[(size_t)by * gw + bx] = (float)(4.0 * (bdx + sx)); vy[(size_t)by * gw + bx] = (float)(4.0 * (bdy + sy));
            err[(size_t)by * gw + bx] = best / 64.f;
        } });
    }
    // rows of blocks over a few threads (each block is worked out on its own: the same result as one after the other)
    template <class F> static void rowsOf(int n, F f) {
        const int nt = std::min({n / 4, 6, (int)std::thread::hardware_concurrency()});
        if (nt < 2) { for (int y = 0; y < n; y++) f(y); return; }
        std::atomic<int> next{0}; auto run = [&] { for (int y; (y = next++) < n;) f(y); };
        std::vector<std::thread> th; try { for (int i = 1; i < nt; i++) th.emplace_back(run); } catch (...) {}
        run(); for (auto& t : th) t.join();
    }
    void frame(int64_t idx, const uint8_t* Y, int pitch) {
        if (!wants(idx)) return;
        int w = want[(size_t)idx]; bool cont = w == curWin && idx == lastIdx + 1;
        pyramid(Y, pitch, curP);
        if (cont) {
            PairStat ps{w, winMouse[(size_t)w] != 0, 0, 0, 0, 0, 0};
            uint64_t s = 0; int rows = 0;                              // the mean difference, exactly as deduplication measures it
            for (int y = 0; y < H; y += 4, rows++) { const uint8_t* a = prevFull.data() + (size_t)y * W; const uint8_t* b = Y + (size_t)y * pitch; for (int x = 0; x < W; x += 2) s += (unsigned)std::abs((int)a[x] - (int)b[x]); }
            ps.md = rows ? (double)s / (rows * ((W + 1) / 2)) : 0;
            std::vector<float> vx, vy, er; std::vector<int> tx; int gw = 0, gh = 0;
            motion(prevP, curP, vx, vy, tx, er, gw, gh);
            std::vector<double> sp; int moving = 0, still = 0;
            for (int by = 1; by + 1 < gh; by++) for (int bx = 1; bx + 1 < gw; bx++) {   // inner blocks (the border ring has things entering)
                size_t i = (size_t)by * gw + bx; if (tx[i] < 10 || er[i] > 20.f) continue;   // flat (any motion fits) or no real match
                ps.tex++; double m = std::sqrt((double)vx[i] * vx[i] + (double)vy[i] * vy[i]);
                if (m >= 1.5) { moving++; sp.push_back(m); } else if (m < 0.75 && er[i] < 4.f) still++;
            }
            if (ps.tex > 0) { ps.mov = (double)moving / ps.tex; ps.stat = (double)still / ps.tex; }
            if (moving >= std::max(3, ps.tex / 33)) { std::sort(sp.begin(), sp.end()); ps.v = sp[(size_t)std::min(sp.size() - 1, (size_t)(0.75 * sp.size()))]; }
            pairs.push_back(ps);
        }
        curWin = w; lastIdx = idx; prevFull.resize((size_t)W * H);
        for (int y = 0; y < H; y++) memcpy(prevFull.data() + (size_t)y * W, Y + (size_t)y * pitch, (size_t)W);
        std::swap(prevP, curP);
    }

    static double pct(std::vector<double> v, double q) { if (v.empty()) return 0; std::sort(v.begin(), v.end()); return v[(size_t)std::min(v.size() - 1, (size_t)std::floor(q * (v.size() - 1) + 0.5))]; }
    static long long gcdll(long long a, long long b) { while (b) { long long t = a % b; a = b; b = t; } return a; }
    // the settings; false: nothing usable was measured (the config stays as it is)
    bool decide(double out, BlurSettings& b, std::string& rep) const {
        // repeats: tiny difference while the window moves
        std::vector<char> dup(pairs.size(), 0), cut(pairs.size(), 0);
        int ctx = 0, ndup = 0, maxRun = 0; double dupMax = 0, realMin = 1e9;
        for (size_t i = 0; i < pairs.size(); i++) cut[i] = pairs[i].md > 48.0;   // a scene cut: no motion to measure
        for (size_t i = 0; i < pairs.size();) {
            size_t j = i; while (j < pairs.size() && pairs[j].win == pairs[i].win) j++;
            double mdMax = 0; bool moving = false;
            for (size_t k = i; k < j; k++) if (!cut[k]) { mdMax = std::max(mdMax, pairs[k].md); moving |= pairs[k].v >= 2.0; }
            int run = 0;
            for (size_t k = i; k < j; k++) {
                if (cut[k] || !moving) { run = 0; continue; }
                bool d = pairs[k].md < 0.35 * mdMax && pairs[k].md < 2.5;
                if (!pairs[k].mouse) { ctx++; if (d) ndup++; }
                if (d) { dup[k] = 1; dupMax = std::max(dupMax, pairs[k].md); run++; maxRun = std::max(maxRun, run); }
                else { realMin = std::min(realMin, pairs[k].md); run = 0; }
            }
            i = j;
        }
        double dupFrac = ctx ? (double)ndup / ctx : 0;
        bool dedup = ndup >= 2 && dupFrac >= 0.03;
        // speeds (px per source frame step): evenly spread windows for the percentile, all for the peak
        std::vector<double> even, fastTurn, hud; double peak = 0; int nv = 0;
        for (size_t i = 0; i < pairs.size(); i++) {
            if (cut[i] || dup[i]) continue; nv++;
            if (!pairs[i].mouse) even.push_back(pairs[i].v); else fastTurn.push_back(pairs[i].v);
            peak = std::max(peak, pairs[i].v);
            if (pairs[i].mov >= 0.5 && pairs[i].tex >= 20) hud.push_back(pairs[i].stat);   // camera moving: what stays put is UI
        }
        if (nv < 6 || even.empty()) {                                  // a very short clip, or nothing in it to measure
            b.blur = true; b.amount = 1; b.interpolate = true; b.preInterpolate = false; b.deduplicate = false;
            b.interpolatedFps = std::to_string((long long)std::llround(gaplessFps(src, out)));
            rep = "auto config: short or low-information clip, adaptive exposure without dropping repeats";
            return true;
        }
        // the fast motion the settings must handle: a gap shows in exactly the fast moments, and costs far more than a little extra
        // blur in the slow ones (a slow streak is short anyway) - so the 97th percentile of the steps, at least the middle of the
        // fastest mouse turns, at least the recorded pointer's fast moves (it gets the same exposure on its own path)
        // the pointer: only the frames where it moves count - it sits still most of a clip, and the percentiles over every frame
        // came out ~0, so a clip whose only fast motion was the pointer (a plain or dark desktop) got no interpolation and the
        // pointer showed as 6 separate copies per output frame instead of one streak
        std::vector<double> curMov; for (double c : cursorSteps) if (c > 0.5) curMov.push_back(c);
        if (curMov.size() < 3) curMov.clear();
        const double v50 = pct(even, 0.5), curFast = pct(curMov, 0.97), hudShare = pct(hud, 0.5);
        const double vPic = std::max(pct(even, 0.97), pct(fastTurn, 0.5)), vFast = std::max(vPic, curFast);   // px per (real) frame step
        const double g = std::max(1.0, W / 1000.0);                    // largest invisible gap between streaks (px)
        const double live = dedup ? 1.0 - dupFrac : 1.0;               // share of steps that carry the game's motion (the rest repeat)
        const double Vs = std::max(vPic * live, curFast) * src, Mout = Vs / out;   // px/s, px per output frame
        // blur amount: the smallest exposure that closes the gap, 0.5 .. 1, in steps of 0.05 (rounded up)
        // Always the full frame time (360 deg shutter): each output frame's streak ends exactly where the next one's starts, so
        // there is never a gap between them, whatever the speed - a shorter exposure only closed the gap up to the clip's 97th
        // percentile, and the fastest flicks (the ones you notice) strobed. Slow motion only gets a short streak anyway.
        double amt = 1.0; (void)Mout;
        // interpolation: needed unless real frames are already closer than the gap (and there are enough of them)
        const double stepReal = vFast, stepPeak = std::max(peak, pct(curMov, 0.995));   // px between consecutive real frames
        // Sparse windows cannot rule out an unsampled flick at low capture rates.
        // 1.48: always. Real frames alone are separate instants: at any recording rate a fast move shows them as layered
        // copies (600 fps, 4000 px/s: 19 ripples along a streak against 1 interpolated - test/interp_hifps.cpp). Only the
        // continuous sampler between interpolated steps gives one unbroken streak, so every rate goes through it alike.
        bool interp = true; (void)stepReal; (void)stepPeak;
        double ifps = interp ? gaplessFps(src, out) : src;
        // apply
        char buf[96];
        b.blur = true; b.amount = amt; b.interpolate = interp; b.preInterpolate = false;
        snprintf(buf, sizeof buf, "%.0f", interp ? ifps : src); b.interpolatedFps = buf;
        if (dedup) {
            double L2 = dupFrac / std::max(0.05, 1.0 - dupFrac);
            b.deduplicate = true; b.dedupRange = std::max(1, std::min(8, std::max(maxRun, (int)std::ceil(L2 - 1e-9)) + 1));
            double t = realMin < 1e8 ? 0.5 * (dupMax + realMin) : 2 * dupMax; t = std::min(t, 0.6 * (realMin < 1e8 ? realMin : 4.0));
            b.dedupThreshold = std::max(0.15, std::min(2.0, t)) / 255.0;
        } else b.deduplicate = false;
        // report
        char r[600];
        snprintf(r, sizeof r, "auto config: motion %.0f px/frame typical, %.0f fast, %.0f peak (%.0f px/s fast)%s%s -> blur amount %.2f (%.0f deg shutter), %s%s",
                 v50, vFast, stepPeak, Vs, hudShare >= 0.05 ? (", UI ~" + std::to_string((int)std::lround(hudShare * 100)) + "% of the picture").c_str() : "",
                 dedup ? (", " + std::to_string((int)std::lround(dupFrac * 100)) + "% repeated frames").c_str() : "",
                 amt, amt * 360, interp ? ("interpolated " + std::string(buf) + " fps").c_str() : "no interpolation (real frames already gap-free)",
                 dedup ? (", dedup range " + std::to_string(b.dedupRange)).c_str() : "");
        rep = r; return true;
    }
};

// The blur's settings from a config (b: with Auto config's choices in it), for any source and output rate - all that's decided before the
// first frame. Returns its window (sub-frames in one output frame's exposure), 0: err.
static int blurSetup(BlurSettings& b, const BlendCfg& c, double srcFps, double outFps, bool hip, InterpSettings& is, double& preFps, std::wstring& err) {
    // 1.48: Auto blur without Auto config: a blur config with interpolation off still blends continuously (real frames
    // alone show as layered copies whenever something moves fast, at any recording rate)
    if (!c.autoConfig && c.autoBlur && b.blur && b.amount > 0 && (!b.interpolate || parseInterpFps(b.interpolatedFps.empty() ? "1200" : b.interpolatedFps, srcFps) <= srcFps + 0.5)) {
        char fb[32]; snprintf(fb, sizeof fb, "%.0f", gaplessFps(srcFps, outFps)); b.interpolate = true; b.interpolatedFps = fb;
    }
    // Blur pipeline settings: interpolated fps, window = int(int(interp/out) * amount) (made odd), weights
    is.srcFps = srcFps; is.outFps = outFps;
    is.interpFps = b.interpolate ? std::max(srcFps, parseInterpFps(b.interpolatedFps.empty() ? "1200" : b.interpolatedFps, srcFps)) : srcFps;
    // Blur: pre-interpolation only with interpolation on and a main method other than RIFE; the main stage then starts
    // from the pre-interpolated fps (and is skipped if that's already at or above the target)
    preFps = 0;
    if (b.interpolate && b.preInterpolate && b.interpMethod.find("rife") == std::string::npos) {
        double pf = parseInterpFps(b.preInterpolatedFps.empty() ? "360" : b.preInterpolatedFps, srcFps);
        if (pf > srcFps + 0.5) { preFps = pf; is.interpFps = std::max(is.interpFps, pf); }
    }
    // the automatic modes: whole steps per output frame, whatever the config's rate is. 1000 steps a second into 60 frames is 16.67 each:
    // windows of 16 with every third step left out - a thin gap in the streak there, every third frame. (Manual: Blur's own rule)
    if ((c.autoConfig || c.autoBlur) && is.interpFps > srcFps + 0.5) is.interpFps = std::ceil(is.interpFps / outFps - 1e-6) * outFps;
    int bf = 1;
    // dynamic blur: the window is the full frame time (the most any frame can need); each output frame then takes as much of
    // it as its own motion needs to leave no gap (InterpEngine::dynAmount), the blur amount being the least it gets
    // 1.48: not above 500 fps. There a frame moves a fraction of a pixel, which motion search can't measure to the
    // precision this needs: measured short, the exposure came out short - gaps (strobing) at moderate speeds, at every
    // output rate (test/interp_dynreal.cpp: 1000 -> 24/30/60 fps). The whole frame time is used instead: never a gap.
    const bool dyn = c.dynamicBlur && b.blur && b.amount > 0 && is.interpFps > srcFps + 0.5 && srcFps <= 500.5;
    const double amtWin = dyn ? 1.0 : b.amount;
    if (b.blur && b.amount > 0) { int gap = (int)(is.interpFps / outFps); bf = (int)(gap * amtWin); if (bf < 1) bf = 1; if (bf % 2 == 0) bf++; }
    { std::string e8; if (!blurWeights(b, bf, is.weights, e8)) { err = std::wstring(e8.begin(), e8.end()); return 0; } }
    is.dynamic = dyn && bf > 1;
    if (is.dynamic) {
        is.dynFloor = c.autoConfig ? 0.3 : std::min(1.0, b.amount);
        is.weightsFor = [b](int n, std::vector<double>& w) { std::string e; if (!blurWeights(b, n, w, e) || w.empty()) w.assign((size_t)n, 1.0 / n); };
    }
    is.noBlocks = c.noBlocks; is.dither = !c.pathDebug;
    is.hq = c.autoBlur; is.quality = c.smartQuality; is.overlayDebug = b.overlayDebug; is.hudSharp = b.hudSharp; is.retime = b.retime; is.dragLock = b.dragLock; is.camModel = b.camModel; is.linear = b.linearLight > 0; is.linearMode = b.linearLight;
    is.continuous = b.blur && b.amount > 0 && bf > 1;   // gap-free blur only when blurring; otherwise frames stay sharp
    is.dedup = b.deduplicate; is.dedupRange = b.dedupRange; is.dedupThreshold = b.dedupThreshold;
    is.filt = b.filters && (b.brightness != 1 || b.contrast != 1 || b.saturation != 1);
    is.bright = (float)(b.brightness - 1); is.cont = (float)b.contrast; is.sat = (float)b.saturation;
    is.sharp = c.autoBlur;                                         // Auto blur: sharp detail (bicubic luma)
    is.pathDebug = c.pathDebug;
    // Manual Blur uses one discrete instant per weight, including both full endpoints.
    if (!c.autoConfig && !c.autoBlur) {
        is.manualBlend=true;
        is.continuous=is.retime=is.dynamic=is.overlay=is.hudSharp=is.dragLock=is.linear=false;
        is.camModel=is.noBlocks=0;
        is.sampleStep=0.f;
        is.overlayDebug=is.pathDebug=false;
        if (!std::isfinite(b.gamma) || b.gamma<=0) {err=L"Blur gamma must be positive.";return 0;}
        if (bf>1 && !hip) is.rgbGamma=b.gamma;
    }
    // FPS game: the camera model on at every frame rate (first-person turns: the edges move faster than the middle)
    if (c.fps && is.camModel) is.camModel = 2;
    // Auto blur: everything for the best result, speed second - candidate motions at every motion edge, a wider final motion
    // search, a sample every pixel of the way, camera model wherever the picture shows one turn (FPS game: always), mouse data if
    // the clip has it. The rest is decided from the clip as it goes (timing, drags, HUD, duplicates) and reported at the end.
    if (c.autoBlur) { is.accurate = true; is.sampleStep = 1.f; }   // (camera model left on Auto: it switches itself on for game clips, off for desktop ones)
    return bf;
}
// configs in a row as one blur (ICChain): is is what the first of them set up, for the clip itself
struct BlurStep { BlurSettings b; InterpSettings is; double src = 0, out = 0; int bf = 1; std::string auto_; };
static bool chainSetup(std::vector<BlurStep>& st, const BlendCfg& c, bool hip, InterpSettings& is, double& preFps, std::wstring& err) {
    std::shared_ptr<ICChain> ch(new ICChain()); double widest = -1; float cont = 1, bright = 0, sat = 1; bool filt = false;
    for (size_t i = 0; i < st.size(); i++) {
        BlurStep& q = st[i]; if (i) { q.src = st[i - 1].out; q.b.camModel = c.camMode; q.b.dragLock = c.dragLock; q.b.retime = false; q.b.hudSharp = c.hudSharp; q.b.linearLight = c.linLight ? (q.b.linearLight ? q.b.linearLight : 1) : 0;
            if (c.autoConfig) { q.b.blur = true; q.b.amount = 1; q.b.interpolate = true; q.b.preInterpolate = false; q.b.interpolatedFps = std::to_string((long long)std::llround(gaplessFps(q.src, q.out))); q.auto_ = "blur amount 1.00"; }
            double p = 0; q.bf = blurSetup(q.b, c, q.src, q.out, hip, q.is, p, err); if (!q.bf) return false; }
        ICChain::Step z; z.src = q.src; z.out = q.out; z.interp = q.is.interpFps; z.cont = q.is.continuous; z.dyn = q.is.dynamic; z.floor = q.is.dynFloor; z.w = q.is.weights; z.wFor = q.is.weightsFor;
        const double wide = (double)z.w.size() / z.interp; if (wide > widest && (q.bf > 1 || widest < 0)) { widest = wide; is.rgbGamma = q.is.rgbGamma; }   // (blending in light of its own: the longest shutter's)
        if (q.is.filt) { filt = true; bright = q.is.cont * bright + q.is.bright; cont *= q.is.cont; sat *= q.is.sat; }   // (one config's brightness, contrast and colour on the other's)
        ch->s.push_back(std::move(z)); }
    ch->init(st[0].src, gaplessFps(st[0].src, st.back().out)); if (ch->smooth() && ch->rate <= st[0].src + 0.5) ch->rate = std::ceil(4 * st[0].src / st.back().out) * st.back().out;
    is.filt = filt; is.bright = bright; is.cont = cont; is.sat = sat; is.outFps = st.back().out; is.interpFps = ch->rate; is.continuous = ch->smooth(); is.dynamic = false; is.weightsFor = nullptr; if (preFps > is.interpFps) preFps = 0;
    is.chain = ch; return true;
}
#ifdef _WIN32

// parameter sets from hvcC / avcC (Annex B: prepended to the first packet fed to NVDEC) and the NAL length size
// Which packets the Auto config scan decodes. The clip is a run of groups, each from a keyframe on and decodable by itself; of a
// group only the packets up to the last one a sampled frame needs go in (decode order, so everything they refer to is there).
struct ScanCache { struct Entry { std::wstring key; AutoAnalysis stats; }; std::mutex m; std::deque<Entry> q; };   // the last clips' motion statistics
inline ScanCache g_scanCache;
struct AnaFeed {
    std::vector<int64_t> idx; std::vector<char> key; int64_t firstT = INT64_MIN;   // per packet: its frame number, starts a group
    std::vector<char> take(const AutoAnalysis& A) const {
        std::vector<char> out; if (A.keys.empty()) return out;
        out.assign(idx.size(), 0);
        for (size_t a = 0; a < idx.size();) {
            size_t b = a + 1; while (b < idx.size() && !key[b]) b++;
            size_t last = a; bool any = a == 0;                         // (the first group always: it sets the decoder up)
            for (size_t i = a; i < b; i++) if (A.wants(idx[i])) { last = i; any = true; }
            if (any) for (size_t i = a; i <= last; i++) out[i] = 1;
            a = b;
        }
        return out;
    }
};
static inline AnaFeed anaPlan(const std::vector<const MkvBlockRef*>& vids, size_t from, size_t to, int64_t accA, int64_t accB, double srcFps, std::vector<int64_t>& keys) {
    AnaFeed f; keys.clear();
    for (size_t i = from; i < to; i++) if (vids[i]->t >= accA && vids[i]->t <= accB && (f.firstT == INT64_MIN || vids[i]->t < f.firstT)) f.firstT = vids[i]->t;
    if (f.firstT == INT64_MIN || !vids[from]->key) { f.firstT = INT64_MIN; return f; }
    int64_t past = INT64_MIN;
    for (size_t i = from; i < to; i++) {
        const int64_t n = std::llround((double)(vids[i]->t - f.firstT) * srcFps / 1000.0);
        // a keyframe that frames before it are still to come after (an open group) doesn't start one: they need the last group too
        bool cut = vids[i]->key; if (cut) for (size_t k = i + 1; k < to && k < i + 9 && cut; k++) cut = vids[k]->t > vids[i]->t;
        if (cut && n <= past) cut = false;
        past = std::max(past, n);
        f.idx.push_back(vids[i]->t <= accB ? n : -1); f.key.push_back(cut);
        if (cut && n >= 0 && vids[i]->t <= accB) keys.push_back(n);
    }
    return f;
}
enum VidCodec { VC_H264 = 0, VC_HEVC = 1, VC_AV1 = 2 };
static inline int vidCodec(const MkvTrackInfo& t) { return t.codec == "V_MPEG4/ISO/AVC" ? VC_H264 : t.codec == "V_MPEGH/ISO/HEVC" ? VC_HEVC : t.codec == "V_AV1" ? VC_AV1 : -1; }
static inline bool vidSetup(const MkvTrackInfo& t) { const int c = vidCodec(t); return c == VC_AV1 || c >= 0 && t.priv.size() >= (c == VC_H264 ? 7u : 23u); }   // (AV1's is in the video as well)
static inline cudaVideoCodec cuvidCodec(const MkvTrackInfo& t) { const int c = vidCodec(t); return c == VC_AV1 ? cudaVideoCodec_AV1 : c == VC_HEVC ? cudaVideoCodec_HEVC : cudaVideoCodec_H264; }
static const wchar_t* const kCodecsText = L"H.264, HEVC and AV1 can be blended";
// NVDEC reads AV1 from the RTX 30 series on
static inline bool nvdecAv1() {
    static int ok = -1; static std::mutex m; std::lock_guard<std::mutex> l(m); if (ok >= 0) return ok == 1; ok = 0;
    CudaFunctions* cu = nullptr; CuvidFunctions* cv = nullptr; CUcontext x = nullptr; CUdevice d = 0;
    if (cuda_load_functions(&cu, nullptr) >= 0 && cuvid_load_functions(&cv, nullptr) >= 0 && cv->cuvidGetDecoderCaps && cu->cuInit(0) == CUDA_SUCCESS && cu->cuDeviceGet(&d, 0) == CUDA_SUCCESS && cu->cuCtxCreate(&x, 0x04, d) == CUDA_SUCCESS) {
        CUVIDDECODECAPS c{}; c.eCodecType = cudaVideoCodec_AV1; c.eChromaFormat = cudaVideoChromaFormat_420; c.nBitDepthMinus8 = 0;
        if (cv->cuvidGetDecoderCaps(&c) == CUDA_SUCCESS && c.bIsSupported) ok = 1;
        cu->cuCtxDestroy(x); }
    if (cv) cuvid_free_functions(&cv); if (cu) cuda_free_functions(&cu); return ok == 1;
}
// this clip through the NVIDIA GPU's decoder; else through Windows' (AV1: FFmpeg)
static inline bool nvReads(const MkvTrackInfo& t) {
    if (!cudaUsable()) return false; if (vidCodec(t) != VC_AV1) return true;
    if (t.priv.size() >= 4 && ((t.priv[2] & 0x40) || (t.priv[2] & 0x0C) != 0x0C)) return false;   // av1C: 10-bit, or not 4:2:0
    return nvdecAv1();
}
// lenSize: how long the length before each NAL is; 0: AV1, whose frames are stored as they are
static inline void blendParamSets(const MkvTrackInfo& t, std::vector<uint8_t>& ps, int& lenSize) {
    const std::vector<uint8_t>& hc = t.priv; ps.clear(); const bool isAvc = vidCodec(t) == VC_H264;
    if (vidCodec(t) == VC_AV1) { lenSize = 0; if (hc.size() > 4) ps.assign(hc.begin() + 4, hc.end()); return; }   // the sequence header
    lenSize = isAvc ? (hc[4] & 3) + 1 : (hc[21] & 3) + 1; size_t p = 23;
    if (isAvc) {                                                       // avcC: SPS list (count & 31), then PPS list
        size_t q = 5;
        for (int pass = 0; pass < 2 && q < hc.size(); pass++) {
            int cnt = pass == 0 ? (hc[q] & 31) : hc[q]; q++;
            for (int i = 0; i < cnt && q + 2 <= hc.size(); i++) {
                size_t l = (hc[q] << 8) | hc[q + 1]; q += 2; if (q + l > hc.size()) break;
                ps.insert(ps.end(), {0, 0, 0, 1}); ps.insert(ps.end(), hc.begin() + q, hc.begin() + q + l); q += l;
            }
        }
    }
    for (int a = 0; !isAvc && a < hc[22] && p + 3 <= hc.size(); a++) {
        int cnt = (hc[p + 1] << 8) | hc[p + 2]; p += 3;
        for (int i = 0; i < cnt && p + 2 <= hc.size(); i++) {
            size_t l = (hc[p] << 8) | hc[p + 1]; p += 2; if (p + l > hc.size()) break;
            ps.insert(ps.end(), {0, 0, 0, 1}); ps.insert(ps.end(), hc.begin() + p, hc.begin() + p + l); p += l;
        }
    }
}

// one stored frame (length-prefixed NALs) as Annex B, with the parameter sets in front when ps is given
static inline void lenToAnnexB(const std::vector<uint8_t>& pk, int lenSize, const std::vector<uint8_t>* ps, std::vector<uint8_t>& ab) {
    if (!lenSize) { av1_strip_td(pk.data(), pk.size(), ab); if (ps) ab.insert(ab.begin(), ps->begin(), ps->end()); return; }
    ab.clear(); if (ps) ab = *ps;
    for (size_t q = 0; q + lenSize <= pk.size();) { size_t l = 0; for (int bb = 0; bb < lenSize; bb++) l = (l << 8) | pk[q + bb]; q += lenSize; if (q + l > pk.size()) break;
        ab.insert(ab.end(), {0, 0, 0, 1}); ab.insert(ab.end(), pk.begin() + q, pk.begin() + q + l); q += l; }
}
// what the blur is doing before it has progress to show (the app's status line): set by the app
inline std::function<void(const std::wstring&)> g_blendNote;
// The blur kernels ship as PTX, which the NVIDIA driver compiles for the GPU the first time they're loaded (and keeps in its
// cache, ~/AppData/Local/NVIDIA/ComputeCache). That compile took up to a minute at the start of the first blur after every
// update - before anything said so. gpuPrewarm does it in the background when Clipper starts (lowest priority), so a blur
// finds it done; the cache is made big enough to keep it.
inline void gpuPrewarm() {
    CudaFunctions* cu = nullptr;
    if (cuda_load_functions(&cu, nullptr) < 0) return;
    CUdevice dev = 0; CUcontext ctx = nullptr;
    if (cu->cuInit(0) == CUDA_SUCCESS && cu->cuDeviceGet(&dev, 0) == CUDA_SUCCESS && !readyKernels(cu) /* (nothing to compile) */ && cu->cuCtxCreate(&ctx, 0x04, dev) == CUDA_SUCCESS) {
        { CUmodule mod = nullptr; if (loadKernels(cu, &mod) == CUDA_SUCCESS && mod) cu->cuModuleUnload(mod); }
        cu->cuCtxDestroy(ctx);
    }
    cuda_free_functions(&cu);
}
// "Keep progress" (the app's second button while a blur runs): the clip being blended ends where it is - what was decoded is
// blended and the file is finished normally (audio cut to the same length), instead of thrown away
inline std::atomic<bool> g_blendStopEarly{false};
inline std::atomic<uint32_t> g_blendBeat{0};                           // a picture decoded or blended (blurproc.h: it isn't stuck)
inline int g_blendFault = 0;                                           // tests: crash (> 0) or hang (< 0) after this many pictures
static void blendBeat() {
    const uint32_t n = ++g_blendBeat; if (!g_blendFault || n < (uint32_t)std::abs(g_blendFault)) return;
    if (g_blendFault > 0) *(volatile int*)16 = 1; for (;;) Sleep(1000);
}
// Windows' decoder (no NVIDIA GPU) over packets [a, b) of a clip - a run starts at a keyframe; the parameter sets go before
// every keyframe. onFrame(Y, UV, pitch, time ms) for each picture, in display order; returning false from it ends the run.
static inline bool mfDecodeRun(MkvReader& rd, gmf::MfVideoDecoder& d, const std::vector<const MkvBlockRef*>& vids, size_t a, size_t b, const std::vector<uint8_t>& ps, int lenSize,
                               const gmf::MfVideoDecoder::FrameFn& onFrame, std::atomic<bool>* cancel, std::wstring& err, const std::function<void(size_t)>& perPacket = nullptr, bool goesOn = false) {
    std::vector<uint8_t> pk, ab;
    for (size_t i = a; i < b && !d.stopped; i++) {
        if (cancel && *cancel) { err = L"cancelled"; return false; }
        if (!rd.read(*vids[i], pk)) { err = L"Read error."; return false; }
        lenToAnnexB(pk, lenSize, ((i == a && !goesOn) || vids[i]->key) ? &ps : nullptr, ab);   // (goesOn: a run handed in frame by frame)
        if (!d.push(ab.data(), ab.size(), vids[i]->t, vids[i]->key, onFrame)) { err = d.err; return false; }
        if (perPacket) perPacket(i);
    }
    if (!goesOn && !d.stopped && !d.drain(onFrame)) { err = d.err; return false; }
    return true;
}

// ---- the GPU against the CPU copy of the same kernels: a small moving scene (a turning camera, something crossing it, a still panel)
// blurred by both, once per start before the first blur (a fraction of a second). They round a little differently, so not to the bit:
// the PSNR between them, -1 when a side failed. A driver or a card that gets something wrong shows here and not in somebody's video.
// manual: the plain blend (Smart Blur and Auto config both off)
static double gpuCheck(CudaFunctions* cu, CudaBackend& gpu, bool plan, bool hud = true, bool lite = false, bool manual = false) {
    const int W = 320, H = 192, P = 512, N = 4; const size_t fb = (size_t)P * H * 3 / 2; std::vector<std::vector<uint8_t>> in(N, std::vector<uint8_t>(fb, 128)), out[2];
    auto tex = [](int x, int y) { unsigned n = (unsigned)(x >> 2) * 374761393u + (unsigned)(y >> 2) * 668265263u; n = (n ^ (n >> 13)) * 1274126177u; return (int)((n ^ (n >> 16)) & 127); };
    for (int f = 0; f < N; f++) for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        const bool box = x >= 40 + 30 * f && x < 80 + 30 * f && y >= 70 && y < 120, hud = x < 60 && y > 170; int s = 0; for (int k = 0; k < 4; k++) s += tex(x + (k & 1) * 2 + 9 * f + 4000, y + (k >> 1) * 2 + 3 * f);
        in[f][(size_t)y * P + x] = (uint8_t)(hud ? ((x >> 2 ^ y >> 2) & 1 ? 200 : 40) : box ? 190 + ((x - 30 * f + y) & 15) : 40 + s / 4);
        if (!(y & 1)) in[f][(size_t)P * (H + y / 2) + x] = (uint8_t)(box && !hud ? (x & 1 ? 170 : 100) : 128);
    }
    CpuBackend cpu; cpu.threads = 2;
    for (int g = 0; g < 2; g++) {
        ICBackend* be = g ? (ICBackend*)&gpu : (ICBackend*)&cpu; InterpPipeline e; InterpSettings s; s.srcFps = s.outFps = 60; s.interpFps = 1920; s.weights.assign(33, 1.0 / 33); s.continuous = s.hudSharp = s.hq = s.sharp = s.accurate = true; s.sampleStep = 0.5f; s.dynamic = false; s.overlay = hud; if (lite) s.quality = 0;
        if (manual) { s.interpFps = 240; s.outFps = 30; s.weights.assign(9, 1.0 / 9); s.manualBlend = true; s.continuous = s.hudSharp = s.hq = s.sharp = s.accurate = s.overlay = false; s.camModel = 0; s.sampleStep = 0.f; }
        uint64_t dst = 0; if (!be->alloc(dst, fb)) return -1; bool ok = e.init(be, W, H, P, s, 0, nullptr, nullptr); if (ok) e.post->planOk = plan;
        e.post->outBuf = [&](int64_t) { return dst; };
        e.post->emit = [&](uint64_t, int64_t) { std::vector<uint8_t> o(fb); blendBeat();
            if (!g) memcpy(o.data(), (void*)(uintptr_t)dst, fb);
            else { CUDA_MEMCPY2D m{}; m.srcMemoryType = CU_MEMORYTYPE_DEVICE; m.srcDevice = (CUdeviceptr)dst; m.srcPitch = P; m.dstMemoryType = CU_MEMORYTYPE_HOST; m.dstHost = o.data(); m.dstPitch = P; m.WidthInBytes = P; m.Height = H * 3 / 2;
                   if (cu->cuStreamSynchronize(0) != CUDA_SUCCESS || cu->cuMemcpy2D(&m) != CUDA_SUCCESS) return false; }
            out[g].push_back(std::move(o)); return true; };
        for (int f = 0; f < N && ok; f++) { const uint64_t b = e.acquireFrame(); ok = b && be->upload(b, in[f].data(), fb) && e.pushFrame(b, f); }
        ok = ok && e.finish(); if (g) cu->cuStreamSynchronize(0); be->release(dst); if (!ok) return -1;
    }
    if (out[0].empty() || out[0].size() != out[1].size()) return -1;
    double se = 0; size_t n = 0; for (size_t k = 0; k < out[0].size(); k++) for (int y = 0; y < H * 3 / 2; y++) for (int x = 0; x < W; x++) { const double d = (double)out[0][k][(size_t)y * P + x] - out[1][k][(size_t)y * P + x]; se += d * d; n++; }
    return se > 0 ? std::min(99., 10 * std::log10(65025. * n / se)) : 99.;
}
// where what the graphics driver made of the kernels is kept
static std::string clCacheDir() {
    wchar_t b[MAX_PATH]{}; const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH); if (!n || n >= MAX_PATH) return "";
    std::wstring d = std::wstring(b) + L"\\Clipper"; CreateDirectoryW(d.c_str(), nullptr); d += L"\\gpu"; CreateDirectoryW(d.c_str(), nullptr); d += L"\\";
    const int k = WideCharToMultiByte(CP_UTF8, 0, d.c_str(), -1, nullptr, 0, nullptr, nullptr); std::string s(k ? k - 1 : 0, 0); if (k) WideCharToMultiByte(CP_UTF8, 0, d.c_str(), -1, &s[0], k, nullptr, nullptr); return s;
}
// A graphics card that isn't NVIDIA's gives the CPU engine's picture to the bit (clrt.h) - or it isn't used: checked before its first blur, with
// every way of drawing that's about to be. Empty: it does.
static std::string clCheck(const BlendCfg& c) {
    static std::mutex m; static double sure = -2, fast = -2, plain = -2; std::lock_guard<std::mutex> l(m); GpuStage at("GPU check");
    if (!c.autoBlur && !c.autoConfig) {                                // the plain blend is the same picture on every PC, to the bit, or the processor makes it
        if (plain < -1.5) { CudaBackend t; plain = t.loadCl() ? gpuCheck(t.cu, t, true, false, false, true) : -1; }
        return plain >= 98.9 ? "" : plain < 0 ? "the graphics driver failed the check" : "the graphics driver rounds the plain blend differently"; }
    auto look = [](bool lite) { CudaBackend t; if (!t.loadCl()) return -1.; double w = gpuCheck(t.cu, t, true, true, lite); if (w >= 45 && !lite) w = std::min(w, gpuCheck(t.cu, t, false, true, false)); return w; };
    if (sure < -1.5) sure = look(false); if (sure >= 45 && fast < -1.5 && c.autoBlur && c.smartQuality == 0) fast = look(true);
    const double w = fast > -1.5 && c.autoBlur && c.smartQuality == 0 ? std::min(sure, fast) : sure;
    if (w >= 45) return ""; char b[160]; if (w < 0) snprintf(b, sizeof b, "the graphics driver failed the check"); else snprintf(b, sizeof b, "the graphics driver's result is off (%.0f dB)", w); return b;   // (below 45 dB a difference could be seen)
}
struct GpuCheck { std::mutex m; bool done = false, liteDone = false, lite = true; double db = 0, was = 0; bool plan = true, hud = true, split = true, wide = true, sift = true; };
inline GpuCheck g_gpuCheck;                                            // (for as long as Clipper runs)
// ---- live view of a blend's output (the app's Live page). A finished frame is copied when the chosen interval has passed; a blend
// never waits for the viewer. GPU frames go to pinned memory with an async copy on the blend's own stream (no stall). A thread sleeps
// until such a copy is there and hands it on at once, always the newest: it was handed on with the next frame, one or two late.
struct LiveTap {
    std::atomic<int> intervalMs{-1};                                   // -1 off, 0 every newest frame (at most ~120 a second), else ms
    std::function<bool()> wanted;                                      // the viewer has taken the last frame
    std::function<void(const uint8_t*, int, int, int, int64_t)> publish;   // (NV12, pitch, w, h, output index)
    std::mutex m; std::chrono::steady_clock::time_point last{};
    bool due() {                                                       // (Windows' tick count goes in steps of 16 ms: every other frame was missed by it)
        const int iv = intervalMs.load(); if (iv < 0 || !publish) return false;
        std::lock_guard<std::mutex> l(m); const auto now = std::chrono::steady_clock::now(); if (now - last < std::chrono::milliseconds(std::max(iv, 8))) return false;
        last = now; return true;
    }
    bool taken() const { return !wanted || wanted(); }
};
static LiveTap g_liveTap;
// the live view's bar is the clip from end to end: what's made of it, in thousandths ("0-253,500-748*": Turbo makes several stretches at
// once; * the one the picture is from)
struct LiveMade { std::mutex m; std::string s; void set(std::string v) { std::lock_guard<std::mutex> l(m); s = std::move(v); } std::string get() { std::lock_guard<std::mutex> l(m); return s; } };
inline LiveMade g_liveMade;
typedef CUresult (CUDAAPI* PFN_cuMemHostAlloc_t)(void**, size_t, unsigned int);
typedef CUresult (CUDAAPI* PFN_cuMemFreeHost_t)(void*);
struct LiveGpuCopy {                                                    // GPU -> pinned copies on their way to the viewer
    struct Buf { void* host = nullptr; size_t cap = 0; CUevent ev = nullptr; int pitch = 0, w = 0, h = 0; int64_t k = 0; bool used = false; } b[3];
    std::deque<int> way; std::mutex m; std::condition_variable go; std::thread th; bool quit = false; const std::atomic<bool>* on = nullptr;   // way: oldest first; on: Turbo's, whether this part is the one that's shown
    bool shown() const { return !on || *on; }
    PFN_cuMemHostAlloc_t hostAlloc = nullptr; PFN_cuMemFreeHost_t freeHost = nullptr;
    void release(CudaFunctions* cu) {
        { std::lock_guard<std::mutex> l(m); quit = true; } go.notify_all(); if (th.joinable()) th.join();
        for (int i : way) if (cu) cu->cuEventSynchronize(b[i].ev);     // (nothing is freed while the GPU still writes to it)
        way.clear(); for (Buf& f : b) { if (f.host && freeHost) freeHost(f.host); if (f.ev && cu) cu->cuEventDestroy(f.ev); f = Buf(); }
    }
    // the newest finished frame to the viewer, as soon as there is one and the last one was taken
    void run(CudaFunctions* cu, CUcontext ctx) {
        CUcontext was; if (ctx && cu->cuCtxPushCurrent(ctx) != CUDA_SUCCESS) return;
        std::unique_lock<std::mutex> l(m);
        for (;;) {
            go.wait(l, [&] { return quit || !way.empty(); }); if (quit) break;
            int i = way.front(); l.unlock(); const bool ok = cu->cuEventSynchronize(b[i].ev) == CUDA_SUCCESS; l.lock();
            if (!ok) { quit = true; break; }                           // (the blend finds out by itself)
            for (;;) {
                while (way.size() > 1 && cu->cuEventQuery(b[way[1]].ev) == CUDA_SUCCESS) { b[i].used = false; way.pop_front(); i = way.front(); }
                if (quit || !shown() || g_liveTap.intervalMs.load() < 0 || g_liveTap.taken()) break;
                go.wait_for(l, std::chrono::milliseconds(4));
            }
            if (quit) break;
            way.pop_front(); const bool show = shown(); l.unlock(); if (show && g_liveTap.publish) g_liveTap.publish((const uint8_t*)b[i].host, b[i].pitch, b[i].w, b[i].h, b[i].k); l.lock(); b[i].used = false;
        }
        l.unlock(); if (ctx) cu->cuCtxPopCurrent(&was);
    }
    void step(CudaFunctions* cu, CUcontext ctx, uint64_t dev, int P, int W, int H, int64_t k, CUstream st) {
        Buf* f = nullptr; { std::lock_guard<std::mutex> l(m); if (quit) return; for (Buf& x : b) if (!x.used) { f = &x; break; } }
        if (!f || !shown() || !g_liveTap.due()) return;
        if (!hostAlloc) { HMODULE d = GetModuleHandleW(L"nvcuda.dll"); if (d) { hostAlloc = (PFN_cuMemHostAlloc_t)GetProcAddress(d, "cuMemHostAlloc"); freeHost = (PFN_cuMemFreeHost_t)GetProcAddress(d, "cuMemFreeHost"); } }
        const size_t need = (size_t)P * H * 3 / 2;
        if (need > f->cap) { if (f->host && freeHost) freeHost(f->host); f->host = nullptr; f->cap = 0; if (!hostAlloc || hostAlloc(&f->host, need, 0) != CUDA_SUCCESS) { f->host = nullptr; return; } f->cap = need; }
        if (!f->ev && cu->cuEventCreate(&f->ev, CU_EVENT_BLOCKING_SYNC | CU_EVENT_DISABLE_TIMING) != CUDA_SUCCESS) { f->ev = nullptr; return; }
        CUDA_MEMCPY2D c{}; c.srcMemoryType = CU_MEMORYTYPE_DEVICE; c.srcDevice = (CUdeviceptr)dev; c.srcPitch = P;
        c.dstMemoryType = CU_MEMORYTYPE_HOST; c.dstHost = f->host; c.dstPitch = P; c.WidthInBytes = W; c.Height = H + H / 2;
        if (cu->cuMemcpy2DAsync(&c, st) != CUDA_SUCCESS || cu->cuEventRecord(f->ev, st) != CUDA_SUCCESS) return;
        f->pitch = P; f->w = W; f->h = H; f->k = k;
        { std::lock_guard<std::mutex> l(m); f->used = true; way.push_back((int)(f - b)); } go.notify_all();
        if (!th.joinable()) th = std::thread([this, cu, ctx] { run(cu, ctx); });
    }
};
static const wchar_t* const kNo444 = L"This GPU can't decode this 4:4:4 recording (HEVC 4:4:4 needs an RTX 20-series card or newer; H.264 4:4:4 an RTX 50).";
// A clip can carry a new stream header halfway (two recordings joined, a site's own cut): the decoder made for the first one is kept only if
// it has the pictures and the size the new one needs. (It was always kept: with too few pictures NVIDIA's decoder wrote past its own memory)
struct NvSeq {
    CUVIDEOFORMAT f{}; int n = 0;
    static int count(const CUVIDEOFORMAT* g, int ahead) { return std::min(32, std::max<int>(g->min_num_decode_surfaces, 1) + ahead); }
    int fits(const CUVIDEOFORMAT* g, int want) const {
        return n >= want && f.codec == g->codec && f.chroma_format == g->chroma_format && f.bit_depth_luma_minus8 == g->bit_depth_luma_minus8 && f.coded_width == g->coded_width && f.coded_height == g->coded_height &&
               !memcmp(&f.display_area, &g->display_area, sizeof f.display_area) ? n : 0; }
    int made(const CUVIDEOFORMAT* g, int k) { f = *g; n = k; return k; }
};
#define REPORT_CUT "-------- Details --------"
struct TurboPart; struct TurboRun; struct BlendRun;                       // (turbo.h)
static int turboTake(TurboPart* t, int64_t k, const std::atomic<bool>* stop); static void turboPut(TurboPart* t, int64_t ms, bool key, std::vector<uint8_t>& d); static void turboHead(TurboPart* t, const std::vector<uint8_t>& h); 
static std::shared_ptr<TurboRun> turboPlan(BlendRun& w, const BlendCfg& c, const std::wstring& in, const std::function<void(double, double)>& progress, std::chrono::steady_clock::time_point began); static bool turboWork(TurboRun& t);
struct BlendRun {
    double tReady = 0, tCheck = 0, tScan = 0, turboAlone = 0, turboTogether = 0, turboPiled = 0;   // seconds: until the first frame could be begun, of it the GPU check and the look over the clip; Turbo's (turbo.h)
    TurboPart* tp = nullptr; int turboParts = 0;                          // a part of a clip, or how many a clip was made in
    // what the engine did, for the comment (all the parts')
    struct Did { int64_t dup = 0, cam = 0, camDrawn = 0, eased = 0, mouse = 0, against = 0, drag = 0, retimed = 0, planned = 0, reused = 0; double off = 0; bool mouseUsed = false; int n = 0; } did;
    void tally(BlendRun& r) { InterpPipeline& e = *r.eng; did.dup += e.dupDropped(); did.cam += e.camPairs(); did.camDrawn += e.camDrawn(); did.eased += e.easedPairs(); did.mouse += e.mousePairs(); did.against += e.mouseAgainst(); did.drag += e.dragPairs(); did.retimed += e.retimed(); did.planned += e.planned(); did.reused += e.planReused(); did.off += e.avgRetime(); did.mouseUsed |= e.mouseUsed(); did.n++; hasCur |= r.hasCur; if (curd.samples.empty()) curd = r.curd;
        if (&r != this && cb && r.cb) { r.cb->harvest(true); cb->waitGpu += r.cb->waitGpu; for (auto& v : r.cb->took) cb->took[v.first] += v.second; for (int k = 0; k < 5; k++) cb->leanStat[k] += r.cb->leanStat[k]; cb->nShared += r.cb->nShared; cb->nBox += r.cb->nBox; } }
    NvSeq seq;
    // inputs
    MkvReader rd; const MkvTrackInfo* vt = nullptr; double srcFps = 0; int W = 0, H = 0, P = 0; int64_t firstT = INT64_MIN;
    std::atomic<bool>* cancel = nullptr; std::wstring err;
    // cuda / nvdec
    CudaFunctions* cu = nullptr; CuvidFunctions* cv = nullptr; CUcontext ctx = nullptr;
    CUvideoparser parser = nullptr; CUvideodecoder dec = nullptr; int surfH = 0; bool is444 = false;
    // no NVIDIA GPU (AMD / Intel): the same engine on the CPU (every thread), Windows' decoder, the GPU's encoder through Windows
    bool host = false; gmf::MfVideoDecoder mdec; std::unique_ptr<CpuBackend> hb; std::unique_ptr<gmf::MemFrameEncoder> me; std::vector<gmf::EncPkt> hpk;
    std::function<bool()> beginOut; bool begun = false;                // host: the file header waits for the encoder's first keyframe (hvcc)
    // AMD Radeon: the GPU kernels through HIP (cb on hipRt's table); frames go up after decoding and down before encoding
    bool winDec = false;                                              // NVIDIA, but decoded by Windows (BlendCfg::safeDecode)
    bool gpuHip = false, gpuCl = false; CudaFunctions* hf = nullptr; std::vector<uint8_t> hipUp, hipDn; std::string hipNote;   // gpuHip: a graphics card that isn't NVIDIA's blends (hf: its calls); gpuCl: through OpenCL, else HIP
    void vram(uint64_t& all, uint64_t& ours, bool& shared) const { all = ours = 0; shared = false; if (!gpuCl) return; ClRt& R = clRt(); all = R.mem; shared = R.shared; std::lock_guard<std::mutex> l(R.bm); for (auto& b : R.bufs) ours += b.second; }
    ICBackend* be() { return host ? (gpuHip ? (ICBackend*)cb.get() : (ICBackend*)hb.get()) : (ICBackend*)cb.get(); }
    // GPU interpolation + Blur blending
    std::unique_ptr<CudaBackend> cb; std::unique_ptr<InterpPipeline> eng; InterpSettings is; double preFps = 0;
    std::vector<BlurStep> steps;                                          // configs in a row (one: just the blur)
    CursorData curd; bool hasCur = false; std::vector<uint64_t> spriteBufs; std::vector<int> spriteW, spriteH;   // per shape index
    std::vector<int> sampleAt;                                         // relative frame -> sample index
    // nvenc (input straight from CUDA memory)
    HMODULE nvdll = nullptr; NV_ENCODE_API_FUNCTION_LIST nv{}; void* enc = nullptr;
    static const int NP = 6; int npool = 1, bframes = 0;
    uint64_t outBufs[NP] = {}; NV_ENC_REGISTERED_PTR reg[NP] = {}; NV_ENC_INPUT_PTR mapped[NP] = {}; NV_ENC_OUTPUT_PTR bs[NP] = {};
    int64_t nSent = 0, nGot = 0, nOut = 0, lastIdx = -1; std::vector<uint8_t> hvcc, tmp;
    // output
    FILE* of = nullptr; MkvStreamWriter mw; std::vector<const MkvBlockRef*> audio; size_t audioPos = 0; std::vector<uint32_t> trackMap;
    std::vector<uint8_t> abuf; bool failed = false;
    double outFps = 60; std::string info; FrameTimes ftimes;
    int64_t outMs(int64_t k) const { return (int64_t)std::floor((double)k * 1000.0 / outFps + 1e-6); }   // when output frame k is shown
    // a frame's number: its slot (variable frame rate: the nearest free one, and its exact time besides)
    int64_t slotOf(int64_t tms, int64_t first, int64_t last, InterpPipeline* e) const { const double p = (double)(tms - first) * srcFps / 1000.0; int64_t i = std::llround(p); if (i <= last) i = last + 1; if (e && ftimes.vfr) e->exactTau(i, p); return i; }
    // trim / preview range, on the clip's own clock (ms). Frames in [accA, accB] are fed to the blending (the range plus room for
    // the blur window and the motion pairs); output frames whose moment lies in [rA, rB) are kept, renumbered from 0 (k0).
    bool rTrim = false; int64_t rA = INT64_MIN, rB = INT64_MAX, accA = INT64_MIN, accB = INT64_MAX, tClip0 = 0, F0 = 0;
    int64_t k0 = 0, kEnd = INT64_MAX, aShift = 0, aEnd = INT64_MAX; bool rangeDone = false, stoppedEarly = false;   // stoppedEarly: "Keep progress" (g_blendStopEarly)
    std::map<uint64_t, std::unique_ptr<MonoBlock>> monos;             // audio tracks made mono, by track number
    MonoBlock* monoFor(uint64_t tn) { auto it = monos.find(tn); return it == monos.end() ? nullptr : it->second.get(); }
    PreviewSink* prev = nullptr; int prevS = 1; std::vector<uint8_t> prevHost; std::map<int64_t, SmallFrame> prevOrig;
    bool av1 = false;                                                  // the encoder makes AV1 (else HEVC)
    LiveGpuCopy live;                                                  // the Live page's copy of the output
    void rangeStart(int64_t firstAcc) {                                // the first fed frame is known: which outputs are kept
        if (!rTrim) { k0 = 0; kEnd = INT64_MAX; aShift = 0; aEnd = INT64_MAX; return; }
        k0 = std::max<int64_t>(0, (int64_t)std::ceil((double)(rA - firstAcc) * outFps / 1000.0 - 1e-9));
        kEnd = rB == INT64_MAX ? INT64_MAX : std::max<int64_t>(k0 + 1, (int64_t)std::ceil((double)(rB - firstAcc) * outFps / 1000.0 - 1e-9));
        aShift = firstAcc + std::llround((double)k0 * 1000.0 / outFps);   // audio moves with the first kept frame
        aEnd = kEnd == INT64_MAX ? INT64_MAX : aShift + std::llround((double)(kEnd - k0) * 1000.0 / outFps);
    }
    // how far it is: the frames made, of those the clip will have (not the frames read, which are ahead of what the live view shows). The
    // speed is the last ~3 s', not the average since the start
    double lastProg = -1, lastSay = -1; std::deque<std::pair<double, int64_t>> spdHist;
    void report(const std::function<void(double, double)>& progress, double el, bool end = false) {
        if (!progress || firstT == INT64_MIN) return;
        if (!madeAll) { int64_t t1 = firstT; for (size_t i = feedFrom; i < feedTo; i++) if (vids[i]->t <= accB) t1 = std::max(t1, vids[i]->t);
            madeAll = std::max<int64_t>(1, std::min(kEnd, (int64_t)std::floor((double)(t1 - firstT) * outFps / 1000.0 + outFps / srcFps + .5)) - k0); }
        const double pr = end ? 1 : std::min(1., (double)nAssigned / (double)madeAll); if (pr <= lastProg || (pr - lastProg < .01 && el - lastSay < .1)) return;
        spdHist.emplace_back(el, nAssigned); while (spdHist.size() > 2 && el - spdHist[1].first >= 3.0) spdHist.pop_front();
        const double dt = el - spdHist.front().first, sp = dt > .5 ? ((double)(nAssigned - spdHist.front().second) / outFps) / dt : el > .2 ? ((double)nAssigned / outFps) / el : 0.;
        g_liveMade.set("0-" + std::to_string(std::llround(pr * 1000)) + "*"); progress(pr, sp); lastProg = pr; lastSay = el;
    }
    int64_t madeAll = 0;
    void smallOf(uint64_t dev, int pitch, SmallFrame& o) {               // GPU NV12 -> host -> small (preview)
        prevHost.resize((size_t)pitch * H * 3 / 2);
        CUDA_MEMCPY2D m{}; m.srcMemoryType = CU_MEMORYTYPE_DEVICE; m.srcDevice = (CUdeviceptr)dev; m.srcPitch = pitch;
        m.dstMemoryType = CU_MEMORYTYPE_HOST; m.dstHost = prevHost.data(); m.dstPitch = pitch; m.WidthInBytes = W; m.Height = H + H / 2;
        if (cu->cuMemcpy2D(&m) != CUDA_SUCCESS) { o.w = o.h = 0; return; }
        nv12Small(prevHost.data(), prevHost.data() + (size_t)pitch * H, pitch, W, H, prevS, o);
    }

    void closeEnc() {
        if (enc) {
            for (int i = 0; i < NP; i++) {
                if (mapped[i]) nv.nvEncUnmapInputResource(enc, mapped[i]);
                if (reg[i]) nv.nvEncUnregisterResource(enc, reg[i]);
                if (bs[i]) nv.nvEncDestroyBitstreamBuffer(enc, bs[i]);
            }
            nv.nvEncDestroyEncoder(enc); enc = nullptr; for (int i = 0; i < NP; i++) { mapped[i] = nullptr; reg[i] = nullptr; bs[i] = nullptr; }
        }
    }
    ~BlendRun() {
        live.release(cu);
        if (parser && cv) cv->cuvidDestroyVideoParser(parser);
        if (dec && cv) cv->cuvidDestroyDecoder(dec);
        eng.reset();                                                       // frees GPU buffers while the context is alive
        if (cu) for (auto b : spriteBufs) if (b) cu->cuMemFree((CUdeviceptr)b);
        if (host) if (ICBackend* b2 = be()) { for (auto b : spriteBufs) if (b) b2->release(b); for (int i = 0; i < NP; i++) if (outBufs[i]) { b2->release(outBufs[i]); outBufs[i] = 0; } }
        me.reset();
        closeEnc();
        if (cu) for (int i = 0; i < NP; i++) { if (slotEv[i]) cu->cuEventDestroy(slotEv[i]); if (outBufs[i]) cu->cuMemFree((CUdeviceptr)outBufs[i]); }
        cb.reset();
        if (ctx && cu && !whole) cu->cuCtxDestroy(ctx);
        if (cv) cuvid_free_functions(&cv);
        if (cu) cuda_free_functions(&cu);
        if (of) fclose(of);
    }

    bool writeAudioUpTo(int64_t t) {
        while (audioPos < audio.size() && audio[audioPos]->t - aShift < t) {
            const MkvBlockRef* b = audio[audioPos++];
            if (b->t < aShift || b->t >= aEnd) continue;                 // outside the trimmed range
            if (!rd.read(*b, abuf)) return false;
            if (auto mb = monoFor(b->track); mb && !mb->apply(abuf)) return false;                  // a track made mono in the editor
            if (!mw.block(trackMap[b->track], b->t - aShift, b->key, false, abuf.data(), abuf.size())) return false;
        }
        return true;
    }
    // Output pipeline: frame k is handed to NVENC when frame k+1 has been queued (so the GPU never sits idle waiting for the
    // CPU), and its bitstream is collected only when its buffer slot comes round again (NVENC runs alongside the blending).
    int64_t nAssigned = 0, nReady = 0; int pendSlot = -1; int64_t pendK = 0; CUevent slotEv[NP] = {};
    BlendTimes times;
    bool drainTo(int64_t upTo) {                                           // collect finished bitstreams in order
        for (; nGot < upTo && nGot < nReady; nGot++) {
            int k = (int)(nGot % npool);
            NV_ENC_LOCK_BITSTREAM lb{}; lb.version = NV_ENC_LOCK_BITSTREAM_VER; lb.outputBitstream = bs[k];
            { GpuStage at("NVENC output"); ScopedTime tw{times.enc}; if (nv.nvEncLockBitstream(enc, &lb) != NV_ENC_SUCCESS) { err = L"NVENC output failed."; return false; } }
            if (av1) av1_strip_td((const uint8_t*)lb.bitstreamBufferPtr, lb.bitstreamSizeInBytes, tmp);
            else mkv_annexb_to_len((const uint8_t*)lb.bitstreamBufferPtr, lb.bitstreamSizeInBytes, tmp);
            bool key = lb.pictureType == NV_ENC_PIC_TYPE_IDR || nGot == 0; int64_t t = outMs((int64_t)lb.outputTimeStamp);
            nv.nvEncUnlockBitstream(enc, bs[k]);
            if (mapped[k]) { nv.nvEncUnmapInputResource(enc, mapped[k]); mapped[k] = nullptr; }
            if (tp) { turboPut(tp, t, key, tmp); continue; }
            if (!writeAudioUpTo(t) || !mw.block(1, t, key, key, tmp.data(), tmp.size())) { err = L"Couldn't write the output file (disk full?)."; return false; }
        }
        return true;
    }
    bool drainEnc() { return drainTo(nSent); }
    bool submitPending() {
        if (pendSlot < 0) return true;
        int sl = pendSlot; pendSlot = -1;
        { ScopedTime tw{times.gpu}; if (!gpuSaid(cu->cuEventSynchronize(slotEv[sl]), "wait")) { err = L"GPU error while blending (driver reset?)."; return false; } }   // this frame's blending only
        NV_ENC_MAP_INPUT_RESOURCE mp{}; mp.version = NV_ENC_MAP_INPUT_RESOURCE_VER; mp.registeredResource = reg[sl];
        if (nv.nvEncMapInputResource(enc, &mp) != NV_ENC_SUCCESS) { err = L"NVENC map failed."; return false; }
        mapped[sl] = mp.mappedResource;
        NV_ENC_PIC_PARAMS pp{}; pp.version = NV_ENC_PIC_PARAMS_VER;
        pp.inputWidth = W; pp.inputHeight = H; pp.inputPitch = P; pp.inputBuffer = mp.mappedResource; pp.bufferFmt = mp.mappedBufferFmt;
        pp.pictureStruct = NV_ENC_PIC_STRUCT_FRAME; pp.outputBitstream = bs[sl]; pp.inputTimeStamp = (uint64_t)pendK;
        NVENCSTATUS es; { GpuStage at("NVENC input"); es = nv.nvEncEncodePicture(enc, &pp); }
        if (es != NV_ENC_SUCCESS && es != NV_ENC_ERR_NEED_MORE_INPUT) { nv.nvEncUnmapInputResource(enc, mapped[sl]); mapped[sl] = nullptr; err = fmt_err(L"NVENC encode failed (%d).", (int)es); return false; }
        nSent++; if (es == NV_ENC_SUCCESS) nReady = nSent;
        return true;
    }
    uint64_t outFor(int64_t) {
        if (prev || host) return outBufs[(int)(nAssigned % npool)];      // preview / CPU: frames are copied out right away
        while (nAssigned - nGot >= npool) {                                // slot still owned by an older frame
            if (nGot >= nReady) { if (!submitPending() || nGot >= nReady) return 0; }
            if (!drainTo(nGot + 1)) return 0;
        }
        return outBufs[(int)(nAssigned % npool)];
    }
    bool encode(uint64_t buf, int64_t k) {
        blendBeat(); g_gpuTrace->picture = (int)k; if (cancel && *cancel) { err = L"cancelled"; return false; }
        if (k < k0) return true;                                         // before the trimmed range (the buffer is reused)
        if (k >= kEnd) { rangeDone = true; return true; }                // after it
        if (tp) { const int m = turboTake(tp, k, cancel); if (m < 0) { err = L"cancelled"; return false; } if (m != 1) { if (m == 2) rangeDone = true; return true; } }   // (a part of the clip: its own stretch only)
        k -= k0;
        if (host) {                                                      // CPU engine: the frame is in memory, done
            const uint8_t* y = (const uint8_t*)(uintptr_t)buf;
            if (gpuHip) {                                                // AMD GPU: this frame's blending, then down to memory
                if (hipDn.size() < (size_t)P * H * 3 / 2) hipDn.resize((size_t)P * H * 3 / 2);
                ScopedTime tw{times.gpu};
                if (!gpuSaid(hf->cuMemcpyDtoHAsync(hipDn.data(), (CUdeviceptr)buf, (size_t)P * H * 3 / 2, cb->mq), "copy") || !gpuSaid(hf->cuStreamSynchronize(cb->mq), "wait")) { err = L"GPU error while blending (driver reset?)."; return false; }
                y = hipDn.data();
            }
            if (prev) {
                if ((int64_t)prev->blurred.size() <= k) prev->blurred.resize((size_t)k + 1);
                nv12Small(y, y + (size_t)P * H, P, W, H, prevS, prev->blurred[(size_t)k]); nAssigned++; nOut = std::max(nOut, k + 1);
                return true;
            }
            if ((!live.on || *live.on) && g_liveTap.intervalMs.load() >= 0 && g_liveTap.taken() && g_liveTap.due()) g_liveTap.publish(y, P, W, H, k);   // in memory already: straight to the viewer
            { ScopedTime tw{times.enc}; if (!me->encode(y, y + (size_t)P * H, P, k, hpk)) { err = me->err; return false; } }
            nAssigned++; nOut = std::max(nOut, k + 1);
            return writeHostPkts();
        }
        if (prev) {                                                      // preview: to memory
            if (cu->cuStreamSynchronize(0) != CUDA_SUCCESS) { err = L"GPU error while blending."; return false; }
            if ((int64_t)prev->blurred.size() <= k) prev->blurred.resize((size_t)k + 1);
            smallOf(buf, P, prev->blurred[(size_t)k]); nAssigned++; nOut = std::max(nOut, k + 1);
            return true;
        }
        int sl = (int)(nAssigned % npool);
        if (outBufs[sl] != buf) { err = L"internal: output slot mismatch"; return false; }
        if (g_liveTap.intervalMs.load() >= 0) live.step(cu, ctx, buf, P, W, H, k, cb->mq);   // Live page: async copy, never waits
        if (!slotEv[sl] && cu->cuEventCreate(&slotEv[sl], CU_EVENT_DISABLE_TIMING) != CUDA_SUCCESS) { err = L"GPU error."; return false; }
        if (cu->cuEventRecord(slotEv[sl], cb->mq) != CUDA_SUCCESS) { err = L"GPU error."; return false; }
        if (!submitPending()) return false;                                // previous frame: its blending has had a whole frame to finish
        pendSlot = sl; pendK = k; nAssigned++; nOut = std::max(nOut, k + 1);
        return true;
    }
    static std::wstring fmt_err(const wchar_t* f, int v) { wchar_t b[128]; swprintf(b, 128, f, v); return b; }
    // CPU path: encoded frames -> the output (the header goes first, once the encoder's first keyframe gives the hvcc)
    bool writeHostPkts() {
        for (auto& p : hpk) {
            if (!begun) {
                if (hvcc.empty() && p.key) { std::vector<uint8_t> src = me->enc.seqHeader; src.insert(src.end(), p.data.begin(), p.data.end()); hvcc = mkv_build_hvcc(src.data(), src.size()); }
                if (hvcc.empty()) { err = L"The GPU's encoder gave no VPS/SPS/PPS."; return false; }
                if (tp) turboHead(tp, hvcc); else if (!beginOut || !beginOut()) { if (err.empty()) err = L"Couldn't write the output file."; return false; }
                begun = true;
            }
            mkv_annexb_to_len(p.data.data(), p.data.size(), tmp);
            const int64_t t = outMs(p.idx); const bool key = p.key || nGot == 0; if (tp) { turboPut(tp, t, key, tmp); nGot++; continue; }
            if (!writeAudioUpTo(t) || !mw.block(1, t, key, key, tmp.data(), tmp.size())) { err = L"Couldn't write the output file (disk full?)."; return false; }
            nGot++;
        }
        hpk.clear(); return true;
    }
    bool initEncoderMf(const BlendCfg& c) {                              // CPU path: HEVC on the GPU through Windows
        const BlurSettings& b = c.blur;
        const int q = std::min(51, std::max(1, b.cq >= 0 ? b.cq : b.quality));
        const double br = std::min(2000, std::max(0, b.bitrateMbps)), mx = std::min(2000, std::max(0, b.maxrateMbps));
        const bool cbr = b.cbr && br > 0;
        me.reset(new gmf::MemFrameEncoder());
        if (!me->init(true, W, H, (int)std::lround(outFps), cbr ? 1 : 0, cbr ? br : (mx > 0 ? mx : br > 0 ? br : 800), 0, q, b.preset, (int)std::lround(2 * outFps))) { err = me->err; return false; }
        npool = 3;
        for (int i = 0; i < npool; i++) if (!be()->alloc(outBufs[i], (size_t)P * H * 3 / 2)) { err = gpuHip ? L"Out of GPU memory." : L"Out of memory."; return false; }
        char rb[96]; if (cbr) snprintf(rb, sizeof rb, "CBR %.0f Mbps", br); else snprintf(rb, sizeof rb, "quality %d", q);
        std::string en; for (wchar_t ch : me->enc.name) en += ch < 128 ? (char)ch : '?';
        info = std::string(rb) + ", HEVC on " + (en.empty() ? std::string("the GPU's hardware encoder") : en);
        if (c.av1) av1NoteMissing = true;
        return true;
    }

    // ---- NVDEC parser callbacks
    static int CUDAAPI onSeq(void* u, CUVIDEOFORMAT* f) {
        BlendRun* s = (BlendRun*)u;
        const int nSurf = NvSeq::count(f, 6);                              // room to decode ahead
        if (s->dec) { if (const int n = s->seq.fits(f, nSurf)) return n; s->cv->cuvidDestroyDecoder(s->dec); s->dec = nullptr; }
        s->is444 = f->chroma_format == cudaVideoChromaFormat_444;
        if ((f->codec != cudaVideoCodec_HEVC && f->codec != cudaVideoCodec_H264 && f->codec != cudaVideoCodec_AV1) || (f->chroma_format != cudaVideoChromaFormat_420 && !s->is444)) { s->err = L"Unsupported video format (only 4:2:0 and 4:4:4 H.264 / HEVC / AV1)."; return 0; }
        if (f->bit_depth_luma_minus8) { s->err = L"This clip is 10-bit (HDR). Blurring works in 8-bit SDR and would change its colors, so it isn't blurred. Export only keeps it exactly as it is."; return 0; }
        int dw = f->display_area.right - f->display_area.left, dh = f->display_area.bottom - f->display_area.top;
        CUVIDDECODECREATEINFO ci{};                                        // (another size from here on: the decoder scales it to the clip's)
        ci.CodecType = f->codec; ci.ChromaFormat = f->chroma_format; ci.OutputFormat = s->is444 ? cudaVideoSurfaceFormat_YUV444 : cudaVideoSurfaceFormat_NV12; ci.bitDepthMinus8 = 0;
        ci.DeinterlaceMode = cudaVideoDeinterlaceMode_Weave; ci.ulNumOutputSurfaces = 2; ci.ulCreationFlags = cudaVideoCreate_PreferCUVID;
        ci.ulNumDecodeSurfaces = nSurf; ci.ulWidth = f->coded_width; ci.ulHeight = f->coded_height;
        ci.ulMaxWidth = f->coded_width; ci.ulMaxHeight = f->coded_height;
        ci.display_area.left = (short)f->display_area.left; ci.display_area.top = (short)f->display_area.top;
        ci.display_area.right = (short)f->display_area.right; ci.display_area.bottom = (short)f->display_area.bottom;
        (void)dw; (void)dh; ci.ulTargetWidth = s->W; ci.ulTargetHeight = s->H;
        if (s->cv->cuvidCreateDecoder(&s->dec, &ci) != CUDA_SUCCESS) { s->dec = nullptr; s->err = s->is444 ? kNo444 : L"NVDEC couldn't create a decoder for this clip."; return 0; }
        s->surfH = s->H;
        return s->seq.made(f, nSurf);
    }
    static int CUDAAPI onDecode(void* u, CUVIDPICPARAMS* p) {
        BlendRun* s = (BlendRun*)u; blendBeat();
        return s->dec && s->cv->cuvidDecodePicture(s->dec, p) == CUDA_SUCCESS ? 1 : 0;
    }
    static int CUDAAPI onDisplay(void* u, CUVIDPARSERDISPINFO* di) {
        BlendRun* s = (BlendRun*)u;
        if (!di || !s->dec || s->failed) return 1;
        if (s->ana) return s->anaFrame(di);
        { int64_t t0 = (int64_t)(di->timestamp / 10000); if (t0 < s->accA || t0 > s->accB || s->rangeDone) return 1; }   // outside the (trimmed) range
        CUVIDPROCPARAMS vp{}; vp.progressive_frame = di->progressive_frame; vp.top_field_first = di->top_field_first;
        CUstream st = s->cb->side; vp.output_stream = st;                  // copy-in on the side queue: blending keeps running
        unsigned long long dptr = 0; unsigned int pitch = 0;
        { GpuStage at("NVDEC picture"); if (s->cv->cuvidMapVideoFrame(s->dec, di->picture_index, &dptr, &pitch, &vp) != CUDA_SUCCESS) { s->err = L"NVDEC map failed."; s->failed = true; return 0; } }
        GpuStage at2("blending"); uint64_t fb = s->eng->acquireFrame();    // GPU frame buffer (pitch P), stays on the GPU
        bool ok = fb != 0;
        CUDA_MEMCPY2D m{};
        m.srcMemoryType = CU_MEMORYTYPE_DEVICE; m.srcDevice = (CUdeviceptr)dptr; m.srcPitch = pitch;
        m.dstMemoryType = CU_MEMORYTYPE_DEVICE; m.dstDevice = (CUdeviceptr)fb; m.dstPitch = s->P; m.WidthInBytes = s->W; m.Height = s->H;
        ok = ok && gpuSaid(s->cu->cuMemcpy2DAsync(&m, st), "copy");
        const unsigned long long plane = (unsigned long long)pitch * ((s->surfH + 1) & ~1);
        if (s->is444) ok = ok && s->cb->c444(dptr + plane, dptr + 2 * plane, (int)pitch, s->W, s->H, fb + (uint64_t)s->P * s->H, s->P, st);
        else {
            m.srcDevice = (CUdeviceptr)(dptr + plane); m.dstDevice = (CUdeviceptr)(fb + (uint64_t)s->P * s->H); m.Height = s->H / 2;
            ok = ok && gpuSaid(s->cu->cuMemcpy2DAsync(&m, st), "copy");
        }
        ok = ok && gpuSaid(s->cu->cuStreamSynchronize(st), "wait");         // the copy only (frame is complete before anyone uses it)
        s->cv->cuvidUnmapVideoFrame(s->dec, dptr);
        if (!ok) { s->err = L"Out of GPU memory."; s->failed = true; return 0; }
        int64_t tms = (int64_t)(di->timestamp / 10000);
        if (s->firstT == INT64_MIN) { s->firstT = tms; s->rangeStart(tms); }
        const int64_t idx = s->slotOf(tms, s->firstT, s->lastIdx, s->eng.get());
        s->lastIdx = idx;
        if (s->prev) {                                                   // preview: this frame is the original at output moments k with round(k * src / out) == idx
            int64_t ka = (int64_t)std::ceil((idx - 0.5) * s->outFps / s->srcFps - 1e-9), kb = (int64_t)std::ceil((idx + 0.5) * s->outFps / s->srcFps - 1e-9);
            ka = std::max(ka, s->k0); kb = std::min(kb, s->kEnd);
            if (ka < kb) { SmallFrame sf; s->smallOf(fb, s->P, sf); for (int64_t k = ka; k < kb; k++) s->prevOrig[k - s->k0] = sf; }
        }
        if (!s->eng->pushFrame(fb, idx)) { if (s->err.empty()) s->err = std::wstring(s->eng->err.begin(), s->eng->err.end()); s->failed = true; return 0; }
        return 1;
    }

    // ---- auto config: a decode-only pass over the clip; the sampled frames' luma goes to the CPU (AutoAnalysis)
    AutoAnalysis* ana = nullptr; int64_t anaFirstT = INT64_MIN, anaLastIdx = -1; std::vector<uint8_t> anaY;
    int anaFrame(CUVIDPARSERDISPINFO* di) {
        int64_t tms = (int64_t)(di->timestamp / 10000);
        if (tms < accA || tms > accB) return 1;                          // outside the trimmed range
        if (anaFirstT == INT64_MIN) anaFirstT = tms;
        const int64_t idx = slotOf(tms, anaFirstT, anaLastIdx, nullptr);   // the same frame numbering as blending
        anaLastIdx = idx;
        if (!ana->wants(idx)) return 1;
        CUVIDPROCPARAMS vp{}; vp.progressive_frame = di->progressive_frame; vp.top_field_first = di->top_field_first;
        unsigned long long dptr = 0; unsigned int pitch = 0;
        if (cv->cuvidMapVideoFrame(dec, di->picture_index, &dptr, &pitch, &vp) != CUDA_SUCCESS) { err = L"NVDEC map failed."; failed = true; return 0; }
        anaY.resize((size_t)W * H);
        CUDA_MEMCPY2D m{}; m.srcMemoryType = CU_MEMORYTYPE_DEVICE; m.srcDevice = (CUdeviceptr)dptr; m.srcPitch = pitch;
        m.dstMemoryType = CU_MEMORYTYPE_HOST; m.dstHost = anaY.data(); m.dstPitch = W; m.WidthInBytes = W; m.Height = H;
        const bool ok = gpuSaid(cu->cuMemcpy2D(&m), "copy");
        cv->cuvidUnmapVideoFrame(dec, dptr);
        if (!ok) { err = L"GPU copy failed (clip analysis)."; failed = true; return 0; }
        ana->frame(idx, anaY.data(), W);
        return 1;
    }
    // runs the analysis pass and sets b (blur amount, interpolation, dedup) from it; false only on a decode error
    bool analyze(const std::vector<const MkvBlockRef*>& vids, size_t feedFrom, size_t feedTo, const std::vector<uint8_t>& ps, int lenSize, BlurSettings& b, std::string& rep,
                 std::function<void(double, double)>& progress) {
        GpuStage at("motion scan");
        // Reuse only motion statistics; decisions are recomputed for the current
        // output fps and shutter. Never retain decoded images or device handles.
        std::mutex& lock = g_scanCache.m; auto& cache = g_scanCache.q;
        std::wstring key;
        BY_HANDLE_FILE_INFORMATION fi{};
        if (GetFileInformationByHandle((HANDLE)_get_osfhandle(_fileno(rd.f)),&fi)
            && (fi.nFileIndexHigh||fi.nFileIndexLow)) {
            auto part=[&](auto x){key+=std::to_wstring(x)+L"/";};
            part(fi.dwVolumeSerialNumber); part(fi.nFileIndexHigh); part(fi.nFileIndexLow);
            part(fi.ftLastWriteTime.dwHighDateTime); part(fi.ftLastWriteTime.dwLowDateTime);
            part(rd.fsize); part(accA); part(accB); part(F0); part(srcFps); part(W); part(H);
            std::lock_guard<std::mutex> guard(lock);
            for(const auto& entry:cache) if(entry.key==key){
                entry.stats.decide(steps[0].out,b,rep);
                return true;
            }
        }
        AutoAnalysis A;
        auto decide=[&](){
            A.decide(steps[0].out,b,rep);
            if(key.empty() || A.pairs.empty() || A.cursorSteps.size()>32768 || A.pairs.size()>512)return;
            AutoAnalysis m; m.src=A.src; m.W=A.W; m.H=A.H; m.nFrames=A.nFrames;
            m.pairs=A.pairs; m.cursorSteps=A.cursorSteps;
            std::lock_guard<std::mutex> guard(lock);
            if(cache.size()>=8)cache.pop_front();
            cache.push_back({key,std::move(m)});
        };
        int64_t nIn = 0; for (auto* v : vids) if (v->t >= accA && v->t <= accB) nIn++;   // frames in the (trimmed) range
        std::vector<double> ms, *msp = nullptr;                        // raw mouse speed per frame (counts), if recorded
        { std::vector<uint8_t> blob; CursorData cd;
          bool haveCd = rd.readAtt("clipper-cursor.bin", blob) && cd.parse(blob) && !cd.samples.empty() && cd.srcW > 0 && cd.srcH > 0;
          if (haveCd) {                                                // the pointer's own steps per frame, in encoded pixels (visible on both sides)
              double sx = (double)cd.dstW / cd.srcW, sy = (double)cd.dstH / cd.srcH; int64_t mx = 0;
              for (auto& sm : cd.samples) mx = std::max(mx, sm.frame);
              const std::vector<uint8_t> stuck = ptrStuck(cd, srcFps);
              if (mx > 0 && mx < 50000000) {
                  std::vector<int> px((size_t)mx + 1, 0), py((size_t)mx + 1, 0); std::vector<signed char> vis((size_t)mx + 1, -1);   // -1: no sample (unchanged)
                  for (auto& sm : cd.samples) if (sm.frame >= 0) { px[(size_t)sm.frame] = sm.x; py[(size_t)sm.frame] = sm.y; vis[(size_t)sm.frame] = sm.vis && !stuck[(size_t)(&sm - cd.samples.data())] ? 1 : 0; }
                  for (size_t f = 1; f < px.size(); f++) {
                      if (vis[f] < 0) { px[f] = px[f - 1]; py[f] = py[f - 1]; vis[f] = vis[f - 1]; }
                      if (vis[f] == 1 && vis[f - 1] == 1 && (int64_t)f > F0 && (int64_t)f < F0 + nIn) A.cursorSteps.push_back(std::hypot((px[f] - px[f - 1]) * sx, (py[f] - py[f - 1]) * sy));
                  }
              }
          }
          if (haveCd && cd.hasRaw) {
              int64_t mx = 0; for (auto& sm : cd.samples) mx = std::max(mx, sm.frame);
              if (mx < 50000000) { std::vector<int64_t> rx((size_t)mx + 1, INT64_MIN), ry((size_t)mx + 1, 0);
                  for (auto& sm : cd.samples) if (sm.frame >= 0) { rx[(size_t)sm.frame] = sm.rx; ry[(size_t)sm.frame] = sm.ry; }
                  ms.assign(rx.size(), 0.0);
                  for (size_t f = 1; f < rx.size(); f++) { if (rx[f] == INT64_MIN) { rx[f] = rx[f - 1]; ry[f] = ry[f - 1]; } if (rx[f - 1] != INT64_MIN) ms[f] = std::hypot((double)(rx[f] - rx[f - 1]), (double)(ry[f] - ry[f - 1])); }
                  msp = &ms; } } }
        if (F0 > 0) {                                                  // trimmed: frame numbers from the first fed frame
            size_t k = (size_t)std::min<int64_t>(F0, (int64_t)ms.size()); ms.erase(ms.begin(), ms.begin() + k);
        }
        const AnaFeed feed = anaPlan(vids, feedFrom, feedTo, accA, accB, srcFps, A.keys);
        A.plan(nIn, srcFps, W, H, msp);
        ana = &A; anaFirstT = INT64_MIN; anaLastIdx = -1;
        if (host || winDec) {                                          // Windows' decoder, the sampled frames' luma straight from memory
            gmf::MfVideoDecoder ad; if (!ad.init(vidCodec(*vt), W, H, srcFps)) { ana = nullptr; err = ad.err; return false; }
            double lastP = -1;
            auto onFrame = [&](const uint8_t* y, const uint8_t*, int pitch, int64_t tms) {
                blendBeat(); if (tms < accA || tms > accB) return true;
                if (anaFirstT == INT64_MIN) anaFirstT = tms;
                const int64_t idx = slotOf(tms, anaFirstT, anaLastIdx, nullptr);
                anaLastIdx = idx;
                if (A.wants(idx)) A.frame(idx, y, pitch);
                return !A.done();                                      // every sampled frame seen: the rest isn't needed
            };
            bool ok2 = mfDecodeRun(rd, ad, vids, feedFrom, feedTo, ps, lenSize, onFrame, cancel, err, [&](size_t) {
                double pr = A.lastWanted > 0 ? std::min(1.0, (double)anaLastIdx / (double)A.lastWanted) : 1.0;
                if (progress && pr - lastP >= 0.02) { progress(pr, -1.0); lastP = pr; } });
            ana = nullptr; firstT = INT64_MIN; lastIdx = -1;
            if (!ok2) return false;
            failed = false; err.clear();
            decide();
            return true;
        }
        CUVIDPARSERPARAMS pp{}; pp.CodecType = cuvidCodec(*vt); pp.ulMaxNumDecodeSurfaces = 1; pp.ulMaxDisplayDelay = 4;
        pp.pUserData = this; pp.pfnSequenceCallback = onSeq; pp.pfnDecodePicture = onDecode; pp.pfnDisplayPicture = onDisplay;
        CUvideoparser ap = nullptr;
        if (cv->cuvidCreateVideoParser(&ap, &pp) != CUDA_SUCCESS) { ana = nullptr; err = L"NVDEC parser failed."; return false; }
        std::vector<uint8_t> pk, ab; double lastProg = -1; bool ok = true;
        const std::vector<char> take = feed.take(A);                   // the packets that lead to a sampled frame
        if (feed.firstT != INT64_MIN) anaFirstT = feed.firstT;
        for (size_t i = feedFrom; i < feedTo && ok; i++) {
            if (!take.empty() && !take[i - feedFrom]) continue;
            if (cancel && *cancel) { err = L"cancelled"; ok = false; break; }
            if (!rd.read(*vids[i], pk)) { err = L"Read error."; ok = false; break; }
            lenToAnnexB(pk, lenSize, i == feedFrom ? &ps : nullptr, ab);
            CUVIDSOURCEDATAPACKET sp{}; sp.flags = CUVID_PKT_TIMESTAMP; sp.payload = ab.data(); sp.payload_size = (unsigned long)ab.size();
            sp.timestamp = (CUvideotimestamp)vids[i]->t * 10000;
            if (cv->cuvidParseVideoData(ap, &sp) != CUDA_SUCCESS || failed || !err.empty()) { if (err.empty()) err = L"Decode error."; ok = false; break; }
            if (A.done()) break;                                       // every sampled frame seen: the rest isn't needed
            double pr = A.lastWanted > 0 ? std::min(1.0, (double)anaLastIdx / (double)A.lastWanted) : 1.0;
            if (progress && pr - lastProg >= 0.02) { progress(pr, -1.0); lastProg = pr; }
        }
        CUVIDSOURCEDATAPACKET eos{}; eos.flags = CUVID_PKT_ENDOFSTREAM;
        cv->cuvidParseVideoData(ap, &eos);
        cv->cuvidDestroyVideoParser(ap);
        if (dec) { cv->cuvidDestroyDecoder(dec); dec = nullptr; }      // the blending pass starts a fresh decoder
        ana = nullptr; firstT = INT64_MIN; lastIdx = -1;
        if (!ok) return false;
        failed = false; err.clear();
        decide();
        return true;
    }

    bool initEncoder(const BlendCfg& c) {
        if (c.av1) {                                                     // AV1 when the GPU encodes it (RTX 40 and newer), else HEVC
            if (initEncoderAs(c, true)) return true;
            if (enc) { for (int i = 0; i < NP; i++) { if (reg[i]) nv.nvEncUnregisterResource(enc, reg[i]); reg[i] = nullptr; if (bs[i]) nv.nvEncDestroyBitstreamBuffer(enc, bs[i]); bs[i] = nullptr; }
                       nv.nvEncDestroyEncoder(enc); enc = nullptr; }
            for (int i = 0; i < NP; i++) if (outBufs[i]) { cu->cuMemFree((CUdeviceptr)outBufs[i]); outBufs[i] = 0; }
            av1NoteMissing = true; err.clear();
        }
        return initEncoderAs(c, false);
    }
    bool av1NoteMissing = false;
    bool initEncoderAs(const BlendCfg& c, bool wantAv1) {
        if (!nvdll) nvdll = LoadLibraryW(L"nvEncodeAPI64.dll");
        if (!nvdll) { err = L"NVENC not found."; return false; }
        typedef NVENCSTATUS(NVENCAPI * PCreate)(NV_ENCODE_API_FUNCTION_LIST*);
        auto create = (PCreate)(void*)GetProcAddress(nvdll, "NvEncodeAPICreateInstance");
        {   typedef NVENCSTATUS(NVENCAPI * PMax)(uint32_t*); auto getMax = (PMax)(void*)GetProcAddress(nvdll, "NvEncodeAPIGetMaxSupportedVersion"); uint32_t mv = 0;   // major << 4 | minor
            if (getMax && getMax(&mv) == NV_ENC_SUCCESS && ((NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION) > mv) { err = L"The NVIDIA driver is too old for blurring: update it to 522 or newer."; return false; } }
        nv = {}; nv.version = NV_ENCODE_API_FUNCTION_LIST_VER;
        if (!create || create(&nv) != NV_ENC_SUCCESS) { err = L"NVENC load failed."; return false; }
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS op{}; op.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
        op.deviceType = NV_ENC_DEVICE_TYPE_CUDA; op.device = ctx; op.apiVersion = NVENCAPI_VERSION;
        if (nv.nvEncOpenEncodeSessionEx(&op, &enc) != NV_ENC_SUCCESS) { enc = nullptr; err = L"NVENC session failed (too many encoders open?)."; return false; }
        av1 = false;
        if (wantAv1) {
            uint32_t n = 0, got = 0; std::vector<GUID> gs;
            if (nv.nvEncGetEncodeGUIDCount(enc, &n) == NV_ENC_SUCCESS && n) { gs.resize(n); if (nv.nvEncGetEncodeGUIDs(enc, gs.data(), n, &got) != NV_ENC_SUCCESS) got = 0; }
            for (uint32_t i = 0; i < got; i++) if (!memcmp(&gs[i], &NV_ENC_CODEC_AV1_GUID, sizeof(GUID))) av1 = true;
            if (!av1) { err = L"no AV1 encoder"; return false; }
        }
        const GUID codec = av1 ? NV_ENC_CODEC_AV1_GUID : NV_ENC_CODEC_HEVC_GUID;
        const BlurSettings& bs_ = c.blur;
        const GUID presets[7] = {NV_ENC_PRESET_P1_GUID, NV_ENC_PRESET_P2_GUID, NV_ENC_PRESET_P3_GUID, NV_ENC_PRESET_P4_GUID, NV_ENC_PRESET_P5_GUID, NV_ENC_PRESET_P6_GUID, NV_ENC_PRESET_P7_GUID};
        GUID pg = presets[bs_.preset - 1];
        NV_ENC_PRESET_CONFIG pc{}; pc.version = NV_ENC_PRESET_CONFIG_VER; pc.presetCfg.version = NV_ENC_CONFIG_VER;
        if (nv.nvEncGetEncodePresetConfigEx(enc, codec, pg, NV_ENC_TUNING_INFO_HIGH_QUALITY, &pc) != NV_ENC_SUCCESS) { err = av1 ? L"AV1 encode unsupported." : L"HEVC encode unsupported."; return false; }
        NV_ENC_CONFIG cfg = pc.presetCfg; cfg.version = NV_ENC_CONFIG_VER; cfg.profileGUID = av1 ? NV_ENC_AV1_PROFILE_MAIN_GUID : NV_ENC_HEVC_PROFILE_MAIN_GUID;
        auto caps = [&](NV_ENC_CAPS q) { NV_ENC_CAPS_PARAM cp{}; cp.version = NV_ENC_CAPS_PARAM_VER; cp.capsToQuery = q; int v = 0;
                                         if (nv.nvEncGetEncodeCaps(enc, codec, &cp, &v) != NV_ENC_SUCCESS) v = 0; return v; };
        // AV1: no B-frames (NVENC's AV1 reordering hides frames inside temporal units; one shown frame per block keeps the file simple)
        bframes = av1 ? 0 : std::min(2, std::max(0, caps(NV_ENC_CAPS_NUM_MAX_BFRAMES))); npool = bframes + 3;
        cfg.gopLength = (uint32_t)std::lround(2 * outFps); cfg.frameIntervalP = bframes + 1;
        uint32_t br = (uint32_t)std::min(2000, std::max(0, bs_.bitrateMbps)) * 1000000u, mx = (uint32_t)std::min(2000, std::max(0, bs_.maxrateMbps)) * 1000000u;
        wchar_t rcInfo[96];
        if (bs_.cbr && br) {
            cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR; cfg.rcParams.averageBitRate = br; cfg.rcParams.maxBitRate = br;
            cfg.rcParams.vbvBufferSize = br; cfg.rcParams.vbvInitialDelay = br;
            swprintf(rcInfo, 96, L"CBR %u Mbps, P%d", br / 1000000u, bs_.preset);
        } else {
            // Blur's NVENC preset: "-preset p5 -rc vbr -cq {quality}" (1 = best). Uncapped unless -maxrate / -b:v say otherwise.
            int q = std::min(51, std::max(1, bs_.cq >= 0 ? bs_.cq : bs_.quality));
            cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR; cfg.rcParams.averageBitRate = 0;
            cfg.rcParams.maxBitRate = mx ? mx : br ? br : 800000000u;           // 800 Mbps = HEVC level 6.2 high tier ceiling
            if (av1) cfg.rcParams.maxBitRate = std::min<uint32_t>(cfg.rcParams.maxBitRate, 240000000u);   // AV1 level 6.3 high tier
            cfg.rcParams.targetQuality = (uint8_t)q;
            cfg.rcParams.vbvBufferSize = cfg.rcParams.maxBitRate; cfg.rcParams.vbvInitialDelay = cfg.rcParams.maxBitRate;
            swprintf(rcInfo, 96, L"CQ %d, P%d", q, bs_.preset);
        }
        info = std::string(rcInfo, rcInfo + wcslen(rcInfo));
        cfg.rcParams.multiPass = NV_ENC_MULTI_PASS_DISABLED; cfg.rcParams.enableLookahead = 0;
        if (av1) {
            auto& a = cfg.encodeCodecConfig.av1Config;
            a.level = NV_ENC_LEVEL_AV1_63; a.tier = NV_ENC_TIER_AV1_1; a.idrPeriod = cfg.gopLength; a.repeatSeqHdr = 1; a.outputAnnexBFormat = 0;
            a.chromaFormatIDC = 1; a.inputPixelBitDepthMinus8 = 0; a.pixelBitDepthMinus8 = 0; a.colorRange = 0; a.chromaSamplePosition = 0;
            a.colorPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709; a.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709; a.matrixCoefficients = NV_ENC_VUI_MATRIX_COEFFS_BT709;
            a.useBFramesAsRef = NV_ENC_BFRAME_REF_MODE_DISABLED;
            info += ", AV1";
        } else {
        auto& h = cfg.encodeCodecConfig.hevcConfig;
        h.useBFramesAsRef = (bframes && (caps(NV_ENC_CAPS_SUPPORT_BFRAME_REF_MODE) & 2)) ? NV_ENC_BFRAME_REF_MODE_MIDDLE : NV_ENC_BFRAME_REF_MODE_DISABLED;
        h.level = NV_ENC_LEVEL_HEVC_62; h.tier = NV_ENC_TIER_HEVC_HIGH;   // never let an auto-picked level cap the bitrate
        h.idrPeriod = cfg.gopLength; h.repeatSPSPPS = 1; h.chromaFormatIDC = 1; h.pixelBitDepthMinus8 = 0;
        auto& vui = h.hevcVUIParameters;
        vui.videoSignalTypePresentFlag = 1; vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED; vui.videoFullRangeFlag = 0;
        vui.colourDescriptionPresentFlag = 1; vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
        vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709; vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
        }
        NV_ENC_INITIALIZE_PARAMS ip{}; ip.version = NV_ENC_INITIALIZE_PARAMS_VER;
        ip.encodeGUID = codec; ip.presetGUID = pg; ip.tuningInfo = NV_ENC_TUNING_INFO_HIGH_QUALITY;
        ip.encodeWidth = W; ip.encodeHeight = H; ip.darWidth = W; ip.darHeight = H; ip.maxEncodeWidth = W; ip.maxEncodeHeight = H;
        { uint32_t rn = 60, rd = 1; bl_rate(outFps, rn, rd); ip.frameRateNum = rn; ip.frameRateDen = rd; } ip.enablePTD = 1; ip.encodeConfig = &cfg;
        { const int mw = caps(NV_ENC_CAPS_WIDTH_MAX), mh = caps(NV_ENC_CAPS_HEIGHT_MAX);   // (0: it didn't say)
          if ((mw && W > mw) || (mh && H > mh)) { wchar_t t[160]; swprintf(t, 160, L"This graphics card's video encoder takes pictures up to %dx%d; the clip is %dx%d.", mw, mh, W, H); err = t; return false; } }
        if (const NVENCSTATUS r = nv.nvEncInitializeEncoder(enc, &ip)) { err = r == NV_ENC_ERR_OUT_OF_MEMORY ? std::wstring(L"Out of GPU memory.") : fmt_err(L"NVENC init failed (%d).", (int)r); return false; }
        for (int i = 0; i < npool; i++) {
            CUdeviceptr d = 0;
            if (cu->cuMemAlloc(&d, (size_t)P * H * 3 / 2) != CUDA_SUCCESS) { err = L"Out of GPU memory."; return false; }
            outBufs[i] = d;
            NV_ENC_REGISTER_RESOURCE rr{}; rr.version = NV_ENC_REGISTER_RESOURCE_VER;
            rr.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR; rr.width = W; rr.height = H; rr.pitch = P;
            rr.resourceToRegister = (void*)(uintptr_t)d; rr.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12; rr.bufferUsage = NV_ENC_INPUT_IMAGE;
            if (const NVENCSTATUS r = nv.nvEncRegisterResource(enc, &rr)) { err = r == NV_ENC_ERR_OUT_OF_MEMORY ? std::wstring(L"Out of GPU memory.") : fmt_err(L"NVENC couldn't use GPU frames (%d).", (int)r); return false; }
            reg[i] = rr.registeredResource;
            NV_ENC_CREATE_BITSTREAM_BUFFER cbb{}; cbb.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
            if (const NVENCSTATUS r = nv.nvEncCreateBitstreamBuffer(enc, &cbb)) { err = r == NV_ENC_ERR_OUT_OF_MEMORY ? std::wstring(L"Out of GPU memory.") : fmt_err(L"NVENC bitstream buffer failed (%d).", (int)r); return false; }
            bs[i] = cbb.bitstreamBuffer;
        }
        uint8_t buf[2048]; uint32_t sz = 0;
        NV_ENC_SEQUENCE_PARAM_PAYLOAD sp{}; sp.version = NV_ENC_SEQUENCE_PARAM_PAYLOAD_VER; sp.inBufferSize = sizeof buf; sp.spsppsBuffer = buf; sp.outSPSPPSPayloadSize = &sz;
        if (nv.nvEncGetSequenceParams(enc, &sp) != NV_ENC_SUCCESS) { err = L"NVENC sequence params failed."; return false; }
        hvcc = av1 ? av1_build_av1c(buf, sz) : mkv_build_hvcc(buf, sz);     // the track's CodecPrivate
        return true;
    }

    // What the file's comment says about the blur: what matters first, in plain words; after REPORT_CUT every detail, a line each ("Name:
    // value"), for finding out what went on. Lines before it are also what the app shows when the blur is done
    std::string report(const BlendCfg& c, const BlurSettings& b, int bf, const std::string& autoRep, double took) {
        std::string top, more; char t[1024];
        auto say = [&](std::string& o, const char* f, auto... a) { snprintf(t, sizeof t, f, a...); o += t; o += '\n'; };
        const bool hasRaw = hasCur && curd.hasRaw, ip = is.interpFps > srcFps + 0.5; const char* const q[3] = {"Fast", "Middle", "Perfect"};
        const double clipS = (double)nOut / outFps, x = took > 0 ? clipS / took : 0.0; const std::string in = bl_fpsText(srcFps), out = bl_fpsText(outFps);
        // --- for the reader
        const std::string mode = c.autoBlur ? std::string("Smart Blur (") + q[std::max(0, std::min(2, c.smartQuality))] + ")" : c.fps ? "Blur (FPS game)" : "Blur";
        auto called = [&](size_t i) { return i < c.names.size() && !c.names[i].empty() ? c.names[i] : "config " + std::to_string(i + 1); };
        if (steps.size() > 1) { std::string l; for (size_t i = 0; i < steps.size(); i++) l += (i ? ", then " : "") + called(i) + " (" + bl_fpsText(steps[i].src) + " to " + bl_fpsText(steps[i].out) + " fps)"; say(top, "%s%s, %zu configs in a row: %s", mode.c_str(), c.autoConfig ? " with Auto config" : "", steps.size(), l.c_str()); }
        else say(top, "%s%s, blur amount %.2f", mode.c_str(), c.autoConfig ? " with Auto config" : "", b.amount);
        say(top, "%s fps%s to %s fps, %dx%d, %s", in.c_str(), ftimes.vfr ? " (variable)" : "", out.c_str(), W, H, info.c_str());
        say(top, "%.1f s of video made in %.1f s (%.2fx real time)", clipS, took, x);
        if (hasCur) {                                                  // recorded with cursor data, but Windows never showed Clipper a pointer
            bool anyVis = false, moved = false;
            for (size_t k = 0; k < curd.samples.size(); k++) { anyVis |= curd.samples[k].vis != 0; if (k && (curd.samples[k].rx != curd.samples[k - 1].rx || curd.samples[k].ry != curd.samples[k - 1].ry)) moved = true; }
            if (!anyVis && moved && curd.hasRaw && !curd.hasLive)
                say(top, "Note: no pointer data. Windows drew the pointer into the picture itself (a software pointer, e.g. WacOS's Mac cursor) and this clip was recorded by an older Clipper, so it blurs as separate copies. Clips recorded now get the pointer data");
        }
        if (host && !gpuHip && !hipNote.empty()) say(top, "Note: blended on the CPU (%s)", hipNote.c_str());
        if (av1NoteMissing) say(top, host ? "Note: AV1 output needs an NVIDIA GPU here - HEVC used" : "Note: AV1 not available on this GPU (RTX 40 or newer needed) - HEVC used");
        // --- every detail
        if (preFps > 0) snprintf(t, sizeof t, "pre-interpolated %.0f -> ", preFps); else t[0] = 0;
        { const std::string pre = t; say(more, "Frames: %s fps%s -> %s%s%.0f -> %s fps, %d-frame window, %lld made", in.c_str(), ftimes.vfr ? " (variable)" : "", pre.c_str(), ip ? "interpolated " : "", is.interpFps, out.c_str(), bf, (long long)nOut); }
        if (steps.size() > 1) for (size_t i = 0; i < steps.size(); i++) { const BlurStep& z = steps[i]; say(more, "Step %zu: %s, %s -> %s fps, blur amount %.2f%s%s", i + 1, called(i).c_str(), bl_fpsText(z.src).c_str(), bl_fpsText(z.out).c_str(), z.is.continuous || z.bf > 1 ? z.b.amount : 0.0, z.is.interpFps > z.src + 0.5 ? ", interpolated " : "", z.is.interpFps > z.src + 0.5 ? (bl_fpsText(z.is.interpFps) + " fps").c_str() : ""); }
        if (autoRep.empty()) say(more, "Settings: %s, config as written, weighting %s, deduplicate %s", mode.c_str(), b.weighting.c_str(), is.dedup ? "on" : "off"); else say(more, "Settings: %s, %s", mode.c_str(), autoRep.c_str());
        if (rTrim) say(more, "Trimmed: %.2f-%.2f s", (double)(aShift - tClip0) / 1000.0, (double)(aShift - tClip0) / 1000.0 + clipS);
        if (did.dup) say(more, "Duplicates removed: %lld", (long long)did.dup);
        say(more, "Pointer: %s", hasCur ? "exact cursor" : "not recorded, blurred as part of the picture");
        say(more, "HUD: %s", is.overlay ? (is.overlayDebug ? "HUD debug view" : is.hudSharp ? "sharp HUD" : "blended HUD") : "HUD protection off");
        if (is.continuous && ip) say(more, "Gap-free: yes");
        if (did.cam > 0 || did.camDrawn > 0) say(more, "Camera model: %lld frame pairs, %lld turns drawn exactly, %lld pairs eased between frames", (long long)did.cam, (long long)did.camDrawn, (long long)did.eased);
        if (did.mouseUsed) say(more, "Mouse: recorded%s, camera turn from the mouse on %lld frame pairs, the picture went against it on %lld", did.mouse > 0 ? "" : " (the picture alone was enough)", (long long)did.mouse, (long long)did.against);
        else say(more, "Mouse: %s", hasRaw ? "recorded, not needed" : "no data in this clip");
        if (did.drag > 0) say(more, "Dragged objects: %lld frame pairs locked to the mouse", (long long)did.drag);
        if (is.retime && ip) { const double av = did.off / std::max(1, did.n);
            if (did.retimed > 0 && av >= 0.03) say(more, "Frame timing: evened from the motion (steps were off by %.0f%% on average)", av * 100); else say(more, "Frame timing: checked (already even)"); }
        if (is.linear) say(more, "Light: %s", is.linearMode == 2 ? "full linear light" : "balanced light");
        // timing: clip length vs time taken, and where the CPU waited (so the slowest engine is visible)
        const double gpu = times.gpu + (cb ? cb->waitGpu : 0), rest = std::max(0.0, took - gpu - times.enc);
        if (c.turbo) say(more, turboParts ? "Turbo: on, %d at once (%.1f s together, %.1f s one alone, %.1f s waiting for what was made ahead)" : "Turbo: on, the clip is made in one piece", turboParts, turboTogether, turboAlone, turboPiled);
        { FILETIME a{}, b{}, k{}, u{}; GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u); const auto sec = [](const FILETIME& f) { return (((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime) * 1e-7; };
          say(more, "Start: %.1f s before the first frame (GPU check %.1f s, looking over the clip %.1f s); processor: %.1f s of work", tReady, tCheck, tScan, sec(k) + sec(u)); }
        say(more, "Speed: took %.1f s for %.1f s of video (%.2fx real time), %.1f frames a second", took, clipS, x, took > 0 ? (double)nOut / took : 0.0);
        if (host && gpuHip) say(more, "Path: %s blending (%s) %.1f s, encoder %.1f s, decoder+CPU %.1f s", gpuCl ? clRt().name.c_str() : "AMD GPU", gpuCl ? "OpenCL" : "HIP", gpu, times.enc, rest);
        else if (host) say(more, "Path: CPU engine on %d threads + decoder %.1f s, encoder %.1f s", hb ? hb->threads : 1, rest, times.enc);
        else {
            say(more, "Path: NVIDIA GPU blending %.1f s, encoder %.1f s, decoder+CPU %.1f s", gpu, times.enc, rest);
            char nm[100] = "?"; int mj = 0, mn = 0, drv = 0; size_t mem = 0; CUdevice dev = 0;
            if (cu->cuDeviceGet(&dev, 0) == CUDA_SUCCESS) { cu->cuDeviceGetName(nm, sizeof nm, dev);
                typedef CUresult (CUDAAPI* PTotal)(size_t*, CUdevice); HMODULE nd = GetModuleHandleW(L"nvcuda.dll"); PTotal total = nd ? (PTotal)(void*)GetProcAddress(nd, "cuDeviceTotalMem_v2") : nullptr; if (total) total(&mem, dev);
                cu->cuDeviceGetAttribute(&mj, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR, dev); cu->cuDeviceGetAttribute(&mn, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR, dev); }
            cu->cuDriverGetVersion(&drv);
            say(more, "GPU: %s, compute %d.%d, %.1f GB, driver with CUDA %d.%d, kernels %s", nm, mj, mn, (double)mem / (1 << 30), drv / 1000, drv % 1000 / 10, cb && cb->ptx ? "compiled by the driver" : "ready-made");
            std::string fb = cb ? cb->fallbacks() : "";              // what isn't used here, and why
            auto off = [&](bool on, const char* s) { if (on) fb += (fb.empty() ? "" : "; ") + std::string(s); };
            off(!g_gpuCheck.split, "searches one thread a block (the GPU check)"); off(!g_gpuCheck.sift, "the HUD in one go (the GPU check)"); off(!g_gpuCheck.plan, "without pair plans (the GPU check)"); off(!g_gpuCheck.hud, "without the HUD's own handling (the GPU check)");
            off(c.careful == 1, "one kernel at a time, searches one thread a block (the graphics driver had stopped)"); off(c.careful > 1, "the plainest kernels only (the graphics driver had stopped)"); off(winDec, vidCodec(*vt) == VC_AV1 ? "AV1 decoded on the CPU (not in a form this GPU reads)" : "Windows' decoder");
            say(more, "Fallbacks: %s", fb.empty() ? "none" : fb.c_str());
            if (!g_gpuCheck.done) say(more, "GPU check: not made (a careful retry)"); else if (g_gpuCheck.db < 0) say(more, "GPU check: couldn't be made");
            else say(more, g_gpuCheck.db < 38 ? "GPU check: differs from the CPU copy, %.1f dB" : "GPU check: matches the CPU copy, %.1f dB", g_gpuCheck.db);
            if (cb && cb->evEl) { cb->harvest(true);
                std::vector<std::pair<double, std::string>> tk; double all = 0; for (auto& v : cb->took) { tk.push_back({v.second, v.first}); all += v.second; } std::sort(tk.rbegin(), tk.rend());
                std::string ks; for (size_t k = 0; k < tk.size() && k < 14; k++) { snprintf(t, sizeof t, "%s%s %.1f", k ? ", " : "", tk[k].second.c_str() + 2, tk[k].first); ks += t; }
                say(more, "GPU time: %.1f s: %s", all, ks.c_str());   // the kernels that took longest
                if (did.planned) say(more, "Pair plans: %lld made, %lld used again", (long long)did.planned, (long long)did.reused);
                long long tot = 0; for (int k = 0; k < 5; k++) tot += cb->leanStat[k];
                if (tot) say(more, "Pixels: lean %.0f%%, full because of: dragged object %.0f%%, cursor %.0f%%, settings %.0f%%, moving edges %.0f%%",
                             100.0 * cb->leanStat[1] / tot, 100.0 * cb->leanStat[4] / tot, 100.0 * cb->leanStat[3] / tot, 100.0 * cb->leanStat[2] / tot, 100.0 * cb->leanStat[0] / tot);
                say(more, "Shared searches: %lld, streaks drawn from copies: %lld", (long long)cb->nShared, (long long)cb->nBox); }
        }
        if (!more.empty()) more.pop_back();
        return top + REPORT_CUT "\n" + more;
    }
    // ---- the steps of a run (the parts of a clip in Turbo take them too: turbo.h)
    std::vector<const MkvBlockRef*> vids; size_t feedFrom = 0, feedTo = 0;   // the video's packets; the ones fed: [feedFrom, feedTo)
    std::vector<uint8_t> ps; int lenSize = 4;                             // parameter sets (Annex B), and how long a NAL's length is
    const std::map<uint64_t, int>* late = nullptr;                        // audio tracks taken earlier (BlendCfg::levels)
    BlendRun* whole = nullptr;                                            // a part of a clip: the run it's a part of
    bool openClip(const std::wstring& inPath) {
        if (!rd.open(inPath.c_str())) { err = L"Couldn't read the clip."; return false; }
        if (late) rd.moveEarlier(*late);
        for (auto& t : rd.tracks) if (t.type == 1 && vidCodec(t) >= 0) { vt = &t; break; }
        if (!vt) {
            for (auto& t : rd.tracks) if (t.type == 1) { err = L"Video codec not supported (" + std::wstring(t.codec.begin(), t.codec.end()) + L"): " + kCodecsText + L"."; return false; }
            for (auto& t : rd.skippedTracks) if (t.type == 1) { err = L"Video codec not supported (" + std::wstring(t.codec.begin(), t.codec.end()) + L"): " + kCodecsText + L"."; return false; }
            err = L"No video in this file."; return false;
        }
        if (!vidSetup(*vt)) { err = L"Missing video codec setup in this file."; return false; }
        W = (int)vt->w; H = (int)vt->h; P = (W + 255) & ~255;
        if (W < 16 || H < 16 || (W & 1) || (H & 1)) { err = L"Bad video size."; return false; }
        vids.clear();
        for (auto& b : rd.blocks) { if (b.track == vt->num) vids.push_back(&b); else audio.push_back(&b); }
        if (vids.size() < 2) { err = L"Clip has no frames."; return false; }
        { std::vector<int64_t> tv; tv.reserve(vids.size()); for (auto* b : vids) tv.push_back(b->t); std::vector<uint8_t> own; const double hd = mkvRate(vt->defDur);
          if (hd > 0 && rd.readAtt("clipper-cursor.bin", own) && !own.empty()) ftimes.fps = hd; else ftimes.init(std::move(tv), hd); srcFps = ftimes.fps; }   // (Clipper's own recordings have their slots: the pointer's data counts in them)
        if (srcFps < 1) { err = L"Couldn't tell the clip's frame rate."; return false; }
        std::stable_sort(audio.begin(), audio.end(), [](const MkvBlockRef* a, const MkvBlockRef* b) { return a->t < b->t; });
        return true;
    }
    // CUDA + NVDEC + kernels
    bool loadGpu(const BlendCfg& c) {
        host = !cudaUsable();
        if (host) {
            if (!c.blur.gpu) hipNote = "gpu: false in the Blur config";
            else if (c.careful > 1) hipNote = "the graphics driver stopped the blur before";
            else {                                                     // AMD and Intel graphics: the same kernels through OpenCL (clrt.h)
                ClRt& R = clRt(); if (R.ok) { if (R.cacheDir.empty()) R.cacheDir = clCacheDir();
                    if (!R.building) R.building = [](int a, int n) { blendBeat(); if (g_blendNote) g_blendNote(a < n ? L"Preparing your graphics card for blurring (only the first time): " + std::to_wstring(a) + L" of " + std::to_wstring(n) : L"Your graphics card is ready."); }; }
                if (c.careful) g_gpuTrace->step = 1;
                cb.reset(new CudaBackend()); if (R.ok && cb->loadCl()) { gpuHip = gpuCl = true; hf = &R.fn; hipNote = whole ? std::string() : clCheck(c); if (!hipNote.empty()) { gpuHip = gpuCl = false; cb.reset(); } } else { hipNote = R.why.empty() ? cb->err : R.why; cb.reset(); }
#ifdef CLIPPER_AMD
                if (!gpuHip) { HipRt& Q = hipRt(); if (Q.ok && Q.use()) { cb.reset(new CudaBackend()); if (cb->load(&Q.fn, true)) { gpuHip = true; hf = &Q.fn; } else cb.reset(); } }   // (AMD Radeon through the driver's HIP runtime)
#endif
            }
            if (g_blendNote && !gpuHip && !whole) g_blendNote(L"Blurring on the processor (" + std::wstring(hipNote.begin(), hipNote.end()) + L").");
            if (!gpuHip) { hb.reset(new CpuBackend()); hb->threads = (int)std::max(1u, std::thread::hardware_concurrency()); }   // else: every CPU thread
        }
        else {
        if (cuda_load_functions(&cu, nullptr) < 0 || cuvid_load_functions(&cv, nullptr) < 0) { err = L"NVIDIA CUDA/NVDEC driver components not found."; return false; }
        CUdevice dev = 0;
        if (cu->cuInit(0) != CUDA_SUCCESS || cu->cuDeviceGet(&dev, 0) != CUDA_SUCCESS) { err = L"No CUDA device."; return false; }
        if (whole) { ctx = whole->ctx; if (cu->cuCtxPushCurrent(ctx) != CUDA_SUCCESS) { err = L"CUDA context failed."; return false; } }   // (the parts of one clip: one context, a queue each)
        else if (const CUresult r = cu->cuCtxCreate(&ctx, 0x04 /*CU_CTX_SCHED_BLOCKING_SYNC: no busy-waiting*/, dev)) { ctx = nullptr; err = (int)r == 2 ? std::wstring(L"Out of GPU memory.") : fmt_err(L"CUDA context failed (error %d).", (int)r); return false; }
        if (c.careful) { g_gpuTrace->step = 1; for (auto& r : g_kernelRace) r.pick = 0; g_kernelsPtx = c.careful > 1; }
        cb.reset(new CudaBackend());
        if (g_blendNote && !whole) g_blendNote(L"Preparing the GPU blur (on some GPUs the driver builds it the first time - up to a minute, once)...");
        if (!cb->load(cu)) { err = std::wstring(cb->err.begin(), cb->err.end()); return false; }
        blendBeat();                                                   // (from here on it's never long without one: blurproc.h)
        { ScopedTime tc{tCheck}; std::lock_guard<std::mutex> once(g_gpuCheck.m); if (!g_gpuCheck.done && !c.careful) { g_gpuCheck.done = true; [&] { GpuCheck& g = g_gpuCheck; CudaBackend t; if (!t.load(cu)) { g.db = -1; return; }   // (its own: buffers are sized by the first picture)
            for (auto& q : t.fRace) q[0] = q[1] = nullptr;             // (nor may a tiny picture decide which build of a kernel is faster)
            GpuStage at("GPU check"); g.db = g.was = gpuCheck(cu, t, true);
            const CUfunction wide = t.fBoxW; for (int k = 1; k < 32 && g.db < 38; k++) { t.sift = !(k & 1); t.split = !(k & 16); t.fBoxW = k & 8 ? nullptr : wide; const double d = gpuCheck(cu, t, !(k & 2), !(k & 4)); if (d > g.db + 3) { g.sift = !(k & 1); g.split = !(k & 16); g.plan = !(k & 2); g.hud = !(k & 4); g.wide = !(k & 8); g.db = d; } } }(); }
          if (c.autoBlur && c.smartQuality == 0 && !g_gpuCheck.liteDone && !c.careful) { g_gpuCheck.liteDone = true; CudaBackend t; if (t.load(cu)) { for (auto& q : t.fRace) q[0] = q[1] = nullptr; const double d = gpuCheck(cu, t, true, g_gpuCheck.hud, true); if (d >= 0 && d < 38) g_gpuCheck.lite = false; } }   // (Fast's own way of drawing, the first time it's asked for)
          if (!g_gpuCheck.split || c.careful) cb->split = false; if (!g_gpuCheck.sift || c.careful) cb->sift = false; if (!g_gpuCheck.wide || c.careful) cb->fBoxW = nullptr; }   // (off then: the shared searches, the short way - everything through the full kernel - and, only if that isn't it, the HUD's part)
        }
        winDec = (c.safeDecode || !nvReads(*vt)) && !host;
        return true;
    }
    // the pointer, the mouse and the engine
    bool initEngine(const BlendCfg& c) {
        std::vector<ic_cursor> drawn; std::vector<uint64_t> spr; std::map<uint64_t, std::vector<std::array<int, 2>>> goneRows;
        // exact cursor data recorded with the clip: keep the cursor out of the interpolation and redraw it on its real path
        { std::vector<uint8_t> blob;
          if (!is.manualBlend && rd.readAtt("clipper-cursor.bin", blob) && curd.parse(blob) && curd.encW == W && curd.encH == H) {
              hasCur = true;
              int64_t maxF = 0; for (auto& sm : curd.samples) maxF = std::max(maxF, sm.frame);
              sampleAt.assign((size_t)std::min<int64_t>(maxF + 1, 10000000), -1);
              for (size_t q = 0; q < curd.samples.size(); q++) if (curd.samples[q].frame >= 0 && curd.samples[q].frame < (int64_t)sampleAt.size()) sampleAt[(size_t)curd.samples[q].frame] = (int)q;
              for (auto& sh : curd.shapes) {
                  int sw = 0, shh = 0; std::vector<uint8_t> spx = curd.sprite(sh, sw, shh);
                  CUdeviceptr d = 0;
                  if (host && gpuHip) { uint64_t hd = 0;
                      if (be()->alloc(hd, spx.size()) && (hf->cuMemcpyHtoDAsync((CUdeviceptr)hd, spx.data(), spx.size(), cb->mq) != CUDA_SUCCESS || hf->cuStreamSynchronize(cb->mq) != CUDA_SUCCESS)) { be()->release(hd); hd = 0; }
                      d = (CUdeviceptr)hd; }
                  else if (host) { uint64_t hd = 0; if (hb->alloc(hd, spx.size())) memcpy((void*)(uintptr_t)hd, spx.data(), spx.size()); d = (CUdeviceptr)hd; }
                  else if (cu->cuMemAlloc(&d, spx.size()) != CUDA_SUCCESS || cu->cuMemcpyHtoD(d, spx.data(), spx.size()) != CUDA_SUCCESS) { if (d) cu->cuMemFree(d); err = L"Out of GPU memory."; return false; }   // (without it the pointer would smear)
                  spriteBufs.push_back(d); spriteW.push_back(sw); spriteH.push_back(shh);
                  auto& rows = goneRows[(uint64_t)d]; for (int y = 0; y < shh; y++) { int a = 0, b = 0; for (int x = 0; x < sw; x++) if (spx[5 * ((size_t)y * sw + x) + 3] || spx[5 * ((size_t)y * sw + x) + 4]) { if (b <= a) a = x; b = x + 1; } rows.push_back({a, b}); }
              }
              const std::vector<uint8_t> stuck = ptrStuck(curd, srcFps);
              // per source frame: exactly where the recorder painted the cursor (same rounding as the recorder)
              drawn.assign(sampleAt.size(), ic_cursor{0, 0, 0, 0, 0}); spr.assign(sampleAt.size(), 0);
              for (size_t f = 0; f < sampleAt.size(); f++) {
                  if (sampleAt[f] < 0) { if (f) { drawn[f] = drawn[f - 1]; spr[f] = spr[f - 1]; } continue; }   // gap: cursor didn't change
                  const auto& sm = curd.samples[(size_t)sampleAt[f]];
                  int si = -1; for (size_t q = 0; q < curd.shapes.size(); q++) if (curd.shapes[q].id == sm.shape) { si = (int)q; break; }
                  if (!sm.vis || si < 0 || !spriteBufs[(size_t)si]) continue;
                  const bool gone = stuck[(size_t)sampleAt[f]] != 0;      // (painted there though the game had hidden it: taken off, not drawn again)
                  // a pointer "found" far from where Windows says the mouse is (a game that hid it - Minecraft - leaves Windows
                  // reporting it shown; the search for its picture then matched flowers and leaves): not the pointer, nothing drawn
                  if (!gone && sm.vis != PTR_PAINTED && sm.lx != INT32_MIN) {
                      const int d = std::abs(sm.x - sm.lx) + std::abs(sm.y - sm.ly);
                      // (the mouse held still by the game - at the screen's centre - while a "pointer" wanders: the same)
                      bool still = false; if (f && sampleAt[f - 1] >= 0) { const auto& pm = curd.samples[(size_t)sampleAt[f - 1]]; still = pm.lx == sm.lx && pm.ly == sm.ly; }
                      if (d > 160 || (still && d > 24)) continue;
                  }
                  ic_cursor& c = drawn[f]; c.vis = gone ? 2 : 1;
                  c.x = (float)std::floor(curd.dstX + sm.x * (double)curd.dstW / curd.srcW + 0.5);
                  c.y = (float)std::floor(curd.dstY + sm.y * (double)curd.dstH / curd.srcH + 0.5);
                  c.sw = spriteW[(size_t)si]; c.sh = spriteH[(size_t)si]; spr[f] = spriteBufs[(size_t)si];
              }
          } }
        eng.reset(new InterpPipeline());
        if (F0 > 0 && hasCur) {                                        // trimmed: frame numbers start at the first fed frame
            size_t k = (size_t)std::min<int64_t>(F0, (int64_t)drawn.size());
            drawn.erase(drawn.begin(), drawn.begin() + k); spr.erase(spr.begin(), spr.begin() + k);
        }
        if (!eng->init(be(), W, H, P, is, preFps, hasCur ? &drawn : nullptr, hasCur ? &spr : nullptr)) { err = host ? L"Out of memory." : L"Out of GPU memory."; return false; }
        if (!host && (!g_gpuCheck.plan || c.careful > 1)) eng->post->planOk = false;
        if (!host && (!g_gpuCheck.lite || c.careful > 1)) eng->post->liteOk = false;
        if (std::any_of(drawn.begin(), drawn.end(), [](const ic_cursor& c) { return c.vis == 2; })) eng->setGone(goneRows);
        if (hasCur && curd.hasRaw) {                                       // raw mouse counts per source frame (gaps: unchanged)
            std::vector<int64_t> mx(sampleAt.size(), 0), my(sampleAt.size(), 0);
            for (size_t f = 0; f < sampleAt.size(); f++) {
                if (sampleAt[f] < 0) { if (f) { mx[f] = mx[f - 1]; my[f] = my[f - 1]; } continue; }
                mx[f] = curd.samples[(size_t)sampleAt[f]].rx; my[f] = curd.samples[(size_t)sampleAt[f]].ry;
            }
            if (F0 > 0) { size_t k = (size_t)std::min<int64_t>(F0, (int64_t)mx.size()); mx.erase(mx.begin(), mx.begin() + k); my.erase(my.begin(), my.begin() + k); }
            eng->setMouse(mx, my);
        }
        if (hasCur && !curd.path.empty()) {                                // the pointer at every mouse report: its path between frames
            std::vector<double> pp; std::vector<float> px, py; pp.reserve(curd.path.size()); px.reserve(curd.path.size()); py.reserve(curd.path.size());
            const double sx = (double)curd.dstW / curd.srcW, sy = (double)curd.dstH / curd.srcH;
            for (auto& q : curd.path) {
                const double f = q.pos / 1e6 - (double)F0; if (f < -2) continue;
                pp.push_back(f); px.push_back((float)(curd.dstX + q.x * sx)); py.push_back((float)(curd.dstY + q.y * sy));
            }
            eng->setCursorFine(pp, px, py);
        }
        if (hasCur && curd.hasLive) {                                      // the live pointer per source frame (drag candidates)
            std::vector<ic_cursor> lv(sampleAt.size(), ic_cursor{0, 0, 0, 0, 0});
            for (size_t f = 0; f < sampleAt.size(); f++) {
                if (sampleAt[f] < 0) { if (f) lv[f] = lv[f - 1]; continue; }
                const auto& sm = curd.samples[(size_t)sampleAt[f]]; if (sm.lx == INT32_MIN) continue;
                lv[f].vis = 1; lv[f].x = (float)std::floor(curd.dstX + sm.lx * (double)curd.dstW / curd.srcW + 0.5); lv[f].y = (float)std::floor(curd.dstY + sm.ly * (double)curd.dstH / curd.srcH + 0.5);
            }
            if (F0 > 0) lv.erase(lv.begin(), lv.begin() + (size_t)std::min<int64_t>(F0, (int64_t)lv.size()));
            eng->setLive(lv);
        }
        eng->in()->sideDiff = cb && (!host || gpuHip) && cb->side != nullptr;
        eng->post->outBuf = [this](int64_t k) { return outFor(k); };
        eng->post->emit = [this](uint64_t buf, int64_t k) { return encode(buf, k); };
        return true;
    }
    // the packets through NVDEC, every picture straight into the engine
    bool decodeNv(const std::function<void(double, double)>& progress, std::chrono::steady_clock::time_point began) {
        CUVIDPARSERPARAMS pp{}; pp.CodecType = cuvidCodec(*vt); pp.ulMaxNumDecodeSurfaces = 1; pp.ulMaxDisplayDelay = 4;   // NVDEC works up to 4 frames ahead
        pp.pUserData = this; pp.pfnSequenceCallback = onSeq; pp.pfnDecodePicture = onDecode; pp.pfnDisplayPicture = onDisplay;
        if (cv->cuvidCreateVideoParser(&parser, &pp) != CUDA_SUCCESS) { err = L"NVDEC parser failed."; return false; }

        std::vector<uint8_t> pk, ab;
        for (size_t i = feedFrom; i < feedTo && !rangeDone; i++) {
            if (g_blendStopEarly) { rangeDone = stoppedEarly = true; break; }   // "Keep progress": the clip ends here (what's decoded is finished)
            if (cancel && *cancel) { err = L"cancelled"; return false; }
            if (!rd.read(*vids[i], pk)) { err = L"Read error."; return false; }
            lenToAnnexB(pk, lenSize, i == feedFrom ? &ps : nullptr, ab);
            CUVIDSOURCEDATAPACKET sp{}; sp.flags = CUVID_PKT_TIMESTAMP; sp.payload = ab.data(); sp.payload_size = (unsigned long)ab.size();
            sp.timestamp = (CUvideotimestamp)vids[i]->t * 10000;
            GpuStage at("NVDEC"); if (cv->cuvidParseVideoData(parser, &sp) != CUDA_SUCCESS || failed || !err.empty()) { if (err.empty()) err = L"Decode error."; return false; }
            report(progress, std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
        }
        CUVIDSOURCEDATAPACKET eos{}; eos.flags = CUVID_PKT_ENDOFSTREAM;
        cv->cuvidParseVideoData(parser, &eos);
        if (failed || !err.empty()) { if (err.empty()) err = L"Decode error."; return false; }
        return true;
    }
    // the packets through Windows' decoder (or FFmpeg's): memory frames, for the CPU engine or up to the graphics card
    bool decodeWin(const std::function<void(double, double)>& progress, std::chrono::steady_clock::time_point began) {
        if (!mdec.init(vidCodec(*vt), W, H, srcFps)) { err = mdec.err; return false; }
        auto onFrame = [&](const uint8_t* y, const uint8_t* uv, int pitch, int64_t tms) -> bool {
            blendBeat(); if (failed || rangeDone) return false;
            if (g_blendStopEarly) { rangeDone = stoppedEarly = true; return false; }   // "Keep progress": the clip ends here
            if (tms < accA || tms > accB) return true;                // outside the (trimmed) range
            uint64_t fb = eng->acquireFrame();
            if (!fb) { if (err.empty()) err = std::wstring(eng->err.begin(), eng->err.end()); if (err.empty()) err = L"Out of memory."; failed = true; return false; }
            if ((gpuHip || winDec) && hipUp.size() < (size_t)P * H * 3 / 2) hipUp.assign((size_t)P * H * 3 / 2, 0);
            uint8_t* d = gpuHip || winDec ? hipUp.data() : (uint8_t*)(uintptr_t)fb;   // AMD GPU: laid out in memory, then one upload
            for (int r = 0; r < H; r++) memcpy(d + (size_t)r * P, y + (size_t)r * pitch, (size_t)W);
            for (int r = 0; r < H / 2; r++) memcpy(d + (size_t)P * H + (size_t)r * P, uv + (size_t)r * pitch, (size_t)W);
            if (winDec && (!gpuSaid(cu->cuMemcpyHtoDAsync((CUdeviceptr)fb, d, (size_t)P * H * 3 / 2, cb->side), "upload") || !gpuSaid(cu->cuStreamSynchronize(cb->side), "wait"))) { err = L"GPU error (upload)."; failed = true; return false; }
            if (gpuHip) {                                            // on the side queue (blending keeps running), complete before use
                CUstream st = cb->side;
                if (!gpuSaid(hf->cuMemcpyHtoDAsync((CUdeviceptr)fb, d, (size_t)P * H * 3 / 2, st), "upload") || !gpuSaid(hf->cuStreamSynchronize(st), "wait")) { err = L"GPU error (upload)."; failed = true; return false; }
            }
            if (firstT == INT64_MIN) { firstT = tms; rangeStart(tms); }
            const int64_t idx = slotOf(tms, firstT, lastIdx, eng.get());
            lastIdx = idx;
            if (prev) {
                int64_t ka = (int64_t)std::ceil((idx - 0.5) * outFps / srcFps - 1e-9), kb = (int64_t)std::ceil((idx + 0.5) * outFps / srcFps - 1e-9);
                ka = std::max(ka, k0); kb = std::min(kb, kEnd);
                if (ka < kb) { SmallFrame sf; nv12Small(d, d + (size_t)P * H, P, W, H, prevS, sf); for (int64_t k = ka; k < kb; k++) prevOrig[k - k0] = sf; }
            }
            if (!eng->pushFrame(fb, idx)) { if (err.empty()) err = std::wstring(eng->err.begin(), eng->err.end()); failed = true; return false; }
            return true;
        };
        const bool ok = mfDecodeRun(rd, mdec, vids, feedFrom, feedTo, ps, lenSize, onFrame, cancel, err, [&](size_t) { report(progress, std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count()); });
        if (!ok || failed || !err.empty()) { if (err.empty()) err = L"Decode error."; return false; }
        return true;
    }
    bool flushEnc() {                                                     // what the encoder still holds
        if (!submitPending()) return false;
        if (!drainTo(nReady)) return false;
        if (nSent > nReady) {                                                  // flush B-frame reordering
            NV_ENC_PIC_PARAMS ep{}; ep.version = NV_ENC_PIC_PARAMS_VER; ep.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
            GpuStage at("NVENC end"); if (nv.nvEncEncodePicture(enc, &ep) != NV_ENC_SUCCESS) { err = L"NVENC flush failed."; return false; }
            nReady = nSent;
        }
        return drainEnc();
    }
    // progress(fraction done, speed): speed = seconds of output video made per second of work (live "0.6x real time")
    bool run(const std::wstring& inPath, const std::wstring& outPath, const BlendCfg& c0, std::function<void(double, double)> progress) {
        ScopedTime total{times.total};
        BlendCfg c = c0; if (c.chain.size() > 2) c.chain.resize(2); steps.assign(1, BlurStep()); steps[0].b = c.blur; for (auto& b : c.chain) { BlurStep q; q.b = b; steps.push_back(q); } for (auto& q : steps) q.out = q.b.outFps;
        c.blur = steps.back().b;                                           // (the file is made the way the last config says)
        outFps = c.blur.outFps;
        late = &c.levels.late; if (!openClip(inPath)) return false;
        // trim / preview range: which frames to decode and feed, which outputs to keep
        prev = c.preview; tClip0 = INT64_MAX; for (auto* v : vids) tClip0 = std::min(tClip0, v->t);
        feedFrom = 0; feedTo = vids.size();
        if (c.tIn > 0 || c.tOut > 0 || prev) {
            rTrim = true;
            rA = tClip0 + std::llround(std::max(0.0, c.tIn) * 1000.0); rB = c.tOut > 0 ? tClip0 + std::llround(c.tOut * 1000.0) : INT64_MAX;
            if (rB != INT64_MAX && rB - rA < std::llround(1000.0 / outFps)) { err = L"The trimmed part is shorter than one output frame."; return false; }
            const int64_t pad = std::max<int64_t>(200, std::llround(4000.0 / srcFps)) + std::llround(1000.0 / outFps) + (steps.size() > 1 ? [&] { double x = 0; for (auto& q : steps) x += 1000.0 / q.out; return std::llround(x); }() : 0);   // blur window + motion pairs
            accA = rA - pad; accB = rB == INT64_MAX ? INT64_MAX : rB + pad;
            int64_t firstAcc = INT64_MAX; for (auto* v : vids) if (v->t >= accA) firstAcc = std::min(firstAcc, v->t);
            if (firstAcc == INT64_MAX) { err = L"The trim start is past the end of the clip."; return false; }
            F0 = std::llround((double)(firstAcc - tClip0) * srcFps / 1000.0);   // its frame number in the whole clip (cursor / mouse data)
            for (size_t i = 0; i < vids.size(); i++) { if (vids[i]->t > firstAcc) break; if (vids[i]->key && vids[i]->t <= firstAcc) feedFrom = i; }   // decoding starts at a keyframe
            if (accB != INT64_MAX) { feedTo = feedFrom; while (feedTo < vids.size() && !(vids[feedTo]->t > accB + 1000)) feedTo++; }   // +1 s: reordered frames
        }
        if (prev) {
            prev->blurred.clear(); prev->orig.clear(); prev->outFps = outFps;
            prevS = std::max(1, (W + prev->maxW - 1) / prev->maxW);
            // Both synchronized NV12 tracks share 128 MiB. Preserve timing
            // and change only the preview scale for long or high-rate ranges.
            const double frames=std::ceil((c.tOut-c.tIn)*outFps)+3;
            if(c.tOut<=c.tIn || frames>65536){err=L"Choose a shorter preview range.";return false;}
            while(frames*(W/prevS)*(H/prevS)*3.0>(128u<<20)) ++prevS;
            if(W/prevS<2||H/prevS<2){err=L"Preview exceeds memory budget.";return false;}
        }

        // parameter sets from hvcC / avcC (Annex B), prepended to the first packet
        blendParamSets(*vt, ps, lenSize);
        if (!loadGpu(c)) return false;
        // auto config: blur amount, interpolation, dedup from the clip (AutoAnalysis); the rest of the config as it is
        BlurSettings b = steps[0].b; std::string autoRep;
        b.camModel = c.camMode; b.dragLock = c.dragLock; b.retime = !c.evenTiming; b.hudSharp = c.hudSharp; b.linearLight = c.linLight ? (b.linearLight ? b.linearLight : 1) : 0;
        if (c.autoConfig) { ScopedTime ts{tScan}; if (!analyze(vids, feedFrom, feedTo, ps, lenSize, b, autoRep, progress)) return false; }

        int bf = blurSetup(b, c, srcFps, steps[0].out, gpuHip && !gpuCl, is, preFps, err); if (!bf) return false;
        steps[0].b = b; steps[0].is = is; steps[0].src = srcFps; steps[0].bf = bf; steps[0].auto_ = autoRep; if (steps.size() > 1) { if (!chainSetup(steps, c, gpuHip, is, preFps, err)) return false; bf = 2 * is.chain->r + 1; }
        if (!host && (!g_gpuCheck.hud || c.careful > 1)) is.overlay = false;

        if (prev) {                                                    // preview: two GPU frames to render into, copied out right away
            npool = 2;
            for (int i = 0; i < npool; i++) {
                if (host) { if (!be()->alloc(outBufs[i], (size_t)P * H * 3 / 2)) { err = L"Out of memory."; return false; } continue; }
                CUdeviceptr d = 0; if (cu->cuMemAlloc(&d, (size_t)P * H * 3 / 2) != CUDA_SUCCESS) { err = L"Out of GPU memory."; return false; } outBufs[i] = d; }
        } else if (!(host ? initEncoderMf(c) : initEncoder(c))) return false;
        // Turbo: the clip in several stretches at once, each a run of its own; this one only reads the sound and writes the file
        std::shared_ptr<TurboRun> turbo; if (c.turbo && !c.careful) turbo = turboPlan(*this, c, inPath, progress, total.s);
        if (!turbo && !initEngine(c)) return false;

        // output tracks: new HEVC / AV1 + the original audio tracks, untouched (a preview writes nothing). The CPU path writes this
        // when the encoder's first keyframe is out (the HEVC setup comes from it); NVENC gives it up front.
        beginOut = [this, &c, outPath]() -> bool {
        EB tracks;
        { EB te, vi, co; te.u(0xD7, 1); te.u(0x73C5, 0x51A5E1ull); te.u(0x83, 1); te.s(0x86, av1 ? "V_AV1" : "V_MPEGH/ISO/HEVC"); te.bin(0x63A2, hvcc);
          te.u(0x9C, 0); te.u(0x88, 1); te.s(0x22B59C, "und"); te.u(0x23E383, (uint64_t)std::llround(1e9 / outFps));
          vi.u(0xB0, W); vi.u(0xBA, H); co.u(0x55B1, 1); co.u(0x55B9, 1); co.u(0x55BA, 1); co.u(0x55BB, 1); vi.el(0x55B0, co); te.el(0xE0, vi); tracks.el(0xAE, te); }
        uint32_t nextTn = 2; uint64_t maxTn = 0; for (auto& t : rd.tracks) maxTn = std::max(maxTn, t.num);
        trackMap.assign((size_t)maxTn + 1, 0);
        bool firstAudio = true;
        for (auto& t : rd.tracks) {
            if (t.type != 2) continue;
            if (std::find(c.mute.begin(), c.mute.end(), t.num) != c.mute.end()) continue;   // muted: not in the output
            trackMap[t.num] = nextTn;
            const bool fold=std::find(c.mono.begin(),c.mono.end(),t.num)!=c.mono.end();
            if (fold || c.levels.count(t.num)) {
                auto mb=std::make_unique<MonoBlock>();
                if(!mb->init(t,fold,trackLevel(c.levels,t.num))) return false;
                monos[t.num]=std::move(mb);
            }
            EB te, au; te.u(0xD7, nextTn); te.u(0x73C5, 0xA0D10ull + nextTn); te.u(0x83, 2); te.s(0x86, t.codec);
            if (!t.priv.empty()) te.bin(0x63A2, t.priv);
            te.u(0x9C, 0); te.u(0x88, firstAudio ? 1 : 0); te.s(0x22B59C, "und"); if (!t.name.empty()) te.s(0x536E, t.name);
            au.f(0xB5, t.rate); au.u(0x9F, t.ch ? t.ch : 2); if (t.bits) au.u(0x6264, t.bits); te.el(0xE1, au); tracks.el(0xAE, te);
            firstAudio = false; nextTn++;
        }
        { std::vector<const MkvBlockRef*> keep; for (auto* a : audio) if (a->track < trackMap.size() && trackMap[a->track]) keep.push_back(a); audio.swap(keep); }
        of = _wfopen(outPath.c_str(), L"wb");
        if (!of) { err = L"Couldn't create the output file."; return false; }
        setvbuf(of, nullptr, _IOFBF, 1 << 20);
        if (!mw.begin(of, tracks)) { err = L"Couldn't write the output file."; return false; }
        return true;
        };
        if (!prev && !host) { if (!beginOut()) return false; begun = true; }

        tReady = std::chrono::duration<double>(std::chrono::steady_clock::now() - total.s).count();
        if (turbo) { closeEnc(); if (host) { me.reset(); for (auto& o : outBufs) if (o) { be()->release(o); o = 0; } } if (!turboWork(*turbo)) return false; }   // (every part has an encoder of its own)
        else if (!(host || winDec ? decodeWin(progress, total.s) : decodeNv(progress, total.s))) return false;
        if (!turbo && !eng->finish()) { if (err.empty()) err = std::wstring(eng->err.begin(), eng->err.end()); return false; }
        if (!turbo) report(progress, std::chrono::duration<double>(std::chrono::steady_clock::now() - total.s).count(), true);
        if (prev) {                                                    // preview: pair each blurred frame with the original at its moment
            size_t n = prev->blurred.size(); prev->orig.assign(n, SmallFrame());
            for (size_t k = 0; k < n; k++) { auto it = prevOrig.find((int64_t)k); if (it != prevOrig.end()) prev->orig[k] = std::move(it->second); else if (k) prev->orig[k] = prev->orig[k - 1]; }
            for (size_t k = n; k-- > 1;) if (prev->orig[k - 1].w == 0) prev->orig[k - 1] = prev->orig[k];   // a gap at the start: the first one there is
            for (size_t k = 0; k < n; k++) if (prev->blurred[k].w == 0 && k) prev->blurred[k] = prev->blurred[k - 1];
            prev->t0 = (double)(aShift - tClip0) / 1000.0;
            char ib[160]; snprintf(ib, sizeof ib, "%s fps -> %s%.0f -> %s fps, %d-frame window", bl_fpsText(srcFps).c_str(), is.interpFps > srcFps + 0.5 ? "interpolated " : "", is.interpFps, bl_fpsText(outFps).c_str(), (int)is.weights.size());
            prev->info = ib; if (!autoRep.empty()) prev->info += ", " + autoRep;
            if (eng->camDrawn() > 0) prev->info += ", " + std::to_string((long long)eng->camDrawn()) + " turns drawn exactly";
            return n > 0 || (err = L"Nothing to preview in that range.", false);
        }
        if (host) {                                                    // the frames still in Windows' encoder
            if (!turbo && (!me->finish(hpk) || !writeHostPkts())) { if (err.empty()) err = me->err; return false; }
            if (!begun) { err = L"Nothing was encoded."; return false; }
        }
        if (!turbo && !flushEnc()) return false;
        if (!writeAudioUpTo(stoppedEarly ? std::llround((double)nOut * 1000.0 / outFps) : INT64_MAX) || !mw.finish((double)nOut * 1000.0 / outFps)) { err = L"Couldn't finish the output file."; return false; }
        bool ok = !fflush(of) && !ferror(of) && !_commit(_fileno(of)); ok = fclose(of) == 0 && ok; of = nullptr;
        if (!ok) err = L"Couldn't finish the output file.";
        if (!turbo) tally(*this);
        info = report(c, b, bf, autoRep, std::chrono::duration<double>(std::chrono::steady_clock::now() - total.s).count());
        return ok && nOut > 0;
    }
};
#include "turbo.h"

// Check a finished output before an original is ever deleted: readable, has video, every audio track present, full length.
static bool verifyBlendOutput(const std::wstring& out, const std::wstring& orig) {
    MkvReader o, i;
    if (!o.open(out.c_str()) || !i.open(orig.c_str())) return false;
    if (!i.skippedTracks.empty()) return false;                        // the original has a track the blend couldn't copy: keep it
    auto stats = [](MkvReader& r, int& audioTracks, int64_t& vEnd, size_t& vCount) {
        audioTracks = 0; vEnd = 0; vCount = 0; uint64_t vnum = 0;
        for (auto& t : r.tracks) { if (t.type == 2) audioTracks++; else if (t.type == 1 && !vnum) vnum = t.num; }
        for (auto& b : r.blocks) if (b.track == vnum) { vCount++; vEnd = std::max(vEnd, b.t); }
    };
    int oa, ia; int64_t oe, ie; size_t oc, ic;
    stats(o, oa, oe, oc); stats(i, ia, ie, ic);
    return oc > 0 && oa == ia && oe >= ie * 0.9 - 100;
}

// ------------------------------------------------------------------ clip scanner (Trim & preview window): one decode pass over a
// clip, keeping a small picture every 1/rate s (for scrubbing) - NVDEC on its own CUDA context, nothing else
struct ClipScanner {
    NvSeq seq;
    bool is444 = false;
    std::wstring err; std::atomic<bool>* cancel = nullptr;
    double fps = 0, dur = 0;                                         // after open
    MkvReader rd; const MkvTrackInfo* vt = nullptr; int W = 0, H = 0;
    std::vector<const MkvBlockRef*> vids; int64_t t0 = 0, t1 = 0;
    CudaFunctions* cu = nullptr; CuvidFunctions* cv = nullptr; CUcontext ctx = nullptr; CUvideoparser parser = nullptr; CUvideodecoder dec = nullptr; int surfH = 0;
    double rate = 10; int s = 1; double nextT = 0; bool failed = false; std::vector<uint8_t> host;
    std::function<void(double, SmallFrame&&)> got;
    int tw = 0, th = 0;                                              // > 0: the decoder scales its output to this (hardware, nearly free)
    // focused scan (scanFocused): picture slots at rate R, filled once each
    bool focused = false; double R = 30; std::vector<char> filled; std::vector<std::pair<int, SmallFrame>> pend;
    ~ClipScanner() {
        if (spr && cv) cv->cuvidDestroyVideoParser(spr);
        if (parser && cv) cv->cuvidDestroyVideoParser(parser);
        if (dec && cv) cv->cuvidDestroyDecoder(dec);
        if (ctx && cu) cu->cuCtxDestroy(ctx);
        if (cv) cuvid_free_functions(&cv);
        if (cu) cuda_free_functions(&cu);
    }
    bool open(const std::wstring& path) {
        if (!rd.open(path.c_str())) { err = L"Couldn't read the clip."; return false; }
        for (auto& t : rd.tracks) if (t.type == 1 && vidCodec(t) >= 0) { vt = &t; break; }
        if (!vt) { err = L"No H.264 / HEVC / AV1 video in this file."; return false; }
        W = (int)vt->w; H = (int)vt->h;
        if (!vidSetup(*vt) || W < 16 || H < 16) { err = L"Missing video setup in this file."; return false; }
        for (auto& b : rd.blocks) if (b.track == vt->num) vids.push_back(&b);
        if (vids.size() < 2) { err = L"Clip has no frames."; return false; }
        t0 = INT64_MAX; t1 = INT64_MIN; for (auto* v : vids) { t0 = std::min(t0, v->t); t1 = std::max(t1, v->t); }
        fps = vt->defDur ? mkvRate(vt->defDur) : (t1 > t0 ? (vids.size() - 1) * 1000.0 / (t1 - t0) : 0);
        if (fps < 1) { err = L"Couldn't tell the clip's frame rate."; return false; }
        dur = (t1 - t0) / 1000.0 + 1.0 / fps;
        return true;
    }
    static int CUDAAPI onSeq(void* u, CUVIDEOFORMAT* f) {
        ClipScanner* s = (ClipScanner*)u; const int nSurf = NvSeq::count(f, 4);
        if (s->dec) { if (const int n = s->seq.fits(f, nSurf)) return n; s->cv->cuvidDestroyDecoder(s->dec); s->dec = nullptr; }
        s->is444 = f->chroma_format == cudaVideoChromaFormat_444;
        if (f->bit_depth_luma_minus8 || (f->chroma_format != cudaVideoChromaFormat_420 && !s->is444)) { s->err = L"Only 8-bit 4:2:0 and 4:4:4 video can be previewed."; return 0; }
        CUVIDDECODECREATEINFO ci{}; int dw = f->display_area.right - f->display_area.left, dh = f->display_area.bottom - f->display_area.top;
        ci.CodecType = f->codec; ci.ChromaFormat = f->chroma_format; ci.OutputFormat = s->is444 ? cudaVideoSurfaceFormat_YUV444 : cudaVideoSurfaceFormat_NV12; ci.DeinterlaceMode = cudaVideoDeinterlaceMode_Weave;
        ci.ulNumOutputSurfaces = 2; ci.ulCreationFlags = cudaVideoCreate_PreferCUVID; ci.ulNumDecodeSurfaces = nSurf;
        ci.ulWidth = f->coded_width; ci.ulHeight = f->coded_height; ci.ulMaxWidth = f->coded_width; ci.ulMaxHeight = f->coded_height;
        ci.display_area.left = (short)f->display_area.left; ci.display_area.top = (short)f->display_area.top; ci.display_area.right = (short)f->display_area.right; ci.display_area.bottom = (short)f->display_area.bottom;
        ci.ulTargetWidth = s->tw > 0 ? s->tw : dw; ci.ulTargetHeight = s->th > 0 ? s->th : dh;
        if (s->cv->cuvidCreateDecoder(&s->dec, &ci) != CUDA_SUCCESS) { s->err = s->is444 ? kNo444 : L"NVDEC couldn't decode this clip."; return 0; }
        s->surfH = (int)ci.ulTargetHeight; return s->seq.made(f, nSurf);
    }
    static int CUDAAPI onDecode(void* u, CUVIDPICPARAMS* p) { ClipScanner* s = (ClipScanner*)u; return s->dec && s->cv->cuvidDecodePicture(s->dec, p) == CUDA_SUCCESS ? 1 : 0; }
    static int CUDAAPI onDisplay(void* u, CUVIDPARSERDISPINFO* di) {
        ClipScanner* s = (ClipScanner*)u; if (!di || !s->dec || s->failed) return 1;
        double t = ((int64_t)(di->timestamp / 10000) - s->t0) / 1000.0;
        if (s->focused) return s->focusedFrame(di, t);
        if (t + 0.5 / s->fps < s->nextT) return 1;                      // not the next picture to keep
        CUVIDPROCPARAMS vp{}; vp.progressive_frame = di->progressive_frame; vp.top_field_first = di->top_field_first;
        unsigned long long dptr = 0; unsigned int pitch = 0;
        if (s->cv->cuvidMapVideoFrame(s->dec, di->picture_index, &dptr, &pitch, &vp) != CUDA_SUCCESS) { s->failed = true; s->err = L"NVDEC map failed."; return 0; }
        s->host.resize((size_t)pitch * s->H * 3 / 2);
        CUDA_MEMCPY2D m{}; m.srcMemoryType = CU_MEMORYTYPE_DEVICE; m.srcDevice = (CUdeviceptr)dptr; m.srcPitch = pitch;
        m.dstMemoryType = CU_MEMORYTYPE_HOST; m.dstHost = s->host.data(); m.dstPitch = pitch; m.WidthInBytes = s->W; m.Height = s->H;
        bool ok = s->cu->cuMemcpy2D(&m) == CUDA_SUCCESS;
        if (s->is444) ok = ok && nv444Host(s->cu, dptr, pitch, (s->surfH + 1) & ~1, s->W, s->H, nullptr, s->host.data() + (size_t)pitch * s->H, (int)pitch);
        else {
        m.srcDevice = (CUdeviceptr)(dptr + (unsigned long long)pitch * ((s->surfH + 1) & ~1)); m.dstHost = s->host.data() + (size_t)pitch * s->H; m.Height = s->H / 2;
        ok = ok && s->cu->cuMemcpy2D(&m) == CUDA_SUCCESS; }
        s->cv->cuvidUnmapVideoFrame(s->dec, dptr);
        if (!ok) { s->failed = true; s->err = L"GPU copy failed."; return 0; }
        SmallFrame sf; nv12Small(s->host.data(), s->host.data() + (size_t)pitch * s->H, (int)pitch, s->W, s->H, s->s, sf);
        if (s->got) s->got(t, std::move(sf));
        while (s->nextT <= t + 0.5 / s->fps) s->nextT += 1.0 / s->rate;
        return 1;
    }
    // focused scan: the decoder's output is already small (tw x th), copied straight into the slot round(t * R) if still empty
    // the sharp picture / the player: only the pictures wanted are copied off the GPU (seeking decodes the rest and
    // drops them as they come out); the player gets each one handed over, in time
    long long sharpWant = -1; bool sharpProvDone = true; double sharpProvAt = 0; std::function<void(SmallFrame&&)> sharpProv;   // sharpProvAt: that picture's own moment
    std::function<bool(long long, SmallFrame&)> playCb; SmallFrame playBuf;
    // the pictures decoded on the way to the one wanted, 20 a second of clip at half size (dragging back over them needs no decoding at all)
    std::map<long long, std::pair<long long, SmallFrame>> passed;    // by twentieth of a second: picture, its own number
    std::function<bool()> moved; bool left = false;                   // moved: the playhead is elsewhere by now - left: stopped for that
    long long passSlot(long long idx) const { return (long long)(idx * 20 / std::max(1.0, R)); }
    bool passWants(long long idx) const { return sharpProv && sharpWant >= 0 && idx < sharpWant && !passed.count(passSlot(idx)); }
    void passKeep(long long idx, const SmallFrame& f) {
        SmallFrame o;
        if (tw <= 960) o = f;
        else {
            o.w = (f.w / 2) & ~1; o.h = (f.h / 2) & ~1; o.y.resize((size_t)o.w * o.h); o.uv.resize((size_t)o.w * o.h / 2);
            for (int y = 0; y < o.h; y++) { const uint8_t *a = &f.y[(size_t)2 * y * f.w], *b = a + f.w; uint8_t* d = &o.y[(size_t)y * o.w];
                for (int x = 0; x < o.w; x++) d[x] = (uint8_t)((a[2 * x] + a[2 * x + 1] + b[2 * x] + b[2 * x + 1] + 2) >> 2); }
            for (int y = 0; y < o.h / 2; y++) { const uint8_t *a = &f.uv[(size_t)2 * y * f.w], *b = a + f.w; uint8_t* d = &o.uv[(size_t)y * o.w];
                for (int x = 0; x < o.w / 2; x++) for (int c = 0; c < 2; c++) d[2 * x + c] = (uint8_t)((a[4 * x + c] + a[4 * x + 2 + c] + b[4 * x + c] + b[4 * x + 2 + c] + 2) >> 2); }
        }
        const long long at = passSlot(sharpWant);
        if (passed.size() >= 80) { auto a = passed.begin(), b = std::prev(passed.end()); passed.erase(at - a->first > b->first - at ? a : b); }   // (the farthest from the playhead goes)
        passed[passSlot(idx)] = {idx, std::move(o)};
    }
    // a kept picture within a twentieth of a second of t: its moment, or -1
    double passedAt(double t, SmallFrame& out) const {
        const long long want = std::llround(t * R), s0 = passSlot(want); long long bd = std::max(1LL, (long long)std::llround(R / 20)) + 1; const SmallFrame* f = nullptr; long long at = 0;
        for (long long k = s0 - 1; k <= s0 + 1; k++) if (auto it = passed.find(k); it != passed.end() && std::llabs(it->second.first - want) < bd) { bd = std::llabs(it->second.first - want); at = it->second.first; f = &it->second.second; }
        if (!f) return -1;
        out = *f; return (double)at / R;
    }
    int focusedFrame(CUVIDPARSERDISPINFO* di, double t) {
        long long idx = std::llround(t * R); if (idx < 0 || idx >= (long long)filled.size() || filled[(size_t)idx]) return 1;
        const bool prov = !playCb && sharpWant >= 0 && !sharpProvDone && sharpProv && idx != sharpWant;
        if (playCb) { if (idx < sharpWant) return 1; }
        const bool keep = !playCb && passWants(idx);
        if (!playCb && sharpWant >= 0 && std::llabs(idx - sharpWant) > 1 && !prov && !keep) return 1;
        CUVIDPROCPARAMS vp{}; vp.progressive_frame = di->progressive_frame; vp.top_field_first = di->top_field_first;
        unsigned long long dptr = 0; unsigned int pitch = 0;
        if (cv->cuvidMapVideoFrame(dec, di->picture_index, &dptr, &pitch, &vp) != CUDA_SUCCESS) { failed = true; err = L"NVDEC map failed."; return 0; }
        SmallFrame local; SmallFrame& f = playCb ? playBuf : local;
        if (f.w != tw || f.h != th) { f.w = tw; f.h = th; f.y.resize((size_t)tw * th); f.uv.resize((size_t)tw * th / 2); }
        CUDA_MEMCPY2D m{}; m.srcMemoryType = CU_MEMORYTYPE_DEVICE; m.srcDevice = (CUdeviceptr)dptr; m.srcPitch = pitch;
        m.dstMemoryType = CU_MEMORYTYPE_HOST; m.dstHost = f.y.data(); m.dstPitch = tw; m.WidthInBytes = tw; m.Height = th;
        bool ok = cu->cuMemcpy2D(&m) == CUDA_SUCCESS;
        if (is444) ok = ok && nv444Host(cu, dptr, pitch, (surfH + 1) & ~1, tw, th, nullptr, f.uv.data(), tw);
        else {
        m.srcDevice = (CUdeviceptr)(dptr + (unsigned long long)pitch * ((surfH + 1) & ~1)); m.dstHost = f.uv.data(); m.Height = th / 2;
        ok = ok && cu->cuMemcpy2D(&m) == CUDA_SUCCESS; }
        cv->cuvidUnmapVideoFrame(dec, dptr);
        if (!ok) { failed = true; err = L"GPU copy failed."; return 0; }
        if (playCb) { if (!playCb(idx, f)) { failed = true; err = L"stopped"; return 0; } return 1; }
        if (keep) passKeep(idx, local);
        if (prov) { sharpProvDone = true; sharpProvAt = (double)idx / R; sharpProv(std::move(local)); return 1; }
        if (sharpWant >= 0 && std::llabs(idx - sharpWant) > 1) return 1;
        filled[(size_t)idx] = 1; pend.push_back({(int)idx, std::move(local)});
        return 1;
    }
    bool feed(CUvideoparser ps_, size_t i, bool first, const std::vector<uint8_t>& ps, int lenSize, std::vector<uint8_t>& pk, std::vector<uint8_t>& ab) {
        if (!rd.read(*vids[i], pk)) { err = L"Read error."; return false; }
        lenToAnnexB(pk, lenSize, first ? &ps : nullptr, ab);
        CUVIDSOURCEDATAPACKET sp{}; sp.flags = CUVID_PKT_TIMESTAMP | (first ? CUVID_PKT_DISCONTINUITY : 0); sp.payload = ab.data(); sp.payload_size = (unsigned long)ab.size(); sp.timestamp = (CUvideotimestamp)vids[i]->t * 10000;
        if (cv->cuvidParseVideoData(ps_, &sp) != CUDA_SUCCESS || failed) { if (err.empty()) err = L"Decode error."; return false; }
        return true;
    }
    // Avidemux-style fast loading: every keyframe first (one decode each: the whole clip is scrubbable in a moment), then whole
    // keyframe intervals (GOPs, each decodable on its own), always the one nearest to where the user is looking (focus()) next -
    // so wherever the slider goes, that part fills in first. R: picture slots per second; maxW: their width. batch(new pictures,
    // intervals done, intervals total) is called after each step.
    bool scanFocused(double R_, int maxW, std::function<double()> focus, std::function<void(std::vector<std::pair<int, SmallFrame>>&&, int, int)> batch) {
        focused = true; R = std::max(0.5, R_);
        tw = std::min(W, maxW) & ~1; th = (int)std::llround((double)H * tw / W) & ~1; if (tw < 16 || th < 16) { tw = W & ~1; th = H & ~1; }
        filled.assign((size_t)std::ceil(dur * R) + 2, 0);
        if (!nvReads(*vt)) return scanFocusedMf(focus, batch);
        if (cuda_load_functions(&cu, nullptr) < 0 || cuvid_load_functions(&cv, nullptr) < 0) { err = L"NVIDIA driver components not found."; return false; }
        CUdevice dev = 0;
        if (cu->cuInit(0) != CUDA_SUCCESS || cu->cuDeviceGet(&dev, 0) != CUDA_SUCCESS || cu->cuCtxCreate(&ctx, 0x04, dev) != CUDA_SUCCESS) { err = L"No CUDA device."; return false; }
        std::vector<uint8_t> ps, pk, ab; int lenSize = 4; blendParamSets(*vt, ps, lenSize);
        std::vector<size_t> g; for (size_t i = 0; i < vids.size(); i++) if (vids[i]->key) g.push_back(i);
        if (g.empty() || g[0] != 0) g.insert(g.begin(), 0);
        const int n = (int)g.size();
        auto mkParser = [&](CUvideoparser& pr) {
            CUVIDPARSERPARAMS pp{}; pp.CodecType = cuvidCodec(*vt); pp.ulMaxNumDecodeSurfaces = 1; pp.ulMaxDisplayDelay = 2;
            pp.pUserData = this; pp.pfnSequenceCallback = onSeq; pp.pfnDecodePicture = onDecode; pp.pfnDisplayPicture = onDisplay;
            return cv->cuvidCreateVideoParser(&pr, &pp) == CUDA_SUCCESS;
        };
        auto flush = [&](CUvideoparser pr) { CUVIDSOURCEDATAPACKET eos{}; eos.flags = CUVID_PKT_ENDOFSTREAM; cv->cuvidParseVideoData(pr, &eos); };
        {   // 1. the keyframes
            CUvideoparser pr = nullptr; if (!mkParser(pr)) { err = L"NVDEC parser failed."; return false; }
            bool ok = true;
            for (int k = 0; k < n && ok; k++) { if (cancel && *cancel) { ok = false; err = L"cancelled"; break; } ok = feed(pr, g[(size_t)k], k == 0, ps, lenSize, pk, ab); }
            flush(pr); cv->cuvidDestroyVideoParser(pr);
            if (!ok) return false;
            batch(std::move(pend), 0, n); pend.clear();
        }
        // 2. whole intervals, nearest to the focus first
        std::vector<double> gt((size_t)n); for (int k = 0; k < n; k++) gt[(size_t)k] = (vids[g[(size_t)k]]->t - t0) / 1000.0;
        std::vector<char> done((size_t)n, 0);
        for (int left = n; left > 0;) {
            if (cancel && *cancel) { err = L"cancelled"; return false; }
            double f = focus(); int best = -1; double bd = 1e18;
            for (int k = 0; k < n; k++) { if (done[(size_t)k]) continue; double a = gt[(size_t)k], b = k + 1 < n ? gt[(size_t)k + 1] : dur;
                double d = f < a ? a - f : (f >= b ? f - b + 1e-3 : 0.0); if (d < bd) { bd = d; best = k; } }
            done[(size_t)best] = 1; left--;
            CUvideoparser pr = nullptr; if (!mkParser(pr)) { err = L"NVDEC parser failed."; return false; }
            size_t e = best + 1 < n ? g[(size_t)best + 1] : vids.size(); bool ok = true;
            for (size_t i = g[(size_t)best]; i < e && ok; i++) { if (cancel && *cancel) { ok = false; err = L"cancelled"; break; } ok = feed(pr, i, i == g[(size_t)best], ps, lenSize, pk, ab); }
            flush(pr); cv->cuvidDestroyVideoParser(pr);
            if (!ok) return false;
            batch(std::move(pend), n - left, n); pend.clear();
        }
        return true;
    }
    // sharpAt: the one picture shown at t (s), at most maxW wide. Its decoder carries on between calls: a later
    // picture in the same keyframe interval continues from where the last call stopped (scrubbing forward and
    // playing cost a few pictures each), anything else starts again from the keyframe before it.
    bool sharpInit = false, sharpMf = false; int sharpW = 0;
    CUvideoparser spr = nullptr; size_t sG = (size_t)-1, sFed = 0;
    void sharpReset() {
        if (spr && cv) { cv->cuvidDestroyVideoParser(spr); } spr = nullptr; sG = (size_t)-1; sFed = 0;
        if (sharpMf) { mdec.discard(); mdec.stopped = false; }
    }
    bool sharpAt(double t, int maxW, SmallFrame& out) {
        if (!sharpSetup(maxW)) return false;
        return sharpDecode(t, out);
    }
    bool sharpSetup(int maxW) {
        if (!sharpInit || sharpW != maxW) {
            sharpReset();
            if (sharpInit && !sharpMf && dec) { cv->cuvidDestroyDecoder(dec); dec = nullptr; }
            sharpInit = true; sharpW = maxW; focused = true; R = fps;
            tw = std::min(W, maxW) & ~1; th = (int)std::llround((double)H * tw / W) & ~1; if (tw < 16 || th < 16) { tw = W & ~1; th = H & ~1; }
            sharpMf = !nvReads(*vt);
            if (sharpMf) { if (!mdec.init(vidCodec(*vt), W, H, fps)) { err = mdec.err; return false; } }
            else if (!cu) {
                if (cuda_load_functions(&cu, nullptr) < 0 || cuvid_load_functions(&cv, nullptr) < 0) { err = L"NVIDIA driver components not found."; return false; }
                CUdevice d0 = 0;
                if (cu->cuInit(0) != CUDA_SUCCESS || cu->cuDeviceGet(&d0, 0) != CUDA_SUCCESS || cu->cuCtxCreate(&ctx, 0x04, d0) != CUDA_SUCCESS) { err = L"No CUDA device."; return false; }
                CUcontext c0; cu->cuCtxPopCurrent(&c0);
            }
        }
        return true;
    }
    size_t blockAt(double t) const { size_t n = 0; double bd = 1e18; for (size_t i = 0; i < vids.size(); i++) { const double d = std::fabs((vids[i]->t - t0) / 1000.0 - t); if (d < bd) { bd = d; n = i; } } return n; }   // the block shown at t
    size_t keyOf(size_t ti) const { size_t g = ti; while (g > 0 && !vids[g]->key) g--; return g; }
    double keyAfter(double t) const { for (size_t i = blockAt(t) + 1; i < vids.size(); i++) if (vids[i]->key) return (vids[i]->t - t0) / 1000.0; return 1e18; }
    bool goesOn(double t) const { const size_t ti = blockAt(t); return keyOf(ti) == sG && ti >= sFed && (sharpMf || spr); }   // forward in the same interval: carried on from where the decoder is
    bool sharpDecode(double t, SmallFrame& out) {
        filled.assign((size_t)std::ceil(dur * R) + 2, 0); pend.clear(); failed = left = false;
        const long long want = std::llround(t * R);
        sharpWant = want; playCb = nullptr;
        struct WantOff { long long& w; ~WantOff() { w = -1; } } wantOff{sharpWant};
        const size_t ti = blockAt(t), g = keyOf(ti); const bool carryOn = goesOn(t);
        sharpProvDone = carryOn || ti - g < 6 || !sharpProv;              // a long way from its keyframe: that shows first
        const size_t from = carryOn ? sFed : g, e = std::min(vids.size(), ti + 24);
        if (!carryOn) sharpReset();
        sG = g;
        std::vector<uint8_t> ps, pk, ab; int lenSize = 4; blendParamSets(*vt, ps, lenSize);
        bool got = false;
        auto pick = [&]() { for (auto& p : pend) if (p.first == want || (!got && std::llabs(p.first - want) <= 1)) { out = std::move(p.second); got = true; if (p.first == want) return true; } return false; };
        if (sharpMf) {
            auto onFrame = [&](const uint8_t* y, const uint8_t* uv, int pitch, int64_t tms) {
                long long idx = std::llround((tms - t0) / 1000.0 * R);
                const bool prov = !sharpProvDone && idx != want, keep = passWants(idx);
                if (std::llabs(idx - want) > 1 && !prov && !keep) return true;
                SmallFrame f; f.w = tw; f.h = th; f.y.resize((size_t)tw * th); f.uv.resize((size_t)tw * th / 2);
                gmf::nv12Scale(y, uv, pitch, W, H, f.y.data(), f.uv.data(), tw, tw, th);
                if (keep) passKeep(idx, f);
                if (prov) { sharpProvDone = true; sharpProvAt = (double)idx / R; sharpProv(std::move(f)); return true; }
                if (std::llabs(idx - want) > 1) return true;
                pend.push_back({(int)idx, std::move(f)});
                return idx < want;
            };
            mdec.stopped = false;
            size_t i = from;
            bool ok = true;
            for (; i < e && ok && !got && !left; i++) { if (i > from && sharpProvDone && moved && moved()) { left = true; break; } ok = mfDecodeRun(rd, mdec, vids, i, i + 1, ps, lenSize, onFrame, cancel, err, nullptr, mdec.ff != nullptr); pick(); if (mdec.stopped) { i++; break; } }
            sFed = i;
            if (left) return false;                                        // (its decoder stays where it is: the next one may carry on from here)
            if (ok && !got && mdec.ff) { if (!mdec.drain(onFrame)) err = mdec.err; pick(); sharpReset(); }   // (FFmpeg gives its last pictures at the end only)
            if (!ok) sharpReset();
            if (!got) pick();
            return got;
        }
        cu->cuCtxPushCurrent(ctx);
        if (!spr) {
            CUVIDPARSERPARAMS pp{}; pp.CodecType = cuvidCodec(*vt); pp.ulMaxNumDecodeSurfaces = 1; pp.ulMaxDisplayDelay = 0;
            pp.pUserData = this; pp.pfnSequenceCallback = onSeq; pp.pfnDecodePicture = onDecode; pp.pfnDisplayPicture = onDisplay;
            if (cv->cuvidCreateVideoParser(&spr, &pp) != CUDA_SUCCESS) { spr = nullptr; err = L"NVDEC parser failed."; CUcontext c0; cu->cuCtxPopCurrent(&c0); return false; }
        }
        bool ok = true; size_t i = from;
        for (; i < e && ok; i++) {
            if (cancel && *cancel) { ok = false; break; }
            if (i > from && sharpProvDone && moved && moved()) { left = true; break; }
            ok = feed(spr, i, i == g, ps, lenSize, pk, ab);
            if (pick()) { i++; break; }
        }
        sFed = i;
        if (left) {}                                                       // (its decoder stays where it is: the next one may carry on from here)
        else if (!ok) sharpReset();
        else if (!got) {                                                   // still held back by the decoder: let it out
            CUVIDSOURCEDATAPACKET eos{}; eos.flags = CUVID_PKT_ENDOFSTREAM; cv->cuvidParseVideoData(spr, &eos);
            pick(); sharpReset();
        }
        CUcontext c0; cu->cuCtxPopCurrent(&c0);
        return got;
    }
    // playAt: plays from t at speed, handing each picture to show(idx, picture) when it's due (late ones are
    // dropped, the decoder never waits for the screen); show returns false to stop
    bool playAt(double t, double speed, int maxW, std::atomic<bool>* stop, const std::function<void(long long, SmallFrame&)>& show) {
        if (!sharpSetup(maxW)) return false;
        sharpReset();
        filled.assign((size_t)std::ceil(dur * R) + 2, 0); pend.clear(); failed = false;
        const long long want = std::llround(t * R);
        const size_t g = keyOf(blockAt(t));
        LARGE_INTEGER qf, q0; QueryPerformanceFrequency(&qf); QueryPerformanceCounter(&q0);
        HANDLE tmr = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, 0x1F0003);
        if (!tmr) tmr = CreateWaitableTimerW(nullptr, TRUE, nullptr);
        bool started = false; LARGE_INTEGER base = q0;
        auto cb = [&](long long idx, SmallFrame& f) -> bool {
            if (stop && *stop) return false;
            if (idx < want) return true;
            LARGE_INTEGER now; QueryPerformanceCounter(&now);
            if (!started) { started = true; base = now; }                  // the clock starts at the first picture shown
            const double due = (double)(idx - want) / (R * speed);
            double el = (double)(now.QuadPart - base.QuadPart) / qf.QuadPart;
            if (el > due + 2.0 / (R * speed)) return true;                  // late: dropped
            while (el < due) {
                const double left = due - el;
                if (left > 0.0015 && tmr) { LARGE_INTEGER d; d.QuadPart = -(LONGLONG)((left - 0.0008) * 1e7); SetWaitableTimer(tmr, &d, 0, nullptr, nullptr, FALSE); WaitForSingleObject(tmr, 50); }
                else SwitchToThread();
                if (stop && *stop) return false;
                QueryPerformanceCounter(&now); el = (double)(now.QuadPart - base.QuadPart) / qf.QuadPart;
            }
            show(idx, f);
            return true;
        };
        std::vector<uint8_t> ps, pk, ab; int lenSize = 4; blendParamSets(*vt, ps, lenSize);
        bool ok = true;
        if (sharpMf) {
            auto onFrame = [&](const uint8_t* y, const uint8_t* uv, int pitch, int64_t tms) {
                long long idx = std::llround((tms - t0) / 1000.0 * R);
                if (idx < want) return true;
                if (playBuf.w != tw || playBuf.h != th) { playBuf.w = tw; playBuf.h = th; playBuf.y.resize((size_t)tw * th); playBuf.uv.resize((size_t)tw * th / 2); }
                gmf::nv12Scale(y, uv, pitch, W, H, playBuf.y.data(), playBuf.uv.data(), tw, tw, th);
                return cb(idx, playBuf);
            };
            mdec.discard(); mdec.stopped = false;
            ok = mfDecodeRun(rd, mdec, vids, g, vids.size(), ps, lenSize, onFrame, stop, err);
            sharpReset();
        } else {
            cu->cuCtxPushCurrent(ctx);
            sharpWant = want; playCb = cb;
            CUVIDPARSERPARAMS pp{}; pp.CodecType = cuvidCodec(*vt); pp.ulMaxNumDecodeSurfaces = 1; pp.ulMaxDisplayDelay = 1;
            pp.pUserData = this; pp.pfnSequenceCallback = onSeq; pp.pfnDecodePicture = onDecode; pp.pfnDisplayPicture = onDisplay;
            CUvideoparser pr = nullptr;
            if (cv->cuvidCreateVideoParser(&pr, &pp) == CUDA_SUCCESS) {
                for (size_t i = g; i < vids.size() && ok; i++) { if (stop && *stop) break; ok = feed(pr, i, i == g, ps, lenSize, pk, ab); }
                if (ok && !(stop && *stop)) { CUVIDSOURCEDATAPACKET eos{}; eos.flags = CUVID_PKT_ENDOFSTREAM; cv->cuvidParseVideoData(pr, &eos); }
                cv->cuvidDestroyVideoParser(pr);
            } else ok = false;
            playCb = nullptr; sharpWant = -1; failed = false;
            CUcontext c0; cu->cuCtxPopCurrent(&c0);
        }
        if (tmr) CloseHandle(tmr);
        return ok;
    }
    // rate: pictures per second of clip; maxW: their width at most
    bool scan(double rate_, int maxW, std::function<void(double)> progress) {
        rate = std::max(0.1, rate_); s = std::max(1, (W + maxW - 1) / maxW); nextT = 0;
        if (!nvReads(*vt)) return scanMf(progress);
        if (cuda_load_functions(&cu, nullptr) < 0 || cuvid_load_functions(&cv, nullptr) < 0) { err = L"NVIDIA driver components not found."; return false; }
        CUdevice dev = 0;
        if (cu->cuInit(0) != CUDA_SUCCESS || cu->cuDeviceGet(&dev, 0) != CUDA_SUCCESS || cu->cuCtxCreate(&ctx, 0x04, dev) != CUDA_SUCCESS) { err = L"No CUDA device."; return false; }
        std::vector<uint8_t> ps; int lenSize = 4; blendParamSets(*vt, ps, lenSize);
        CUVIDPARSERPARAMS pp{}; pp.CodecType = cuvidCodec(*vt); pp.ulMaxNumDecodeSurfaces = 1; pp.ulMaxDisplayDelay = 4;
        pp.pUserData = this; pp.pfnSequenceCallback = onSeq; pp.pfnDecodePicture = onDecode; pp.pfnDisplayPicture = onDisplay;
        if (cv->cuvidCreateVideoParser(&parser, &pp) != CUDA_SUCCESS) { err = L"NVDEC parser failed."; return false; }
        std::vector<uint8_t> pk, ab; double lastP = -1;
        for (size_t i = 0; i < vids.size(); i++) {
            if (cancel && *cancel) { err = L"cancelled"; return false; }
            if (!rd.read(*vids[i], pk)) { err = L"Read error."; return false; }
            lenToAnnexB(pk, lenSize, i == 0 ? &ps : nullptr, ab);
            CUVIDSOURCEDATAPACKET sp{}; sp.flags = CUVID_PKT_TIMESTAMP; sp.payload = ab.data(); sp.payload_size = (unsigned long)ab.size(); sp.timestamp = (CUvideotimestamp)vids[i]->t * 10000;
            if (cv->cuvidParseVideoData(parser, &sp) != CUDA_SUCCESS || failed) { if (err.empty()) err = L"Decode error."; return false; }
            double p = (double)(i + 1) / vids.size(); if (progress && p - lastP >= 0.02) { progress(p); lastP = p; }
        }
        CUVIDSOURCEDATAPACKET eos{}; eos.flags = CUVID_PKT_ENDOFSTREAM; cv->cuvidParseVideoData(parser, &eos);
        return !failed;
    }
    // ---- no NVIDIA GPU: Windows' decoder, frames scaled on the CPU (same pictures, same timing as above)
    gmf::MfVideoDecoder mdec;
    bool scanMf(std::function<void(double)> progress) {
        if (!mdec.init(vidCodec(*vt), W, H, fps)) { err = mdec.err; return false; }
        std::vector<uint8_t> ps; int lenSize = 4; blendParamSets(*vt, ps, lenSize);
        double lastP = -1;
        auto onFrame = [&](const uint8_t* y, const uint8_t* uv, int pitch, int64_t tms) {
            double t = (tms - t0) / 1000.0;
            if (t + 0.5 / fps < nextT) return true;                      // not the next picture to keep
            SmallFrame sf; nv12Small(y, uv, pitch, W, H, s, sf);
            if (got) got(t, std::move(sf));
            while (nextT <= t + 0.5 / fps) nextT += 1.0 / rate;
            return true;
        };
        return mfDecodeRun(rd, mdec, vids, 0, vids.size(), ps, lenSize, onFrame, cancel, err, [&](size_t i) {
            double p = (double)(i + 1) / vids.size(); if (progress && p - lastP >= 0.02) { progress(p); lastP = p; } });
    }
    bool scanFocusedMf(std::function<double()> focus, std::function<void(std::vector<std::pair<int, SmallFrame>>&&, int, int)> batch) {
        if (!mdec.init(vidCodec(*vt), W, H, fps)) { err = mdec.err; return false; }
        std::vector<uint8_t> ps; int lenSize = 4; blendParamSets(*vt, ps, lenSize);
        std::vector<size_t> g; for (size_t i = 0; i < vids.size(); i++) if (vids[i]->key) g.push_back(i);
        if (g.empty() || g[0] != 0) g.insert(g.begin(), 0);
        const int n = (int)g.size();
        auto onFrame = [&](const uint8_t* y, const uint8_t* uv, int pitch, int64_t tms) {
            double t = (tms - t0) / 1000.0; long long idx = std::llround(t * R);
            if (idx < 0 || idx >= (long long)filled.size() || filled[(size_t)idx]) return true;
            SmallFrame f; f.w = tw; f.h = th; f.y.resize((size_t)tw * th); f.uv.resize((size_t)tw * th / 2);
            gmf::nv12Scale(y, uv, pitch, W, H, f.y.data(), f.uv.data(), tw, tw, th);
            filled[(size_t)idx] = 1; pend.push_back({(int)idx, std::move(f)});
            return true;
        };
        // 1. the keyframes: one decode each
        for (int k = 0; k < n; k++) {
            mdec.discard(); mdec.stopped = false;
            if (!mfDecodeRun(rd, mdec, vids, g[(size_t)k], g[(size_t)k] + 1, ps, lenSize, onFrame, cancel, err)) return false;
        }
        batch(std::move(pend), 0, n); pend.clear();
        // 2. whole intervals, nearest to the focus first
        std::vector<double> gt((size_t)n); for (int k = 0; k < n; k++) gt[(size_t)k] = (vids[g[(size_t)k]]->t - t0) / 1000.0;
        std::vector<char> done((size_t)n, 0);
        for (int left = n; left > 0;) {
            if (cancel && *cancel) { err = L"cancelled"; return false; }
            double f = focus(); int best = -1; double bd = 1e18;
            for (int k = 0; k < n; k++) { if (done[(size_t)k]) continue; double a = gt[(size_t)k], b = k + 1 < n ? gt[(size_t)k + 1] : dur;
                double d = f < a ? a - f : (f >= b ? f - b + 1e-3 : 0.0); if (d < bd) { bd = d; best = k; } }
            done[(size_t)best] = 1; left--;
            size_t e = best + 1 < n ? g[(size_t)best + 1] : vids.size();
            mdec.discard(); mdec.stopped = false;
            if (!mfDecodeRun(rd, mdec, vids, g[(size_t)best], e, ps, lenSize, onFrame, cancel, err)) return false;
            batch(std::move(pend), n - left, n); pend.clear();
        }
        return true;
    }
};

// how a blur is run: in a process of its own (blurproc.h, set by the app); empty: right here
inline std::function<bool(const std::wstring&, const std::wstring&, const BlendCfg&, std::atomic<bool>&, std::function<void(double, double)>, std::wstring&, std::string*)> g_blendExec;
// Blur one clip with Blur-compatible settings. Writes "<name> (blur).mkv" next to it via a .part file. Returns output path or empty + err.
static std::wstring blendClip(const std::wstring& in, const BlendCfg& c, std::atomic<bool>& cancel, std::function<void(double, double)> progress, std::wstring& err, std::string* info = nullptr) {
    std::wstring base = in; { size_t sl = base.find_last_of(L"\\/"), dot = base.find_last_of(L'.'); if (dot != std::wstring::npos && (sl == std::wstring::npos || dot > sl)) base = base.substr(0, dot); }
    std::wstring out = (c.customBase.empty() ? base + c.suffix : c.customBase) + L".mkv", part = out + L".part";
    bool ok;
    if (g_blendExec) ok = g_blendExec(in, part, c, cancel, progress, err, info);
    else { BlendRun r; r.cancel = &cancel; ok = r.run(in, part, c, progress); err = r.err; if (info) *info = r.info; }   // destructor closes everything first
    if (!ok) { DeleteFileW(part.c_str()); return {}; }
    if (!MoveFileExW(part.c_str(), out.c_str(), (c.customBase.empty() ? MOVEFILE_REPLACE_EXISTING : 0) | MOVEFILE_WRITE_THROUGH)) { err = L"Rename failed. Finished blend retained at " + part; return {}; }
    return out;
}
// Render c.tIn .. c.tOut of a clip into c.preview (small frames in memory), with the same settings a blend would use.
static bool previewClip(const std::wstring& in, const BlendCfg& c, std::atomic<bool>& cancel, std::function<void(double, double)> progress, std::wstring& err) {
    if (!c.preview) { err = L"internal: no preview target"; return false; }
    BlendRun r; r.cancel = &cancel; bool ok = r.run(in, L"", c, progress); err = r.err; return ok;
}
#endif
