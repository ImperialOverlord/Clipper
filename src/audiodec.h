// audiodec.h - reading Clipper's audio tracks back (FLAC / PCM blocks) and the mono mix used when recording and exporting.
#pragma once
#include "mkv.h"
#include <algorithm>
#include <cmath>

// ------------------------------------------------------------------ FLAC decoder (frames as stored in Matroska: one frame per block)
struct FlacBR {
    const uint8_t* p; size_t n, pos = 0; bool bad = false;   // pos in bits
    // the next bits, from the top; at least 57 of them are real (or zeros, past the end)
    uint64_t peek() const {
        const size_t b = pos >> 3; uint64_t v = 0;
        if (b + 8 <= n) { const uint8_t* q = p + b; v = (uint64_t)q[0] << 56 | (uint64_t)q[1] << 48 | (uint64_t)q[2] << 40 | (uint64_t)q[3] << 32 | (uint64_t)q[4] << 24 | (uint64_t)q[5] << 16 | (uint64_t)q[6] << 8 | q[7]; }
        else for (size_t i = 0; i < 8; i++) v = v << 8 | (b + i < n ? p[b + i] : 0);
        return v << (pos & 7);
    }
    uint32_t bits(int k) {
        if (k <= 0) return 0;
        if (pos + (size_t)k > n * 8) { bad = true; pos = n * 8; return 0; }
        const uint32_t v = (uint32_t)(peek() >> (64 - k)); pos += (size_t)k; return v;
    }
    int32_t sbits(int k) { if (!k) return 0; uint32_t v = bits(k); return (int32_t)(v << (32 - k)) >> (32 - k); }
    uint32_t unary() {
        const size_t from = pos;
        for (;;) {
            const uint64_t v = peek() >> 7;                       // (57 bits)
            if (v) { pos += (size_t)__builtin_clzll(v) - 7; break; }
            pos += 57; if (pos >= n * 8) break;
        }
        if (pos >= n * 8) { bad = true; pos = n * 8; return (uint32_t)(pos - from); }
        return (uint32_t)(pos++ - from);
    }
    void align() { pos = (pos + 7) & ~(size_t)7; }
};
struct FlacDec {
    int rate = 48000, ch = 2, bps = 16; uint32_t lastNum = 0;
    bool init(const std::vector<uint8_t>& priv) {                     // "fLaC" + STREAMINFO (or STREAMINFO alone)
        size_t o = 0;
        if (priv.size() >= 4 && !memcmp(priv.data(), "fLaC", 4)) o = 4;
        if (priv.size() < o + 4 + 18) return false;
        const uint8_t* si = priv.data() + o + 4;                      // after the 4-byte metadata block header
        rate = (si[10] << 12) | (si[11] << 4) | (si[12] >> 4);
        ch = ((si[12] >> 1) & 7) + 1; bps = (((si[12] & 1) << 4) | (si[13] >> 4)) + 1;
        return rate > 0 && ch > 0;
    }
    static bool residual(FlacBR& b, int order, int bs, int32_t* r) {
        int method = (int)b.bits(2); if (method > 1) return false;
        int po = (int)b.bits(4), parts = 1 << po, pbits = method ? 5 : 4, esc = method ? 31 : 15;
        int i = 0;
        for (int pt = 0; pt < parts; pt++) {
            int cnt = po ? (bs >> po) - (pt == 0 ? order : 0) : bs - order;
            if (cnt < 0) return false;
            int k = (int)b.bits(pbits);
            if (k == esc) { int raw = (int)b.bits(5); for (int j = 0; j < cnt; j++) r[i++] = b.sbits(raw); }
            else for (int j = 0; j < cnt; j++) {
                const uint64_t w = b.peek(); const int z = w ? __builtin_clzll(w) : 64; uint32_t u;
                if (z + 1 + k <= 57 && b.pos + (size_t)(z + 1 + k) <= b.n * 8) {      // the whole number is in view
                    u = ((uint32_t)z << k) | (k ? (uint32_t)(w << (z + 1) >> (64 - k)) : 0); b.pos += (size_t)(z + 1 + k);
                } else { const uint32_t q = b.unary(); u = (q << k) | b.bits(k); if (b.bad) return false; }
                r[i++] = (int32_t)(u >> 1) ^ -(int32_t)(u & 1);
            }
            if (b.bad) return false;
        }
        return true;
    }
    static bool subframe(FlacBR& b, int bs, int sbps, int32_t* x) {
        if (b.bits(1)) return false;
        int type = (int)b.bits(6); int wasted = 0;
        if (b.bits(1)) { wasted = (int)b.unary() + 1; sbps -= wasted; }
        if (type == 0) { int32_t v = b.sbits(sbps); for (int i = 0; i < bs; i++) x[i] = v; }
        else if (type == 1) { for (int i = 0; i < bs; i++) x[i] = b.sbits(sbps); }
        else if (type >= 8 && type <= 12) {
            int order = type - 8; for (int i = 0; i < order; i++) x[i] = b.sbits(sbps);
            if (!residual(b, order, bs, x + order)) return false;
            for (int i = order; i < bs; i++) {
                int32_t rr = x[i];
                switch (order) { case 0: break; case 1: x[i] = rr + x[i - 1]; break; case 2: x[i] = rr + 2 * x[i - 1] - x[i - 2]; break;
                                 case 3: x[i] = rr + 3 * x[i - 1] - 3 * x[i - 2] + x[i - 3]; break; case 4: x[i] = rr + 4 * x[i - 1] - 6 * x[i - 2] + 4 * x[i - 3] - x[i - 4]; break; }
            }
        } else if (type >= 32) {
            int order = type - 31; for (int i = 0; i < order; i++) x[i] = b.sbits(sbps);
            int prec = (int)b.bits(4) + 1; if (prec == 16) return false;
            int shift = b.sbits(5); if (shift < 0) return false;
            int32_t c[32]; for (int i = 0; i < order; i++) c[i] = b.sbits(prec);
            if (!residual(b, order, bs, x + order)) return false;
            for (int i = order; i < bs; i++) { int64_t s = 0; for (int j = 0; j < order; j++) s += (int64_t)c[j] * x[i - 1 - j]; x[i] += (int32_t)(s >> shift); }
        } else return false;
        if (wasted) for (int i = 0; i < bs; i++) x[i] <<= wasted;
        return !b.bad;
    }
    // one frame -> interleaved samples scaled to 16-bit range (appended); false: not a FLAC frame
    bool frame(const uint8_t* p, size_t n, std::vector<int16_t>& out, int& frameCh) {
        FlacBR b{p, n};
        if (b.bits(14) != 0x3FFE) return false;
        b.bits(1); b.bits(1);
        int bsc = (int)b.bits(4), src = (int)b.bits(4), ca = (int)b.bits(4), ssc = (int)b.bits(3); b.bits(1);
        { uint32_t c = b.bits(8), v = c; int extra = 0; while (c & 0x80) { c = (c << 1) & 0xFF; extra++; }   // UTF-8 coded frame number
          if (extra > 1) { v &= 0x7F >> extra; for (int i = 0; i < extra - 1; i++) v = (v << 6) | (b.bits(8) & 0x3F); } lastNum = v; }
        int bs = 0;
        if (bsc == 1) bs = 192; else if (bsc >= 2 && bsc <= 5) bs = 576 << (bsc - 2); else if (bsc == 6) bs = (int)b.bits(8) + 1; else if (bsc == 7) bs = (int)b.bits(16) + 1; else if (bsc >= 8) bs = 256 << (bsc - 8);
        if (src == 12) b.bits(8); else if (src == 13 || src == 14) b.bits(16);
        b.bits(8);                                                     // CRC-8
        static const int ssTab[8] = {0, 8, 12, 0, 16, 20, 24, 32};
        int fbps = ssc ? ssTab[ssc] : bps; if (!fbps || bs <= 0 || b.bad) return false;
        int nch = ca < 8 ? ca + 1 : 2; frameCh = nch;
        std::vector<int32_t> s((size_t)bs * nch);
        for (int c = 0; c < nch; c++) {
            int sb = fbps + ((ca == 8 && c == 1) || (ca == 9 && c == 0) || (ca == 10 && c == 1) ? 1 : 0);
            if (!subframe(b, bs, sb, &s[(size_t)c * bs])) return false;
        }
        if (nch == 2 && ca >= 8) {
            int32_t* L = &s[0]; int32_t* Rr = &s[(size_t)bs];
            for (int i = 0; i < bs; i++) {
                if (ca == 8) Rr[i] = L[i] - Rr[i];                     // left / side
                else if (ca == 9) L[i] = L[i] + Rr[i];                 // side / right
                else { int32_t mid = (L[i] << 1) | (Rr[i] & 1), side = Rr[i]; L[i] = (mid + side) >> 1; Rr[i] = (mid - side) >> 1; }   // mid / side
            }
        }
        size_t o = out.size(); out.resize(o + (size_t)bs * nch);
        for (int i = 0; i < bs; i++) for (int c = 0; c < nch; c++) {
            int32_t v = s[(size_t)c * bs + i]; v = fbps > 16 ? (int32_t)(((int64_t)v + (1 << (fbps - 17))) >> (fbps - 16)) : (fbps < 16 ? v << (16 - fbps) : v);
            out[o + (size_t)i * nch + c] = (int16_t)std::max(-32768, std::min(32767, v));
        }
        return true;
    }
};

