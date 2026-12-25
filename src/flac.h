// flac.h - tiny lossless FLAC encoder (fixed predictors + partitioned Rice + stereo decorrelation). 16-bit PCM.
#pragma once
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <algorithm>

struct FlacBW {                                              // bits into o, four bytes at a time (room for `more` bytes is made up front)
    std::vector<uint8_t>& o; uint64_t acc = 0; int n = 0; size_t at;
    explicit FlacBW(std::vector<uint8_t>& out, size_t more = 64) : o(out), at(out.size()) { o.resize(at + more + 16); }
    ~FlacBW() { flush(); o.resize(at); }
    void room(size_t more) { if (at + more + 16 > o.size()) o.resize(at + more + 16 + o.size() / 2); }
    void flush() { while (n >= 8) { n -= 8; o[at++] = uint8_t(acc >> n); } }
    void put(uint32_t v, int bits) {
        if (!bits) return;
        acc = (acc << bits) | (bits == 32 ? v : (v & ((1u << bits) - 1)));
        n += bits;
        if (n >= 32) { n -= 32; const uint32_t w = (uint32_t)(acc >> n); uint8_t* q = &o[at]; q[0] = uint8_t(w >> 24); q[1] = uint8_t(w >> 16); q[2] = uint8_t(w >> 8); q[3] = uint8_t(w); at += 4; }
    }
    void unary(uint32_t q) { while (q >= 31) { put(0, 31); q -= 31; } put(1, (int)q + 1); }
    void align() { if (n & 7) put(0, 8 - (n & 7)); flush(); }
};

static inline uint8_t flac_crc8(const uint8_t* p, size_t n) {
    uint8_t c = 0;
    for (size_t i = 0; i < n; i++) { c ^= p[i]; for (int b = 0; b < 8; b++) c = (c & 0x80) ? uint8_t((c << 1) ^ 0x07) : uint8_t(c << 1); }
    return c;
}
struct FlacCrc16 { uint16_t t[256]; FlacCrc16() { for (int i = 0; i < 256; i++) { uint16_t c = uint16_t(i << 8); for (int b = 0; b < 8; b++) c = (c & 0x8000) ? uint16_t((c << 1) ^ 0x8005) : uint16_t(c << 1); t[i] = c; } } };
static inline uint16_t flac_crc16(const uint8_t* p, size_t n) {
    // (made once, by whichever thread gets here first: with a plain flag, two clips saving at once could use a table not filled in yet -
    // frames with a wrong checksum, which players drop)
    static const FlacCrc16 crc; const uint16_t* t = crc.t;
    uint16_t c = 0;
    for (size_t i = 0; i < n; i++) c = uint16_t((c << 8) ^ t[(c >> 8) ^ p[i]]);
    return c;
}

// the difference of order O at x[i] (one loop per order, nothing to decide inside: the compiler does 4 to 8 samples at a time)
template <int O> static inline int32_t flac_diff(const int32_t* x) {
    if (O == 0) return x[0]; if (O == 1) return x[0] - x[-1]; if (O == 2) return x[0] - 2 * x[-1] + x[-2];
    if (O == 3) return x[0] - 3 * x[-1] + 3 * x[-2] - x[-3]; return x[0] - 4 * x[-1] + 6 * x[-2] - 4 * x[-3] + x[-4];
}
template <int O> static inline void flac_res(const int32_t* x, int n, int32_t* r) { for (int i = O; i < n; i++) r[i] = flac_diff<O>(x + i); }
template <int O> static inline uint64_t flac_abs(const int32_t* x, int n) {
    uint64_t s = 0;
    for (int i = O; i < n;) { const int e = i + 1024 < n ? i + 1024 : n; uint32_t p = 0; for (; i < e; i++) { const int32_t d = flac_diff<O>(x + i); p += (uint32_t)(d < 0 ? -d : d); } s += p; }   // (1024 x 2^21 fits 32 bits)
    return s;
}
static inline void flac_residual(const int32_t* x, int n, int order, int32_t* r) {
    switch (order) { case 0: flac_res<0>(x, n, r); break; case 1: flac_res<1>(x, n, r); break; case 2: flac_res<2>(x, n, r); break; case 3: flac_res<3>(x, n, r); break; default: flac_res<4>(x, n, r); }
}
static inline uint64_t flac_abs_sum(const int32_t* x, int n, int order) {
    switch (order) { case 0: return flac_abs<0>(x, n); case 1: return flac_abs<1>(x, n); case 2: return flac_abs<2>(x, n); case 3: return flac_abs<3>(x, n); default: return flac_abs<4>(x, n); }
}
// best fixed order (by abs residual sum) -> returns order, writes cost
static inline int flac_best_order(const int32_t* x, int n, uint64_t& cost) {
    int best = 0; cost = UINT64_MAX;
    for (int o = 0; o <= 4 && o < n; o++) { uint64_t c = flac_abs_sum(x, n, o); if (c < cost) { cost = c; best = o; } }
    return best;
}

