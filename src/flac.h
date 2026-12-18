// flac.h - tiny lossless FLAC encoder (fixed predictors + partitioned Rice + stereo decorrelation). 16-bit PCM.
#pragma once
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <algorithm>

struct FlacBW {
    std::vector<uint8_t>& o; uint64_t acc = 0; int n = 0;
    explicit FlacBW(std::vector<uint8_t>& out) : o(out) {}
    void put(uint32_t v, int bits) {
        if (!bits) return;
        acc = (acc << bits) | (bits == 32 ? v : (v & ((1u << bits) - 1)));
        n += bits;
        while (n >= 8) { n -= 8; o.push_back(uint8_t(acc >> n)); }
    }
    void unary(uint32_t q) { while (q >= 31) { put(0, 31); q -= 31; } put(1, (int)q + 1); }
    void align() { if (n) put(0, 8 - n); }
};

static inline uint8_t flac_crc8(const uint8_t* p, size_t n) {
    uint8_t c = 0;
    for (size_t i = 0; i < n; i++) { c ^= p[i]; for (int b = 0; b < 8; b++) c = (c & 0x80) ? uint8_t((c << 1) ^ 0x07) : uint8_t(c << 1); }
    return c;
}
static inline uint16_t flac_crc16(const uint8_t* p, size_t n) {
    static uint16_t t[256]; static bool init = false;
    if (!init) { for (int i = 0; i < 256; i++) { uint16_t c = uint16_t(i << 8); for (int b = 0; b < 8; b++) c = (c & 0x8000) ? uint16_t((c << 1) ^ 0x8005) : uint16_t(c << 1); t[i] = c; } init = true; }
    uint16_t c = 0;
    for (size_t i = 0; i < n; i++) c = uint16_t((c << 8) ^ t[(c >> 8) ^ p[i]]);
    return c;
}

static inline void flac_residual(const int32_t* x, int n, int order, int32_t* r) {
    for (int i = order; i < n; i++) {
        switch (order) {
        case 0: r[i] = x[i]; break;
        case 1: r[i] = x[i] - x[i - 1]; break;
        case 2: r[i] = x[i] - 2 * x[i - 1] + x[i - 2]; break;
        case 3: r[i] = x[i] - 3 * x[i - 1] + 3 * x[i - 2] - x[i - 3]; break;
        default: r[i] = x[i] - 4 * x[i - 1] + 6 * x[i - 2] - 4 * x[i - 3] + x[i - 4]; break;
        }
    }
}
static inline uint64_t flac_abs_sum(const int32_t* x, int n, int order) {
    uint64_t s = 0;
    for (int i = order; i < n; i++) {
        int32_t r;
        switch (order) {
        case 0: r = x[i]; break;
        case 1: r = x[i] - x[i - 1]; break;
        case 2: r = x[i] - 2 * x[i - 1] + x[i - 2]; break;
        case 3: r = x[i] - 3 * x[i - 1] + 3 * x[i - 2] - x[i - 3]; break;
        default: r = x[i] - 4 * x[i - 1] + 6 * x[i - 2] - 4 * x[i - 3] + x[i - 4]; break;
        }
        s += (uint64_t)std::abs(r);
    }
    return s;
}
// best fixed order (by abs residual sum) -> returns order, writes cost
static inline int flac_best_order(const int32_t* x, int n, uint64_t& cost) {
    int best = 0; cost = UINT64_MAX;
    for (int o = 0; o <= 4 && o < n; o++) { uint64_t c = flac_abs_sum(x, n, o); if (c < cost) { cost = c; best = o; } }
    return best;
}