// Decodable: FLAC and PCM (Clipper's own clips). Returns false for other codecs (AAC, AC-3: copied, not mixed).
static inline bool audioDecodable(const MkvTrackInfo& t) { return t.codec == "A_FLAC" || t.codec.rfind("A_PCM/", 0) == 0; }
// one audio track's blocks -> interleaved 16-bit samples
struct AudioBlockDec {
    FlacDec fd; bool flac = false, fl = false; int bits = 16, chs = 2, rate = 48000;
    bool init(const MkvTrackInfo& t) {
        rate = (int)std::lround(t.rate > 0 ? t.rate : 48000.0); flac = t.codec == "A_FLAC";
        if (flac) { if (!fd.init(t.priv)) return false; rate = fd.rate; return true; }
        if (t.codec.rfind("A_PCM/", 0) != 0) return false;
        fl = t.codec == "A_PCM/FLOAT/IEEE"; bits = t.bits ? (int)t.bits : (fl ? 32 : 16); chs = t.ch ? (int)t.ch : 2;
        return bits == 8 || bits == 16 || bits == 24 || bits == 32;
    }
    bool decode(const std::vector<uint8_t>& buf, std::vector<int16_t>& pcm, int& nch) {
        pcm.clear(); nch = chs;
        if (flac) return fd.frame(buf.data(), buf.size(), pcm, nch) && nch > 0;
        size_t bpsB = (size_t)bits / 8, frames = buf.size() / (bpsB * chs); pcm.resize(frames * chs);
        for (size_t i = 0; i < frames * chs; i++) {
            const uint8_t* q = buf.data() + i * bpsB; int v = 0;
            if (fl) { float f; memcpy(&f, q, 4); v = (int)std::lround(std::max(-1.f, std::min(1.f, f)) * 32767.f); }
            else if (bits == 16) v = (int16_t)(q[0] | (q[1] << 8));
            else if (bits == 24) v = std::min(32767, (((int32_t)((uint32_t)q[0] << 8 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 24) >> 8) + 0x80) >> 8);   // (to the nearest)
            else if (bits == 32) v = std::min(32767, (int)(((int64_t)(int32_t)(q[0] | (q[1] << 8) | (q[2] << 16) | ((uint32_t)q[3] << 24)) + 0x8000) >> 16));
            else v = ((int)q[0] - 128) << 8;
            pcm[i] = (int16_t)v;
        }
        return true;
    }
};