struct FlacBuf { std::vector<int32_t> r; std::vector<uint64_t> cur, fine; };   // (kept between frames: nothing allocated per frame)
// known: the best order, when stereo already worked it out (-1: not)
static inline void flac_subframe(FlacBW& bw, const int32_t* x, int n, int bps, FlacBuf& t, int known = -1) {
    bool constant = true;
    for (int i = 1; i < n; i++) if (x[i] != x[0]) { constant = false; break; }
    if (constant) { bw.put(0, 8); bw.put((uint32_t)x[0], bps); return; }
    uint64_t c; const int order = known >= 0 ? known : flac_best_order(x, n, c);
    t.r.resize(n); int32_t* r = t.r.data();
    flac_residual(x, n, order, r);
    for (int i = order; i < n; i++) r[i] = (int32_t)(((uint32_t)r[i] << 1) ^ (uint32_t)(r[i] >> 31));   // signed -> 0, -1, 1, -2 .. as 0, 1, 2, 3 ..
    const uint32_t* z = (const uint32_t*)r;
    // partition sums at the finest usable order
    int maxP = 0;
    while (maxP < 8 && (n % (2 << maxP)) == 0 && (n >> (maxP + 1)) > order) maxP++;
    std::vector<uint64_t>& sum = t.fine; sum.assign((size_t)1 << maxP, 0);
    const int plen = n >> maxP;
    for (int q = 0; q < (1 << maxP); q++) { uint64_t a = 0; const int e = q == (1 << maxP) - 1 ? n : (q + 1) * plen; for (int i = q ? q * plen : order; i < e; i++) a += z[i]; sum[q] = a; }
    auto bestK = [](uint64_t S, uint64_t cnt, uint64_t& bits) {
        int bk = 0; bits = UINT64_MAX;
        for (int k = 0; k <= 14; k++) { uint64_t b = cnt * (k + 1) + (S >> k); if (b < bits) { bits = b; bk = k; } else if (b > bits) break; }   // (one minimum: up again is past it)
        return bk;
    };
    int bestP = 0; uint64_t bestBits = UINT64_MAX;
    std::vector<uint64_t>& cur = t.cur; cur = sum;
    for (int p = maxP; p >= 0; p--) {
        uint64_t tot = 0; int parts = 1 << p, len = n >> p;
        for (int q = 0; q < parts; q++) { uint64_t b; bestK(cur[q], (uint64_t)(len - (q == 0 ? order : 0)), b); tot += b + 4; }
        if (tot < bestBits) { bestBits = tot; bestP = p; }
        if (p) { for (int q = 0; q < parts / 2; q++) cur[q] = cur[2 * q] + cur[2 * q + 1]; cur.resize(parts / 2); }
    }
    if (bestBits + 6 + (uint64_t)order * bps >= (uint64_t)n * bps) { // verbatim is smaller
        bw.room((size_t)n * 3); bw.put(2, 8);
        for (int i = 0; i < n; i++) bw.put((uint32_t)x[i], bps);
        return;
    }
    bw.room((size_t)(bestBits / 8) + (size_t)n * 3 + 64);
    bw.put((uint32_t)(0x08 | order) << 1, 8);           // 0 | 001xxx | 0
    for (int i = 0; i < order; i++) bw.put((uint32_t)x[i], bps);
    bw.put(0, 2); bw.put((uint32_t)bestP, 4);
    int parts = 1 << bestP, len = n >> bestP;
    const int per = maxP - bestP;                             // finest partitions in each of the chosen ones
    for (int q = 0; q < parts; q++) {
        int beg = q * len + (q == 0 ? order : 0), end = (q + 1) * len;
        uint64_t S = 0; for (int f = q << per; f < (q + 1) << per; f++) S += sum[f];
        uint64_t b; const int k = bestK(S, (uint64_t)(end - beg), b);
        bw.put((uint32_t)k, 4);
        for (int i = beg; i < end; i++) {
            const uint32_t u = z[i], hi = u >> k;
            if (hi + 1 + k <= 31) bw.put((1u << k) | (u & ((1u << k) - 1)), (int)hi + 1 + k);   // the zeros, the one and the low bits at once
            else { bw.unary(hi); bw.put(u & ((1u << k) - 1), k); }
        }
    }
}

