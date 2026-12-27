#pragma once
// Undoes gen_ptx.py's packing of the GPU code: 4 bytes of size, 4 of CRC-32, then a raw deflate stream (RFC 1951). The code for each
// NVIDIA generation packs to a quarter; only the one this GPU needs is opened, when a blur starts.
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

struct Unpack {
    const uint8_t* p; const uint8_t* e; uint64_t v = 0; int n = 0; bool bad = false;
    uint16_t lit[1 << 15], dist[1 << 15];                               // by the next 15 bits: symbol << 4 | its length (0: no such code)
    int over = 0;                                                       // bytes asked for past the end
    void fill() { while (n <= 48) { if (p < e) v |= (uint64_t)*p++ << n; else if (++over > 16) bad = true; n += 8; } }
    uint32_t bits(int k) { fill(); const uint32_t r = (uint32_t)(v & ((1ull << k) - 1)); v >>= k; n -= k; return r; }
    static bool table(uint16_t* t, const uint8_t* len, int count) {
        int c[16] = {}, next[16] = {}, code = 0; for (int i = 0; i < count; i++) c[len[i]]++;
        c[0] = 0; for (int l = 1; l < 16; l++) { code = (code + c[l - 1]) << 1; next[l] = code; if (code + c[l] > 1 << l) return false; }
        memset(t, 0, sizeof(uint16_t) << 15);
        for (int i = 0; i < count; i++) if (const int l = len[i]) {
            int r = 0; const int q = next[l]++; for (int b = 0; b < l; b++) if (q >> b & 1) r |= 1 << (l - 1 - b);   // (codes come highest bit first)
            for (int k = r; k < 1 << 15; k += 1 << l) t[k] = (uint16_t)(i << 4 | l);
        }
        return true;
    }
    int sym(const uint16_t* t) { fill(); const uint16_t s = t[v & 0x7FFF]; if (!s) { bad = true; return 0; } v >>= s & 15; n -= s & 15; return s >> 4; }
    // false: damaged (out is then not to be used)
    bool inflate(uint8_t* o, size_t size) {
        static const uint16_t lb[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258}, db[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
        static const uint8_t lx[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0}, dx[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13}, order[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
        size_t at = 0;
        for (bool last = false; !last && !bad;) {
            last = bits(1) != 0; const int kind = (int)bits(2);
            if (kind == 0) {
                bits(n & 7); const uint32_t k = bits(16), nk = bits(16); if ((k ^ nk) != 0xFFFF || k > size - at) return false;
                for (uint32_t i = 0; i < k; i++) o[at++] = (uint8_t)bits(8);
                continue;
            }
            uint8_t len[320] = {}; int nl = 288, nd = 30;
            if (kind == 1) { for (int i = 0; i < 288; i++) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8; for (int i = 0; i < 30; i++) len[288 + i] = 5; }
            else if (kind == 2) {
                nl = (int)bits(5) + 257; nd = (int)bits(5) + 1; const int nc = (int)bits(4) + 4; if (nl > 286 || nd > 30) return false;
                uint8_t cl[19] = {}; for (int i = 0; i < nc; i++) cl[order[i]] = (uint8_t)bits(3);
                if (!table(lit, cl, 19)) return false;
                for (int i = 0; i < nl + nd && !bad;) {
                    const int s = sym(lit); if (s < 16) { len[i++] = (uint8_t)s; continue; }
                    if (s == 16 && !i) return false; const uint8_t w = s == 16 ? len[i - 1] : 0; int k = s == 16 ? 3 + (int)bits(2) : s == 17 ? 3 + (int)bits(3) : 11 + (int)bits(7);
                    if (i + k > nl + nd) return false; while (k--) len[i++] = w;
                }
            } else return false;
            if (bad || !table(lit, len, nl) || !table(dist, len + nl, nd)) return false;
            for (;;) {
                int s = sym(lit); if (bad) return false;
                if (s < 256) { if (at >= size) return false; o[at++] = (uint8_t)s; continue; }
                if (s == 256) break; if ((s -= 257) >= 29) return false;
                const size_t k = lb[s] + bits(lx[s]); const int d = sym(dist); if (bad || d >= 30) return false; const size_t back = db[d] + bits(dx[d]);
                if (back > at || k > size - at) return false;
                for (size_t i = 0; i < k; i++, at++) o[at] = o[at - back];
            }
        }
        return !bad && at == size && over * 8 <= n;
    }
};
// empty: damaged. A 0 is put after what's in it, so that text is a string too
static inline std::vector<uint8_t> unpack(const uint8_t* d, size_t len) {
    std::vector<uint8_t> o; if (len < 9) return o; uint32_t size, crc; memcpy(&size, d, 4); memcpy(&crc, d + 4, 4); if (size > 64u << 20) return o;
    o.resize((size_t)size + 1); auto u = std::unique_ptr<Unpack>(new Unpack()); u->p = d + 8; u->e = d + len;
    if (!u->inflate(o.data(), size)) { o.clear(); return o; }
    uint32_t t[256], c = ~0u; for (uint32_t i = 0; i < 256; i++) { uint32_t r = i; for (int k = 0; k < 8; k++) r = r >> 1 ^ (r & 1 ? 0xEDB88320u : 0); t[i] = r; }
    for (size_t i = 0; i < size; i++) c = c >> 8 ^ t[(c ^ o[i]) & 255];
    if (~c != crc) o.clear();
    return o;
}