// Mono from stereo: out = wl*L + (1-wl)*R in both channels, wl following each side's share of the energy over ~2 s (per 10 ms
// block, gliding). A mic that only comes in on one side keeps its full level (a plain average would lose 6 dB); the same sound
// on both sides keeps its level; real stereo becomes the average (-3 dB of power, like any downmix). Samples in [-1, 1].
struct MonoMixer {
    double eL = -1, eR = 0, wPrev = 0.5;
    void run(double* d, int64_t fr, int rate) {                      // d: interleaved stereo, in place
        const int64_t blk = std::max(1, rate / 100);
        for (int64_t b = 0; b < fr; b += blk) {
            const int64_t n = std::min(blk, fr - b); double sl = 0, sr = 0;
            for (int64_t i = 0; i < n; i++) { double l = d[(b + i) * 2], r = d[(b + i) * 2 + 1]; sl += l * l; sr += r * r; }
            sl /= n; sr /= n;
            if (sl + sr > 1e-9) {                                     // not silence
                if (eL < 0) { eL = sl; eR = sr; }
                else { double a = std::min(1.0, (double)n / (2.0 * rate)); eL += a * (sl - eL); eR += a * (sr - eR); }
            }
            const double w = eL > 0 || eR > 0 ? std::max(0.0, eL) / (std::max(0.0, eL) + eR + 1e-18) : 0.5;
            for (int64_t i = 0; i < n; i++) {
                const double wl = wPrev + (w - wPrev) * (double)(i + 1) / (double)n;
                const double v = wl * d[(b + i) * 2] + (1.0 - wl) * d[(b + i) * 2 + 1];
                d[(b + i) * 2] = d[(b + i) * 2 + 1] = v;
            }
            wPrev = w;
        }
    }
    std::vector<double> tmp;
    void run16(int16_t* d, int64_t fr, int rate) {
        tmp.resize((size_t)fr * 2); for (size_t i = 0; i < tmp.size(); i++) tmp[i] = d[i] / 32768.0;
        run(tmp.data(), fr, rate);
        for (size_t i = 0; i < tmp.size(); i++) d[i] = (int16_t)std::max(-32768L, std::min(32767L, std::lround(tmp[i] * 32768.0)));
    }
    void runF(float* d, int64_t fr, int rate) {
        tmp.assign(d, d + (size_t)fr * 2); run(tmp.data(), fr, rate);
        for (size_t i = 0; i < tmp.size(); i++) d[i] = (float)tmp[i];
    }
};
#include <map>
// what the editor does to a clip's sound: each track's volume (%), and how much earlier a track is taken (microseconds: Sync, a mic that's
// behind another). It goes wherever the volumes go: the list, its notes, the blur's own process, every kind of export
struct TrackLevels : std::map<uint64_t,int> {
    std::map<uint64_t,int> late;
    bool empty() const { return std::map<uint64_t,int>::empty() && late.empty(); }
    void clear() { std::map<uint64_t,int>::clear(); late.clear(); }
};
static inline int trackLevel(const TrackLevels& levels,uint64_t track) {
    auto it=levels.find(track);
    return it==levels.end()?100:it->second;
}
// Only changed tracks pass through this processor. Preserve native PCM depth.
struct MonoBlock {
    bool mono=false;
    double gain=1;
    AudioBlockDec dec; MonoMixer mx; bool ok = false; std::vector<int16_t> pcm; std::vector<uint8_t> out; std::vector<double> d;
    bool init(const MkvTrackInfo& t,bool fold,int percent) {
        mono=fold; gain=percent/100.;
        ok=dec.init(t) && (dec.flac ? dec.fd.bps==16 && dec.fd.ch>=1 && dec.fd.ch<=2 :
            (dec.fl ? dec.bits==32 : t.codec=="A_PCM/INT/LIT"));
        return ok;
    }
    bool apply(std::vector<uint8_t>& buf) {
        if (!ok) return false;
        if (dec.flac) {
            int nch=0;
            if (!dec.decode(buf,pcm,nch)||nch!=dec.fd.ch||pcm.empty()) return false;
            if (mono && nch==2) mx.run16(pcm.data(), (int64_t)pcm.size()/2,dec.rate);
            if (gain!=1) for(auto& v:pcm) v=(int16_t)std::clamp(std::lround(v*gain),-32768L,32767L);
            flac_frame(out,pcm.data(),(int)(pcm.size()/nch),nch,dec.fd.lastNum,dec.rate);
            buf.swap(out);
            return true;
        }
        const size_t B = (size_t)dec.bits / 8, n = buf.size() / B; if(buf.size()%B || !n) return false; d.resize(n);
        for (size_t i = 0; i < n; i++) {                              // PCM: to [-1, 1] and back in the same format
            const uint8_t* q = &buf[i * B];
            if (dec.fl) { float f; memcpy(&f, q, 4); d[i] = f; }
            else if (B == 2) d[i] = (int16_t)(q[0] | (q[1] << 8)) / 32768.0;
            else if (B == 3) d[i] = ((int32_t)((q[0] << 8) | (q[1] << 16) | ((uint32_t)q[2] << 24)) >> 8) / 8388608.0;
            else if (B == 4) d[i] = (int32_t)(q[0] | (q[1] << 8) | (q[2] << 16) | ((uint32_t)q[3] << 24)) / 2147483648.0;
            else d[i] = ((int)q[0] - 128) / 128.0;
        }
        if (mono && dec.chs==2) mx.run(d.data(), (int64_t)(n / 2), dec.rate);
        for (size_t i = 0; i < n; i++) {
            uint8_t* q = &buf[i * B]; const double v = std::max(-1.0, std::min(1.0, d[i]*gain));
            if (dec.fl) { float f = (float)v; memcpy(q, &f, 4); }
            else if (B == 2) { int x = (int)std::lround(v * 32767.0); q[0] = (uint8_t)x; q[1] = (uint8_t)(x >> 8); }
            else if (B == 3) { int x = (int)std::lround(v * 8388607.0); q[0] = (uint8_t)x; q[1] = (uint8_t)(x >> 8); q[2] = (uint8_t)(x >> 16); }
            else if (B == 4) { int64_t x = std::llround(v * 2147483647.0); q[0] = (uint8_t)x; q[1] = (uint8_t)(x >> 8); q[2] = (uint8_t)(x >> 16); q[3] = (uint8_t)(x >> 24); }
            else q[0] = (uint8_t)std::lround(v * 127.0 + 128.0);
        }
        return true;
    }
};