// Encode one frame from interleaved s16. n <= 65536. frameNum = index of this frame (fixed 4096 blocking).
static inline void flac_frame(std::vector<uint8_t>& out, const int16_t* pcm, int n, int ch, uint32_t frameNum, int rate = 0) {
    out.clear();
    static thread_local std::vector<std::vector<int32_t>> c; static thread_local std::vector<int32_t> side, mid; static thread_local FlacBuf t;
    if ((int)c.size() < ch) c.resize(ch); for (int k = 0; k < ch; k++) c[k].resize(n);
    for (int i = 0; i < n; i++) for (int k = 0; k < ch; k++) c[k][i] = pcm[(size_t)i * ch + k];
    int assign = ch - 1;
    int ol = -1, or_ = -1, os = -1, om = -1;
    if (ch == 2) {
        side.resize(n); mid.resize(n);
        for (int i = 0; i < n; i++) { side[i] = c[0][i] - c[1][i]; mid[i] = (c[0][i] + c[1][i]) >> 1; }
        uint64_t cl, cr, cs, cm;
        ol = flac_best_order(c[0].data(), n, cl); or_ = flac_best_order(c[1].data(), n, cr);
        os = flac_best_order(side.data(), n, cs); om = flac_best_order(mid.data(), n, cm);
        uint64_t lr = cl + cr, ls = cl + cs, rs = cr + cs, ms = cm + cs, m = std::min(std::min(lr, ls), std::min(rs, ms));
        assign = m == lr ? 1 : m == ms ? 10 : m == ls ? 8 : 9;
    }
    // header
    uint8_t h[16]; int hl = 0;
    h[hl++] = 0xFF; h[hl++] = 0xF8;
    bool odd = n != 4096;
    int rc = rate == 44100 ? 9 : rate == 48000 ? 10 : rate == 96000 ? 11 : rate == 32000 ? 8 : rate == 88200 ? 1 : rate == 192000 ? 3 :
             rate == 16000 ? 5 : rate == 22050 ? 6 : rate == 24000 ? 7 : rate == 8000 ? 4 : 0;   // explicit rate code when standard
    h[hl++] = uint8_t(((odd ? 7 : 12) << 4) | rc);      // block size code | sample rate
    h[hl++] = uint8_t((assign << 4) | (4 << 1));        // channels | 16-bit
    uint32_t v = frameNum;                              // UTF-8 style frame number
    if (v < 0x80) h[hl++] = uint8_t(v);
    else {
        int bytes = v < 0x800 ? 2 : v < 0x10000 ? 3 : v < 0x200000 ? 4 : v < 0x4000000 ? 5 : 6;
        h[hl++] = uint8_t((0xFF00 >> bytes) | (v >> (6 * (bytes - 1))));
        for (int b = bytes - 2; b >= 0; b--) h[hl++] = uint8_t(0x80 | ((v >> (6 * b)) & 0x3F));
    }
    if (odd) { h[hl++] = uint8_t((n - 1) >> 8); h[hl++] = uint8_t(n - 1); }
    h[hl] = flac_crc8(h, hl); hl++;
    out.insert(out.end(), h, h + hl);
    { FlacBW bw(out, (size_t)n * ch * 2 + 256);
      if (ch != 2) { for (int k = 0; k < ch; k++) flac_subframe(bw, c[k].data(), n, 16, t); }
      else if (assign == 1) { flac_subframe(bw, c[0].data(), n, 16, t, ol); flac_subframe(bw, c[1].data(), n, 16, t, or_); }
      else if (assign == 8) { flac_subframe(bw, c[0].data(), n, 16, t, ol); flac_subframe(bw, side.data(), n, 17, t, os); }
      else if (assign == 9) { flac_subframe(bw, side.data(), n, 17, t, os); flac_subframe(bw, c[1].data(), n, 16, t, or_); }
      else { flac_subframe(bw, mid.data(), n, 16, t, om); flac_subframe(bw, side.data(), n, 17, t, os); }
      bw.align(); }
    uint16_t crc = flac_crc16(out.data(), out.size());
    out.push_back(uint8_t(crc >> 8)); out.push_back(uint8_t(crc));
}

// "fLaC" + STREAMINFO (last metadata block): Matroska A_FLAC CodecPrivate / start of a .flac file
static inline std::vector<uint8_t> flac_header(int rate, int ch, uint64_t total) {
    std::vector<uint8_t> o = {'f', 'L', 'a', 'C', 0x80, 0x00, 0x00, 34};
    { FlacBW bw(o);
    bw.put(4096, 16); bw.put(4096, 16); bw.put(0, 24); bw.put(0, 24);
    bw.put((uint32_t)rate, 20); bw.put((uint32_t)ch - 1, 3); bw.put(15, 5);
    bw.put(uint32_t(total >> 32) & 0xF, 4); bw.put(uint32_t(total), 32);
    for (int i = 0; i < 4; i++) bw.put(0, 32);           // MD5 unknown
    }
    return o;
}