static inline void flac_subframe(FlacBW& bw, const int32_t* x, int n, int bps) {
    bool constant = true;
    for (int i = 1; i < n; i++) if (x[i] != x[0]) { constant = false; break; }
    if (constant) { bw.put(0, 8); bw.put((uint32_t)x[0], bps); return; }
    uint64_t c; int order = flac_best_order(x, n, c);
    std::vector<int32_t> r(n);
    flac_residual(x, n, order, r.data());
    // partition sums at the finest usable order
    int maxP = 0;
    while (maxP < 8 && (n % (2 << maxP)) == 0 && (n >> (maxP + 1)) > order) maxP++;
    std::vector<uint64_t> sum((size_t)1 << maxP, 0);
    int plen = n >> maxP;
    for (int i = order; i < n; i++) { uint32_t u = (uint32_t)(r[i] << 1) ^ (uint32_t)(r[i] >> 31); sum[i / plen] += u; }
    auto bestK = [](uint64_t S, uint64_t cnt, uint64_t& bits) {
        int bk = 0; bits = UINT64_MAX;
        for (int k = 0; k <= 14; k++) { uint64_t b = cnt * (k + 1) + (S >> k); if (b < bits) { bits = b; bk = k; } }
        return bk;
    };
    int bestP = 0; uint64_t bestBits = UINT64_MAX;
    std::vector<uint64_t> cur = sum;
    for (int p = maxP; p >= 0; p--) {
        uint64_t tot = 0; int parts = 1 << p, len = n >> p;
        for (int q = 0; q < parts; q++) { uint64_t b; bestK(cur[q], (uint64_t)(len - (q == 0 ? order : 0)), b); tot += b + 4; }
        if (tot < bestBits) { bestBits = tot; bestP = p; }
        if (p) { for (int q = 0; q < parts / 2; q++) cur[q] = cur[2 * q] + cur[2 * q + 1]; cur.resize(parts / 2); }
    }
    if (bestBits + 6 + (uint64_t)order * bps >= (uint64_t)n * bps) { // verbatim is smaller
        bw.put(2, 8);
        for (int i = 0; i < n; i++) bw.put((uint32_t)x[i], bps);
        return;
    }
    bw.put((uint32_t)(0x08 | order) << 1, 8);           // 0 | 001xxx | 0
    for (int i = 0; i < order; i++) bw.put((uint32_t)x[i], bps);
    bw.put(0, 2); bw.put((uint32_t)bestP, 4);
    int parts = 1 << bestP, len = n >> bestP;
    std::vector<uint64_t> ps(parts, 0);
    for (int i = order; i < n; i++) { uint32_t u = (uint32_t)(r[i] << 1) ^ (uint32_t)(r[i] >> 31); ps[i / len] += u; }
    for (int q = 0; q < parts; q++) {
        int beg = q * len + (q == 0 ? order : 0), end = (q + 1) * len;
        uint64_t b; int k = bestK(ps[q], (uint64_t)(end - beg), b);
        bw.put((uint32_t)k, 4);
        for (int i = beg; i < end; i++) {
            uint32_t u = (uint32_t)(r[i] << 1) ^ (uint32_t)(r[i] >> 31);
            bw.unary(u >> k);
            bw.put(u & ((1u << k) - 1), k);
        }
    }
}

// Encode one frame from interleaved s16. n <= 65536. frameNum = index of this frame (fixed 4096 blocking).
static inline void flac_frame(std::vector<uint8_t>& out, const int16_t* pcm, int n, int ch, uint32_t frameNum, int rate = 0) {
    out.clear();
    std::vector<std::vector<int32_t>> c(ch, std::vector<int32_t>(n));
    for (int i = 0; i < n; i++) for (int k = 0; k < ch; k++) c[k][i] = pcm[(size_t)i * ch + k];
    int assign = ch - 1;
    std::vector<int32_t> side, mid;
    if (ch == 2) {
        side.resize(n); mid.resize(n);
        for (int i = 0; i < n; i++) { side[i] = c[0][i] - c[1][i]; mid[i] = (c[0][i] + c[1][i]) >> 1; }
        uint64_t cl, cr, cs, cm;
        flac_best_order(c[0].data(), n, cl); flac_best_order(c[1].data(), n, cr);
        flac_best_order(side.data(), n, cs); flac_best_order(mid.data(), n, cm);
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
    FlacBW bw(out);
    if (assign == 1 || ch != 2) { for (int k = 0; k < ch; k++) flac_subframe(bw, c[k].data(), n, 16); }
    else if (assign == 8) { flac_subframe(bw, c[0].data(), n, 16); flac_subframe(bw, side.data(), n, 17); }
    else if (assign == 9) { flac_subframe(bw, side.data(), n, 17); flac_subframe(bw, c[1].data(), n, 16); }
    else { flac_subframe(bw, mid.data(), n, 16); flac_subframe(bw, side.data(), n, 17); }
    bw.align();
    uint16_t crc = flac_crc16(out.data(), out.size());
    out.push_back(uint8_t(crc >> 8)); out.push_back(uint8_t(crc));
}

// "fLaC" + STREAMINFO (last metadata block): Matroska A_FLAC CodecPrivate / start of a .flac file
static inline std::vector<uint8_t> flac_header(int rate, int ch, uint64_t total) {
    std::vector<uint8_t> o = {'f', 'L', 'a', 'C', 0x80, 0x00, 0x00, 34};
    FlacBW bw(o);
    bw.put(4096, 16); bw.put(4096, 16); bw.put(0, 24); bw.put(0, 24);
    bw.put((uint32_t)rate, 20); bw.put((uint32_t)ch - 1, 3); bw.put(15, 5);
    bw.put(uint32_t(total >> 32) & 0xF, 4); bw.put(uint32_t(total), 32);
    for (int i = 0; i < 4; i++) bw.put(0, 32);           // MD5 unknown
    return o;
}
