// interp_core.h - motion-compensated frame interpolation + Blur-style accumulation.
// Every function here is compiled three ways: as plain C++ (CPU backend / tests), as CUDA device code (NVIDIA: PTX) and as HIP
// device code (AMD: code objects for each Radeon generation).
// NV12 frames: Y plane (w x h, pitch p), then interleaved UV plane (w x h/2, pitch p) at Y + p*h.
// What everything here relies on:
//  - Motion is in full-size pixels per pair of frames. The forward field is on A's 8x8 blocks and points to B, the backward field on B's
//    and points to A. A thing seen at x in A is at x + v in B; at instant t (0 = A, 1 = B) at x + t v. Drawing pixel x at t reads A at
//    x - t v and B at x + (1 - t) v, weighted 1 - t and t.
//  - A match is real when the round trip A -> B -> A misses by no more than max(2 px, 10%) (ic_occ_fill_block, ic_mv_tol).
//  - The shutter is a list of time ranges with weights that add up to 1, per pair (ic_sublist); sampling finer never changes the sum.
//  - Blending is on the stored values, as Blur does; in light only when the config says so (sl->lin, rgbGamma).
//  - Reads outside the picture are clamped to its edge, and a thing's own mask is 0 there.
//  - One GPU queue: work runs in the order it was given; only copies back to the CPU have a fence each (fieldCopy / fieldRead).
#pragma once
#if defined(__CUDA__) || defined(__CUDACC__) || defined(__HIP__)
#define IC_HD __device__
#else
#define IC_HD inline
#include <cstdint>
#include <cstring>
#endif

typedef unsigned char ic_u8;

// sharp detail (Auto blur): luma sampled with Catmull-Rom (bicubic) instead of bilinear in the warps (ic_bilin4). A global switch
// so every warp honours it without passing it down: the GPU's is a constant set before each blending pass (CudaBackend::synth),
// the CPU's a plain variable (CpuBackend::synth).
#if defined(__CUDA__) || defined(__CUDACC__) || defined(__HIP__)
extern "C" { __attribute__((constant)) int ic_g_sharp = 0; }
#else
inline int ic_g_sharp = 0;
#endif

#ifndef IC_ATOM_MAX
#define IC_ATOM_MAX(p, v) do { unsigned o_ = __atomic_load_n((p), __ATOMIC_RELAXED); while (o_ < (v) && !__atomic_compare_exchange_n((p), &o_, (v), true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {} } while (0)
#endif
IC_HD int ic_clampi(int v, int a, int b) { return v < a ? a : v > b ? b : v; }
IC_HD int ic_min2(int a, int b) { return a < b ? a : b; }
IC_HD int ic_max2(int a, int b) { return a > b ? a : b; }
IC_HD float ic_clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }
IC_HD int ic_absi(int v) { return v < 0 ? -v : v; }
IC_HD float ic_absf(float v) { return v < 0 ? -v : v; }
IC_HD float ic_maxf(float a, float b) { return a > b ? a : b; }
IC_HD float ic_minf(float a, float b) { return a < b ? a : b; }
IC_HD float ic_floorf(float v) { return __builtin_floorf(v); }
IC_HD float ic_sqrtf(float v) { return __builtin_sqrtf(v); }
// sin / cos for small angles (|x| <= ~1.5, a camera turn per frame): Taylor to x^11, ~1e-7 - no math library on the GPU side
IC_HD void ic_sincos_small(float x, float* sn, float* cs) {
    float x2 = x * x;
    *sn = x * (1.f - x2 / 6.f * (1.f - x2 / 20.f * (1.f - x2 / 42.f * (1.f - x2 / 72.f * (1.f - x2 / 110.f)))));
    *cs = 1.f - x2 / 2.f * (1.f - x2 / 12.f * (1.f - x2 / 30.f * (1.f - x2 / 56.f * (1.f - x2 / 90.f * (1.f - x2 / 132.f)))));
}

// bilinear sample of an 8-bit plane with edge clamping
IC_HD float ic_bilin(const ic_u8* p, int pitch, int w, int h, float x, float y) {
    x = ic_clampf(x, 0.f, (float)(w - 1)); y = ic_clampf(y, 0.f, (float)(h - 1));
    int x0 = (int)x, y0 = (int)y, x1 = x0 + 1 < w ? x0 + 1 : x0, y1 = y0 + 1 < h ? y0 + 1 : y0;
    float fx = x - x0, fy = y - y0;
    float a = p[y0 * pitch + x0], b = p[y0 * pitch + x1], c = p[y1 * pitch + x0], d = p[y1 * pitch + x1];
    return (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fy;
}
// bilinear sample of one component of the interleaved UV plane (cw x ch chroma pixels)
IC_HD float ic_bilinUV(const ic_u8* uv, int pitch, int cw, int ch, float x, float y, int comp) {
    x = ic_clampf(x, 0.f, (float)(cw - 1)); y = ic_clampf(y, 0.f, (float)(ch - 1));
    int x0 = (int)x, y0 = (int)y, x1 = x0 + 1 < cw ? x0 + 1 : x0, y1 = y0 + 1 < ch ? y0 + 1 : y0;
    float fx = x - x0, fy = y - y0;
    float a = uv[y0 * pitch + 2 * x0 + comp], b = uv[y0 * pitch + 2 * x1 + comp], c = uv[y1 * pitch + 2 * x0 + comp], d = uv[y1 * pitch + 2 * x1 + comp];
    return (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fy;
}

// both chroma values at once: a U V pair is one 16-bit read (rows start at even addresses), 4 reads instead of 8
IC_HD void ic_bilinUV2(const ic_u8* uv, int pitch, int cw, int ch, float x, float y, float* o) {
    x = ic_clampf(x, 0.f, (float)(cw - 1)); y = ic_clampf(y, 0.f, (float)(ch - 1));
    const int x0 = (int)x, y0 = (int)y, x1 = x0 + 1 < cw ? x0 + 1 : x0, y1 = y0 + 1 < ch ? y0 + 1 : y0; const float fx = x - x0, fy = y - y0;
    const unsigned short* r0 = (const unsigned short*)(uv + y0 * pitch); const unsigned short* r1 = (const unsigned short*)(uv + y1 * pitch);
    const unsigned A = r0[x0], B = r0[x1], C = r1[x0], D = r1[x1];
    for (int k = 0; k < 2; k++) { const float a = (float)(A >> (8 * k) & 255u), b = (float)(B >> (8 * k) & 255u), c = (float)(C >> (8 * k) & 255u), d = (float)(D >> (8 * k) & 255u);
        o[k] = (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fy; }
}
// at least 5 pixels from q on, in the low bytes: two aligned 32-bit reads (a GPU fetches a byte at the price of a word). Frame rows are
// padded to a multiple of 4, so the words never leave the row
IC_HD unsigned long long ic_px5(const ic_u8* q) {
    const unsigned k = (unsigned)((unsigned long long)q & 3ull); const unsigned* a = (const unsigned*)(q - k);
    return ((unsigned long long)a[0] | (unsigned long long)a[1] << 32) >> (8u * k);
}
// eight pixels in a row from q (three words)
IC_HD unsigned long long ic_px8(const ic_u8* q) {
    const unsigned k = (unsigned)((unsigned long long)q & 3ull); const unsigned* a = (const unsigned*)(q - k);
    const unsigned long long v = ((unsigned long long)a[0] | (unsigned long long)a[1] << 32) >> (8u * k);
    return k ? v | (unsigned long long)a[2] << (64u - 8u * k) : v;
}
// (these two where every row starts on a multiple of eight: w is one)
IC_HD unsigned long long ic_ld8(const ic_u8* p) {
#ifdef __CUDA_ARCH__
    return *(const unsigned long long*)p;
#else
    unsigned long long v; memcpy(&v, p, 8); return v;
#endif
}
IC_HD void ic_st8(ic_u8* p, unsigned long long v) {
#ifdef __CUDA_ARCH__
    *(unsigned long long*)p = v;
#else
    memcpy(p, &v, 8);
#endif
}
IC_HD void ic_st44(ic_u8* p, unsigned long long v) { ((unsigned*)p)[0] = (unsigned)v; ((unsigned*)p)[1] = (unsigned)(v >> 32); }   // ... on a multiple of four
// ---- 2x downsample (box), one destination pixel
IC_HD void ic_down(const ic_u8* s, int sp, int sw, int sh, ic_u8* d, int dp, int x, int y) {
    int x0 = ic_clampi(2 * x, 0, sw - 1), x1 = ic_clampi(2 * x + 1, 0, sw - 1), y0 = ic_clampi(2 * y, 0, sh - 1), y1 = ic_clampi(2 * y + 1, 0, sh - 1);
    d[y * dp + x] = (ic_u8)((s[y0 * sp + x0] + s[y0 * sp + x1] + s[y1 * sp + x0] + s[y1 * sp + x1] + 2) >> 2);
}

// ---- static overlay detector state (see ic_ovl_count): per-pixel planes, per-block motion context, per-tile flags
typedef unsigned long long ic_sz;
IC_HD int ic_ovl_tw(int w) { return (w + 31) / 32; }
IC_HD int ic_ovl_th(int h) { return (h + 31) / 32; }
IC_HD ic_sz ic_al16(ic_sz v) { return (v + 15) & ~(ic_sz)15; }
// [C u8 constant-overlay evidence][P u8 last mask][Q u8 this pair's findings][of the box round the centre: AI s8 alpha*100][BI s16 beta*8]
// [S 6 float planes: least-squares sums, of that box too (ic_ovl_centre)][context: 3 short per 8x8 block]
// [flags: 1 byte per 32x32 tile][the HUD's edges, see ic_hud_edge_px: gradient x, y (s8, half), travel (u8)]
IC_HD int ic_ovl_rx(int w) { return w / 12 > 64 ? w / 12 : 64; }
IC_HD int ic_ovl_ry(int h) { return h / 8 > 64 ? h / 8 : 64; }
IC_HD ic_sz ic_ovl_SN(int w, int h) { return (ic_sz)(2 * ic_ovl_rx(w) + 1) * (2 * ic_ovl_ry(h) + 1); }                          // pixels of that box
IC_HD ic_sz ic_ovl_so(int w, int h, int x, int y) { return (ic_sz)(y - h / 2 + ic_ovl_ry(h)) * (2 * ic_ovl_rx(w) + 1) + (x - w / 2 + ic_ovl_rx(w)); }   // ... and one's place in it
IC_HD ic_sz ic_ovl_off_AI(int w, int h) { return ic_al16((ic_sz)w * h * 3); }
IC_HD ic_sz ic_ovl_off_BI(int w, int h) { return ic_al16(ic_ovl_off_AI(w, h) + ic_ovl_SN(w, h)); }
IC_HD ic_sz ic_ovl_off_S(int w, int h) { return ic_al16(ic_ovl_off_BI(w, h) + ic_ovl_SN(w, h) * 2); }
IC_HD ic_sz ic_ovl_off_ctx(int w, int h) { return ic_ovl_off_S(w, h) + ic_ovl_SN(w, h) * 24; }
IC_HD ic_sz ic_ovl_off_pf(int w, int h) { return ic_al16(ic_ovl_off_ctx(w, h) + (ic_sz)((w + 7) / 8) * ((h + 7) / 8) * 6); }
IC_HD ic_sz ic_hud_off_g(int w, int h) { return ic_al16(ic_ovl_off_pf(w, h) + (ic_sz)ic_ovl_tw(w) * ic_ovl_th(h)); }
IC_HD ic_sz ic_hud_off_mv(int w, int h) { return ic_al16(ic_hud_off_g(w, h) + (ic_sz)w * h * 3); }
IC_HD ic_sz ic_hud_off_rate(int w, int h) { return ic_al16(ic_hud_off_mv(w, h) + (ic_sz)((w + 7) / 8) * ((h + 7) / 8)); }
IC_HD ic_sz ic_ovl_off_ref(int w, int h) { return ic_hud_off_rate(w, h) + 16; }
IC_HD ic_sz ic_ovl_state_bytes(int w, int h) { return ic_al16(ic_ovl_off_ref(w, h) + (ic_sz)w * h); }
// how fast frames follow each other: 4 = 60 a second or fewer, 16 = 240. And how long what stands still has to do so to be the HUD's: a frame or two,
// but where something moved on its own just now (the mv plane, by blocks: ic_ovl_ctx_block) as long as those would last at 60 a second - at 240
// whoever turns round stands still for a few as well
IC_HD int ic_hud_rate(const ic_u8* C, int w, int h) { const int q = C[ic_hud_off_rate(w, h)]; return q < 4 ? 4 : q; }
IC_HD signed char* ic_hud_g(ic_u8* C, int w, int h) { return (signed char*)(C + ic_hud_off_g(w, h)); }
IC_HD float* ic_ovl_S(ic_u8* C, int w, int h) { return (float*)(C + ic_ovl_off_S(w, h)); }
IC_HD short* ic_ovl_ctx(ic_u8* C, int w, int h) { return (short*)(C + ic_ovl_off_ctx(w, h)); }
IC_HD ic_u8* ic_ovl_pflags(ic_u8* C, int w, int h) { return C + ic_ovl_off_pf(w, h); }
// last pair's mask for the motion search, only for blocks near an overlay (tile flags); null = the plain fast path
IC_HD const ic_u8* ic_ovl_prior(const ic_u8* ovl, int w, int h, int bx, int by) {
    if (!ovl) return 0;
    int tw = ic_ovl_tw(w), th = ic_ovl_th(h);
    int tx = ic_clampi((bx * 8 + 4) >> 5, 0, tw - 1), ty = ic_clampi((by * 8 + 4) >> 5, 0, th - 1);
    return ic_ovl_pflags((ic_u8*)ovl, w, h)[ty * tw + tx] ? ovl + (ic_sz)w * h : 0;
}

// ---- block motion estimation, one 8x8 block: finds v so that A(x) ~ B(x + v).
// Candidates: parent-level vectors (x2) of this block and its 4 neighbours, zero; then a full search of +-R around the best.
// Cost = SAD + lambda * |v - predictor| (keeps the field coherent, like SVP's penalties).
// the sum of |a - b| over four bytes at once (one instruction on NVIDIA)
IC_HD int ic_sad4(unsigned a, unsigned b, int s) {
#if defined(IC_CL)                                                    // (OpenCL C: tools/gen_cl.py)
    const uchar4 d = abs_diff(as_uchar4(a), as_uchar4(b)); return s + d.x + d.y + d.z + d.w;
#elif defined(__CUDA__) && !defined(__HIP__)
    int r; __asm__("vabsdiff4.u32.u32.u32.add %0, %1, %2, %3;" : "=r"(r) : "r"(a), "r"(b), "r"(s)); return r;
#else
    for (int k = 0; k < 32; k += 8) s += ic_absi((int)(a >> k & 255u) - (int)(b >> k & 255u));
    return s;
#endif
}
IC_HD int ic_sad8(const ic_u8* A, const ic_u8* B, int p, int w, int h, int x0, int y0, int vx, int vy, int best) {
    int s = 0;
    bool inside = x0 + vx >= 0 && y0 + vy >= 0 && x0 + vx + 8 <= w && y0 + vy + 8 <= h && x0 + 8 <= w && y0 + 8 <= h;
    for (int yy = 0; yy < 8; yy++) {
        if (inside) {
            const ic_u8* a = A + (y0 + yy) * p + x0; const ic_u8* b = B + (y0 + yy + vy) * p + x0 + vx;
            const unsigned long long a4 = ic_px5(a), a8 = ic_px5(a + 4), b4 = ic_px5(b), b8 = ic_px5(b + 4);   // (whole words: 8 reads a row at most instead of 16)
            s = ic_sad4((unsigned)a8, (unsigned)b8, ic_sad4((unsigned)a4, (unsigned)b4, s));
        } else {
            int ay = ic_clampi(y0 + yy, 0, h - 1), by = ic_clampi(y0 + yy + vy, 0, h - 1);
            for (int xx = 0; xx < 8; xx++) {
                int ax = ic_clampi(x0 + xx, 0, w - 1), bx = ic_clampi(x0 + xx + vx, 0, w - 1);
                s += ic_absi((int)A[ay * p + ax] - (int)B[by * p + bx]);
            }
        }
        if (s >= best) return s;                                   // early out
    }
    return s;
}
// Same with known overlay pixels left out (HUD / crosshair pixels stay put and would vote for zero motion, or drag the
// block's motion towards them): a masked pixel in A or at its match in B costs nothing.
IC_HD int ic_sad8m(const ic_u8* A, const ic_u8* B, int p, int w, int h, int x0, int y0, int vx, int vy, int best, const ic_u8* M) {
    int s = 0;
    for (int yy = 0; yy < 8; yy++) {
        int ay = ic_clampi(y0 + yy, 0, h - 1), by = ic_clampi(y0 + yy + vy, 0, h - 1);
        for (int xx = 0; xx < 8; xx++) {
            int ax = ic_clampi(x0 + xx, 0, w - 1), bx = ic_clampi(x0 + xx + vx, 0, w - 1);
            if (M[ay * w + ax] > 100 || M[by * w + bx] > 100) continue;
            s += ic_absi((int)A[ay * p + ax] - (int)B[by * p + bx]);
        }
        if (s >= best) return s;
    }
    return s;
}
IC_HD int ic_masked_frac(const ic_u8* M, int w, int h, int x0, int y0) {   // pixels (of 64) of the block that are overlay
    int n = 0;
    for (int yy = 0; yy < 8; yy++) for (int xx = 0; xx < 8; xx++) n += M[ic_clampi(y0 + yy, 0, h - 1) * w + ic_clampi(x0 + xx, 0, w - 1)] > 100;
    return n;
}
#define IC_SADX(vx_, vy_, best_) (M ? ic_sad8m(A, B, p, w, h, x0, y0, (vx_), (vy_), (best_), M) : ic_sad8(A, B, p, w, h, x0, y0, (vx_), (vy_), (best_)))
// Temporal candidate (tf = previous frame pair's full-res field, scaled by the gap ratio ts): scrolling / panning keeps the
// same motion from frame to frame, so this stops repeating patterns (text rows, list items) from snapping to the wrong period.
#ifndef IC_WIDE_R
#define IC_WIDE_R 48                                        // wide search at the coarsest level (1/8 size): +-384 px at full size
#endif
#ifndef IC_WIDE_STEP
#define IC_WIDE_STEP 4                                      // ...every 4th position (the 1/8 picture is smooth), then settled +-2
#endif
#ifndef IC_WIDE_SAD
#define IC_WIDE_SAD 384                                     // ...only where the best nearby match is off by > 6 levels per pixel
#endif
#ifndef IC_OVL_STILLCHK
#define IC_OVL_STILLCHK 1
#endif
#include "interp_turn.h"
// how far a motion is off what's expected there: what the level below (or the last pair) says; with the view's turn known, that, or standing on the screen as a weapon does
#ifndef IC_ME_STAND
#define IC_ME_STAND 12
#endif
#ifndef IC_ME_WAYS
#define IC_ME_WAYS IC_WAYS
#endif
#ifndef IC_ME_THING
#define IC_ME_THING 4
#endif
#ifndef IC_ME_EASY
#define IC_ME_EASY 96                                      // two levels a pixel: noise
#endif
IC_HD int ic_me_off(int x, int y, int px, int py, const int* g, int known) {
    int d = ic_absi(x - px) + ic_absi(y - py); if (!known) return d; d = ic_min2(d, ic_absi(x) + ic_absi(y) + IC_ME_STAND);
    for (int k = 0; k < IC_ME_WAYS; k++) if (known >> k & 1) d = ic_min2(d, ic_absi(x - g[2 * k]) + ic_absi(y - g[2 * k + 1]) + (k ? IC_ME_THING : 0)); return d; }
// (go 1: only as far as a glance goes; false: there's more to it)
IC_HD bool ic_me_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* par, int pbw, int pbh,
                       short* out, int bw, int bx, int by, int R, int lambda,
                       const short* tf, int tbw, int tbh, int ls, float ts, int still, const ic_u8* ovl, const float* turn, int back, int go = 0) {
    const int wideOk = R >> 8 & 1, easy = R >> 9 & 1; R &= 255;      // the wide search is asked for in R's high bits (low frame-rate sources), and Fast's shortcut: what fits already isn't looked at any closer
    int x0 = bx * 8, y0 = by * 8; const ic_u8* M = ic_ovl_prior(ovl, w, h, bx, by);
    // mostly overlay: it stays put - if it really is unchanged in place (a see-through HUD panel with a cone passing behind it,
    // or the detection's margin round a panel, is not: forced still, that thing tore into squares at the panel)
    if (M && ic_masked_frac(M, w, h, x0, y0) >= 38 && (!IC_OVL_STILLCHK || ic_sad8(A, B, p, w, h, x0, y0, 0, 0, 1 << 30) <= 64 * 6)) { out[2 * (by * bw + bx)] = 0; out[2 * (by * bw + bx) + 1] = 0; return true; }
    int cx[7 + IC_WAYS], cy[7 + IC_WAYS], nc = 0;
    int px = 0, py = 0;
    if (par) {
        int pbx = ic_clampi(bx / 2, 0, pbw - 1), pby = ic_clampi(by / 2, 0, pbh - 1);
        const int ox[5] = {0, -1, 1, 0, 0}, oy[5] = {0, 0, 0, -1, 1};
        for (int i = 0; i < 5; i++) {
            int qx = ic_clampi(pbx + ox[i], 0, pbw - 1), qy = ic_clampi(pby + oy[i], 0, pbh - 1);
            cx[nc] = 2 * par[2 * (qy * pbw + qx)]; cy[nc] = 2 * par[2 * (qy * pbw + qx) + 1]; nc++;
        }
        px = cx[0]; py = cy[0];
    }
    if (tf) {
        int fbx = ic_clampi((bx << ls) + ((1 << ls) >> 1), 0, tbw - 1), fby = ic_clampi((by << ls) + ((1 << ls) >> 1), 0, tbh - 1);
        float sc = ts / (float)(1 << ls);
        int tvx = (int)ic_floorf(tf[2 * (fby * tbw + fbx)] * sc + 0.5f), tvy = (int)ic_floorf(tf[2 * (fby * tbw + fbx) + 1] * sc + 0.5f);
        cx[nc] = tvx; cy[nc] = tvy; nc++;
        if (!par) { px = tvx; py = tvy; }                          // coarsest level: last pair's motion is the predictor
    }
    int g[2 * IC_WAYS] = {0, 0, 0, 0, 0, 0}, known = 0; if (turn) for (int k = 0; k < IC_ME_WAYS; k++) if (ic_turn_at(turn + k * IC_TURN_FL, back, ls, bx, by, g + 2 * k, g + 2 * k + 1)) { known |= 1 << k; cx[nc] = g[2 * k]; cy[nc] = g[2 * k + 1]; nc++; }   // (as good guesses as the last pair's)
    cx[nc] = 0; cy[nc] = 0; nc++;
    // unchanged block with no motion around it (coarse estimate ~0): still - skip the search. Both tests matter: a block
    // can look the same in A and B while something passes through it in between (its trail needs the motion vector)
    if (still > 0 && par && ic_absi(px) <= 1 && ic_absi(py) <= 1 && IC_SADX(0, 0, still + 1) <= still) {
        out[2 * (by * bw + bx)] = 0; out[2 * (by * bw + bx) + 1] = 0; return true;
    }
    int bvx = 0, bvy = 0, bcost = 0x7fffffff;
    for (int i = 0; i < nc; i++) {
        bool had = false; for (int j = 0; j < i && !had; j++) had = cx[j] == cx[i] && cy[j] == cy[i]; if (had) continue;   // (the same guess from several sides, most of the time)
        int pen = lambda * ic_me_off(cx[i], cy[i], px, py, g, known);
        if (pen >= bcost) continue;
        int c = IC_SADX(cx[i], cy[i], bcost - pen) + pen;
        if (c < bcost) { bcost = c; bvx = cx[i]; bvy = cy[i]; }
        if (easy && bcost - pen <= IC_ME_EASY) break;
    }
    if (easy && par && bcost <= IC_ME_EASY) { out[2 * (by * bw + bx)] = (short)bvx; out[2 * (by * bw + bx) + 1] = (short)bvy; return true; }
    if (go == 1) return false;
    int sx = bvx, sy = bvy;
    // downhill, one pixel at a time (up to R + 1 steps): the start is close already - the level below, last pair, a neighbour - so the lowest
    // spot around is where all of (2 R + 1)^2 places would have led, for a tenth of the looks
    if (par && R > 2) {
        for (int it = 0, ox = 1 << 20, oy = ox; it < R + 1; it++) {
            const int cx0 = bvx, cy0 = bvy;
            for (int k = 0; k < 9; k++) {
                const int vx = cx0 + k % 3 - 1, vy = cy0 + k / 3 - 1; if (k == 4 || (ic_absi(vx - ox) <= 1 && ic_absi(vy - oy) <= 1)) continue;
                const int pen = lambda * ic_me_off(vx, vy, px, py, g, known); if (pen >= bcost) continue;
                const int c = IC_SADX(vx, vy, bcost - pen) + pen; if (c < bcost) { bcost = c; bvx = vx; bvy = vy; }
            }
            if (bvx == cx0 && bvy == cy0) break;
            ox = cx0; oy = cy0;
        }
    } else
    for (int dy = -R; dy <= R; dy++) for (int dx = -R; dx <= R; dx++) {
        int vx = sx + dx, vy = sy + dy;
        int pen = lambda * ic_me_off(vx, vy, px, py, g, known);
        if (pen >= bcost) continue;
        int c = IC_SADX(vx, vy, bcost - pen) + pen;
        if (c < bcost) { bcost = c; bvx = vx; bvy = vy; }
    }
    // coarsest level, no good match near the predictor: the motion may be bigger than the search reaches (a window flung
    // across the screen, a 60 fps clip of a fast turn: hundreds of px per frame). Look wide (every 4th position up to
    // IC_WIDE_R coarse px = 8x that at full size), take it only if it matches clearly better, then settle it to the pixel.
    if (!par && R > 0 && wideOk) {
        int bsad = bcost - lambda * ic_me_off(bvx, bvy, px, py, g, known);
        if (bsad > IC_WIDE_SAD) {
            // must beat half the local best, and be unique: repeating content (text rows, tiles, fences) matches equally well
            // at several places, and a far guess there is a coin toss - the second best match 4+ coarse px away must be clearly worse
            int wx = bvx, wy = bvy, wc = bcost, w2 = bcost, lim = bcost / 2;
            for (int dy = -IC_WIDE_R; dy <= IC_WIDE_R; dy += IC_WIDE_STEP) for (int dx = -IC_WIDE_R; dx <= IC_WIDE_R; dx += IC_WIDE_STEP) {
                if (ic_absi(dx - sx) <= R && ic_absi(dy - sy) <= R) continue;         // already searched
                int pen = lambda * ic_me_off(dx, dy, px, py, g, known);
                if (pen >= lim) continue;
                int c = IC_SADX(dx, dy, lim - pen) + pen;
                if (c >= lim) continue;
                if (c < wc) { if (wc < bcost && (ic_absi(wx - dx) >= 4 || ic_absi(wy - dy) >= 4) && wc < w2) w2 = wc; wc = c; wx = dx; wy = dy; }
                else if ((ic_absi(wx - dx) >= 4 || ic_absi(wy - dy) >= 4) && c < w2) w2 = c;
            }
            if (wc < bcost && 3 * w2 < 4 * wc + 64) wc = bcost;                       // not unique: keep the local result
            if (wc < bcost) {
                bcost = wc; bvx = wx; bvy = wy; int cx0 = wx, cy0 = wy;
                for (int dy = -IC_WIDE_STEP / 2; dy <= IC_WIDE_STEP / 2; dy++) for (int dx = -IC_WIDE_STEP / 2; dx <= IC_WIDE_STEP / 2; dx++) {
                    if (!dx && !dy) continue;
                    int vx = cx0 + dx, vy = cy0 + dy, pen = lambda * ic_me_off(vx, vy, px, py, g, known);
                    if (pen >= bcost) continue;
                    int c = IC_SADX(vx, vy, bcost - pen) + pen;
                    if (c < bcost) { bcost = c; bvx = vx; bvy = vy; }
                }
            }
        }
    }
    out[2 * (by * bw + bx)] = (short)bvx; out[2 * (by * bw + bx) + 1] = (short)bvy;
    return true;
}

// The coarsest level's search, shared out. That picture is small - some five hundred blocks - but each is looked for everywhere: a thread a block left
// a graphics card waiting for its longest one with nearly nothing at work. Here every row of places is a thread of its own: near (ic_me_near), what
// they found put together (ic_me_mid), then the rows of the wide search where that's called for (ic_me_far), and the end of it (ic_me_last). The same
// motion as ic_me_block's to the bit: of two places that match alike the first one in its order counts. IC_MEC words a block: a word a row, or two
// (the best two of it); from IC_MEC_S on where the near search was centred, what it found and its cost (-1: done)
#define IC_MEC 56
#define IC_MEC_S 50
struct ic_mec { int px, py, g[2 * IC_WAYS], known; };
IC_HD void ic_me_prior(ic_mec* q, int bx, int by, const short* tf, int tbw, int tbh, int ls, float ts, const float* turn, int back) {
    q->px = q->py = 0; q->known = 0; for (int k = 0; k < 2 * IC_WAYS; k++) q->g[k] = 0;
    if (tf) { const int fbx = ic_clampi((bx << ls) + ((1 << ls) >> 1), 0, tbw - 1), fby = ic_clampi((by << ls) + ((1 << ls) >> 1), 0, tbh - 1); const float sc = ts / (float)(1 << ls);
        q->px = (int)ic_floorf(tf[2 * (fby * tbw + fbx)] * sc + 0.5f); q->py = (int)ic_floorf(tf[2 * (fby * tbw + fbx) + 1] * sc + 0.5f); }
    if (turn) for (int k = 0; k < IC_ME_WAYS; k++) if (ic_turn_at(turn + k * IC_TURN_FL, back, ls, bx, by, q->g + 2 * k, q->g + 2 * k + 1)) q->known |= 1 << k;
}
IC_HD void ic_me_guess(const ic_mec* q, const ic_u8* A, const ic_u8* B, int p, int w, int h, int bx, int by, int lambda, const short* tf, int* vx, int* vy, int* cost) {
    int cx[2 + IC_WAYS], cy[2 + IC_WAYS], nc = 0; if (tf) { cx[nc] = q->px; cy[nc] = q->py; nc++; }
    for (int k = 0; k < IC_ME_WAYS; k++) if (q->known >> k & 1) { cx[nc] = q->g[2 * k]; cy[nc] = q->g[2 * k + 1]; nc++; } cx[nc] = 0; cy[nc] = 0; nc++;
    *vx = *vy = 0; *cost = 0x7fffffff;
    for (int i = 0; i < nc; i++) { bool had = false; for (int j = 0; j < i && !had; j++) had = cx[j] == cx[i] && cy[j] == cy[i]; if (had) continue;
        const int pen = lambda * ic_me_off(cx[i], cy[i], q->px, q->py, q->g, q->known); if (pen >= *cost) continue;
        const int c = ic_sad8(A, B, p, w, h, bx * 8, by * 8, cx[i], cy[i], *cost - pen) + pen; if (c < *cost) { *cost = c; *vx = cx[i]; *vy = cy[i]; } }
}
#define IC_MEC_ARGS const ic_u8* A, const ic_u8* B, int p, int w, int h, short* out, int bw, int R, int lambda, const short* tf, int tbw, int tbh, int ls, float ts, const float* turn, int back, unsigned* rows
IC_HD void ic_me_near(IC_MEC_ARGS, int i, int row) {
    R &= 255; if (row > 2 * R) return; const int bx = i % bw, by = i / bw; ic_mec q; int sx, sy, b, at = -1; ic_me_prior(&q, bx, by, tf, tbw, tbh, ls, ts, turn, back); ic_me_guess(&q, A, B, p, w, h, bx, by, lambda, tf, &sx, &sy, &b);
    for (int dx = -R; dx <= R; dx++) { const int vx = sx + dx, vy = sy + row - R, pen = lambda * ic_me_off(vx, vy, q.px, q.py, q.g, q.known); if (pen >= b) continue;
        const int c = ic_sad8(A, B, p, w, h, bx * 8, by * 8, vx, vy, b - pen) + pen; if (c < b) { b = c; at = dx + R; } }
    rows[(ic_sz)i * IC_MEC + row] = at < 0 ? ~0u : (unsigned)b << 8 | (unsigned)at;
}
IC_HD void ic_me_mid(IC_MEC_ARGS, int i) {
    const int wideOk = R >> 8 & 1; R &= 255; const int bx = i % bw, by = i / bw; ic_mec q; int sx, sy, b; ic_me_prior(&q, bx, by, tf, tbw, tbh, ls, ts, turn, back); ic_me_guess(&q, A, B, p, w, h, bx, by, lambda, tf, &sx, &sy, &b);
    unsigned* r = rows + (ic_sz)i * IC_MEC; int vx = sx, vy = sy; for (int k = 0; k <= 2 * R; k++) if (r[k] != ~0u && (int)(r[k] >> 8) < b) { b = (int)(r[k] >> 8); vx = sx + (int)(r[k] & 255u) - R; vy = sy + k - R; }
    out[2 * i] = (short)vx; out[2 * i + 1] = (short)vy; int* s = (int*)r + IC_MEC_S; s[0] = sx; s[1] = sy; s[2] = vx; s[3] = vy;
    s[4] = wideOk && b - lambda * ic_me_off(vx, vy, q.px, q.py, q.g, q.known) > IC_WIDE_SAD ? b : -1;
}
IC_HD void ic_me_far(IC_MEC_ARGS, int i, int row) {
    R &= 255; unsigned* r = rows + (ic_sz)i * IC_MEC; const int* s = (const int*)r + IC_MEC_S; const int dy = row * IC_WIDE_STEP - IC_WIDE_R; if (s[4] < 0 || dy > IC_WIDE_R) return;
    const int bx = i % bw, by = i / bw, lim = s[4] / 2; ic_mec q; ic_me_prior(&q, bx, by, tf, tbw, tbh, ls, ts, turn, back); int c1 = lim, c2 = lim, at = -1;
    for (int k = 0, dx = -IC_WIDE_R; dx <= IC_WIDE_R; dx += IC_WIDE_STEP, k++) { if (ic_absi(dx - s[0]) <= R && ic_absi(dy - s[1]) <= R) continue;
        const int pen = lambda * ic_me_off(dx, dy, q.px, q.py, q.g, q.known); if (pen >= c2) continue;
        const int c = ic_sad8(A, B, p, w, h, bx * 8, by * 8, dx, dy, c2 - pen) + pen; if (c < c1) { c2 = c1; c1 = c; at = k; } else if (c < c2) c2 = c; }
    r[2 * row] = at < 0 ? ~0u : (unsigned)c1 << 8 | (unsigned)at; r[2 * row + 1] = c2 < lim ? (unsigned)c2 : ~0u;
}
IC_HD void ic_me_last(IC_MEC_ARGS, int i) {
    const unsigned* r = rows + (ic_sz)i * IC_MEC; const int* s = (const int*)r + IC_MEC_S; if (s[4] < 0) return;
    const int bx = i % bw, by = i / bw, b0 = s[4]; int wc = b0, w2 = b0, wx = 0, wy = 0;   // (w2: the second best of all of them - any two places lie 4 apart)
    for (int k = 0; k <= 2 * IC_WIDE_R / IC_WIDE_STEP; k++) { if (r[2 * k] == ~0u) continue; const int c = (int)(r[2 * k] >> 8), c2 = r[2 * k + 1] == ~0u ? b0 : (int)r[2 * k + 1];
        if (c < wc) { if (wc < w2) w2 = wc; wc = c; wx = (int)(r[2 * k] & 255u) * IC_WIDE_STEP - IC_WIDE_R; wy = k * IC_WIDE_STEP - IC_WIDE_R; } else if (c < w2) w2 = c; if (c2 < w2) w2 = c2; }
    if (wc >= b0 || 3 * w2 < 4 * wc + 64) return;
    ic_mec q; ic_me_prior(&q, bx, by, tf, tbw, tbh, ls, ts, turn, back); int b = wc, vx = wx, vy = wy;
    for (int dy = -IC_WIDE_STEP / 2; dy <= IC_WIDE_STEP / 2; dy++) for (int dx = -IC_WIDE_STEP / 2; dx <= IC_WIDE_STEP / 2; dx++) { if (!dx && !dy) continue;
        const int ux = wx + dx, uy = wy + dy, pen = lambda * ic_me_off(ux, uy, q.px, q.py, q.g, q.known); if (pen >= b) continue;
        const int c = ic_sad8(A, B, p, w, h, bx * 8, by * 8, ux, uy, b - pen) + pen; if (c < b) { b = c; vx = ux; vy = uy; } }
    out[2 * i] = (short)vx; out[2 * i + 1] = (short)vy;
}

// ---- after the coarsest search: a far vector (outside the nearby search around both the last pair's motion and no motion)
// is only kept if 2+ of its 8 neighbours found about the same or are clearly explained by it (real fast things move as a whole; a lone far match is a
// look-alike - typically background that was just covered or uncovered and has no real match). Otherwise: neighbours' median.
IC_HD void ic_wide_clean_block(const short* in, short* out, int bw, int bh, int bx, int by, const short* tf, int tbw, int tbh, int ls, float ts, int R,
                                const ic_u8* A, const ic_u8* B, int p, int w, int h) {
    int i = 2 * (by * bw + bx), vx = in[i], vy = in[i + 1];
    out[i] = (short)vx; out[i + 1] = (short)vy;
#ifdef IC_NO_WCLEAN
    return;
#endif
    int tvx = 0, tvy = 0;
    if (tf) {
        int fbx = ic_clampi((bx << ls) + ((1 << ls) >> 1), 0, tbw - 1), fby = ic_clampi((by << ls) + ((1 << ls) >> 1), 0, tbh - 1);
        float sc = ts / (float)(1 << ls);
        tvx = (int)ic_floorf(tf[2 * (fby * tbw + fbx)] * sc + 0.5f); tvy = (int)ic_floorf(tf[2 * (fby * tbw + fbx) + 1] * sc + 0.5f);
    }
    bool nearT = ic_absi(vx - tvx) <= R + 1 && ic_absi(vy - tvy) <= R + 1, near0 = ic_absi(vx) <= R + 1 && ic_absi(vy) <= R + 1;
    if (nearT || near0) return;
    int sup = 0, nx[8], ny[8], n = 0;
    for (int oy = -1; oy <= 1; oy++) for (int ox = -1; ox <= 1; ox++) {
        if (!ox && !oy) continue;
        int x = bx + ox, y = by + oy; if (x < 0 || y < 0 || x >= bw || y >= bh) continue;
        int ux = in[2 * (y * bw + x)], uy = in[2 * (y * bw + x) + 1];
        if (ic_absi(ux - vx) <= 2 && ic_absi(uy - vy) <= 2) sup++;
        else if (A) {                                          // or v explains that neighbour clearly better than staying put
            int s0 = ic_sad8(A, B, p, w, h, x * 8, y * 8, 0, 0, 0x7fffffff), sv = ic_sad8(A, B, p, w, h, x * 8, y * 8, vx, vy, 0x7fffffff);
            if (sv + 128 <= s0 && sv <= 2 * IC_WIDE_SAD) sup++;
        }
        nx[n] = ux; ny[n] = uy; n++;
    }
    if (sup >= 2 || n == 0) return;
    if (A) {                                                   // a thin fast thing is one lone block at 1/8 size: keep a near-exact match
        int sv = ic_sad8(A, B, p, w, h, bx * 8, by * 8, vx, vy, 0x7fffffff), s0 = ic_sad8(A, B, p, w, h, bx * 8, by * 8, 0, 0, 0x7fffffff);
        if (sv <= IC_WIDE_SAD / 4 && s0 >= 4 * sv + 128) return;
    }
    for (int a = 1; a < n; a++) for (int b = a; b > 0 && nx[b] < nx[b - 1]; b--) { int t = nx[b]; nx[b] = nx[b - 1]; nx[b - 1] = t; }
    for (int a = 1; a < n; a++) for (int b = a; b > 0 && ny[b] < ny[b - 1]; b--) { int t = ny[b]; ny[b] = ny[b - 1]; ny[b - 1] = t; }
    out[i] = (short)nx[n / 2]; out[i + 1] = (short)ny[n / 2];
}
#ifndef IC_SB2_MIN
#define IC_SB2_MIN 8.f                                      // lean blending: travel (px) from which the 2 px streak copy is used
#endif
#ifndef IC_SMALL_T
#define IC_SMALL_T 20                                       // small moving things: a pixel 'disagrees' beyond this
#endif
#ifndef IC_SMALL_R
#ifndef IC_OBJ_LBGMAX
#define IC_OBJ_LBGMAX 100
#endif
#ifndef IC_OBJ_BGMAX
#define IC_OBJ_BGMAX 24                                     // things moving on their own: looked for only where what's behind moves <= 24 px a frame
#endif
#ifndef IC_SMALL_W
#define IC_SMALL_W 48                                       // ...then, if nothing fits there, a coarse search +-48 px (fast small things)
#endif
#define IC_SMALL_R 8                                        // ...and their own search reaches +-8 px around the block's motion
#endif
#ifndef IC_CAM_STAY
#define IC_CAM_STAY 4                                       // camera model: pixels of a block that stay put (and don't fit the camera) that keep its own motion
#endif
#ifndef IC_CAM_BAD
#define IC_CAM_BAD 14                                       // camera model: a block matching worse than this (mean abs per pixel) has no real match
#endif
// ---- camera model. A camera turning maps one frame onto the next by one projective transform (H, 3x3, row major, A -> B in
// block-centre pixels), fitted on the CPU from the motion field. A block takes the camera's motion where it matches about as
// well as its own (smooth, no stray blocks) or where neither matches (background just covered/uncovered by something that
// doesn't move with the camera - a gun, the HUD - has no match of its own; its real motion is the camera's). Blocks that
// clearly match better on their own (HUD, gun, players) keep theirs.
#ifndef IC_CONF_LO
#define IC_CONF_LO 8.f                                      // motion confidence: full up to this mean difference (+ half the block's detail)
#endif
#ifndef IC_CONF_HI
#define IC_CONF_HI 20.f                                     // ...none from this (+ its detail)
#endif
// ---- motion confidence. A block's motion is trusted as far as it explains the block: the mean difference between A and B
// along it, measured against the block's own detail (sharp detail can't line up perfectly at whole-pixel motion, a flat block
// has nowhere to hide). Where it doesn't explain it - things changing shape, appearing, flashing, a screen changing at once,
// motion beyond what was found - warping along it is what makes squares. There the blend fades (smoothly, the confidence is
// blended between blocks like the motion) to a plain mix of the two real frames: never a square, at worst a soft double image.
#ifndef IC_CONF_OBJ
#define IC_CONF_OBJ 1
#endif
IC_HD void ic_conf_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* F, int bw, int bx, int by, ic_u8* out) {
    // the motion is stored in whole pixels while the real one is fractional: a sharp edge 0.3 px off looks like a bad match - the
    // block is judged at its best half-pixel offset around the stored motion
    int vx = F[2 * (by * bw + bx)], vy = F[2 * (by * bw + bx) + 1], gs = 0; float best = 1e9f;
    for (int yy = 0; yy < 8; yy++) for (int xx = 0; xx < 8; xx++) {
        int x = ic_clampi(bx * 8 + xx, 0, w - 1), y = ic_clampi(by * 8 + yy, 0, h - 1), a = A[(long long)y * p + x];
        gs += ic_absi(a - (int)A[(long long)y * p + ic_clampi(x + 1, 0, w - 1)]) + ic_absi(a - (int)A[(long long)ic_clampi(y + 1, 0, h - 1) * p + x]);
    }
    // (the nine positions share their pixels: each is the mean of 1, 2 or 4 neighbours, so three rows of three, one new column a step,
    //  give all nine - 240 reads instead of 2304. Sums of quarters below 2^24: exact)
    {
        int S[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};                        // (times 4)
        for (int yy = 0; yy < 8; yy++) {
            const int y = ic_clampi(by * 8 + yy, 0, h - 1); int c0[3], c1[3], c2[3];   // rows above, at, below; columns left, at, right
            for (int xx = 0; xx < 8; xx++) {
                const int x = ic_clampi(bx * 8 + xx, 0, w - 1), a = 4 * (int)A[(long long)y * p + x], X = x + vx;
                for (int k = 0; k < 3; k++) { const ic_u8* R = B + (long long)ic_clampi(y + vy + k - 1, 0, h - 1) * p;
                    if (xx) { c0[k] = c1[k]; c1[k] = c2[k]; } else { c0[k] = R[ic_clampi(X - 1, 0, w - 1)]; c1[k] = R[ic_clampi(X, 0, w - 1)]; }
                    c2[k] = R[ic_clampi(X + 1, 0, w - 1)]; }
                if (xx && x == ic_clampi(bx * 8 + xx - 1, 0, w - 1)) for (int k = 0; k < 3; k++) { const ic_u8* R = B + (long long)ic_clampi(y + vy + k - 1, 0, h - 1) * p; c0[k] = R[ic_clampi(X - 1, 0, w - 1)]; c1[k] = R[ic_clampi(X, 0, w - 1)]; }   // (past the frame's edge: the column repeats)
                S[4] += ic_absi(a - 4 * c1[1]); S[3] += ic_absi(a - 2 * (c0[1] + c1[1])); S[5] += ic_absi(a - 2 * (c1[1] + c2[1]));
                S[1] += ic_absi(a - 2 * (c1[0] + c1[1])); S[7] += ic_absi(a - 2 * (c1[1] + c1[2]));
                S[0] += ic_absi(a - (c0[0] + c1[0] + c0[1] + c1[1])); S[2] += ic_absi(a - (c1[0] + c2[0] + c1[1] + c2[1]));
                S[6] += ic_absi(a - (c0[1] + c1[1] + c0[2] + c1[2])); S[8] += ic_absi(a - (c1[1] + c2[1] + c1[2] + c2[2]));
            }
        }
        int m = S[0]; for (int k = 1; k < 9; k++) m = S[k] < m ? S[k] : m; best = 0.25f * (float)m;
    }
    // a small thing moving on its own (a casing, a marker over a player, a particle): part of the block is it, the rest is the
    // background moving with the blocks round it. Each pixel is then explained by one of the two motions - the block's own or its
    // surroundings' (median of the 8 neighbours) - and it's a real object, not a look-alike, when the pixels the surroundings'
    // motion can't explain ARE explained by the block's own. Judged that way, it keeps its trust (and isn't a "lone block" below):
    // its pixels are moved, a streak, instead of fading between its two places like layered frames
    bool obj = false;
    {
        const int bh0 = (h + 7) >> 3; int nx[8], ny[8], n = 0;
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
            if (!dx && !dy) continue;
            const int qx = ic_clampi(bx + dx, 0, bw - 1), qy = ic_clampi(by + dy, 0, bh0 - 1);
            nx[n] = F[2 * (qy * bw + qx)]; ny[n] = F[2 * (qy * bw + qx) + 1]; n++;
        }
        for (int a2 = 1; a2 < n; a2++) { int v = nx[a2], c2 = a2 - 1; while (c2 >= 0 && nx[c2] > v) { nx[c2 + 1] = nx[c2]; c2--; } nx[c2 + 1] = v; }
        for (int a2 = 1; a2 < n; a2++) { int v = ny[a2], c2 = a2 - 1; while (c2 >= 0 && ny[c2] > v) { ny[c2 + 1] = ny[c2]; c2--; } ny[c2 + 1] = v; }
        const int mx = (nx[3] + nx[4]) / 2, my = (ny[3] + ny[4]) / 2;
        if (IC_CONF_OBJ && (ic_absi(mx - vx) > 2 || ic_absi(my - vy) > 2)) {
            int nd = 0, no = 0; float s2 = 0.f;
            for (int yy = 0; yy < 8; yy++) for (int xx = 0; xx < 8; xx++) {
                int x = ic_clampi(bx * 8 + xx, 0, w - 1), y = ic_clampi(by * 8 + yy, 0, h - 1), a = A[(long long)y * p + x];
                int eo = ic_absi(a - (int)B[(long long)ic_clampi(y + vy, 0, h - 1) * p + ic_clampi(x + vx, 0, w - 1)]);
                int em = ic_absi(a - (int)B[(long long)ic_clampi(y + my, 0, h - 1) * p + ic_clampi(x + mx, 0, w - 1)]);
                if (em > IC_SMALL_T) { nd++; no += eo <= IC_SMALL_T / 2; }
                s2 += (float)(eo < em ? eo : em);
            }
            if (nd >= 4 && no * 10 >= nd * 7) { obj = true; best = s2 < best ? s2 : best; }
        }
    }
    float m = best * (1.f / 64.f), g = gs * (1.f / 128.f), lo = IC_CONF_LO + 0.6f * g, hi = IC_CONF_HI + 1.2f * g;
    float c = 1.f - (m - lo) / (hi - lo); c = c < 0.f ? 0.f : (c > 1.f ? 1.f : c);
    if (obj) { out[by * bw + bx] = (ic_u8)(c * 255.f + 0.5f); return; }
    // a lone block: its motion matches, but none of the blocks round it moves like it (a look-alike found by the search, not a
    // thing moving on its own - that would be several blocks moving together). Warped on its own it shows as a square that
    // jumps out of the streak; it gets no trust, so the blend there takes the smoothed motion of its surroundings instead (a
    // streak with them - fading in over the block's width, so there is no edge either). A real small object spanning a block
    // or more has neighbours that move with it, and keeps its own motion.
    {
        const int bh = (h + 7) >> 3; int nx[8], ny[8], n = 0, agree = 0;
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
            if (!dx && !dy) continue;
            const int qx = ic_clampi(bx + dx, 0, bw - 1), qy = ic_clampi(by + dy, 0, bh - 1);
            nx[n] = F[2 * (qy * bw + qx)]; ny[n] = F[2 * (qy * bw + qx) + 1]; n++;
        }
        for (int a2 = 1; a2 < n; a2++) { int v = nx[a2], c2 = a2 - 1; while (c2 >= 0 && nx[c2] > v) { nx[c2 + 1] = nx[c2]; c2--; } nx[c2 + 1] = v; }
        for (int a2 = 1; a2 < n; a2++) { int v = ny[a2], c2 = a2 - 1; while (c2 >= 0 && ny[c2] > v) { ny[c2 + 1] = ny[c2]; c2--; } ny[c2 + 1] = v; }
        const int mx = (nx[3] + nx[4]) / 2, my = (ny[3] + ny[4]) / 2;
        const float sp = (float)(ic_absi(mx) > ic_absi(my) ? ic_absi(mx) : ic_absi(my)), tol = 2.f + 0.25f * sp;
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
            if (!dx && !dy) continue;
            const int qx = ic_clampi(bx + dx, 0, bw - 1), qy = ic_clampi(by + dy, 0, bh - 1);
            const int ux = F[2 * (qy * bw + qx)], uy = F[2 * (qy * bw + qx) + 1];
            agree += (float)(ic_absi(ux - vx) > ic_absi(uy - vy) ? ic_absi(ux - vx) : ic_absi(uy - vy)) <= tol;
        }
        const float dev = (float)(ic_absi(vx - mx) > ic_absi(vy - my) ? ic_absi(vx - mx) : ic_absi(vy - my));
        if (agree < 2 && dev > tol) { const float k = (dev - tol) / tol; c *= 1.f - (k > 1.f ? 1.f : k); }
    }
    out[by * bw + bx] = (ic_u8)(c * 255.f + 0.5f);
}
// ---- the picture's edges. Where the camera turns, new content comes in at one edge and leaves at the other: there the block
// search has nothing to find (its match lies outside the other frame), and whatever look-alike it settles on warps and smears
// the edge (the classic bubbly, stretched border of interpolated turns). The motion there is the motion just inside, carried
// on to the edge: the field is continued from the first blocks inward whose own match lies inside the frame (their value,
// and the trend between them and the ones two further in), along each row from the left / right edge and each column from
// the top / bottom. A block takes the continued motion only where that motion really does reach outside the other frame
// (content arriving / leaving) and its own motion matches badly - so a gun, a hand or a HUD at the edge that holds still on
// screen (and matches) keeps its own. mode 1: copy in -> out (the fix is written to a scratch field, then copied back).
IC_HD void ic_edge_vec(const short* F, int bw, int bh, int bx, int by, float* vx, float* vy) {
    // median of the block and its neighbours across the row/column it isn't scanned along (robust to one stray block)
    float xs[3], ys[3]; int n = 0;
    for (int o = -1; o <= 1; o++) { int yy = ic_clampi(by + o, 0, bh - 1); xs[n] = F[2 * (yy * bw + bx)]; ys[n] = F[2 * (yy * bw + bx) + 1]; n++; }
    float a = xs[0], b = xs[1], c = xs[2]; *vx = a > b ? (b > c ? b : (a > c ? c : a)) : (a > c ? a : (b > c ? c : b));
    a = ys[0]; b = ys[1]; c = ys[2]; *vy = a > b ? (b > c ? b : (a > c ? c : a)) : (a > c ? a : (b > c ? c : b));
}
IC_HD void ic_edge_vecv(const short* F, int bw, int bh, int bx, int by, float* vx, float* vy) {
    float xs[3], ys[3]; int n = 0;
    for (int o = -1; o <= 1; o++) { int xx = ic_clampi(bx + o, 0, bw - 1); xs[n] = F[2 * (by * bw + xx)]; ys[n] = F[2 * (by * bw + xx) + 1]; n++; }
    float a = xs[0], b = xs[1], c = xs[2]; *vx = a > b ? (b > c ? b : (a > c ? c : a)) : (a > c ? a : (b > c ? c : b));
    a = ys[0]; b = ys[1]; c = ys[2]; *vy = a > b ? (b > c ? b : (a > c ? c : a)) : (a > c ? a : (b > c ? c : b));
}
// ---- repeating textures. Sand, grass, bricks, tiles: an 8x8 block of a pattern that repeats every 16 px matches itself
// 16 px further on just as well, and in fast motion the search lands on such a copy - neighbouring blocks on different copies
// (the field shows jumps of exactly 16, 32, 48 px), and the in-between frames bubble and warp. A bigger window sees what an 8x8
// block can't (the pattern's irregularities, a shadow, an edge), so each block's motion is decided again among a few
// candidates - its own, the backward field's at its match, its neighbours' two and four blocks away, the median around it -
// by the match over a 32x32 window round the block (every 2nd pixel), with a small pull towards the median around it.
IC_HD int ic_sad32(const ic_u8* A, const ic_u8* B, int p, int w, int h, int cx, int cy, int vx, int vy, int best) {
    int s = 0;
    if (cx >= 15 && cy >= 15 && cx + 16 < w && cy + 16 < h && cx + vx >= 15 && cy + vy >= 15 && cx + vx + 16 < w && cy + vy + 16 < h) {   // inside: words, every other byte masked
        for (int yy = -15; yy < 16; yy += 2) {
            const ic_u8* a = A + (long long)(cy + yy) * p + cx - 15; const ic_u8* b = B + (long long)(cy + yy + vy) * p + cx + vx - 15;
            const unsigned ka = (unsigned)((unsigned long long)a & 3ull), kb = (unsigned)((unsigned long long)b & 3ull);
            const unsigned* qa = (const unsigned*)(a - ka); const unsigned* qb = (const unsigned*)(b - kb); unsigned long long ra = qa[0], rb = qb[0];
            for (int k = 1; k <= 8; k++) {
                ra |= (unsigned long long)qa[k] << 32; rb |= (unsigned long long)qb[k] << 32;
                s = ic_sad4((unsigned)(ra >> (8u * ka)) & 0x00ff00ffu, (unsigned)(rb >> (8u * kb)) & 0x00ff00ffu, s); ra >>= 32; rb >>= 32;
            }
            if (s >= best) return s;
        }
        return s;
    }
    for (int yy = -15; yy < 16; yy += 2) {
        const int ay = ic_clampi(cy + yy, 0, h - 1), by2 = ic_clampi(cy + yy + vy, 0, h - 1);
        for (int xx = -15; xx < 16; xx += 2) {
            const int ax = ic_clampi(cx + xx, 0, w - 1), bx2 = ic_clampi(cx + xx + vx, 0, w - 1);
            s += ic_absi((int)A[(long long)ay * p + ax] - (int)B[(long long)by2 * p + bx2]);
        }
        if (s >= best) return s;
    }
    return s;
}
// ---- where the motion can't be told. At low frame rates a big turn over plain ground (sand, grass, water, a wall) has no
// one answer: every block finds a different copy of the pattern, the two fields disagree, and the in-between frames bubble
// where a shadow or an edge crosses that patchwork. A block whose forward and backward motion don't meet again
// (A -> B -> back to A misses) takes the median of the blocks around it that do (up to 12 blocks away) - one smooth motion for the
// whole plain stretch, so edges crossing it move as one piece and blur into clean streaks; with none around, the picture's
// overall motion.
IC_HD bool ic_fb_ok(const short* f, const short* g, int bw, int bh, int x, int y) {
    const int vx = f[2 * (y * bw + x)], vy = f[2 * (y * bw + x) + 1];
    const int tx = ic_clampi((x * 8 + 4 + vx) >> 3, 0, bw - 1), ty = ic_clampi((y * 8 + 4 + vy) >> 3, 0, bh - 1);
    const int e = ic_absi(vx + g[2 * (ty * bw + tx)]) + ic_absi(vy + g[2 * (ty * bw + tx) + 1]);
    return e * 20 <= 60 + 3 * (ic_absi(vx) + ic_absi(vy));
}
IC_HD void ic_fb_fill_block(const short* in, const short* other, short* out, int bw, int bh, int bx, int by, int gvx, int gvy) {
    const int i = by * bw + bx;
    out[2 * i] = in[2 * i]; out[2 * i + 1] = in[2 * i + 1];
    if (ic_fb_ok(in, other, bw, bh, bx, by)) return;
    short mx[49], my[49]; int n = 0;
    for (int dy = -12; dy <= 12; dy += 4) for (int dx = -12; dx <= 12; dx += 4) {
        const int xx = bx + dx, yy = by + dy;
        if (xx < 0 || yy < 0 || xx >= bw || yy >= bh || !ic_fb_ok(in, other, bw, bh, xx, yy)) continue;
        mx[n] = in[2 * (yy * bw + xx)]; my[n] = in[2 * (yy * bw + xx) + 1]; n++;
    }
    if (n < 3) { out[2 * i] = (short)gvx; out[2 * i + 1] = (short)gvy; return; }
    for (int a = 1; a < n; a++) { short t = mx[a]; int b = a - 1; while (b >= 0 && mx[b] > t) { mx[b + 1] = mx[b]; b--; } mx[b + 1] = t; }
    for (int a = 1; a < n; a++) { short t = my[a]; int b = a - 1; while (b >= 0 && my[b] > t) { my[b + 1] = my[b]; b--; } my[b + 1] = t; }
    out[2 * i] = mx[n / 2]; out[2 * i + 1] = my[n / 2];
}
// (plain functions, not lambdas: this file is also turned into OpenCL C - tools/gen_cl.py)
IC_HD void ic_put24(int* cx, int* cy, int* n, int x, int y) { for (int k = 0; k < *n; k++) if (cx[k] == x && cy[k] == y) return; if (*n < 24) { cx[*n] = x; cy[*n] = y; ++*n; } }
IC_HD int ic_alias_cost(const ic_u8* A, const ic_u8* B, int p, int w, int h, int cx, int cy, bool inside, int vx0, int vy0, int vx1, int vy1, int medx, int medy, int gvx, int gvy, int vx, int vy, int lim) {
    if (inside && (cx + vx < vx0 - 2 || cx + vx >= vx1 + 2 || cy + vy < vy0 - 2 || cy + vy >= vy1 + 2)) return lim;
    const int dev = ic_min2(ic_absi(vx - medx) + ic_absi(vy - medy), ic_absi(vx - gvx) + ic_absi(vy - gvy));
    const int pen = 12 * ic_min2(dev, 64);
    return pen >= lim ? lim : pen + ic_sad32(A, B, p, w, h, cx, cy, vx, vy, lim - pen);
}
IC_HD void ic_alias_fix_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, const short* other, short* out, int bw, int bh, int bx, int by, int gvx, int gvy,
                                int vx0 = 0, int vy0 = 0, int vx1 = 1 << 20, int vy1 = 1 << 20) {
    const int i = by * bw + bx;
    const int ox = in[2 * i], oy = in[2 * i + 1];
    out[2 * i] = (short)ox; out[2 * i + 1] = (short)oy;
    // what the region does: the median over 15x15 blocks (every 3rd) - smooth where the blocks themselves jump between copies
    short mx[25], my[25]; int n = 0;
    for (int dy = -6; dy <= 6; dy += 3) for (int dx = -6; dx <= 6; dx += 3) {
        const int xx = ic_clampi(bx + dx, 0, bw - 1), yy = ic_clampi(by + dy, 0, bh - 1);
        mx[n] = in[2 * (yy * bw + xx)]; my[n] = in[2 * (yy * bw + xx) + 1]; n++;
    }
    for (int a = 1; a < n; a++) { short t = mx[a]; int b = a - 1; while (b >= 0 && mx[b] > t) { mx[b + 1] = mx[b]; b--; } mx[b + 1] = t; }
    for (int a = 1; a < n; a++) { short t = my[a]; int b = a - 1; while (b >= 0 && my[b] > t) { my[b + 1] = my[b]; b--; } my[b + 1] = t; }
    const int medx = mx[n / 2], medy = my[n / 2];
    int cvx[24], cvy[24], nc = 0;
    ic_put24(cvx, cvy, &nc, ox, oy);
    for (int r = 0; r <= 4; r += 2) {                                 // the region's and the picture's motion, and a little around them
        ic_put24(cvx, cvy, &nc, medx + r, medy); ic_put24(cvx, cvy, &nc, medx - r, medy); ic_put24(cvx, cvy, &nc, medx, medy + r); ic_put24(cvx, cvy, &nc, medx, medy - r);
        ic_put24(cvx, cvy, &nc, gvx + r, gvy); ic_put24(cvx, cvy, &nc, gvx - r, gvy); ic_put24(cvx, cvy, &nc, gvx, gvy + r); ic_put24(cvx, cvy, &nc, gvx, gvy - r);
    }
    {   // the backward field where this block lands: its reverse
        const int tx = ic_clampi((bx * 8 + 4 + ox) / 8, 0, bw - 1), ty = ic_clampi((by * 8 + 4 + oy) / 8, 0, bh - 1);
        ic_put24(cvx, cvy, &nc, -other[2 * (ty * bw + tx)], -other[2 * (ty * bw + tx) + 1]);
    }
    const int nb[4][2] = {{-3, 0}, {3, 0}, {0, -3}, {0, 3}};
    for (int k = 0; k < 4; k++) { const int xx = ic_clampi(bx + nb[k][0], 0, bw - 1), yy = ic_clampi(by + nb[k][1], 0, bh - 1); ic_put24(cvx, cvy, &nc, in[2 * (yy * bw + xx)], in[2 * (yy * bw + xx) + 1]); }
    const int cx = bx * 8 + 4, cy = by * 8 + 4;
    // the match over 32x32 plus a pull towards the region's motion: a jump to another copy of the pattern costs as much as a
    // clearly worse match, so the region stays in one piece; real separate motion (an edge, a mob) still wins by its match
    // a block of the picture never takes its content from the bars round it (a taskbar, a window border): that's the smear
    // of dark blobs dragged into the game along the bottom
    const bool inside = cx >= vx0 && cx < vx1 && cy >= vy0 && cy < vy1;
    int best = ic_alias_cost(A, B, p, w, h, cx, cy, inside, vx0, vy0, vx1, vy1, medx, medy, gvx, gvy, ox, oy, (1 << 30) - 1), bvx = ox, bvy = oy;
    if (best == (1 << 30) - 1) { bvx = medx; bvy = medy; best = ic_alias_cost(A, B, p, w, h, cx, cy, inside, vx0, vy0, vx1, vy1, medx, medy, gvx, gvy, medx, medy, (1 << 30) - 1); if (best == (1 << 30) - 1) { bvx = 0; bvy = 0; } }
#ifndef IC_AF_OK
#define IC_AF_OK 512
#endif
    if (best <= IC_AF_OK && bvx == ox && bvy == oy) return;          // (2 levels a pixel over the whole window, and the region's own motion: noise is all that's left to match better)
    for (int k = 1; k < nc; k++) { const int c = ic_alias_cost(A, B, p, w, h, cx, cy, inside, vx0, vy0, vx1, vy1, medx, medy, gvx, gvy, cvx[k], cvy[k], best); if (c < best) { best = c; bvx = cvx[k]; bvy = cvy[k]; } }
    out[2 * i] = (short)bvx; out[2 * i + 1] = (short)bvy;
}
IC_HD int ic_max2i(int a, int b) { return a > b ? a : b; }
IC_HD void ic_put32(const short* in, int bw, int l, int t, int r, int b, short* sx, short* sy, int* n, int x, int y) { if (*n < 32 && x >= l && x < r && y >= t && y < b) { sx[*n] = in[2 * (y * bw + x)]; sy[*n] = in[2 * (y * bw + x) + 1]; ++*n; } }
// ---- the screen's edges follow the camera. Turning, the strip at the edge is new picture (it wasn't in the last frame) or
// a tall thing whose shape changes fast (a mountain growing and shrinking at the border); the motion search there finds
// nothing real and picks something wrong (a mountain "sliding down" while everything turns sideways). A block in the
// edge band takes the motion of the picture just inside the band (the median of a few blocks along its row / column,
// beside it on the inner side), unless its own motion fits clearly better - something there really moving on its own
// (a player, a projectile) keeps it.
IC_HD void ic_edge_cam_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, short* out, int bw, int bh, int bx, int by,
                             int vx0, int vy0, int vx1, int vy1, const short* other = 0) {
    const int i = by * bw + bx;
    const int ox = in[2 * i], oy = in[2 * i + 1];
    out[2 * i] = (short)ox; out[2 * i + 1] = (short)oy;
    const int l = vx0 >> 3, t = vy0 >> 3, r = (vx1 + 7) >> 3, b = (vy1 + 7) >> 3;
    const int vw = r - l, vh = b - t; if (vw < 24 || vh < 16) return;
    const int bandX = ic_max2i(4, vw / 10), bandY = ic_max2i(4, vh / 10);
    const int dl = bx - l, dr = r - 1 - bx, dt = by - t, db = b - 1 - by;
    if (dl < 0 || dr < 0 || dt < 0 || db < 0) return;                 // (outside the picture: the bars)
    const bool inL = dl < bandX, inR = dr < bandX, inT = dt < bandY, inB = db < bandY;
    if (!inL && !inR && !inT && !inB) return;
    short sx[32], sy[32]; int n = 0;
    for (int k = 0; k < 4; k++) for (int d = -3; d <= 3; d += 2) {
        if (inL) ic_put32(in, bw, l, t, r, b, sx, sy, &n, l + bandX + 2 * k, by + d);
        if (inR) ic_put32(in, bw, l, t, r, b, sx, sy, &n, r - 1 - bandX - 2 * k, by + d);
        if (inT) ic_put32(in, bw, l, t, r, b, sx, sy, &n, bx + d, t + bandY + 2 * k);
        if (inB) ic_put32(in, bw, l, t, r, b, sx, sy, &n, bx + d, b - 1 - bandY - 2 * k);
    }
    if (n < 6) return;
    for (int a = 1; a < n; a++) { short v = sx[a]; int c = a - 1; while (c >= 0 && sx[c] > v) { sx[c + 1] = sx[c]; c--; } sx[c + 1] = v; }
    for (int a = 1; a < n; a++) { short v = sy[a]; int c = a - 1; while (c >= 0 && sy[c] > v) { sy[c + 1] = sy[c]; c--; } sy[c + 1] = v; }
    const int cx = sx[n / 2], cy = sy[n / 2];
    // the inside must agree with itself (a real camera motion there), else there's nothing to go by
    int agree = 0; for (int a = 0; a < n; a++) agree += ic_absi(sx[a] - cx) + ic_absi(sy[a] - cy) <= 3 + (ic_absi(cx) + ic_absi(cy)) / 5;
    // (sx, sy are sorted per axis: count by the sorted lists is only a rough check - the spread of the middle half)
    const int sprX = sx[n * 3 / 4] - sx[n / 4], sprY = sy[n * 3 / 4] - sy[n / 4];
    (void)agree;
    if (sprX + sprY > 4 + (ic_absi(cx) + ic_absi(cy)) / 3) return;
    const int dev = ic_absi(ox - cx) + ic_absi(oy - cy);
    if (dev <= 2 + (ic_absi(cx) + ic_absi(cy)) / 8) return;           // already moving with it
    const int pcx = bx * 8 + 4, pcy = by * 8 + 4;
    const int own = ic_sad32(A, B, p, w, h, pcx, pcy, ox, oy, 1 << 30), cam = ic_sad32(A, B, p, w, h, pcx, pcy, cx, cy, 1 << 30);
    // its own motion only if it matches far better (and well): something moving on its own
    if (own * 5 < cam * 3 && own < 256 * 10) return;
    // nor where both searches, there and back, agree on it and it matches at least as well (a post going by near the edge, what's behind it)
    if (other && own <= cam && ic_fb_ok(in, other, bw, bh, bx, by)) return;
    out[2 * i] = (short)cx; out[2 * i + 1] = (short)cy;
}
// ---- "Never show blocks". A square in the blur needs the motion to jump from one block to the next; a field without jumps
// can't make one. For fast moments (or always, when asked) the field is averaged over 5x5 blocks - k of the way - so it
// changes only gradually everywhere: a wrong guess bends and smears the picture a little, it can't cut a square out of it.
// own (ic_own_*): blocks with a verified motion of their own keep it, and aren't averaged into the picture round them.
// the known blocks (255) round a block: how many move alike (as the first of them), and their mean motion
IC_HD bool ic_own_same(const short* f, int i, int j) {
    const int vx = f[2 * i], vy = f[2 * i + 1], d = ic_min2(1000, ic_absi(f[2 * j] - vx) > ic_absi(f[2 * j + 1] - vy) ? ic_absi(f[2 * j] - vx) : ic_absi(f[2 * j + 1] - vy));
    return d * 20 <= 40 + 3 * (ic_absi(vx) > ic_absi(vy) ? ic_absi(vx) : ic_absi(vy));
}
IC_HD int ic_own_around(const short* f, const ic_u8* K, int bw, int bh, int bx, int by, int* ux, int* uy) {
    int best = 0;
    for (int a = 0; a < 9; a++) {
        const int xa = bx + a % 3 - 1, ya = by + a / 3 - 1; if (a == 4 || xa < 0 || ya < 0 || xa >= bw || ya >= bh || K[ya * bw + xa] != 255) continue;
        int n = 0, sx = 0, sy = 0;
        for (int b = 0; b < 9; b++) { const int x = bx + b % 3 - 1, y = by + b / 3 - 1; if (b == 4 || x < 0 || y < 0 || x >= bw || y >= bh || K[y * bw + x] != 255) continue;
            if (ic_own_same(f, ya * bw + xa, y * bw + x)) { n++; sx += f[2 * (y * bw + x)]; sy += f[2 * (y * bw + x) + 1]; } }
        if (n > best) { best = n; *ux = (int)ic_floorf((float)sx / n + 0.5f); *uy = (int)ic_floorf((float)sy / n + 0.5f); }
        if (best >= 4) break;
    }
    return best;
}
#ifndef IC_ALIKE
#define IC_ALIKE 8
#endif
IC_HD void ic_box_smooth_block(const short* in, short* out, int bw, int bh, int bx, int by, float k, const ic_u8* own, int alike) {   // alike (Fast): only with those that go much the same way - where two things meet nothing in between is true
    const int i = by * bw + bx, tol = 4 + (ic_absi(in[2 * i]) + ic_absi(in[2 * i + 1])) / IC_ALIKE; float sx = 0.f, sy = 0.f; int n = 0;
    if (own && own[i] && own[i] != 255) { int ux = in[2 * i], uy = in[2 * i + 1]; ic_own_around(in, own, bw, bh, bx, by, &ux, &uy); out[2 * i] = (short)ux; out[2 * i + 1] = (short)uy; return; }
    const bool mine = own && own[i];                                   // each with its own kind: a thing's blocks with the thing's, the picture's with the picture's
    for (int dy = -2; dy <= 2; dy++) for (int dx = -2; dx <= 2; dx++) {
        const int x = ic_clampi(bx + dx, 0, bw - 1), y = ic_clampi(by + dy, 0, bh - 1), j = y * bw + x;
        if (own && (mine ? own[j] != 255 || !ic_own_same(in, i, j) : own[j] != 0)) continue;
        if (alike && ic_absi(in[2 * j] - in[2 * i]) + ic_absi(in[2 * j + 1] - in[2 * i + 1]) > tol) continue;
        sx += (float)in[2 * j]; sy += (float)in[2 * j + 1]; n++;
    }
    const float vx = (float)in[2 * i], vy = (float)in[2 * i + 1];
    const float ox = vx + k * (sx / (float)n - vx), oy = vy + k * (sy / (float)n - vy);
    out[2 * i] = (short)(ox < 0.f ? ox - 0.5f : ox + 0.5f); out[2 * i + 1] = (short)(oy < 0.f ? oy - 0.5f : oy + 0.5f);
}
// ---- things with a motion of their own, in a fast moment. The smoothing above can't tell a wrong guess from a player running across
// the view while the camera turns: averaged with the turn, his motion was gone, and he melted into the background or stood there twice.
// A block is known to move on its own when everything speaks for it:
//   1. its motion isn't the picture's (more than IC_OWN_D px, or a quarter of the speed, off the overall motion g),
//   2. it explains the block's pixels, at least twice as well as g does (ic_sad8, at most IC_OWN_SAD a pixel),
//   3. A -> B -> A comes back to within 2 px (or 15%), and
//   4. at least 3 of the 8 blocks round it move the same way (a look-alike stands alone).
// Then the blocks inside it that couldn't be told on their own (flat, or their motion lost) are filled in from those, and the map S marks
// every block the thing passes on its way from A to B. There the pair counts as unsmoothed (ic_smk_at): per-pixel motion, the choice
// between two motions, covered and uncovered background, the object layer - all of it, just as in a calm moment.
// Layout of the map (bytes, bw x bh each): A's blocks, B's blocks (step 1), A's, B's (filled in), S.
#ifndef IC_OWN_D
#define IC_OWN_D 8
#endif
#ifndef IC_OWN_N
#define IC_OWN_N 4
#endif
#ifndef IC_OWN_Q
#define IC_OWN_Q 2
#endif
#ifndef IC_OWN_SAD
#define IC_OWN_SAD 6
#endif
IC_HD bool ic_own_other(int vx, int vy, int gx, int gy) {
    const int d = ic_absi(vx - gx) > ic_absi(vy - gy) ? ic_absi(vx - gx) : ic_absi(vy - gy), m = ic_absi(gx) > ic_absi(gy) ? ic_absi(gx) : ic_absi(gy);
    return d > IC_OWN_D && IC_OWN_Q * d > m;
}
IC_HD int ic_own_find(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* f, const short* o, int bw, int bh, int bx, int by, int gx, int gy) {
    const int i = by * bw + bx, vx = f[2 * i], vy = f[2 * i + 1];
    if (!ic_own_other(vx, vy, gx, gy)) return 0;
    const int tx = ic_clampi((bx * 8 + 4 + vx) >> 3, 0, bw - 1), ty = ic_clampi((by * 8 + 4 + vy) >> 3, 0, bh - 1), sp = ic_absi(vx) > ic_absi(vy) ? ic_absi(vx) : ic_absi(vy); bool back = false;
    for (int k = 0; k < 9 && !back; k++) {                             // (any block where it lands: it covers parts of up to four)
        const int j = ic_clampi(ty + k / 3 - 1, 0, bh - 1) * bw + ic_clampi(tx + k % 3 - 1, 0, bw - 1), e = ic_absi(vx + o[2 * j]) > ic_absi(vy + o[2 * j + 1]) ? ic_absi(vx + o[2 * j]) : ic_absi(vy + o[2 * j + 1]);
        back = e * 20 <= 40 + 3 * sp; }
    if (!back) return 0;
    int n = 0; for (int k = 0; k < 9; k++) { const int x = bx + k % 3 - 1, y = by + k / 3 - 1; if (k != 4 && x >= 0 && y >= 0 && x < bw && y < bh) n += ic_own_same(f, i, y * bw + x); }
    if (n < IC_OWN_N) return 0;
    const int s = ic_sad8(A, B, p, w, h, bx * 8, by * 8, vx, vy, 64 * IC_OWN_SAD); if (s >= 64 * IC_OWN_SAD) return 0;
    return ic_sad8(A, B, p, w, h, bx * 8, by * 8, gx, gy, 2 * s + 64) >= 2 * s + 64 ? 255 : 0;
}
// a block not known, with known ones round it (at least 3 of 8, moving alike): does their motion explain it at least as well as the picture's?
// Then it's part of the thing: 255 if it moves so already, 128 if its own motion was lost (it takes theirs: ic_box_smooth_block)
IC_HD int ic_own_fill(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* f, const ic_u8* K, int bw, int bh, int bx, int by, int gx, int gy) {
    const int i = by * bw + bx; if (K[i]) return K[i];
    int ux, uy; if (ic_own_around(f, K, bw, bh, bx, by, &ux, &uy) < 3) return 0;
    const int s = ic_sad8(A, B, p, w, h, bx * 8, by * 8, ux, uy, 1 << 30);
    if (ic_sad8(A, B, p, w, h, bx * 8, by * 8, gx, gy, s) < s) return 0;
    const int d = ic_absi(f[2 * i] - ux) > ic_absi(f[2 * i + 1] - uy) ? ic_absi(f[2 * i] - ux) : ic_absi(f[2 * i + 1] - uy);
    return d <= 2 ? 255 : 128;
}
IC_HD void ic_own_sweep(const short* f, int bw, int bh, int bx, int by, ic_u8* S) {   // (many write the same 255: no order needed)
    const int i = by * bw + bx, vx = f[2 * i], vy = f[2 * i + 1], sp = ic_absi(vx) > ic_absi(vy) ? ic_absi(vx) : ic_absi(vy), n = sp / 8 + 1;
    for (int k = 0; k <= n; k++) {
        const int x = (bx * 8 + vx * k / n + 4096) / 8 - 512, y = (by * 8 + vy * k / n + 4096) / 8 - 512;
        for (int q = -1; q <= 2; q++) for (int r = -1; r <= 2; r++) if (x + r >= 0 && y + q >= 0 && x + r < bw && y + q < bh) S[(y + q) * bw + x + r] = 255;
    }
}
// ---- steady over time. A block whose motion swings about from one frame pair to the next while everything round it moves on
// steadily isn't shaking - the search lost it (fast turns: look-alikes, blur, things changing shape) and every wrong guess is
// a piece of picture going the wrong way: the artifacts in a fast turn. Here a block is checked against the motion round it
// (median of 9, two blocks apart) and against its own motion in the previous pair: off from both - while the area round it
// moved the same way in both pairs - it takes the area's motion, as far as it was off. A thing that really moves on its own
// keeps doing so from pair to pair, and keeps its motion. prev: the previous pair's field (same direction), 0: none.
IC_HD void ic_sortn(short* v, int n) { for (int a = 1; a < n; a++) { short t = v[a]; int b = a - 1; while (b >= 0 && v[b] > t) { v[b + 1] = v[b]; b--; } v[b + 1] = t; } }
IC_HD void ic_temporal_block(const short* in, const short* prev, short* out, int bw, int bh, int bx, int by,
                              const ic_u8* A = 0, const ic_u8* B = 0, int p = 0, int w = 0, int h = 0) {
    const int i = by * bw + bx;
    const int vx = in[2 * i], vy = in[2 * i + 1];
    out[2 * i] = (short)vx; out[2 * i + 1] = (short)vy;
    if (!prev) return;
    // the area: 5x5 samples 3 blocks apart (about 100 px round it at 1080p) - wide enough that a turn's lost patch is outvoted
    short cx[25], cy[25], px[25], py[25]; int n = 0;
    for (int dy = -6; dy <= 6; dy += 3) for (int dx = -6; dx <= 6; dx += 3) {
        const int x = ic_clampi(bx + dx, 0, bw - 1), y = ic_clampi(by + dy, 0, bh - 1), j = y * bw + x;
        cx[n] = in[2 * j]; cy[n] = in[2 * j + 1]; px[n] = prev[2 * j]; py[n] = prev[2 * j + 1]; n++;
    }
    ic_sortn(cx, n); ic_sortn(cy, n); ic_sortn(px, n); ic_sortn(py, n);
    const int mx = cx[n / 2], my = cy[n / 2], pmx = px[n / 2], pmy = py[n / 2];
    const float sp = (float)(ic_absi(mx) > ic_absi(my) ? ic_absi(mx) : ic_absi(my)), tol = 3.f + 0.25f * sp;
    // the area moves steadily (much the same in both pairs: a turn speeds up and slows down, it doesn't swing about)
    const float da = (float)(ic_absi(mx - pmx) > ic_absi(my - pmy) ? ic_absi(mx - pmx) : ic_absi(my - pmy));
    if (da > 2.f * tol + 4.f) return;
    const float dm = (float)(ic_absi(vx - mx) > ic_absi(vy - my) ? ic_absi(vx - mx) : ic_absi(vy - my));
    const float dp = (float)(ic_absi(vx - prev[2 * i]) > ic_absi(vy - prev[2 * i + 1]) ? ic_absi(vx - prev[2 * i]) : ic_absi(vy - prev[2 * i + 1]));
    float d = dm < dp ? dm : dp;                                       // off from both: the nearer one decides how much
    // a small thing moving on its own (a casing, a marker): it isn't at this block in the previous pair, it was one step back along
    // its motion - the previous field there moving the same way means it's a steady object, not a swing: kept. (Back is -v for
    // the forward field and +v for the backward one; both are looked at.)
    for (int sg = -1; sg <= 1 && d > tol; sg += 2) {
        const int qx = ic_clampi((bx * 8 + 4 + sg * vx) >> 3, 0, bw - 1), qy = ic_clampi((by * 8 + 4 + sg * vy) >> 3, 0, bh - 1), j = qy * bw + qx;
        const float dc = (float)(ic_absi(vx - prev[2 * j]) > ic_absi(vy - prev[2 * j + 1]) ? ic_absi(vx - prev[2 * j]) : ic_absi(vy - prev[2 * j + 1]));
        const float own = (float)(ic_absi(vx) > ic_absi(vy) ? ic_absi(vx) : ic_absi(vy));
        if (dc <= 3.f + 0.25f * own) d = 0.f;                         // (a thrown thing curves and slows a little each frame)
        else d = dc < d ? dc : d;
    }
    if (d <= tol) return;
    // the block's own motion explains its pixels clearly better than the area's (a thing moving on its own - a casing just thrown
    // out has no history to agree with): it's real, kept. A swing (lost in a fast blurry turn) matches no better than the area
    if (A && B) {
        const int so = ic_sad8(A, B, p, w, h, bx * 8, by * 8, vx, vy, 1 << 30), sm = ic_sad8(A, B, p, w, h, bx * 8, by * 8, mx, my, 1 << 30);
        if (so * 2 < sm && so < 64 * 24) return;
    }
    const float k = ic_clampf(d / tol - 1.f, 0.f, 1.f);
    const float ox = (float)vx + k * (float)(mx - vx), oy = (float)vy + k * (float)(my - vy);
    out[2 * i] = (short)(ox < 0.f ? ox - 0.5f : ox + 0.5f); out[2 * i + 1] = (short)(oy < 0.f ? oy - 0.5f : oy + 0.5f);
}
IC_HD void ic_edge_fix_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, short* out, int bw, int bh, int bx, int by, int mode,
                             int vx0, int vy0, int vx1, int vy1) {
    // (vx0, vy0) - (vx1, vy1): the moving part of the picture in pixels - the frame, less still bars along its sides (a taskbar,
    // a title bar, the black or desktop round a windowed game): content goes under those exactly as past the frame's edge
    const int i = by * bw + bx;
    out[2 * i] = in[2 * i]; out[2 * i + 1] = in[2 * i + 1];
    if (mode == 1) return;
    const int x0 = bx * 8, y0 = by * 8;
    if (x0 < vx0 || y0 < vy0 || x0 + 8 > vx1 || y0 + 8 > vy1) return;   // in a bar: its own (still) motion
    const int cb0 = (vx0 + 7) / 8, cb1 = vx1 / 8 - 1, rb0 = (vy0 + 7) / 8, rb1 = vy1 / 8 - 1;   // the blocks inside
    if (cb1 - cb0 < 8 || rb1 - rb0 < 8) return;
    const float fx0 = (float)vx0, fy0 = (float)vy0, fx1 = (float)vx1, fy1 = (float)vy1;
    float ox = in[2 * i], oy = in[2 * i + 1];
    float ex = ox, ey = oy; bool have = false;
    const int RX = (cb1 - cb0) / 3, RY = (rb1 - rb0) / 3;
    if (bx - cb0 < RX) {                                            // from the left edge
        for (int k = bx + 1; k < bx + RX && k + 2 <= cb1; k++) {
            float ux, uy; ic_edge_vec(in, bw, bh, k, by, &ux, &uy);
            if (8 * k + ux < fx0 || 8 * k + 8 + ux > fx1) continue;   // its own match is outside too: further in
            float wx, wy; ic_edge_vec(in, bw, bh, k + 2, by, &wx, &wy);
            float sx = ic_clampf((ux - wx) * 0.5f, -1.5f, 1.5f), sy = ic_clampf((uy - wy) * 0.5f, -1.5f, 1.5f);
            float cx = ux + sx * (float)(k - bx), cy = uy + sy * (float)(k - bx);
            if ((float)x0 + cx < fx0) { ex = cx; ey = cy; have = true; }   // it reaches outside the other frame
            break;
        }
    }
    if (!have && cb1 - bx < RX) {                                   // from the right edge
        for (int k = bx - 1; k > bx - RX && k - 2 >= cb0; k--) {
            float ux, uy; ic_edge_vec(in, bw, bh, k, by, &ux, &uy);
            if (8 * k + ux < fx0 || 8 * k + 8 + ux > fx1) continue;
            float wx, wy; ic_edge_vec(in, bw, bh, k - 2, by, &wx, &wy);
            float sx = ic_clampf((ux - wx) * 0.5f, -1.5f, 1.5f), sy = ic_clampf((uy - wy) * 0.5f, -1.5f, 1.5f);
            float cx = ux + sx * (float)(bx - k), cy = uy + sy * (float)(bx - k);
            if ((float)x0 + 8.f + cx > fx1) { ex = cx; ey = cy; have = true; }
            break;
        }
    }
    if (by - rb0 < RY) {                                            // from the top edge (a turn up / down)
        for (int k = by + 1; k < by + RY && k + 2 <= rb1; k++) {
            float ux, uy; ic_edge_vecv(in, bw, bh, bx, k, &ux, &uy);
            if (8 * k + uy < fy0 || 8 * k + 8 + uy > fy1) continue;
            float wx, wy; ic_edge_vecv(in, bw, bh, bx, k + 2, &wx, &wy);
            float sx = ic_clampf((ux - wx) * 0.5f, -1.5f, 1.5f), sy = ic_clampf((uy - wy) * 0.5f, -1.5f, 1.5f);
            float cx = ux + sx * (float)(k - by), cy = uy + sy * (float)(k - by);
            if ((float)y0 + cy < fy0) { if (!have) { ex = cx; ey = cy; } else { ey = cy; } have = true; }
            break;
        }
    } else if (rb1 - by < RY) {                                     // from the bottom edge
        for (int k = by - 1; k > by - RY && k - 2 >= rb0; k--) {
            float ux, uy; ic_edge_vecv(in, bw, bh, bx, k, &ux, &uy);
            if (8 * k + uy < fy0 || 8 * k + 8 + uy > fy1) continue;
            float wx, wy; ic_edge_vecv(in, bw, bh, bx, k - 2, &wx, &wy);
            float sx = ic_clampf((ux - wx) * 0.5f, -1.5f, 1.5f), sy = ic_clampf((uy - wy) * 0.5f, -1.5f, 1.5f);
            float cx = ux + sx * (float)(by - k), cy = uy + sy * (float)(by - k);
            if ((float)y0 + 8.f + cy > fy1) { if (!have) { ex = cx; ey = cy; } else { ey = cy; } have = true; }
            break;
        }
    }
    if (!have) return;
    // its own motion: kept if it matches (something holding still at the edge, or a real local motion); its match quality is
    // judged against the block's own detail (a flat block matches anything)
    int gs = 0;
    for (int yy = 0; yy < 8; yy++) for (int xx = 0; xx < 8; xx++) {
        int x = ic_clampi(x0 + xx, 0, w - 1), y = ic_clampi(y0 + yy, 0, h - 1), a = A[(long long)y * p + x];
        gs += ic_absi(a - (int)A[(long long)y * p + ic_clampi(x + 1, 0, w - 1)]) + ic_absi(a - (int)A[(long long)ic_clampi(y + 1, 0, h - 1) * p + x]);
    }
    const int ivx = (int)ox, ivy = (int)oy;
    const bool ownIn = x0 + ivx >= vx0 && y0 + ivy >= vy0 && x0 + 8 + ivx <= vx1 && y0 + 8 + ivy <= vy1;
    const int sad = ic_sad8(A, B, p, w, h, x0, y0, ivx, ivy, 1 << 30);
    const float m = sad * (1.f / 64.f), g = gs * (1.f / 128.f);
    const bool good = ownIn && m < 4.f + 0.35f * g;
    if (good && ic_absf(ox - ex) + ic_absf(oy - ey) > 2.f) return;   // a match of its own, different from the turn: keep it
    // its own motion lands inside and matches better than the carried-on one would (a casing flying past near the edge, turning so
    // it matches itself only so-so): the carried-on motion is no improvement - kept
    if (ownIn && ic_absf(ox - ex) + ic_absf(oy - ey) > 2.f) {
        const int iex = (int)(ex + (ex >= 0.f ? 0.5f : -0.5f)), iey = (int)(ey + (ey >= 0.f ? 0.5f : -0.5f));
        if (x0 + iex >= vx0 && y0 + iey >= vy0 && x0 + 8 + iex <= vx1 && y0 + 8 + iey <= vy1 && sad < ic_sad8(A, B, p, w, h, x0, y0, iex, iey, 1 << 30)) return;
    }
    out[2 * i] = (short)(ex + (ex >= 0.f ? 0.5f : -0.5f)); out[2 * i + 1] = (short)(ey + (ey >= 0.f ? 0.5f : -0.5f));
}
// the fallback motion: each block's motion averaged with its neighbours' (5x5 blocks, weighted by their confidence, so bad
// blocks don't pollute it) - smooth, so it can't make block edges, and still following the scene (a camera turn keeps streaking)
IC_HD void ic_smooth_block(const short* F, const ic_u8* C, int bw, int bh, int bx, int by, short* out) {
    float sx = 0, sy = 0, sw = 0;
    for (int oy = -2; oy <= 2; oy++) for (int ox = -2; ox <= 2; ox++) {
        int x = ic_clampi(bx + ox, 0, bw - 1), y = ic_clampi(by + oy, 0, bh - 1), i = y * bw + x;
        float wk = (0.05f + C[i] * (1.f / 255.f)) * ((ox == 0 ? 3.f : ic_absi(ox) == 1 ? 2.f : 1.f) * (oy == 0 ? 3.f : ic_absi(oy) == 1 ? 2.f : 1.f));
        sx += wk * F[2 * i]; sy += wk * F[2 * i + 1]; sw += wk;
    }
    out[2 * (by * bw + bx)] = (short)ic_floorf(sx / sw + 0.5f); out[2 * (by * bw + bx) + 1] = (short)ic_floorf(sy / sw + 0.5f);
}
IC_HD float ic_conf_at(const ic_u8* C, int bw, int bh, float x, float y) {
    float fx = ic_clampf((x - 3.5f) * 0.125f, 0.f, (float)(bw - 1)), fy = ic_clampf((y - 3.5f) * 0.125f, 0.f, (float)(bh - 1));
    int x0 = (int)fx, y0 = (int)fy, x1 = x0 + 1 < bw ? x0 + 1 : x0, y1 = y0 + 1 < bh ? y0 + 1 : y0; float ax = fx - x0, ay = fy - y0;
    float v = (1.f - ay) * ((1.f - ax) * C[y0 * bw + x0] + ax * C[y0 * bw + x1]) + ay * ((1.f - ax) * C[y1 * bw + x0] + ax * C[y1 * bw + x1]);
    return v * (1.f / 255.f);
}

// per-block detail (max - min of the 8x8 luma), for the camera fit: a flat block's motion is any motion
IC_HD void ic_blk_tex(const ic_u8* A, int p, int w, int h, int bw, int bx, int by, ic_u8* out) {
    int lo = 255, hi = 0;
    for (int yy = 0; yy < 8; yy++) for (int xx = 0; xx < 8; xx++) { int v = A[(long long)ic_clampi(by * 8 + yy, 0, h - 1) * p + ic_clampi(bx * 8 + xx, 0, w - 1)]; lo = v < lo ? v : lo; hi = v > hi ? v : hi; }
    out[by * bw + bx] = (ic_u8)(hi - lo);
}
// How far along the way from A to B a frame between them (M) has come, by one block: 128 + 256ths of the way off z0, 0: can't be said. Two columns share a place in
// out (bw / 2 wide): every other block, like a chess board
#define IC_AT_R 6
IC_HD void ic_mid_block(const ic_u8* A, const ic_u8* M, int p, int w, int h, const short* F, int bw, float z0, int gx, int by, ic_u8* out) {
    const int bx = 2 * gx + (by & 1); ic_u8* o = out + (ic_sz)by * (bw / 2) + gx; *o = 0; if (bx >= bw) return; const short* f = F + 2 * ((ic_sz)by * bw + bx); const int vx = f[0], vy = f[1], X = 8 * bx, Y = 8 * by;
    const int hor = ic_absi(vx) >= ic_absi(vy), maj = hor ? vx : vy, mnr = hor ? vy : vx, len = ic_absi(maj); if (len < 5 || X + 8 > w || Y + 8 > h) return;
    int lo = 255, hi = 0; for (int k = 0; k < 16; k++) { const int v = A[(ic_sz)(Y + 2 * (k >> 2)) * p + X + 2 * (k & 3) + (k >> 2 & 1)]; lo = v < lo ? v : lo; hi = v > hi ? v : hi; } if (hi - lo < 10) return;
    const float sl = (float)mnr / (float)maj, sg = maj < 0 ? -1.f : 1.f; const int c = (int)(z0 * (float)len + .5f), R = ic_min2(IC_AT_R, 1 + (len >> 2)); int s[2 * IC_AT_R + 1], b = -1;
    for (int k = -R; k <= R; k++) { const float m = sg * (float)(c + k); const int dm = (int)m, dn = (int)ic_floorf(m * sl + .5f), dx = hor ? dm : dn, dy = hor ? dn : dm; if (X + dx < 0 || Y + dy < 0 || X + dx + 8 > w || Y + dy + 8 > h) return;
        int e = 0; for (int j = 0; j < 16; j++) { const int x = X + 2 * (j & 3) + (j >> 2 & 1), y = Y + 2 * (j >> 2); e += ic_absi((int)A[(ic_sz)y * p + x] - (int)M[(ic_sz)(y + dy) * p + x + dx]); } s[k + R] = e; if (b < 0 || e < s[b]) b = k + R; }
    if (b == 0 || b == 2 * R || s[b] > 16 * 12) return; const int l = s[b - 1], r = s[b + 1], q = l + r - 2 * s[b]; if (q < 24) return;   // (flat, or nothing like it there)
    const float z = ((float)(c + b - R) + .5f * (float)(l - r) / (float)q) / (float)len; *o = (ic_u8)ic_clampi(128 + (int)ic_floorf((z - z0) * 256.f + .5f), 1, 255);
}
IC_HD void ic_cam_fix_block(short* F, const ic_u8* A, const ic_u8* B, int p, int w, int h, int bw, int bh, int bx, int by, const float* Hm, const ic_u8* OM, int strict) {
    int i = 2 * (by * bw + bx), vx = F[i], vy = F[i + 1];
    if (OM) {                                                       // HUD pixels in or right next to the block: it stays as it is
        for (int yy = by * 8 - 2; yy < by * 8 + 10; yy++) for (int xx = bx * 8 - 2; xx < bx * 8 + 10; xx++) {
            if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
            if (OM[(long long)yy * w + xx] >= 252) return;
        }
    }
    float cx = bx * 8.f + 3.5f, cy = by * 8.f + 3.5f, z = Hm[6] * cx + Hm[7] * cy + Hm[8];
    if (z < 1e-3f && z > -1e-3f) return;
    float px = (Hm[0] * cx + Hm[1] * cy + Hm[2]) / z, py = (Hm[3] * cx + Hm[4] * cy + Hm[5]) / z;
    int hx = (int)ic_floorf(px - cx + 0.5f), hy = (int)ic_floorf(py - cy + 0.5f);
    if (ic_absi(hx - vx) <= 1 && ic_absi(hy - vy) <= 1) return;
    if (ic_absi(hx) > 1000 || ic_absi(hy) > 1000) return;
    int sc = ic_sad8(A, B, p, w, h, bx * 8, by * 8, vx, vy, 0x7fffffff);
    bool outH = bx * 8 + hx < 0 || by * 8 + hy < 0 || bx * 8 + hx + 8 > w || by * 8 + hy + 8 > h;   // the camera says: leaves the picture
    if (outH) { if (sc > 64 * IC_CAM_BAD) { F[i] = (short)hx; F[i + 1] = (short)hy; } return; }
    int sh = ic_sad8(A, B, p, w, h, bx * 8, by * 8, hx, hy, 0x7fffffff);
    {   // part of the block stays put where the camera's motion doesn't fit (a HUD edge, the gun): it's not plain background
        int stay = 0;
        for (int yy = 0; yy < 8; yy++) for (int xx = 0; xx < 8; xx++) {
            int x = bx * 8 + xx, y = by * 8 + yy; if (x >= w || y >= h) continue;
            int a = A[(long long)y * p + x], b0 = B[(long long)y * p + x], bh2 = B[(long long)ic_clampi(y + hy, 0, h - 1) * p + ic_clampi(x + hx, 0, w - 1)];
            if (ic_absi(a - b0) <= 4 && ic_absi(a - bh2) > 16) stay++;
        }
        if (stay >= IC_CAM_STAY) return;
    }
#ifndef IC_CAM_MODE
#define IC_CAM_MODE 0
#endif
    if (strict) { F[i] = (short)hx; F[i + 1] = (short)hy; return; }
    int margin = (IC_CAM_MODE == 1 || IC_CAM_MODE == 3) ? 0 : (sc / 8 > 64 ? sc / 8 : 64);
    bool badRule = IC_CAM_MODE != 2 && IC_CAM_MODE != 3 && sc > 64 * IC_CAM_BAD && sh <= sc + sc / 2;
    if (sh <= sc + margin || badRule) { F[i] = (short)hx; F[i + 1] = (short)hy; }
}

// ---- 3x3 median of a vector field (per component), one block
IC_HD int ic_med9(int* v) {
    for (int i = 0; i < 5; i++) { int m = i; for (int j = i + 1; j < 9; j++) if (v[j] < v[m]) m = j; int t = v[i]; v[i] = v[m]; v[m] = t; }
    return v[4];
}
// the motion of the 8x8 block containing (x, y) - no blending across blocks
// how far the field's motion is from v round (x, y): each of the 4 nearest blocks' own difference, blended bilinearly. The
// nearest block alone made this jump at every block border - any choice weighed by it came out in 8x8 squares; blending the
// motions first made a border between two right motions look wrong for both. sg = -1: a backward field (negated). linf: max of
// x / y instead of their sum.
IC_HD float ic_dev_bil2(const short* f, int bw, int bh, float x, float y, float vx, float vy, float sg, float* linf) {   // (returns the sum of both differences; *linf: the larger)
    float fx = ic_clampf((x - 3.5f) * 0.125f, 0.f, (float)(bw - 1)), fy = ic_clampf((y - 3.5f) * 0.125f, 0.f, (float)(bh - 1));
    const int x0 = (int)fx, y0 = (int)fy, x1 = x0 + 1 < bw ? x0 + 1 : x0, y1 = y0 + 1 < bh ? y0 + 1 : y0;
    const float ax = fx - (float)x0, ay = fy - (float)y0;
    const int bxs[4] = {x0, x1, x0, x1}, bys[4] = {y0, y0, y1, y1}; const float ws[4] = {(1.f - ax) * (1.f - ay), ax * (1.f - ay), (1.f - ax) * ay, ax * ay};
    float d = 0.f, m = 0.f;
    for (int k = 0; k < 4; k++) {
        const short* q = f + 2 * (bys[k] * bw + bxs[k]); const float ex = ic_absf(sg * (float)q[0] - vx), ey = ic_absf(sg * (float)q[1] - vy);
        d += ws[k] * (ex + ey); m += ws[k] * (ex > ey ? ex : ey);
    }
    *linf = m; return d;
}
IC_HD float ic_dev_bil(const short* f, int bw, int bh, float x, float y, float vx, float vy, float sg) { float m; ic_dev_bil2(f, bw, bh, x, y, vx, vy, sg, &m); return m; }
IC_HD void ic_vec_nn(const short* f, int bw, int bh, float x, float y, float* vx, float* vy) {
    int bx = ic_clampi((int)ic_floorf(x * 0.125f), 0, bw - 1), by = ic_clampi((int)ic_floorf(y * 0.125f), 0, bh - 1);
    *vx = (float)f[2 * (by * bw + bx)]; *vy = (float)f[2 * (by * bw + bx) + 1];
}
// ---- occlusion fill. A block of A that gets covered by B (or of B that was covered in A) has no match on the other side, so
// its motion is junk (whatever happened to look least bad). It's a background block: the neighbouring pair in time still
// sees it, and its motion there is its real one. F: the field to fix (on frame X's grid, X -> Y), G: the opposite field (Y's
// grid, Y -> X) for the forward/backward check, T: the neighbouring pair's field on X's grid pointing away from Y, sc: this
// gap / that gap. A block whose round trip X -> Y -> X misses by more than max(2 px, 10%) takes -T * sc - if T itself is
// sure of that spot (its own round trip lands; TG: T's opposite field).
IC_HD void ic_occ_fill_block(short* F, const short* G, const short* T, const short* TG, int bw, int bh, int bx, int by, float sc) {
    int i = 2 * (by * bw + bx); float vx = F[i], vy = F[i + 1], cx = bx * 8.f + 3.5f, cy = by * 8.f + 3.5f, gx_, gy_;
    ic_vec_nn(G, bw, bh, cx + vx, cy + vy, &gx_, &gy_);
    float m = ic_absf(vx) > ic_absf(vy) ? ic_absf(vx) : ic_absf(vy), tol = m * 0.1f > 2.f ? m * 0.1f : 2.f;
    if (ic_absf(vx + gx_) <= tol && ic_absf(vy + gy_) <= tol) return;                  // round trip lands: a real match
    float tx = T[i], ty = T[i + 1], ux, uy;
    ic_vec_nn(TG, bw, bh, cx + tx, cy + ty, &ux, &uy);
    float mt = ic_absf(tx) > ic_absf(ty) ? ic_absf(tx) : ic_absf(ty), tt = mt * 0.1f > 2.f ? mt * 0.1f : 2.f;
    if (ic_absf(tx + ux) > tt || ic_absf(ty + uy) > tt) return;                         // not sure there either: leave it
    float nx = -tx * sc, ny = -ty * sc;
    F[i] = (short)ic_floorf(nx + 0.5f); F[i + 1] = (short)ic_floorf(ny + 0.5f);
}

// Motion candidates per 32x32 tile (4x4 blocks) - up to 4 distinct motions found in the tile and the
// ring around it (96x96 px), from both fields. Stored right after the forward field: per tile {n, pad, v0x, v0y, ...}.
#define IC_TILE 4
#define IC_TCAND 4
#define IC_TRK 2                                           // small things crossing this tile (ic_trk_*): {n, then ax ay vx vy hx hy each}
#define IC_TRK0 (2 + 2 * IC_TCAND)
#define IC_TSTRIDE (IC_TRK0 + 2 + 6 * IC_TRK)
#ifndef IC_TRING
#define IC_TRING 4                                         // neighbourhood ring in blocks (4 = 32 px each side: 96x96 px)
#endif
IC_HD int ic_tiles_w(int bw) { return (bw + IC_TILE - 1) / IC_TILE; }
IC_HD const short* ic_tiles_of(const short* fab, int bw, int bh) { return fab + 2 * bw * bh; }
// a motion of its own: clearly apart from the area's (8 px, or half the area's speed) - not the same surface a little nearer or
// further, which moves a few px differently and showed everywhere as "things of their own"
IC_HD float ic_obj_tol(float ax, float ay, float bx, float by) {
    const float m = ic_absf(bx) > ic_absf(by) ? ic_absf(bx) : ic_absf(by), t = 0.5f * m; return t > 8.f ? t : 8.f;
}
IC_HD void ic_tiles_block(const short* fab, const short* fba, short* tiles, int bw, int bh, int tx, int ty) {
    // every distinct motion (up to 16) with its count; the list keeps the most common ones - and, if the most common few leave it
    // out, the most common motion clearly apart from the area's (a thing moving on its own covers few blocks: a fast casing lost
    // its place to the background's small variations, and nothing downstream could move it)
    short* volatile own = tiles + (ty * ic_tiles_w(bw) + tx) * IC_TSTRIDE;   // (volatile: each thread keeps its own copy, see gen_ptx.py)
    int vx[16], vy[16], cnt[16], n = 0;
    for (int f = 0; f < 2; f++) {
        const short* F = f ? fba : fab; int sg = f ? -1 : 1;
        for (int by = ty * IC_TILE - IC_TRING; by < ty * IC_TILE + IC_TILE + IC_TRING; by += 2)
            for (int bx = tx * IC_TILE - IC_TRING; bx < tx * IC_TILE + IC_TILE + IC_TRING; bx += 2) {
                if (bx < 0 || by < 0 || bx >= bw || by >= bh) continue;
                int x = sg * F[2 * (by * bw + bx)], y = sg * F[2 * (by * bw + bx) + 1], k = 0;
                for (; k < n; k++) if (vx[k] == x && vy[k] == y) { cnt[k]++; break; }
                if (k == n) {
                    if (n < 16) { vx[n] = x; vy[n] = y; cnt[n] = 1; n++; }
                    else { int m = 0; for (int q = 1; q < n; q++) if (cnt[q] < cnt[m]) m = q; if (cnt[m] <= 1) { vx[m] = x; vy[m] = y; cnt[m] = 1; } }
                }
            }
    }
    for (int a = 1; a < n; a++) for (int b = a; b > 0 && cnt[b] > cnt[b - 1]; b--) {   // most common motion first
        int t = cnt[b]; cnt[b] = cnt[b - 1]; cnt[b - 1] = t; t = vx[b]; vx[b] = vx[b - 1]; vx[b - 1] = t; t = vy[b]; vy[b] = vy[b - 1]; vy[b - 1] = t; }
#ifndef IC_TILES_OBJ
#define IC_TILES_OBJ 1
#endif
    if (n > IC_TCAND && IC_TILES_OBJ) {
        bool has = false; int obj = -1;
        for (int k = 1; k < n; k++) {
            const float tl = ic_obj_tol((float)vx[k], (float)vy[k], (float)vx[0], (float)vy[0]);
            if (ic_absf((float)(vx[k] - vx[0])) > tl || ic_absf((float)(vy[k] - vy[0])) > tl) { if (k < IC_TCAND) has = true; else if (obj < 0 && cnt[k] >= 2) obj = k; }
        }
        if (!has && obj >= 0) { vx[IC_TCAND - 1] = vx[obj]; vy[IC_TCAND - 1] = vy[obj]; }
        n = IC_TCAND;
    }
    if (n > IC_TCAND) n = IC_TCAND;
    short* o = own; o[0] = (short)n; o[1] = 0;
    for (int k = 0; k < IC_TCAND; k++) { o[2 + 2 * k] = (short)(k < n ? vx[k] : 0); o[3 + 2 * k] = (short)(k < n ? vy[k] : 0); }
}
// the speed of the neighbourhood: the most common motion of this quad's tile (its candidate list, ic_tiles_block), as the larger
// of |x| and |y|. Robust where the motion right here is garbage (leaves against the sky, repeating texture).
IC_HD float ic_tile_speed(const short* fab, int bw, int bh, float cx, float cy) {
    if (!fab) return 0.f;
    int tx = ic_clampi((int)(cx * 0.125f) / IC_TILE, 0, ic_tiles_w(bw) - 1), ty = ic_clampi((int)(cy * 0.125f) / IC_TILE, 0, (bh + IC_TILE - 1) / IC_TILE - 1);
    const short* T = ic_tiles_of(fab, bw, bh) + (ty * ic_tiles_w(bw) + tx) * IC_TSTRIDE;
    if (T[0] <= 0) return 0.f;
    float a = ic_absf((float)T[2]), b = ic_absf((float)T[3]); return a > b ? a : b;
}
// Cleanup after the motion search: each block also tries the dominant motions of its neighbourhood (the per-tile candidate
// list) and takes one that matches clearly better. Repeating content - text rows, characters, list items, tiles - lets a block
// lock onto the same-looking row next door; rigid things (a dragged window, a scrolling page, a camera pan) move as one, so
// the neighbourhood's real motion is in the list and lines up the actual content.
// how far a is from B's pixel (X, Y), less what a part of a pixel of motion makes on an edge: motions are whole pixels, and a bright line
// a third of a pixel off is a third of its height off on both its sides - that isn't another thing, nor a bad match
IC_HD int ic_hdiff(int a, const ic_u8* B, int p, int w, int h, int X, int Y) {
    const int b = B[(long long)Y * p + X], d = a - b, m = ic_absi(d); if (m <= 8) return m; int e = 0;
    const ic_u8* q = B + (long long)Y * p + X; const int sg = d > 0 ? 1 : -1;
    if (X > 0) e = ic_max2i(e, sg * ((int)q[-1] - b)); if (X < w - 1) e = ic_max2i(e, sg * ((int)q[1] - b)); if (Y > 0) e = ic_max2i(e, sg * ((int)q[-p] - b)); if (Y < h - 1) e = ic_max2i(e, sg * ((int)q[p] - b));
    return ic_max2i(m - e * 2 / 5, 0);
}
// a pixel this motion doesn't explain
IC_HD int ic_unexplained(const ic_u8* A, const ic_u8* B, int p, int w, int h, int x, int y, int vx, int vy) {
    return ic_hdiff(A[(long long)y * p + x], B, p, w, h, ic_clampi(x + vx, 0, w - 1), ic_clampi(y + vy, 0, h - 1)) > IC_SMALL_T;
}
IC_HD int ic_msad(const ic_u8* A, const ic_u8* B, int p, int w, int h, const int* sx, const int* sy, int ns, int ux, int uy, int lim) {
    int c = 0;
    // truncated: the changed pixels are the thing as it is in A (they match under its motion) and the background where the thing
    // sits in B (they match nothing) - the latter mustn't drown the former
    for (int k = 0; k < ns && c < lim; k++) c += ic_min2(ic_hdiff(A[(long long)sy[k] * p + sx[k]], B, p, w, h, ic_clampi(sx[k] + ux, 0, w - 1), ic_clampi(sy[k] + uy, 0, h - 1)), 30);
    return c;
}
// ... with a little extra for the way there: a match no better than one nearer by is no reason to go farther (a pole looks the same all the way up)
IC_HD int ic_msadf(const ic_u8* A, const ic_u8* B, int p, int w, int h, const int* sx, const int* sy, int ns, int ux, int uy, int lim, int cx, int cy) {
    const int pen = ns * (ic_absi(ux - cx) + ic_absi(uy - cy)) / 48; return pen >= lim ? lim : pen + ic_msad(A, B, p, w, h, sx, sy, ns, ux, uy, lim - pen);
}
// the most pixels of a w0 x h0 patch at (x, y) - every sth of them, both ways - this motion can leave unexplained, from the sums of its rows
// alone (in words: a twentieth of the reads asking each one takes; most blocks have none)
IC_HD int ic_unexpl_max(const ic_u8* A, const ic_u8* B, int p, int w, int h, int x, int y, int n4, int h0, int st, int vx, int vy) {
    if (x < 0 || y < 0 || x + 4 * n4 > w || y + h0 > h || x + vx < 0 || y + vy < 0 || x + vx + 4 * n4 > w || y + vy + h0 > h) return 1 << 20;
    const unsigned mask = st == 2 ? 0x00ff00ffu : 0xffffffffu; int c = 0;
    for (int j = 0; j < h0; j += st) { int s = 0; const ic_u8* a = A + (long long)(y + j) * p + x; const ic_u8* b = B + (long long)(y + j + vy) * p + x + vx;
        for (int i = 0; i < n4; i++) s = ic_sad4((unsigned)ic_px5(a + 4 * i) & mask, (unsigned)ic_px5(b + 4 * i) & mask, s);
        c += s / (IC_SMALL_T + 1); }
    return c;
}
// The pixels of a block (n x n of them from (x, y), every st-th) its motion doesn't explain, and how badly it misses them.
struct ic_smallq { int ns, lo, hi, c0; int sx[64], sy[64]; };
IC_HD void ic_small_px(const ic_u8* A, const ic_u8* B, int p, int w, int h, int x, int y, int n, int st, int vx, int vy, ic_smallq* q) {
    q->ns = 0; q->lo = 255; q->hi = 0; q->c0 = 0;
    for (int yy = 0; yy < n; yy += st) for (int xx = 0; xx < n; xx += st) {
        const int X = x + xx, Y = y + yy; if (X < 0 || Y < 0 || X >= w || Y >= h) continue;
        if (ic_unexplained(A, B, p, w, h, X, Y, vx, vy)) { const int a = A[(long long)Y * p + X]; q->sx[q->ns] = X; q->sy[q->ns] = Y; q->ns++; q->lo = a < q->lo ? a : q->lo; q->hi = a > q->hi ? a : q->hi; }
    }
}
// Small fast things (an ejected casing, a particle, a far-away player): a few pixels of the block move, the rest is still
// background, so the block's match follows the background and the thing gets no motion at all - it then just fades between
// its two places in 8x8 steps. If only a minority of the block disagrees under the chosen motion, search again matching only
// those pixels: they're the moving thing. (The quads then pick between this and the neighbours' motion: ic_vec_pick.)
// true: there's something to look for near by (+-IC_SMALL_R), q: its pixels
IC_HD bool ic_small_near(const ic_u8* A, const ic_u8* B, int p, int w, int h, int x0, int y0, int bvx, int bvy, ic_smallq* q) {
    if (ic_unexpl_max(A, B, p, w, h, x0, y0, 2, 8, 1, bvx, bvy) < 6) return false;
    ic_small_px(A, B, p, w, h, x0, y0, 8, 1, bvx, bvy, q);
    if (q->ns < 6 || q->ns > 40 || q->hi - q->lo < 24) return false;   // flat changed pixels (background a thing left) match any shift: no evidence
    q->c0 = ic_msad(A, B, p, w, h, q->sx, q->sy, q->ns, bvx, bvy, 0x7fffffff); return true;
}
#define IC_NEAR_N ((2 * IC_SMALL_R + 1) * (2 * IC_SMALL_R + 1))
IC_HD void ic_near_at(int k, int bvx, int bvy, int* ux, int* uy) { *ux = bvx + k % (2 * IC_SMALL_R + 1) - IC_SMALL_R; *uy = bvy + k / (2 * IC_SMALL_R + 1) - IC_SMALL_R; }
IC_HD bool ic_near_ok(int cb, const ic_smallq* q) { return cb * 3 <= q->c0 * 2 && cb <= 20 * q->ns; }
// Not found near the background's motion: something much faster than what's behind it (a casing flying out, a marker over
// a running player, a flat-coloured object that fills the block so its own pixels can't say where they went). Its pixels
// that disagree are gathered over the block and 4 px around (every 2nd pixel: its edges, which carry the shape), then a
// coarse search +-IC_SMALL_W every 3 px and +-2 around the best. Stricter than the near search: a few pixels matched over a
// wide area can land on look-alike texture by chance. 0: nothing, 1: a neighbour's motion fits (in *pvx, *pvy), 2: to be looked for
IC_HD int ic_small_wide(const ic_u8* A, const ic_u8* B, int p, int w, int h, int x0, int y0, int bvx, int bvy, const short* nf, int bw, int bh, ic_smallq* q, int* pvx, int* pvy) {
    if (IC_SMALL_W <= 0 || ic_absi(bvx) > IC_OBJ_BGMAX || ic_absi(bvy) > IC_OBJ_BGMAX) return 0;   // (not in a fast turn: there it found look-alikes)
    if (ic_unexpl_max(A, B, p, w, h, x0 - 4, y0 - 4, 4, 16, 2, bvx, bvy) < 4) return 0;
    ic_small_px(A, B, p, w, h, x0 - 4, y0 - 4, 16, 2, bvx, bvy, q); if (q->ns < 4) return 0;
    q->c0 = ic_msad(A, B, p, w, h, q->sx, q->sy, q->ns, bvx, bvy, 0x7fffffff);
    if (nf) {
        // the neighbours' motions first: the inside of a flat-coloured thing matches any shift within itself, but a neighbour on
        // its edge (where the shape is) found its real motion - it spreads over the whole thing, block by block
        const int bx = x0 >> 3, by = y0 >> 3; int wb = q->c0, wx = bvx, wy = bvy;
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
            if (!dx && !dy) continue;
            const int qx = bx + dx, qy = by + dy; if (qx < 0 || qy < 0 || qx >= bw || qy >= bh) continue;
            const int ux = nf[2 * (qy * bw + qx)], uy = nf[2 * (qy * bw + qx) + 1];
            if (ic_absi(ux - bvx) <= 2 && ic_absi(uy - bvy) <= 2) continue;
            const int c = ic_msad(A, B, p, w, h, q->sx, q->sy, q->ns, ux, uy, wb); if (c < wb) { wb = c; wx = ux; wy = uy; }
        }
        if (wb * 3 <= q->c0 && wb <= 6 * q->ns) { *pvx = wx; *pvy = wy; return 1; }
    }
    return q->hi - q->lo < 24 ? 0 : 2;
}
#define IC_WIDE_D (2 * (IC_SMALL_W / 3) + 1)
#define IC_WIDE_N (IC_WIDE_D * IC_WIDE_D)
IC_HD void ic_wide_at(int k, int bvx, int bvy, int* ux, int* uy) { *ux = bvx + 3 * (k % IC_WIDE_D) - IC_SMALL_W; *uy = bvy + 3 * (k / IC_WIDE_D) - IC_SMALL_W; }
// the last step: +-2 px round the best of the wide search (wb: how well it fits), and is it good enough
IC_HD void ic_wide_end(const ic_u8* A, const ic_u8* B, int p, int w, int h, int bvx, int bvy, const ic_smallq* q, int wb, int wx, int wy, int* pvx, int* pvy) {
    const int cx0 = wx, cy0 = wy;
    for (int dy = -2; dy <= 2; dy++) for (int dx = -2; dx <= 2; dx++) {
        if (!dx && !dy) continue;
        int c = ic_msadf(A, B, p, w, h, q->sx, q->sy, q->ns, cx0 + dx, cy0 + dy, wb, bvx, bvy); if (c < wb) { wb = c; wx = cx0 + dx; wy = cy0 + dy; }
    }
    wb -= q->ns * (ic_absi(wx - bvx) + ic_absi(wy - bvy)) / 48; if (wb * 3 <= q->c0 && wb <= 8 * q->ns) { *pvx = wx; *pvy = wy; }
}
// all of it, one block after the other
IC_HD void ic_small_fix(const ic_u8* A, const ic_u8* B, int p, int w, int h, int x0, int y0, const ic_u8* M, int* pvx, int* pvy,
                         const short* nf = 0, int bw = 0, int bh = 0) {
#ifdef IC_NO_SMALL
    return;
#endif
    if (M && ic_masked_frac(M, w, h, x0, y0) > 0) return;
    const int bvx = *pvx, bvy = *pvy; ic_smallq q; int ux, uy;
    if (ic_small_near(A, B, p, w, h, x0, y0, bvx, bvy, &q)) {
        int cb = q.c0, bx = bvx, by = bvy;
        for (int k = 0; k < IC_NEAR_N; k++) { ic_near_at(k, bvx, bvy, &ux, &uy); if (ux == bvx && uy == bvy) continue;
            const int c = ic_msadf(A, B, p, w, h, q.sx, q.sy, q.ns, ux, uy, cb, bvx, bvy); if (c < cb) { cb = c; bx = ux; by = uy; } }
        if (ic_near_ok(cb, &q)) { *pvx = bx; *pvy = by; return; }
    }
    if (ic_small_wide(A, B, p, w, h, x0, y0, bvx, bvy, nf, bw, bh, &q, pvx, pvy) != 2) return;
    int wb = q.c0, wx = bvx, wy = bvy;
    for (int k = 0; k < IC_WIDE_N; k++) { ic_wide_at(k, bvx, bvy, &ux, &uy); if (ux == bvx && uy == bvy) continue;
        const int c = ic_msadf(A, B, p, w, h, q.sx, q.sy, q.ns, ux, uy, wb, bvx, bvy); if (c < wb) { wb = c; wx = ux; wy = uy; } }
    ic_wide_end(A, B, p, w, h, bvx, bvy, &q, wb, wx, wy, pvx, pvy);
}
// The same for a GPU, where a kernel lasts as long as its slowest block: the few blocks with something to look for (one in a hundred; each
// took a thousand times as long as the others, and held up all of them, a dozen times a frame) go on a list, and 64 threads share out
// the places to look at of each. Every thread's best is a number that sorts by fit, then by order (cost << bits | place), the smallest of them the
// very place the loop above finds.
IC_HD bool ic_small_need(const ic_u8* A, const ic_u8* B, int p, int w, int h, int x0, int y0, const ic_u8* M, int* pvx, int* pvy, const short* nf, int bw, int bh) {
#ifdef IC_NO_SMALL
    return false;
#endif
    if (M && ic_masked_frac(M, w, h, x0, y0) > 0) return false;
    ic_smallq q; if (ic_small_near(A, B, p, w, h, x0, y0, *pvx, *pvy, &q)) return true;
    return ic_small_wide(A, B, p, w, h, x0, y0, *pvx, *pvy, nf, bw, bh, &q, pvx, pvy) == 2;
}
#define IC_SHARE 64
// step 0: near, 1: wide (best0: what step 0 found). ~0: nothing better than what there is
IC_HD unsigned ic_small_part(const ic_u8* A, const ic_u8* B, int p, int w, int h, int bx, int by, int bvx, int bvy, const short* nf, int bw, int bh, int step, int c, unsigned best0) {
    ic_smallq q; int ux, uy; const bool hit = ic_small_near(A, B, p, w, h, bx * 8, by * 8, bvx, bvy, &q); unsigned best = ~0u;
    if (step == 0) { if (!hit) return best; }
    else { if (hit && best0 != ~0u && ic_near_ok((int)(best0 >> 9), &q)) return best; int vx = bvx, vy = bvy; if (ic_small_wide(A, B, p, w, h, bx * 8, by * 8, bvx, bvy, nf, bw, bh, &q, &vx, &vy) != 2) return best; }
    int cb = q.c0; const int N = step ? IC_WIDE_N : IC_NEAR_N, sh = step ? 11 : 9;
    for (int k = c; k < N; k += IC_SHARE) { if (step) ic_wide_at(k, bvx, bvy, &ux, &uy); else ic_near_at(k, bvx, bvy, &ux, &uy); if (ux == bvx && uy == bvy) continue;
        const int e = ic_msadf(A, B, p, w, h, q.sx, q.sy, q.ns, ux, uy, cb, bvx, bvy); if (e < cb) { cb = e; best = (unsigned)e << sh | (unsigned)k; } }
    return best;
}
IC_HD void ic_small_end(const ic_u8* A, const ic_u8* B, int p, int w, int h, int bx, int by, const short* nf, int bw, int bh, const unsigned* best, short* o) {
    int vx = o[0], vy = o[1]; const int bvx = vx, bvy = vy; ic_smallq q;
    if (ic_small_near(A, B, p, w, h, bx * 8, by * 8, bvx, bvy, &q) && best[0] != ~0u && ic_near_ok((int)(best[0] >> 9), &q)) ic_near_at((int)(best[0] & 511u), bvx, bvy, &vx, &vy);
    else if (ic_small_wide(A, B, p, w, h, bx * 8, by * 8, bvx, bvy, nf, bw, bh, &q, &vx, &vy) == 2) {
        int wx = bvx, wy = bvy, wb = q.c0; if (best[1] != ~0u) { wb = (int)(best[1] >> 11); ic_wide_at((int)(best[1] & 2047u), bvx, bvy, &wx, &wy); }
        ic_wide_end(A, B, p, w, h, bvx, bvy, &q, wb, wx, wy, &vx, &vy); }
    o[0] = (short)vx; o[1] = (short)vy;
}
// A flat block (sky, a blank wall: nothing in it to match) matches every motion equally, so the search's answer there is noise - yet
// it was used: blended into the motion of the edges beside it (a cone's tip against black sky warped with the sky's random
// motion and grew dark "horns"), smoothed into the field. mode 11: it takes the median motion of the textured blocks round it
// (7x7), which is what it really does (it moves with what it belongs to); with none round, it stays.
#ifndef IC_FLAT_G
#define IC_FLAT_G 48                                          // a block this flat (sum of |steps| over 8x8) has no motion of its own
#endif
IC_HD int ic_blk_grad(const ic_u8* A, int p, int w, int h, int bx, int by) {
    int g = 0;
    for (int yy = 0; yy < 8; yy++) for (int xx = 0; xx < 8; xx++) {
        const int x = ic_clampi(bx * 8 + xx, 0, w - 2), y = ic_clampi(by * 8 + yy, 0, h - 2), a = A[(long long)y * p + x];
        g += ic_absi(a - (int)A[(long long)y * p + x + 1]) + ic_absi(a - (int)A[(long long)(y + 1) * p + x]);
    }
    return g;
}
// G: every block's ic_blk_grad, worked out once per frame (a flat block asked for its 48 neighbours', 9000 pixels each time)
IC_HD void ic_flat_fill_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, const short* G, short* out, int bw, int bh, int bx, int by) {
    const int i = by * bw + bx; out[2 * i] = in[2 * i]; out[2 * i + 1] = in[2 * i + 1];
    if (G[i] >= IC_FLAT_G) return;
    if (!B) return;
    short xs[49], ys[49]; int n = 0;
    for (int dy = -3; dy <= 3; dy++) for (int dx = -3; dx <= 3; dx++) {
        const int qx = bx + dx, qy = by + dy; if ((!dx && !dy) || qx < 0 || qy < 0 || qx >= bw || qy >= bh) continue;
        if (G[qy * bw + qx] < 4 * IC_FLAT_G) continue;   // (clearly textured ones only)
        xs[n] = in[2 * (qy * bw + qx)]; ys[n] = in[2 * (qy * bw + qx) + 1]; n++;
    }
    if (n < 3) return;
    ic_sortn(xs, n); ic_sortn(ys, n);
    // only where the textured blocks round agree (sky round a cone: the scene moves as one). Where they don't - a fast knife over a
    // blank wall - any one choice for the blank block is a guess that shows as a square; it keeps what it had
    const int mx = xs[n / 2], my = ys[n / 2]; const float tl = ic_maxf(3.f, 0.2f * (float)(ic_absi(mx) > ic_absi(my) ? ic_absi(mx) : ic_absi(my)));
    if ((float)(mx - xs[0]) > tl || (float)(xs[n - 1] - mx) > tl || (float)(my - ys[0]) > tl || (float)(ys[n - 1] - my) > tl) return;
    out[2 * i] = (short)mx; out[2 * i + 1] = (short)my;
}
// a block the search held still (0,0) that the field fixes gave the motion around it: still again where still matches its pixels at
// least as well (the crosshair, a HUD piece, the gun - in front of a turn, they don't move with it)
IC_HD void ic_still_keep_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, const short* was, short* out, int bw, int bx, int by) {
    const int i = by * bw + bx, vx = in[2 * i], vy = in[2 * i + 1];
    out[2 * i] = (short)vx; out[2 * i + 1] = (short)vy;
    if (!was || was[2 * i] || was[2 * i + 1] || (!vx && !vy)) return;
    const int s0 = ic_sad8(A, B, p, w, h, bx * 8, by * 8, 0, 0, 1 << 30), s1 = ic_sad8(A, B, p, w, h, bx * 8, by * 8, vx, vy, 1 << 30);
    if (s0 <= s1) { out[2 * i] = 0; out[2 * i + 1] = 0; }
}
// a block whose own motion the search had found and the fixes since took away (thin and fast things: a blade, a post close by, a tracer - at
// any one place they're there for a single pair, unlike what's round them, so every rule about steadiness is against them). It's put back
// where it's beyond doubt: it explains the block far better than what's there now, by a clearly different motion, and where it lands the
// other direction's search leads back (S: both searches, this direction's first or second: dir)
IC_HD void ic_search_keep_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, const short* S, short* out, int bw, int bh, int bx, int by, int dir) {
    const int i = by * bw + bx, vx = in[2 * i], vy = in[2 * i + 1]; out[2 * i] = (short)vx; out[2 * i + 1] = (short)vy;
    const short *f = S + (dir ? 2 * bw * bh : 0), *g = S + (dir ? 0 : 2 * bw * bh); const int sx = f[2 * i], sy = f[2 * i + 1], len = ic_max2i(ic_absi(sx), ic_absi(sy)), d = ic_max2i(ic_absi(sx - vx), ic_absi(sy - vy));
    if (len < 2 || d < 2 || 4 * d < len) return;
    const int cv = ic_sad8(A, B, p, w, h, bx * 8, by * 8, vx, vy, 1 << 30); if (cv < 64 * 4) return;
    const int cs = ic_sad8(A, B, p, w, h, bx * 8, by * 8, sx, sy, cv); if (cs * 3 > cv) return;
    const int lx = (bx * 8 + 4 + sx) >> 3, ly = (by * 8 + 4 + sy) >> 3, lim = cs + ic_max2i(64, cs / 2);
    for (int k = 0; k < 9; k++) { const int X = lx + k % 3 - 1, Y = ly + k / 3 - 1; if (X < 0 || Y < 0 || X >= bw || Y >= bh) continue; const int ux = -g[2 * (Y * bw + X)], uy = -g[2 * (Y * bw + X) + 1];
        if (4 * ic_max2i(ic_absi(ux - sx), ic_absi(uy - sy)) > 2 * len + 8 || ic_sad8(A, B, p, w, h, bx * 8, by * 8, ux, uy, lim + 1) > lim) continue;
        out[2 * i] = (short)sx; out[2 * i + 1] = (short)sy; return; }
}
// ---- things moving fast on their own (an ejected casing flies 150+ px a frame while the wall behind stands still). Their pixels are
// exactly where the background's motion fails, in both frames: A has the thing where B shows wall, B has it where A shows wall.
// mode 8: per block, how many pixels its own motion leaves unexplained (into out's x; y = 0).
// mode 9: a block of A with such pixels tries the jumps to every block of B within +-IC_OBJ_R blocks that has such pixels too (the
// thing went somewhere unexplained), refined +-4 px around the best few, matching only its unexplained pixels. A real thing
// lands far better there than anywhere else - also when it turns on the way (truncated differences: a different side showing
// costs a little, not everything).
#ifndef IC_OBJ_R
#define IC_OBJ_R 30                                           // blocks (240 px at 1080p): a casing at 60 fps
#endif
IC_HD void ic_resid_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, short* out, int bw, int bx, int by) {
    const int i = by * bw + bx, vx = in[2 * i], vy = in[2 * i + 1]; int n = 0;
    for (int yy = 0; yy < 8; yy++) for (int xx = 0; xx < 8; xx++) {
        const int x = ic_clampi(bx * 8 + xx, 0, w - 1), y = ic_clampi(by * 8 + yy, 0, h - 1);
        n += ic_unexplained(A, B, p, w, h, x, y, vx, vy);
    }
    out[2 * i] = (short)n; out[2 * i + 1] = 0;
}
// its pixels the motion here doesn't explain, the block and 4 px round it (every 2nd). false: too few to be a thing, or not looked for here
IC_HD bool ic_obj_px(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, const short* resB, int bw, int bx, int by, ic_smallq* q) {
    const int vx = in[2 * (by * bw + bx)], vy = in[2 * (by * bw + bx) + 1];
    if (!resB || ic_absi(vx) > IC_OBJ_BGMAX || ic_absi(vy) > IC_OBJ_BGMAX) return false;
    ic_small_px(A, B, p, w, h, bx * 8 - 4, by * 8 - 4, 16, 2, vx, vy, q); return q->ns >= 6;
}
struct ic_top3 { int c[3], x[3], y[3]; };                         // the best three so far (of two alike, the first)
IC_HD void ic_top_add(ic_top3* t, int c, int x, int y) {
    if (c >= t->c[2]) return;
    int k = 2; while (k > 0 && c < t->c[k - 1]) { t->c[k] = t->c[k - 1]; t->x[k] = t->x[k - 1]; t->y[k] = t->y[k - 1]; k--; }
    t->c[k] = c; t->x[k] = x; t->y[k] = y;
}
IC_HD void ic_top_none(ic_top3* t) { for (int k = 0; k < 3; k++) { t->c[k] = 0x7fffffff; t->x[k] = t->y[k] = 0; } }
#define IC_OBJ_D (2 * IC_OBJ_R + 1)
#define IC_OBJ_HALF 256                                       // with the reach: every other block only (a thing covers several, and those beside one that found it take it over: a second look, reach 0)
#define IC_OBJ_QUARTER 512                                    // ... every other one each way (Fast)
#define IC_OBJ_NEAR 1024                                      // the second look: a neighbour's motion as it is and right beside it, not 7 px round it as well (Fast)
#define IC_OBJ_NB 4000                                        // (on a row of its own after the others: ic_obj_part)
IC_HD bool ic_obj_skip(int R, int bx, int by) { return ((R & IC_OBJ_HALF) && ((bx ^ by) & 1)) || ((R & IC_OBJ_QUARTER) && ((bx | by) & 1)); }
// one row of the blocks round this one: where the other frame's motion leaves something unexplained too
IC_HD void ic_obj_row(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, const short* resB, int bw, int bh, int bx, int by, const ic_smallq* q, int row, ic_top3* t, int R) {   // R: blocks round it that are looked at, at most IC_OBJ_R
    const int qy = by - IC_OBJ_R + row, vx = in[2 * (by * bw + bx)], vy = in[2 * (by * bw + bx) + 1]; if (qy < 0 || qy >= bh || ic_absi(qy - by) > R) return;
    for (int qx = bx - R; qx <= bx + R; qx++) {
        if (qx < 0 || qx >= bw) continue;                         // (or right beside one: a thing can end just short of the block it lines up with)
        const int o = 2 * (qy * bw + qx); if (resB[o] < 8 && !(qx > 0 && resB[o - 2] >= 8) && !(qx + 1 < bw && resB[o + 2] >= 8) && !(qy > 0 && resB[o - 2 * bw] >= 8) && !(qy + 1 < bh && resB[o + 2 * bw] >= 8)) continue;
        const int ux = (qx - bx) * 8, uy = (qy - by) * 8;
        if (ic_absi(ux - vx) <= 12 && ic_absi(uy - vy) <= 12) continue;   // (near the motion here: the near searches' job)
        ic_top_add(t, ic_msadf(A, B, p, w, h, q->sx, q->sy, q->ns, ux, uy, t->c[2], 0, 0), ux, uy);
    }
}
// and the neighbours' motions (a second pass spreads a thing's motion over all of it: inside, where it turns, its own jump
// search can lose against look-alikes; next to a block that found it, the same motion is the natural guess)
IC_HD void ic_obj_nbs(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, int bw, int bh, int bx, int by, const ic_smallq* q, ic_top3* t, int which) {   // which: says which neighbour, not its motion
    const int vx = in[2 * (by * bw + bx)], vy = in[2 * (by * bw + bx) + 1];
    for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
        const int qx = bx + dx, qy = by + dy; if ((!dx && !dy) || qx < 0 || qy < 0 || qx >= bw || qy >= bh) continue;
        const int ux = in[2 * (qy * bw + qx)], uy = in[2 * (qy * bw + qx) + 1];
        if (ic_absi(ux - vx) <= 8 && ic_absi(uy - vy) <= 8) continue;
        ic_top_add(t, ic_msadf(A, B, p, w, h, q->sx, q->sy, q->ns, ux, uy, t->c[2], 0, 0), which ? 3 * (dy + 1) + dx + 1 : ux, uy);
    }
}
// +-7 px round a find, every 2nd first (a thing's edge can lie at a block's far end: up to 7 px from where the blocks say): f 0 the coarse
// 7 x 7 places round it, 1 the 3 x 3 round the best of those
IC_HD void ic_obj_fine(const ic_u8* A, const ic_u8* B, int p, int w, int h, const ic_smallq* q, int f, int* kb, int* kx, int* ky) {
    const int S = f ? 1 : 2, N = f ? 1 : 3, cx = *kx, cy = *ky;
    for (int dy = -N; dy <= N; dy++) for (int dx = -N; dx <= N; dx++) {
        const int u = cx + S * dx, v = cy + S * dy, c = ic_msadf(A, B, p, w, h, q->sx, q->sy, q->ns, u, v, *kb, 0, 0); if (c < *kb) { *kb = c; *kx = u; *ky = v; } }
}
IC_HD void ic_obj_take(const ic_u8* A, const ic_u8* B, int p, int w, int h, const ic_smallq* q, int wb, int wx, int wy, int vx, int vy, short* o) {
    if (wb == 0x7fffffff) return;
    const int ns = q->ns, c0 = ic_msad(A, B, p, w, h, q->sx, q->sy, ns, vx, vy, 0x7fffffff); wb -= ns * (ic_absi(wx) + ic_absi(wy)) / 48;
    // (a thing coming nearer grows on the way - a cone the view flies past: its pixels match only so-so at any single shift, so
    //  a looser bar, paid for with a clearly bigger improvement over the motion here)
    if ((wb * 2 <= c0 && wb <= 12 * ns) || (wb * 5 <= c0 * 2 && wb <= 17 * ns)) { o[0] = (short)wx; o[1] = (short)wy; }
}
IC_HD void ic_obj_search_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, const short* resB, short* out, int bw, int bh, int bx, int by, int R) {
    const int i = by * bw + bx, vx = in[2 * i], vy = in[2 * i + 1];
    out[2 * i] = (short)vx; out[2 * i + 1] = (short)vy;
    if (ic_obj_skip(R, bx, by)) return;
    const int far_ = R & 255; if (!far_) { bool any = false; for (int k = 0; k < 9 && !any; k++) { const int qx = bx + k % 3 - 1, qy = by + k / 3 - 1; if (qx < 0 || qy < 0 || qx >= bw || qy >= bh) continue; const short* u = in + 2 * (qy * bw + qx); any = ic_absi(u[0] - vx) > 8 || ic_absi(u[1] - vy) > 8; } if (!any) return; }   // (nothing to take over: ic_obj_nbs)
    ic_smallq q; if (!ic_obj_px(A, B, p, w, h, in, resB, bw, bx, by, &q)) return;
    ic_top3 t; ic_top_none(&t);
    if (far_) for (int row = 0; row < IC_OBJ_D; row++) ic_obj_row(A, B, p, w, h, in, resB, bw, bh, bx, by, &q, row, &t, far_);
    ic_obj_nbs(A, B, p, w, h, in, bw, bh, bx, by, &q, &t, 0);
    int wb = 0x7fffffff, wx = vx, wy = vy;
    for (int k = 0; k < 3 && t.c[k] != 0x7fffffff; k++) {
        int kb = 0x7fffffff, kx = t.x[k], ky = t.y[k]; if (R & IC_OBJ_NEAR) kb = t.c[k]; else ic_obj_fine(A, B, p, w, h, &q, 0, &kb, &kx, &ky);
        ic_obj_fine(A, B, p, w, h, &q, 1, &kb, &kx, &ky);
        if (kb < wb) { wb = kb; wx = kx; wy = ky; }
    }
    ic_obj_take(A, B, p, w, h, &q, wb, wx, wy, vx, vy, out + 2 * i);
}
// shared out like ic_small_part: a row each, and the neighbours' motions (their best three, cost << 12 | place), then seven places each round each of the
// three (cost << 6 | place), then a place each round the best of those
IC_HD void ic_obj_part(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, const short* resB, int bw, int bh, int bx, int by, int row, unsigned* rows, int R) {
    ic_smallq q; ic_top3 t; ic_top_none(&t);
    if (ic_obj_px(A, B, p, w, h, in, resB, bw, bx, by, &q)) { if (row < IC_OBJ_D) ic_obj_row(A, B, p, w, h, in, resB, bw, bh, bx, by, &q, row, &t, R); else ic_obj_nbs(A, B, p, w, h, in, bw, bh, bx, by, &q, &t, 1); }
    for (int k = 0; k < 3; k++) rows[3 * row + k] = t.c[k] == 0x7fffffff ? ~0u : (unsigned)t.c[k] << 12 | (unsigned)(row < IC_OBJ_D ? row * IC_OBJ_D + t.x[k] / 8 + IC_OBJ_R : IC_OBJ_NB + t.x[k]);
}
IC_HD bool ic_obj_tops(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, const short* resB, int bw, int bh, int bx, int by, const unsigned* rows, ic_smallq* q, ic_top3* t) {
    ic_top_none(t); if (!ic_obj_px(A, B, p, w, h, in, resB, bw, bx, by, q)) return false;
    for (int k = 0; k < 3 * (IC_OBJ_D + 1); k++) if (rows[k] != ~0u) { const int at = (int)(rows[k] & 4095u); int x = (at % IC_OBJ_D - IC_OBJ_R) * 8, y = (at / IC_OBJ_D - IC_OBJ_R) * 8;
        if (at >= IC_OBJ_NB) { const int o = 2 * ((by + (at - IC_OBJ_NB) / 3 - 1) * bw + bx + (at - IC_OBJ_NB) % 3 - 1); x = in[o]; y = in[o + 1]; } ic_top_add(t, (int)(rows[k] >> 12), x, y); }
    return true;
}
IC_HD unsigned ic_obj_part2(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, const short* resB, int bw, int bh, int bx, int by, const unsigned* rows, int k, int row) {
    ic_smallq q; ic_top3 t; if (!ic_obj_tops(A, B, p, w, h, in, resB, bw, bh, bx, by, rows, &q, &t) || t.c[k] == 0x7fffffff) return ~0u;
    int kb = 0x7fffffff; unsigned best = ~0u;
    for (int dx = -3; dx <= 3; dx++) { const int c = ic_msadf(A, B, p, w, h, q.sx, q.sy, q.ns, t.x[k] + 2 * dx, t.y[k] + 2 * (row - 3), kb, 0, 0); if (c < kb) { kb = c; best = (unsigned)c << 6 | (unsigned)(row * 7 + dx + 3); } }
    return best;
}
// (place: 0..8 of the 3 x 3 round what ic_obj_part2's threads found for the k-th)
IC_HD unsigned ic_obj_part3(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, const short* resB, int bw, int bh, int bx, int by, const unsigned* rows, const unsigned* best, int k, int place) {
    ic_smallq q; ic_top3 t; if (place == 4 || !ic_obj_tops(A, B, p, w, h, in, resB, bw, bh, bx, by, rows, &q, &t) || t.c[k] == 0x7fffffff) return ~0u;
    const int at = (int)(best[k] & 63u), kb = (int)(best[k] >> 6), c = ic_msadf(A, B, p, w, h, q.sx, q.sy, q.ns, t.x[k] + 2 * (at % 7 - 3) + place % 3 - 1, t.y[k] + 2 * (at / 7 - 3) + place / 3 - 1, kb, 0, 0);
    return c < kb ? (unsigned)c << 6 | (unsigned)place : ~0u;
}
IC_HD void ic_obj_end(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, const short* resB, short* out, int bw, int bh, int bx, int by, const unsigned* rows, const unsigned* best) {   // best: ic_obj_part2's three, then ic_obj_part3's
    const int i = by * bw + bx, vx = in[2 * i], vy = in[2 * i + 1]; ic_smallq q; ic_top3 t; if (!ic_obj_tops(A, B, p, w, h, in, resB, bw, bh, bx, by, rows, &q, &t)) return;
    int wb = 0x7fffffff, wx = vx, wy = vy;
    for (int k = 0; k < 3 && t.c[k] != 0x7fffffff; k++) {
        const int at = (int)(best[k] & 63u); int kb = (int)(best[k] >> 6), kx = t.x[k] + 2 * (at % 7 - 3), ky = t.y[k] + 2 * (at / 7 - 3);
        if (best[3 + k] != ~0u) { const int f = (int)(best[3 + k] & 63u); kb = (int)(best[3 + k] >> 6); kx += f % 3 - 1; ky += f / 3 - 1; }
        if (kb < wb) { wb = kb; wx = kx; wy = ky; }
    }
    ic_obj_take(A, B, p, w, h, &q, wb, wx, wy, vx, vy, out + 2 * i);
}
// The other field's view of a small thing (mode 7 of the edge pass): blocks of B whose backward motion lands right on this
// block of A are where something from here went. If this block's own motion leaves some of its pixels unexplained and that
// motion explains them, it's taken - the thing gets its motion in both fields (a casing found going forward but not back
// was moved half the time and faded the other half: layered copies).
#ifndef IC_PROJ_R
#define IC_PROJ_R 104
#endif
IC_HD void ic_proj_fill_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, const short* other, short* out, int bw, int bh, int bx, int by) {
    const int i = by * bw + bx, vx = in[2 * i], vy = in[2 * i + 1];
    out[2 * i] = (short)vx; out[2 * i + 1] = (short)vy;
    if (!other || ic_absi(vx) > IC_OBJ_LBGMAX || ic_absi(vy) > IC_OBJ_LBGMAX) return;   // (not past a fast turn's things)
    const int x0 = bx * 8, y0 = by * 8;
    int sx[64], sy[64], ns = 0;
    for (int yy = -4; yy < 12; yy += 2) for (int xx = -4; xx < 12; xx += 2) {
        int x = x0 + xx, y = y0 + yy; if (x < 0 || y < 0 || x >= w || y >= h) continue;
        if (ic_unexplained(A, B, p, w, h, x, y, vx, vy)) { sx[ns] = x; sy[ns] = y; ns++; }
    }
    if (ns < 4) return;
    const int c0 = ic_msad(A, B, p, w, h, sx, sy, ns, vx, vy, 0x7fffffff); int wb = c0, wx = vx, wy = vy;
    const int R = IC_PROJ_R;   // (a cone the view flies past jumps ~90 px a frame at 60 fps)
    for (int dy = -R; dy <= R; dy += 8) for (int dx = -R; dx <= R; dx += 8) {
        const int qx = bx + dx / 8, qy = by + dy / 8; if (qx < 0 || qy < 0 || qx >= bw || qy >= bh) continue;
        const int ux = other[2 * (qy * bw + qx)], uy = other[2 * (qy * bw + qx) + 1];
        if (ic_absi(dx + ux) > 8 || ic_absi(dy + uy) > 8) continue;    // lands back on this block
        if (ic_absi(-ux - vx) <= 2 && ic_absi(-uy - vy) <= 2) continue;
        const int c = ic_msad(A, B, p, w, h, sx, sy, ns, -ux, -uy, wb); if (c < wb) { wb = c; wx = -ux; wy = -uy; }
    }
    if (wb * 3 <= c0 && wb <= 6 * ns) { out[2 * i] = (short)wx; out[2 * i + 1] = (short)wy; }
}
// f -> o, every other block (col 0 or 1, like a chessboard; the rest are copied): the second half decides from the first half's results,
// so a fix still spreads, and in a fixed order. (In place, a block saw its neighbours before or after their own fix, whichever
// GPU thread came first: the same clip came out a little different every time, and still parts could shimmer from frame to frame)
// SPLIT: true where ic_small_fix has something to look for: left to others (ic_small_part), o: the motion so far
template <bool SPLIT> IC_HD bool ic_refine_block_t(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* f, short* o, const short* tiles, int sg, int bw, int bh, int bx, int by, const ic_u8* ovl, int col) {
    int i = 2 * (by * bw + bx), vx = f[i], vy = f[i + 1]; const bool small = !(col & 2); col &= 1;   // (+2: small things aren't looked for)
    if (((bx + by) & 1) != col) { o[i] = (short)vx; o[i + 1] = (short)vy; return false; }
    int x0 = bx * 8, y0 = by * 8; const ic_u8* M = ic_ovl_prior(ovl, w, h, bx, by);
    if (M && ic_masked_frac(M, w, h, x0, y0) >= 38 && (!IC_OVL_STILLCHK || ic_sad8(A, B, p, w, h, x0, y0, 0, 0, 1 << 30) <= 64 * 6)) { o[i] = 0; o[i + 1] = 0; return false; }   // (as in ic_me_block)
    const short* T = tiles + ((by / IC_TILE) * ic_tiles_w(bw) + (bx / IC_TILE)) * IC_TSTRIDE;
    // cost = match error + a small bias by rank: on flat or ambiguous content (where every motion matches about equally)
    // the neighbourhood's dominant motion wins, so blank areas of a window move with the window instead of picking noise
    // that then bleeds into the text next to them; a block whose own motion matches clearly better keeps it
    int own = 3;                                                   // own vector ranks after the top candidates unless listed
    for (int k = 0; k < T[0] && k < IC_TCAND; k++) if (sg * T[2 + 2 * k] == vx && sg * T[3 + 2 * k] == vy) { own = k; break; }
    // flat block (no detail to match): any of the neighbourhood's real motions may be right - something passing through a
    // flat area needs its motion there for the trail - so a listed vector keeps its place and only noise is replaced.
    // Textured block: a tie between motions is a repeating-content trap (text, tiles), so the dominant motion wins.
    if (own == 0) {                                                // already the neighbourhood's top motion: others must beat it by 8+
        int best = IC_SADX(vx, vy, 0x7fffffff), bvx = vx, bvy = vy;
        for (int k = 1; k < T[0] && k < IC_TCAND && best > 8 * k; k++) {
            int ux = sg * T[2 + 2 * k], uy = sg * T[3 + 2 * k];
            int c = IC_SADX(ux, uy, best - 8 * k) + 8 * k;
            if (c < best) { best = c; bvx = ux; bvy = uy; }
        }
        const bool more = SPLIT && small && ic_small_need(A, B, p, w, h, x0, y0, M, &bvx, &bvy, f, bw, bh); if (!SPLIT && small) ic_small_fix(A, B, p, w, h, x0, y0, M, &bvx, &bvy, f, bw, bh);
        o[i] = (short)bvx; o[i + 1] = (short)bvy; return more;
    }
    int grad = 0;
    for (int yy = 0; yy < 8; yy++) for (int xx = 0; xx < 7; xx++) {
        int x = ic_clampi(bx * 8 + xx, 0, w - 2), y = ic_clampi(by * 8 + yy, 0, h - 2);
        grad += ic_absi((int)A[y * p + x + 1] - (int)A[y * p + x]) + ic_absi((int)A[(y + 1) * p + x] - (int)A[y * p + x]);
    }
    bool flat = grad < 160, listed = own < IC_TCAND && own < T[0];
    int bias = flat ? (listed ? 0 : 24) : 8 * own;
    int best = IC_SADX(vx, vy, 0x7fffffff) + bias, bvx = vx, bvy = vy;
    for (int k = 0; k < T[0] && k < IC_TCAND; k++) {
        int ux = sg * T[2 + 2 * k], uy = sg * T[3 + 2 * k];
        if (ux == vx && uy == vy) continue;
        int pen = (flat && listed) ? 8 + 8 * k : 8 * k; if (pen >= best) continue;
        int c = IC_SADX(ux, uy, best - pen) + pen;
        if (c < best) { best = c; bvx = ux; bvy = uy; }
    }
    // Content that changed instead of moving (a HUD number counting up, an icon swapping, a flash): no motion explains it, and the
    // search picks whatever odd shift makes the old content look most like the new - warping along it scatters pieces of strokes
    // (dots, fragments). A poor best match (>= 8 per pixel) that disagrees with the neighbourhood falls back to standing still or
    // the neighbourhood's motion, whichever matches better, as long as that's not much worse.
    {
        int sb = IC_SADX(bvx, bvy, 0x7fffffff);
        int tx = T[0] > 0 ? sg * T[2] : 0, ty = T[0] > 0 ? sg * T[3] : 0;
        if (sb >= 8 * 64 && !(bvx == tx && bvy == ty) && !(bvx == 0 && bvy == 0)) {
            int c0 = IC_SADX(0, 0, 0x7fffffff), ct = (tx || ty) ? IC_SADX(tx, ty, 0x7fffffff) : c0;
            int cx = c0 <= ct ? 0 : tx, cy = c0 <= ct ? 0 : ty, cb = c0 <= ct ? c0 : ct;
            if (cb * 2 <= sb * 3) { bvx = cx; bvy = cy; }
        }
    }
    const bool more = SPLIT && small && ic_small_need(A, B, p, w, h, x0, y0, M, &bvx, &bvy, f, bw, bh); if (!SPLIT && small) ic_small_fix(A, B, p, w, h, x0, y0, M, &bvx, &bvy, f, bw, bh);
    o[i] = (short)bvx; o[i + 1] = (short)bvy; return more;
}
IC_HD void ic_refine_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* f, short* o, const short* tiles, int sg, int bw, int bh, int bx, int by, const ic_u8* ovl, int col) { ic_refine_block_t<false>(A, B, p, w, h, f, o, tiles, sg, bw, bh, bx, by, ovl, col); }
IC_HD void ic_median_block(const short* in, short* out, int bw, int bh, int bx, int by) {
    int vx[9], vy[9], k = 0;
    for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
        int qx = ic_clampi(bx + dx, 0, bw - 1), qy = ic_clampi(by + dy, 0, bh - 1);
        vx[k] = in[2 * (qy * bw + qx)]; vy[k] = in[2 * (qy * bw + qx) + 1]; k++;
    }
    out[2 * (by * bw + bx)] = (short)ic_med9(vx); out[2 * (by * bw + bx) + 1] = (short)ic_med9(vy);
}

// per-pixel vector: bilinear interpolation between 8x8 block centres (smooth field, like OBMC)
IC_HD void ic_vec(const short* f, int bw, int bh, float x, float y, float* vx, float* vy) {
    float fx = (x - 3.5f) * 0.125f, fy = (y - 3.5f) * 0.125f;
    fx = ic_clampf(fx, 0.f, (float)(bw - 1)); fy = ic_clampf(fy, 0.f, (float)(bh - 1));
    int x0 = (int)fx, y0 = (int)fy, x1 = x0 + 1 < bw ? x0 + 1 : x0, y1 = y0 + 1 < bh ? y0 + 1 : y0;
    float ax = fx - x0, ay = fy - y0;
    const short* a = f + 2 * (y0 * bw + x0); const short* b = f + 2 * (y0 * bw + x1);
    const short* c = f + 2 * (y1 * bw + x0); const short* d = f + 2 * (y1 * bw + x1);
    float tx = a[0] + (b[0] - a[0]) * ax, bx_ = c[0] + (d[0] - c[0]) * ax;
    float ty = a[1] + (b[1] - a[1]) * ax, by_ = c[1] + (d[1] - c[1]) * ax;
    *vx = tx + (bx_ - tx) * ay; *vy = ty + (by_ - ty) * ay;
}

// ---- mouse cursor (known exactly from the recording): kept out of the motion interpolation and redrawn at its true
// in-between position. Sprite: sw x sh pixels at video scale, 5 bytes each: Y*a, U*a, V*a (premultiplied), alpha, invert.
struct ic_cursor { int vis; float x, y; int sw, sh; };
struct ic_curpair { ic_cursor a, b; };
struct ic_rect2 { int n; int x0[2], y0[2], x1[2], y1[2]; };   // up to two rectangles (cursor areas) to skip
IC_HD int ic_curA8(const ic_u8* sp, const ic_cursor& c, float x, float y) {   // alpha|invert (0..255) of the sprite under (x, y)
    if (!c.vis || !sp) return 0;
    int u = (int)ic_floorf(x - c.x + 0.5f), v = (int)ic_floorf(y - c.y + 0.5f);
    if (u < 0 || v < 0 || u >= c.sw || v >= c.sh) return 0;
    const ic_u8* q = sp + 5 * (v * c.sw + u); return q[3] > q[4] ? q[3] : q[4];
}
// ... over the 2x2 luma block of a chroma sample centred at luma (lx, ly): the recorder's NV12 cursor changes the chroma of every
// block it touches, so a chroma value is "under the cursor" if any of its four luma pixels is
IC_HD int ic_curA8uv(const ic_u8* sp, const ic_cursor& c, float lx, float ly) {
    int a = 0;
    for (int k = 0; k < 4; k++) { int v = ic_curA8(sp, c, lx - 0.5f + (float)(k & 1), ly - 0.5f + (float)(k >> 1)); a = v > a ? v : a; }
    return a;
}
// Taking the painted cursor off a frame. The recorder painted  out = Ypm + (1 - a) * bg  (sprite premultiplied, alpha a), so
// where a is at most half (soft shadow, antialiased edges) the background comes back exactly: bg = (out - Ypm) / (1 - a).
// Opaque or inverting pixels hide it: false (the caller takes the background from another frame). v: value in / out.
IC_HD bool ic_unpaintY(const ic_u8* sp, const ic_cursor& c, float x, float y, float* v) {
    if (!c.vis || !sp) return true;
    int u = (int)ic_floorf(x - c.x + 0.5f), w = (int)ic_floorf(y - c.y + 0.5f);
    if (u < 0 || w < 0 || u >= c.sw || w >= c.sh) return true;
    const ic_u8* q = sp + 5 * (w * c.sw + u);
    if (q[4]) return false;
    if (!q[3]) return true;
    const float a = q[3] * (1.f / 255.f); if (a > 0.5f) return false;
    *v = ic_clampf((*v - (float)q[0]) / (1.f - a), 0.f, 255.f); return true;
}
// a bilinear sample of frame F at (x, y) with the painted cursor taken off each of its four pixels first (exact for soft parts);
// false if a pixel it needs is hidden (opaque / inverting)
IC_HD bool ic_bilin_unpaint(const ic_u8* F, int pitch, int w, int h, const ic_u8* sp, const ic_cursor& c, float x, float y, float* out) {
    x = ic_clampf(x, 0.f, (float)(w - 1)); y = ic_clampf(y, 0.f, (float)(h - 1));
    int x0 = (int)x, y0 = (int)y, x1 = x0 + 1 < w ? x0 + 1 : x0, y1 = y0 + 1 < h ? y0 + 1 : y0;
    float fx = x - x0, fy = y - y0, v[4];
    const int xs[4] = {x0, x1, x0, x1}, ys[4] = {y0, y0, y1, y1}; const float wt[4] = {(1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy};
    for (int k = 0; k < 4; k++) { v[k] = F[ys[k] * pitch + xs[k]]; if (wt[k] > 0.f && !ic_unpaintY(sp, c, (float)xs[k], (float)ys[k], &v[k])) return false; }
    *out = wt[0] * v[0] + wt[1] * v[1] + wt[2] * v[2] + wt[3] * v[3]; return true;
}
// A pixel the painted cursor hides completely, filled from the same frame: the nearest visible pixels left, right, above and
// below it (soft cursor pixels taken off exactly), weighted by closeness. Where the cursor holds a window it moves with it, so
// no other frame ever shows what's under it - and an older clean view of that spot holds something else by now: either one
// put a cursor-shaped patch of the wrong picture into every real frame, and blended along the drag those patches showed as
// separate cursors next to the redrawn streak. The pixels around it are what is under it (title bars, flat UI, text rows).
IC_HD float ic_cur_fill(const ic_u8* F, int pitch, int w, int h, const ic_u8* sp, const ic_cursor& c, float x, float y) {
    const int xi = ic_clampi((int)ic_floorf(x + 0.5f), 0, w - 1), yi = ic_clampi((int)ic_floorf(y + 0.5f), 0, h - 1);
    const int reach = (c.sw > c.sh ? c.sw : c.sh) + 2;
    float acc = 0.f, ws = 0.f;
    const int dxs[4] = {-1, 1, 0, 0}, dys[4] = {0, 0, -1, 1};
    for (int d = 0; d < 4; d++)
        for (int k = 1; k <= reach; k++) {
            const int px = xi + dxs[d] * k, py = yi + dys[d] * k;
            if (px < 0 || py < 0 || px >= w || py >= h) break;
            float v = (float)F[py * pitch + px];
            if (!ic_unpaintY(sp, c, (float)px, (float)py, &v)) continue;   // still hidden: further out
            const float wt = 1.f / (float)k; acc += wt * v; ws += wt; break;
        }
    return ws > 0.f ? acc / ws : (float)F[yi * pitch + xi];
}
// the same for chroma channel ch (0 U, 1 V) of the chroma sample centred at luma (lx, ly): the block's four sprite pixels averaged
IC_HD bool ic_unpaintUV(const ic_u8* sp, const ic_cursor& c, float lx, float ly, int ch, float* v) {
    if (!c.vis || !sp) return true;
    float A = 0, P = 0; int any = 0;
    for (int k = 0; k < 4; k++) {
        int u = (int)ic_floorf(lx - 0.5f + (float)(k & 1) - c.x + 0.5f), w = (int)ic_floorf(ly - 0.5f + (float)(k >> 1) - c.y + 0.5f);
        if (u < 0 || w < 0 || u >= c.sw || w >= c.sh) continue;
        const ic_u8* q = sp + 5 * (w * c.sw + u);
        if (q[4]) return false;
        if (q[3]) { A += q[3] * (1.f / 255.f) * 0.25f; P += (float)q[1 + ch] * 0.25f; any = 1; }
    }
    if (!any) return true;
    if (A > 0.5f) return false;
    *v = ic_clampf((*v - P) / (1.f - A), 0.f, 255.f); return true;
}
// sample sprite channel ch (0 Y, 1 U, 2 V, 3 A, 4 I) bilinear at sprite-local (u, v); outside = 0
IC_HD float ic_spr(const ic_u8* sp, int sw, int sh, float u, float v, int ch) {
    if (u <= -1.f || v <= -1.f || u >= (float)sw || v >= (float)sh) return 0.f;
    int x0 = (int)ic_floorf(u), y0 = (int)ic_floorf(v); float fx = u - x0, fy = v - y0; float r = 0;
    for (int k = 0; k < 4; k++) {
        int xx = x0 + (k & 1), yy = y0 + (k >> 1);
        float wgt = ((k & 1) ? fx : 1.f - fx) * ((k >> 1) ? fy : 1.f - fy);
        float val = (xx >= 0 && yy >= 0 && xx < sw && yy < sh) ? (float)sp[5 * (yy * sw + xx) + ch] : 0.f;   // colours are premultiplied by alpha
        r += wgt * val;
    }
    return r;
}
// composite the cursor over a background value: ch 0 = luma (at x, y), 1/2 = chroma (at chroma pixel cx, cy -> luma 2cx+0.5)
IC_HD float ic_cur_over(float bg, const ic_cursor& c, const ic_u8* sp, float x, float y, int ch) {
    if (!c.vis) return bg;
    float u = x - c.x, v = y - c.y;
    float a = ic_spr(sp, c.sw, c.sh, u, v, 3) * (1.f / 255.f), inv = ic_spr(sp, c.sw, c.sh, u, v, 4) * (1.f / 255.f);
    if (a <= 0.f && inv <= 0.f) return bg;
    float col = ic_spr(sp, c.sw, c.sh, u, v, ch);
    if (a > 0.f) col = col / a;                                   // un-premultiply (bilinear on premultiplied colour)
    float r = bg + inv * (255.f - 2.f * bg);                      // XOR-style invert (I-beam etc.)
    return r + (col - r) * ic_clampf(a, 0.f, 1.f);
}

// ---- synthesis + accumulation, one 2x2 luma quad (= one chroma pixel).
// For each sub-frame j (time t_j between A and B, Blur weight w_j): build the in-between frame from both directions'
// motion and add w_j * it into the float accumulators. t = 0 reproduces A exactly.
// ---- static overlays: crosshair, HUD panels, text, hit markers - anything drawn over the moving picture. Left to the motion
// search it gets dragged along with the scene (smeared) and the background around it gets the wrong motion. Per pixel, every
// frame pair, two detectors, both only where the picture around is really moving (context: >= 25% of the blocks within
// 48 px move coherently; nothing is learned while the screen is still, and what was learned is kept):
//  1. constant overlays (solid dots, text, outlines): the pixel is unchanged, has detail around it (a motion would tell it
//     from its surroundings: flat areas are the same either way), and the motion doesn't explain it (A moved along the motion
//     doesn't land on B's value, for the context's motion or any block next to it). Evidence counts up, clear contrary evidence
//     (explained within a few levels) counts down, a real change resets. Confirmed overlays stay while nothing moves.
//  2. overlays that follow the background (inverted, see-through, anti-aliased edges): the pixel is a FIXED function of the
//     background passing behind it. Each pair gives samples (the background that should be there -> what is there) and a
//     running least-squares line per pixel is kept. Overlay = the motion misses the pixel but one fixed line explains it.
// Then flat interiors between flagged pixels are filled (big panels), and the result is kept alive over single-pair dropouts.
// The next pair's motion search leaves flagged pixels out, so they stop biasing the motion of the picture around them.
// Layout after the field: [field][tiles][mask M, a byte per pixel][the background-following ones near the centre (ic_ovl_centre): alpha s8 x100
// and beta s16 x8 per pixel of that box][flags per 32x32 tile: any of the mask within 16 px][ic_hud_cell per tile: 3 short]
// M: 255 / 254 solid (254: in its first pair), 253 its unchanged rim, 252 soft (anti-aliased, see-through), 251 closed in by edges and unchanged,
// 101..250 follows the background, 2 an edge known but not to be seen just now, 0 the picture
IC_HD ic_u8* ic_ovl_mask(const short* fab, int bw, int bh) {
    return (ic_u8*)(ic_tiles_of(fab, bw, bh) + ic_tiles_w(bw) * ((bh + IC_TILE - 1) / IC_TILE) * IC_TSTRIDE);
}
IC_HD signed char* ic_ovl_al(const short* fab, int bw, int bh, int w, int h) { return (signed char*)ic_ovl_mask(fab, bw, bh) + ic_al16((ic_sz)w * h); }
IC_HD short* ic_ovl_be(const short* fab, int bw, int bh, int w, int h) { return (short*)(ic_ovl_al(fab, bw, bh, w, h) + ic_al16(ic_ovl_SN(w, h))); }
IC_HD ic_u8* ic_ovl_flags(const short* fab, int bw, int bh, int w, int h) { return (ic_u8*)(ic_ovl_be(fab, bw, bh, w, h) + ic_ovl_SN(w, h)); }
IC_HD short* ic_ovl_cells(const short* fab, int bw, int bh, int w, int h) { return (short*)(ic_ovl_flags(fab, bw, bh, w, h) + ((ic_sz)(ic_ovl_tw(w) * ic_ovl_th(h) + 1) & ~(ic_sz)1)); }
IC_HD ic_sz ic_ovl_pair_bytes(int w, int h) { return ic_al16((ic_sz)w * h) + ic_al16(ic_ovl_SN(w, h)) + ic_ovl_SN(w, h) * 2 + (ic_sz)ic_ovl_tw(w) * ic_ovl_th(h) * 7 + 2; }   // all of it after the tiles
IC_HD int ic_ovl_b4w(int w) { return (w + 3) >> 2; }          // the 4x4 px cells of the panels' map (ic_hud_cell4)
IC_HD int ic_ovl_b4h(int h) { return (h + 3) >> 2; }
#define IC_OVL_SAME 8                                      // unchanged: within this (compression noise on a still overlay)
#define IC_OVL_RESET 14                                    // changed: more than this resets the constant evidence
#define IC_OVL_EXPL 14                                     // a motion "explains" the pixel when it predicts it within this
#define IC_OVL_G 0.85f                                     // per pair: older least-squares evidence fades (about 7 pairs)
// background-following overlays (inverted / see-through crosshairs) only near the screen centre, where crosshairs are: elsewhere
// the per-pixel function fit can only find false hits in busy scenery (drawn with a wrong function they show as dark / bright specks)
IC_HD int ic_ovl_centre(int w, int h, int x, int y) { return ic_absi(x - w / 2) <= ic_ovl_rx(w) && ic_absi(y - h / 2) <= ic_ovl_ry(h); }
// (from 120 a second on in the blocks right beside too: a thing slows down into its last few pixels, too slow there to be seen moving)
IC_HD int ic_hud_wait(const ic_u8* C, int w, int h, int bw, int x, int y) {
    const ic_u8* m = C + ic_hud_off_mv(w, h); const int bx = x >> 3, by = y >> 3, r = ic_hud_rate(C, w, h), own = m[(ic_sz)by * bw + bx];
    if (r >= 8 && ic_ovl_centre(w, h, x, y)) return own > r ? r : 4;   // (round the crosshair no longer than at 60: a hitmarker is there for a thirtieth of a second, over someone moving)
    if (own) return r;
    if (r >= 8) for (int k = 0; k < 9; k++) { const int X = bx + k % 3 - 1, Y = by + k / 3 - 1; if (X >= 0 && Y >= 0 && X < bw && Y < (h + 7) / 8 && m[(ic_sz)Y * bw + X]) return r; }
    return 4;
}
IC_HD int ic_ovl_xhair(int w, int h, int x, int y) {   // the crosshair's own spot: a small box at the very centre
    const int r = h / 24 > 24 ? h / 24 : 24;
    return ic_absi(x - w / 2) <= r && ic_absi(y - h / 2) <= r;
}
// Where a bin's sample sits inside it, per quad: 0.5 (the middle) when samples are close (<= 1.5 px of travel apart) or a
// streak copy covers the bin; otherwise a per-quad pseudo-random position that also changes every frame. Regularly spaced samples
// print faint repeated copies of sharp edges (gaps); staggered per pixel they dissolve into a fine grain that averages out.
IC_HD float ic_jit(int qx, int qy, float seed) {
    unsigned n = (unsigned)qx * 374761393u + (unsigned)qy * 668265263u + (unsigned)(int)(seed * 1048576.f) * 2246822519u;
    n = (n ^ (n >> 13)) * 1274126177u; n ^= n >> 16;
    return 0.06f + 0.88f * (float)(n & 0xFFFF) * (1.f / 65536.f);
}
IC_HD int ic_px(const ic_u8* F, int p, int w, int h, int x, int y) { return F[ic_clampi(y, 0, h - 1) * p + ic_clampi(x, 0, w - 1)]; }
IC_HD int ic_mnear(const ic_u8* P, int w, int h, int x, int y) {   // overlay at or next to (x, y) last pair
    for (int k = 0; k < 5; k++) { int X = x + (k == 1) - (k == 2), Y = y + (k == 3) - (k == 4);
        if (X >= 0 && Y >= 0 && X < w && Y < h && P[Y * w + X] > 100) return 1; }
    return 0;
}
// motion context of one 8x8 block: 33 blocks around it (itself + neighbours, rings at 2, 4 and 6 blocks): the dominant motion
// among those that move, and whether the picture around is really moving: most of it (>= 17 of 33 move, >= 12 agree). A lone
// moving object (a dragged bar, a window) doesn't make the static things beside it look like overlays
IC_HD void ic_ovl_ctx_block(const short* fab, int bw, int bh, ic_u8* C, int w, int h, const ic_u8* A, const ic_u8* B, int p, int bx, int by) {
    const signed char ox[33] = {0,-1,1,0,0,-1,1,-1,1, -2,2,0,0,-2,2,-2,2, -4,4,0,0,-4,4,-4,4, -6,6,0,0,-6,6,-6,6};
    const signed char oy[33] = {0,0,0,-1,1,-1,-1,1,1, 0,0,-2,2,-2,-2,2,2, 0,0,-4,4,-4,-4,4,4, 0,0,-6,6,-6,-6,6,6};
    int vx[33], vy[33], n = 0;
    for (int k = 0; k < 33; k++) {
        int X = ic_clampi(bx + ox[k], 0, bw - 1), Y = ic_clampi(by + oy[k], 0, bh - 1);
        int u = fab[2 * (Y * bw + X)], v = fab[2 * (Y * bw + X) + 1];
        if (ic_absi(u) + ic_absi(v) >= 1) { vx[n] = u; vy[n] = v; n++; }   // even slow motion (a 1 px shift of a bright marker shows)
    }
    {   // something here moves on its own, not with the picture (known for as long as two frames last at 60 a second: ic_hud_wait; from 120 a second
        // on three times as long: a thing slowing down and turning round crawls a pixel or less a frame for dozens of them)
        const int rate = ic_hud_rate(C, w, h), fine = rate >= 8;
        const short* c = ic_ovl_cells(fab, bw, bh, w, h) + 3 * (ic_min2(by >> 2, ic_ovl_th(h) - 1) * ic_ovl_tw(w) + ic_min2(bx >> 2, ic_ovl_tw(w) - 1)); int own = 0;
        for (int k = 0; k < 9 && !own; k++) { const int X = ic_clampi(bx + ox[k], 0, bw - 1), Y = ic_clampi(by + oy[k], 0, bh - 1), u = fab[2 * (Y * bw + X)], v = fab[2 * (Y * bw + X) + 1];
            if (ic_absi(u) + ic_absi(v) < 1 || ic_absi(u - c[0]) + ic_absi(v - c[1]) <= 2 + (ic_absi(c[0]) + ic_absi(c[1])) / 8) continue;
            int eo = 0, e0 = 0, ec = 0; for (int j = 0; j < 32; j++) { const int x = 8 * X + (j & 3) * 2 + (j >> 2 & 1), y = 8 * Y + (j >> 2), b = ic_px(B, p, w, h, x, y); eo += ic_absi(b - ic_px(A, p, w, h, x - u, y - v)); e0 += ic_absi(b - ic_px(A, p, w, h, x, y)); ec += ic_absi(b - ic_px(A, p, w, h, x - c[0], y - c[1])); }
            own = 2 * eo + 64 < ic_min2(e0, ec); }
        ic_u8* mv = C + ic_hud_off_mv(w, h) + (ic_sz)by * bw + bx; *mv = (ic_u8)(own ? fine ? rate * 3 / 2 : rate / 2 : *mv ? *mv - 1 : 0);
    }
    int best = 0, bc = 0;
    for (int i = 0; i < n; i++) { int cnt = 0; for (int j = 0; j < n; j++) cnt += ic_absi(vx[j] - vx[i]) + ic_absi(vy[j] - vy[i]) <= 1; if (cnt > bc) { bc = cnt; best = i; } }
    short* ctx = ic_ovl_ctx(C, w, h) + 3 * (by * bw + bx);
    // slow (1 px) motion counts only when clearly coherent (a real slow turn, not noise)
    if (n >= 17 && (ic_absi(vx[best]) + ic_absi(vy[best]) >= 2 ? bc >= 12 : bc >= 14)) { ctx[0] = (short)vx[best]; ctx[1] = (short)vy[best]; ctx[2] = 1; } else { ctx[0] = 0; ctx[1] = 0; ctx[2] = 0; }
}
IC_HD int ic_ovl_pred(const ic_u8* A, const ic_u8* B, int p, int w, int h, int x, int y, int a, int b, int vx, int vy) {
    int ea = ic_absi(b - ic_px(A, p, w, h, x - vx, y - vy)), eb = ic_absi(a - ic_px(B, p, w, h, x + vx, y + vy));
    return ea < eb ? ea : eb;                                      // how well the motion predicts this pixel (either direction)
}
// the same over the 3x3 patch around the pixel (mean abs error x 1): a repeating pattern (text rows, tiles) can line up with its
// own shift for one pixel by chance, but not for nine
IC_HD int ic_ovl_pred9(const ic_u8* A, const ic_u8* B, int p, int w, int h, int x, int y, int vx, int vy) {
    int ea = 0, eb = 0;
    for (int k = 0; k < 9; k++) {
        int X = x + k % 3 - 1, Y = y + k / 3 - 1;
        ea += ic_absi(ic_px(B, p, w, h, X, Y) - ic_px(A, p, w, h, X - vx, Y - vy));
        eb += ic_absi(ic_px(A, p, w, h, X, Y) - ic_px(B, p, w, h, X + vx, Y + vy));
    }
    ea = (ea + 4) / 9; eb = (eb + 4) / 9; return ea < eb ? ea : eb;
}
// a pixel known as a function of what's behind it, where the motion says nothing (a slow or still picture, HUD all round): what's behind it is what
// the nearest clear pixels show. Not true any more: the function is far off what's there for all of them, and it looks like one of them itself (an
// icon by the crosshair fades out slowly, frame by frame less than any change counts for: its brightest pixels stood there as white specks for good)
IC_HD int ic_ovl_gone(const ic_u8* F, const ic_u8* P, int p, int w, int h, int x, int y, float al, float be) {
    const float v = (float)F[y * p + x]; int n = 0, like = 0; float miss = 1e9f;
    for (int d = 0; d < 4; d++) for (int k = 1; k <= 16; k++) { const int X = x + k * ((d == 0) - (d == 1)), Y = y + k * ((d == 2) - (d == 3)); if (X < 0 || Y < 0 || X >= w || Y >= h) break; if (P[(ic_sz)Y * w + X] > 100) continue;
        const float u = (float)F[Y * p + X]; n++; miss = ic_minf(miss, ic_absf(ic_clampf(al * u + be, 0.f, 255.f) - v)); like += ic_absf(u - v) <= 10.f; break; }
    return n && like && miss > 24.f;
}
IC_HD void ic_ovl_count(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, int bw, int bh, ic_u8* C, int x, int y) {
    ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + x;
    int a = A[y * p + x], b = B[y * p + x], d = ic_absi(a - b), c = C[o];
    ic_u8* Q = C + 2 * N; Q[o] = 0;
    const short* ctx = ic_ovl_ctx(C, w, h) + 3 * ((y >> 3) * bw + (x >> 3));
    int cvx = ctx[0], cvy = ctx[1];
    // what's known is known of a value: once it has crept away from it (a slow fade: every step too small to count as a change) only new evidence counts
    ic_u8* ref = C + ic_ovl_off_ref(w, h) + o; if (!c) *ref = (ic_u8)b; const int crept = c && ic_absi(b - (int)*ref) > IC_OVL_RESET;
    if (!ctx[2]) {
        // the picture around isn't clearly moving: nothing new is learned, but known overlays are kept - unchanged, or changing in
        // place (a pulsing / glowing number, a ticking counter) better than the small local motion explains. Without this, a
        // slow drift drags a pulsing HUD number by a pixel or two (doubled edges, specks).
        int bi = 2 * (ic_clampi(y >> 3, 0, bh - 1) * bw + ic_clampi(x >> 3, 0, bw - 1)), lvx = fab[bi], lvy = fab[bi + 1];
        int moving = ic_absi(lvx) + ic_absi(lvy) >= 1, same = d <= IC_OVL_SAME, inPlace = 0;
        const int held = C[N + o] > 100;
        if (held && !same && moving && d <= 80) {
            int ip = ic_ovl_pred9(A, B, p, w, h, x, y, 0, 0), mp = ic_ovl_pred9(A, B, p, w, h, x, y, lvx, lvy);
            inPlace = ip + 6 < mp && 2 * ip < mp;
        }
        if (d > IC_OVL_RESET && !(inPlace && held)) c = 0;
        if (same) Q[o] |= 1;
        if (held && (same || inPlace)) Q[o] |= 4;
        if (inPlace && held) { Q[o] |= 32; *ref = (ic_u8)b; } else if (crept) c = 0;
        if (held && ic_ovl_centre(w, h, x, y)) { const ic_sz so = ic_ovl_so(w, h, x, y); const int ai = ((const signed char*)(C + ic_ovl_off_AI(w, h)))[so], bi = ((const short*)(C + ic_ovl_off_BI(w, h)))[so];
            if ((ai || bi) && ic_ovl_gone(B, C + N, p, w, h, x, y, ai * 0.01f, bi * 0.125f)) { Q[o] = (ic_u8)((Q[o] & ~4) | 2); c = 0; float* S = ic_ovl_S(C, w, h); const ic_sz sN = ic_ovl_SN(w, h); for (int k = 0; k < 6; k++) S[k * sN + so] = 0.f; } }
        C[o] = (ic_u8)c; return;
    }   // still: hold what was learned (nothing to check it against)                      // the picture around isn't moving: keep what we know
    const int U = d <= IC_OVL_SAME, inS = ic_ovl_centre(w, h, x, y), held = C[N + o] > 100;
    if (!U && !c && !held && !inS) { C[o] = 0; return; }              // (changed, and nothing known of it: nearly every pixel in a turn)
    int lo = 255, hi = 0;                                          // detail around the pixel (5x5 window, 9 samples)
    for (int k = 0; k < 9; k++) { int v = ic_px(A, p, w, h, x + (k % 3 - 1) * 2, y + (k / 3 - 1) * 2); lo = v < lo ? v : lo; hi = v > hi ? v : hi; }
    const int T = hi - lo >= 20;
    // changed, but in place: the 3x3 patch is predicted clearly better by "it stayed here" than by the motion around it - an
    // overlay fading in or out, pulsing, or a HUD number ticking. Still an overlay; it's gone once the motion explains it better
    int ipb = 0;
    if ((c || held) && !U && T && d <= 80) { int ip = ic_ovl_pred9(A, B, p, w, h, x, y, 0, 0), mp = ic_ovl_pred9(A, B, p, w, h, x, y, cvx, cvy); ipb = ip + 6 < mp && 2 * ip < mp; }
    // Preserve a confirmed centre contour through a colour switch for
    // one pair. No unbounded hold if it vanishes or the scene changes.
    if(d>IC_OVL_RESET && c>=2 && C[N+o]>=254 && ic_ovl_xhair(w,h,x,y) && T) Q[o]|=32;
    if (d > IC_OVL_RESET && !(ipb && held)) c = 0;          // in place keeps confidence only for an overlay already protected
    // 1. constant overlay: only for an unchanged pixel with detail around it, judged on the 3x3 patch against the context's
    // motion and the blocks next to it (the best of them)
    if (U && T) {
        int pp = ic_ovl_pred9(A, B, p, w, h, x, y, cvx, cvy), lu = cvx, lv = cvy;
        for (int k = 0; k < 9 && pp > 3; k++) {
            int X = ic_clampi((x >> 3) + k % 3 - 1, 0, bw - 1), Y = ic_clampi((y >> 3) + k / 3 - 1, 0, bh - 1);
            int u = fab[2 * (Y * bw + X)], v = fab[2 * (Y * bw + X) + 1];
            if (ic_absi(u) + ic_absi(v) < 1 || (u == cvx && v == cvy) || (u == lu && v == lv)) continue;   // (tried already: where the picture moves as one, all nine are the same)
            lu = u; lv = v; const int e = ic_ovl_pred9(A, B, p, w, h, x, y, u, v); pp = e < pp ? e : pp;
        }
        if (c==0 && d<=3 && pp>=36 && hi-lo>=55 && ic_ovl_xhair(w,h,x,y)
            && ic_ovl_pred9(A,B,p,w,h,x,y,0,0)*3 < pp) c=1;
        if (pp >= 10) { c = c < 64 ? c + 1 : 64; Q[o] |= 8; } else if (pp <= 3 && c > 0) c--;   // 8: overlay evidence in THIS pair   // capped: a long-still thing (3rd-person body) is forgotten in ~64 pairs, not 255
    }
    if (ipb || (Q[o] & 8)) *ref = (ic_u8)b; else if (crept) c = 0;
    C[o] = (ic_u8)c;
    if (U) Q[o] |= 1;
    // candidate solid overlay pixel this pair: fresh evidence twice in a row, or confirmed and unchanged, or confirmed, already
    // protected and changing in place (fading). The mask pass keeps only candidates with >= 2 candidate neighbours.
    const int hq = c < 2 ? 1000 : ic_hud_wait(C, w, h, bw, x, y) / 2; if (((Q[o] & 8) && c >= hq) || (c >= hq + 2 && U) || (c >= hq && ipb && C[N + o] > 100)) Q[o] |= 32;                                               // unchanged while the picture moves: part of an overlay if enclosed by one
    // 2. fixed function of the background
    int vx = cvx, vy = cvy;
    const ic_u8* P = C + N;
    if (!inS) { if (held && d > 20 && !ipb && !(Q[o] & 32)) { Q[o] |= 2; C[o] = 0; } return; }   // (away from the crosshair nothing has a function: solid, and a real change that isn't in place - gone)
    float* S = ic_ovl_S(C, w, h); const ic_sz sN = ic_ovl_SN(w, h), so = ic_ovl_so(w, h, x, y);
    int px = x - vx, py = y - vy, qx = x + vx, qy = y + vy;
    // a prediction is only usable if it comes from background (not from the overlay itself, e.g. along a crosshair arm)
    int okP = px >= 0 && py >= 0 && px < w && py < h && !ic_mnear(P, w, h, px, py);
    int okQ = qx >= 0 && qy >= 0 && qx < w && qy < h && !ic_mnear(P, w, h, qx, qy);
    // check what was learned against this pair, texture or not: a constant overlay that changed, or a background-following one
    // that no longer matches its function (crosshair gone: 3rd person, menu, death screen, scene cut), is dropped at once
    // instead of fading out over several pairs (flag bit 2, applied in the mask pass: no race with neighbours reading P)
    if (P[o] > 100) {
        int ai = ((const signed char*)(C + ic_ovl_off_AI(w, h)))[so], bi = ((const short*)(C + ic_ovl_off_BI(w, h)))[so];
        float al = ai * 0.01f, be = bi * 0.125f;
        int bad = 0, hold = 0;
        if (ai == 0 && bi == 0) bad = d > 20 && !ipb && !(Q[o]&32);                // solid: a real change that isn't in place (fading stays, gone is gone)                       // solid, from the unchanged-pixel counter: a big change (translucent HUD and inverted-over-dark wobble less)
        else {
            // per usable sample: how well the learned function predicts the pixel (ef) vs plain motion (em: it's just background).
            // Contradicted = the function misses by a lot, or the motion explains it clearly better (the overlay is gone: in a
            // dark scene, a gone overlay's function can still land within the tolerance, so "no worse than motion" isn't enough)
            int nb = 0, nbad = 0, nbg = 0;
            for (int k = 0; k < 2; k++) {
                if (!(k ? okQ : okP)) continue;
                float u = k ? (float)B[qy * p + qx] : (float)A[py * p + px], v = k ? (float)a : (float)b;
                float ef = ic_absf(al * u + be - v), em = ic_absf(u - v);
                                nb++; nbad += ef > 28.f || (em <= 10.f && ef > em + 6.f); nbg += em <= 10.f;
            }
            if (!nb && ai == 0) { nb = 1; nbad = ic_absf((float)a - be) > 28.f && ic_absf((float)b - be) > 28.f; }   // nothing to compare with
            bad = (nb && nbad == nb) || (!(nb && nbg == 0) && ic_ovl_gone(B, P, p, w, h, x, y, al, be));
            hold = !bad && nbg == 0;                                   // held only on positive evidence (or nothing to check against)
        }
        if (bad) { Q[o] |= 2; for (int k = 0; k < 6; k++) S[k * sN + so] = 0.f; C[o] = 0; return; }
        if (hold) Q[o] |= 4;                                       // a learned function not contradicted: hold it (no fade while turns slow down)
    }
    if (!T || (!okP && !okQ)) {                                    // no detail: nothing to learn; clearly background: forget
        if (ic_absi(vx) + ic_absi(vy) >= 4 && ic_ovl_pred(A, B, p, w, h, x, y, a, b, vx, vy) <= 5) for (int k = 0; k < 6; k++) S[k * sN + so] *= 0.5f;
        return;
    }
    float g = IC_OVL_G, ep = 0, eq = 0;
    float sn = S[so] * g, sp = S[sN + so] * g, sv = S[2 * sN + so] * g, spp = S[3 * sN + so] * g, soo = S[4 * sN + so] * g, spo = S[5 * sN + so] * g;
    if (okP && (A[py * p + px] < 6 || A[py * p + px] > 249 || b < 6 || b > 249)) okP = 0;   // clipped: the linear model doesn't hold
    if (okQ && (B[qy * p + qx] < 6 || B[qy * p + qx] > 249 || a < 6 || a > 249)) okQ = 0;
    if (okP) { float u = (float)A[py * p + px], v = (float)b; sn += 1; sp += u; sv += v; spp += u * u; soo += v * v; spo += u * v; ep = ic_absf(u - v); }
    if (okQ) { float u = (float)B[qy * p + qx], v = (float)a; sn += 1; sp += u; sv += v; spp += u * u; soo += v * v; spo += u * v; eq = ic_absf(u - v); }
    // a clear motion that explains the pixel: it's background (now) -> forget faster
    if (ic_absi(vx) + ic_absi(vy) >= 4 && ep <= 10.f && eq <= 10.f) { sn *= 0.5f; sp *= 0.5f; sv *= 0.5f; spp *= 0.5f; soo *= 0.5f; spo *= 0.5f; }
    S[so] = sn; S[sN + so] = sp; S[2 * sN + so] = sv; S[3 * sN + so] = spp; S[4 * sN + so] = soo; S[5 * sN + so] = spo;
}
// ---- the HUD's edges. Text, icons, frames and panels, solid or see-through, sharp or anti-aliased: what they share is that their edges
// stay where they are while the picture behind them moves. Per pixel the edge (its gradient) a run started with is kept, and how far the
// picture has moved past it meanwhile (px). Held for IC_HUD_T px, without the picture's own motion explaining it (a ledge along the turn,
// a fence that lands on itself): it's the HUD's. In a fast turn that's one pair of frames; in a slow one a few, in which it could smear by
// less than those few px. The picture standing still teaches nothing, and what's known stays known.
// One coincidence isn't proof, though: in a picture full of straight lines one of them lands where another was every few pairs of frames. So a
// pair counts for no more than half of what it takes (a third at 240 frames a second: more pairs, more coincidences), except where the piece stands there as it was and the motion would have put something
// else in its place; and a pair in which the motion does explain the edge takes some of it back.
#define IC_HUD_T 6
#define IC_HUD_PAIR 3                                      // the most one pair counts for (px), until the edge is known
#define IC_GHOSTS 1
#define IC_HUD_G 12                                        // the least edge looked at (levels)
// the picture's motion around a 32x32 tile: what most of what moves near it does (blocks of the HUD hold still: not asked), else what most
// of the whole picture does. {x, y, speed}; the speed is negative when most of the picture stands still (somebody runs past a wall: the wall
// isn't the HUD) - then only what something moves right behind teaches anything (ic_hud_edge_px)
IC_HD void ic_hud_cell(const short* fab, int bw, int bh, short* out, int tx, int ty) {
    int vx[196], vy[196], mov = 0; out[0] = out[1] = out[2] = 0;
    for (int k = 0; k < 196; k++) { const int o = 2 * ((2 * (k / 14) + 1) * bh / 28 * bw + (2 * (k % 14) + 1) * bw / 28); mov += ic_absi(fab[o]) + ic_absi(fab[o + 1]) >= 1; }
    for (int all = 0; all < 2; all++) {
        int n = 0;
        for (int k = 0; k < 196; k++) {
            const int i = k % 14, j = k / 14, X = all ? (2 * i + 1) * bw / 28 : ic_clampi(tx * 4 + 2 * i - 11, 0, bw - 1), Y = all ? (2 * j + 1) * bh / 28 : ic_clampi(ty * 4 + 2 * j - 11, 0, bh - 1);
            const int u = fab[2 * (Y * bw + X)], v = fab[2 * (Y * bw + X) + 1]; if (ic_absi(u) + ic_absi(v) >= 1) { vx[n] = u; vy[n] = v; n++; }
        }
        if (n < (all ? 40 : 14)) continue;
        int best = 0, bc = 0; const int st = n / 24 + 1;
        for (int i = 0; i < n; i += st) { const int tol = 2 + (ic_absi(vx[i]) + ic_absi(vy[i])) / 10; int c = 0; for (int j = 0; j < n; j++) c += ic_absi(vx[j] - vx[i]) + ic_absi(vy[j] - vy[i]) <= tol; if (c > bc) { bc = c; best = i; } }
        if (bc < 6 || bc * (all ? 8 : 3) < n) continue;
        const int tol = 2 + (ic_absi(vx[best]) + ic_absi(vy[best])) / 10; int sx = 0, sy = 0; for (int j = 0; j < n; j++) if (ic_absi(vx[j] - vx[best]) + ic_absi(vy[j] - vy[best]) <= tol) { sx += vx[j]; sy += vy[j]; }
        const float in = 1.f / (float)bc; out[0] = (short)ic_floorf((float)sx * in + 0.5f); out[1] = (short)ic_floorf((float)sy * in + 0.5f);
        out[2] = (short)ic_max2i(ic_absi(out[0]), ic_absi(out[1])); if (mov < 60) out[2] = -out[2]; return;
    }
}
IC_HD void ic_hud_grad(const ic_u8* F, int p, int w, int h, int x, int y, int* gx, int* gy) {   // Sobel / 4: an edge's height in levels
    const int a = ic_px(F, p, w, h, x - 1, y - 1), b = ic_px(F, p, w, h, x, y - 1), c = ic_px(F, p, w, h, x + 1, y - 1), d = ic_px(F, p, w, h, x - 1, y), e = ic_px(F, p, w, h, x + 1, y),
              f = ic_px(F, p, w, h, x - 1, y + 1), g = ic_px(F, p, w, h, x, y + 1), i = ic_px(F, p, w, h, x + 1, y + 1);
    *gx = (c - a + 2 * (e - d) + i - f) / 4; *gy = (f - a + 2 * (g - b) + i - c) / 4;
}
// the same edge: the same way (within ~30 degrees), up to 3x as strong or weak (see-through ones change with what's behind them)
IC_HD int ic_hud_same(int ax, int ay, int bx, int by) {
    const int aa = ax * ax + ay * ay, bb = bx * bx + by * by, ab = ax * bx + ay * by;
    return aa >= IC_HUD_G * IC_HUD_G && bb >= IC_HUD_G * IC_HUD_G && ab > 0 && aa <= 9 * bb && bb <= 9 * aa && (float)ab * (float)ab >= 0.74f * (float)aa * (float)bb;
}
IC_HD int ic_hud_like(int ax, int ay, int bx, int by) { return 5 * (ic_absi(ax - bx) + ic_absi(ay - by)) <= 2 * (ic_absi(bx) + ic_absi(by)); }   // the same strength too (motion moves an edge as it is)
// (ax, ay, bx, by: A's and B's gradient there)
IC_HD void ic_hud_edge_px(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, int bw, int bh, ic_u8* C, int x, int y, int ax, int ay, int bx, int by) {
    const ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + x; signed char* G = ic_hud_g(C, w, h); ic_u8* T = (ic_u8*)G + 2 * N; ic_u8* Q = C + 2 * N;
    const bool eb = bx * bx + by * by >= IC_HUD_G * IC_HUD_G; const int kx = 2 * G[o], ky = 2 * G[N + o]; bool on = ic_hud_same(ax, ay, bx, by);
    if (T[o] > IC_HUD_T) {                                          // known: there while either frame shows it. Neither does (what's behind has its colour just now, or
        if (!ic_hud_same(kx, ky, bx, by) && !ic_hud_same(kx, ky, ax, ay)) {   // something passed): it's remembered a while, as part of its frame only
            // (... unless none of what was known round it was to be seen in the last pair either: then it isn't hidden, it has gone - a row of the kill feed, an icon)
            int see = 0, ghost = 0; const ic_u8* P = C + N; if (P[o] == 2) for (int k = 0; k < 49 && !see; k++) { const int X = x + 6 * (k % 7 - 3), Y = y + 6 * (k / 7 - 3); if (X < 0 || Y < 0 || X >= w || Y >= h) continue; const int m = P[(ic_sz)Y * w + X]; see += m >= 252; ghost += m == 2; }
            T[o] = (ic_u8)(eb && on ? 0 : eb ? T[o] / 4 : P[o] == 2 && !see && ghost >= IC_GHOSTS ? T[o] / 2 : T[o] - 1 - T[o] / 32); if (T[o] <= IC_HUD_T) T[o] = 0; return; }
    } else {
        // (while it isn't known yet, no more than 2.2x as strong or weak either: a picture's edge that happens to lie where the one before was)
        const int aa = ax * ax + ay * ay, bb = bx * bx + by * by, kk = T[o] ? kx * kx + ky * ky : bb; on = on && aa <= 5 * bb && bb <= 5 * aa && kk <= 5 * bb && bb <= 5 * kk;
        if (!on) { T[o] = 0; return; }
        if (T[o] == 0 || !ic_hud_same(kx, ky, bx, by)) { T[o] = 1; G[o] = (signed char)ic_clampi(ax / 2, -127, 127); G[N + o] = (signed char)ic_clampi(ay / 2, -127, 127); }   // a new run
    }
    Q[o] |= 128;                                                   // (whether it's held long enough: T, below)
    const short* c = ic_ovl_cells(fab, bw, bh, w, h) + 3 * ((y >> 5) * ic_ovl_tw(w) + (x >> 5)); const int sp = ic_absi(c[2]);
    int beside = c[2] > 0; for (int k = 0; k < 25 && sp && !beside; k++) { const int X = ic_clampi(x + k % 5 - 2, 0, w - 1), Y = ic_clampi(y + k / 5 - 2, 0, h - 1); beside = ic_absi((int)A[Y * p + X] - (int)B[Y * p + X]) > 8; }
    if (sp >= 1 && beside) {
        // explained by the picture's motion here, or by that of anything moving nearby (a door sliding by keeps its top edge in place too)? Asked
        // both ways: text finds itself in text one way by chance
        const float bn = 1.f / ic_sqrtf((float)(bx * bx + by * by + 1)), nx = (float)bx * bn, ny = (float)by * bn;
        int ex = 0; const short* tl = ic_tiles_of(fab, bw, bh) + IC_TSTRIDE * (ic_clampi(y >> 5, 0, (bh + IC_TILE - 1) / IC_TILE - 1) * ic_tiles_w(bw) + ic_clampi(x >> 5, 0, ic_tiles_w(bw) - 1));
        for (int k = -1; k < IC_TCAND && k < tl[0] && !ex; k++) {
            const int vx = k >= 0 ? tl[2 + 2 * k] : c[0], vy = k >= 0 ? tl[3 + 2 * k] : c[1]; if (ic_absi(vx) + ic_absi(vy) < 1 || (k >= 0 && vx == c[0] && vy == c[1])) continue;
            // an edge the picture slides along: a motion a few % off already puts it a pixel or two beside itself (looked for there too), brighter or dimmer than here
            // (and the motion is in whole pixels, the picture's isn't: up to one off along it too)
            const float V = ic_sqrtf((float)(vx * vx + vy * vy)), mx = (float)vx / V, my = (float)vy / V; const int S = ic_absf((float)vx * nx + (float)vy * ny) <= 0.2f * V + 1.f ? 2 : 0; int found = 0;
            for (int t = 0; t < 3 && found != 3; t++) { const float m = t == 0 ? 0.f : t == 1 ? 1.f : -1.f; const int tx = (int)ic_floorf(m * mx + 0.5f), ty = (int)ic_floorf(m * my + 0.5f);
                for (int d = -S; d <= S && !(found & 1); d++) { int gx, gy; ic_hud_grad(A, p, w, h, x - vx + tx + (int)ic_floorf((float)d * nx + 0.5f), y - vy + ty + (int)ic_floorf((float)d * ny + 0.5f), &gx, &gy); if (S ? ic_hud_same(gx, gy, bx, by) : ic_hud_like(gx, gy, bx, by)) found |= 1; }
                for (int d = -S; d <= S && !(found & 2); d++) { int gx, gy; ic_hud_grad(B, p, w, h, x + vx + tx + (int)ic_floorf((float)d * nx + 0.5f), y + vy + ty + (int)ic_floorf((float)d * ny + 0.5f), &gx, &gy); if (S ? ic_hud_same(gx, gy, ax, ay) : ic_hud_like(gx, gy, ax, ay)) found |= 2; }
            }
            ex = found == 3;
        }
        if (ex) { if (T[o] > 1 && T[o] <= IC_HUD_T) T[o]--; }
        else if (T[o] > IC_HUD_T) T[o] = (ic_u8)ic_min2(255, T[o] + sp);
        else {
            // as it was, the pixel and those beside it along the edge, where every motion around would have changed them: sure at once
            const int ux = (int)ic_floorf(0.5f - ny), uy = (int)ic_floorf(0.5f + nx); int st = 0, mp = 255;
            for (int k = -1; k <= 1; k++) st = ic_max2i(st, ic_absi(ic_px(A, p, w, h, x + k * ux, y + k * uy) - ic_px(B, p, w, h, x + k * ux, y + k * uy)));
            for (int k = -1; k < IC_TCAND && k < tl[0] && st <= 6 && mp >= 12; k++) {
                const int vx = k >= 0 ? tl[2 + 2 * k] : c[0], vy = k >= 0 ? tl[3 + 2 * k] : c[1]; if (ic_absi(vx) + ic_absi(vy) < 1) continue; int ea = 0, eb = 0;
                for (int q = -1; q <= 1; q++) { const int X = x + q * ux, Y = y + q * uy; ea += ic_absi(ic_px(B, p, w, h, X, Y) - ic_px(A, p, w, h, X - vx, Y - vy)); eb += ic_absi(ic_px(A, p, w, h, X, Y) - ic_px(B, p, w, h, X + vx, Y + vy)); }
                mp = ic_min2(mp, ic_min2(ea, eb) / 3);
            }
            const int q = ic_hud_wait(C, w, h, bw, x, y), sure = ic_max2i(1, (4 * IC_HUD_T + q / 2) / q), r = ic_hud_rate(C, w, h), some = r < 12 ? IC_HUD_PAIR : r < 24 ? 2 : 1;
            // (where something moved on its own just now, from 180 frames a second on, only every rate / 8th pair counts: 1/17 s in all, whatever the rate - else the
            //  edges of whoever turns round, still for a dozen frames, became the HUD's)
            const int slow = q >= 12 && C[ic_hud_off_rate(w, h) + 1] % (q / 8) ? 0 : 1;
            T[o] = (ic_u8)(T[o] + slow * ic_min2(sp, st <= 6 && mp >= 12 ? sure : some));
        }
    }
    if (T[o] <= IC_HUD_T) Q[o] &= ~128;
}
// a long level (or upright) edge of a panel, in a level (upright) turn: along itself the picture's motion explains it as well as holding still
// does. It's the panel's all the same where it runs, unbroken and held, into one that's known - its corners always are.
IC_HD void ic_hud_line_px(const ic_u8* B, int p, int w, int h, ic_u8* C, int x, int y) {
    const ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + x; const ic_u8* T = (const ic_u8*)ic_hud_g(C, w, h) + 2 * N; ic_u8* Q = C + 2 * N;
    if (T[o] < 1 || T[o] > IC_HUD_T || (Q[o] & 128)) return;
    // right beside pieces that are known, and nothing explains it either: the side of a thin line
    if (T[o] > IC_HUD_PAIR) { int n = 0; for (int k = 0; k < 9; k++) { const int X = x + k % 3 - 1, Y = y + k / 3 - 1; n += k != 4 && X >= 0 && Y >= 0 && X < w && Y < h && T[(ic_sz)Y * w + X] > IC_HUD_T; } if (n >= 3) { Q[o] |= 128; return; } }
    int gx, gy; ic_hud_grad(B, p, w, h, x, y, &gx, &gy); const bool level = ic_absi(gy) >= 2 * ic_absi(gx); if (!level && ic_absi(gx) < 2 * ic_absi(gy)) return;
    const signed char* G0 = (const signed char*)ic_hud_g(C, w, h); const signed char* G = G0 + (level ? N : 0); const signed char* Z = G0 + (level ? 0 : N); const int sg = G[o] > 0 ? 1 : -1, lim = level ? w / 3 : h / 3;
    for (int d = -1; d <= 1; d += 2) { int along = Z[o], across = G[o]; for (int k = 1; k <= lim; k++) {
        const int X = level ? x + d * k : x, Y = level ? y : y + d * k; if (X < 0 || Y < 0 || X >= w || Y >= h) break; const ic_sz q = (ic_sz)Y * w + X;
        if (T[q] < 1 || G[q] * sg <= 0) break; along += Z[q]; across += G[q];
        if (T[q] > IC_HUD_T) { if (10 * ic_absi(along) <= ic_absi(across)) { Q[o] |= 128; return; } break; }   // (level to the pixel: a soft slanting edge of the picture has long level runs too)
    } }
}
// detector 2's verdict for one pixel: 0..1
IC_HD float ic_ovl_fit(const float* S, ic_sz N, ic_sz o, float* alpha, float* beta) {
    float n = S[o]; if (n < 6.f) return 0.f;
    float in = 1.f / n, mp = S[N + o] * in, mo = S[2 * N + o] * in;
    float vp = S[3 * N + o] * in - mp * mp, vo = S[4 * N + o] * in - mo * mo, cv = S[5 * N + o] * in - mp * mo;
    vp = vp < 0.f ? 0.f : vp; vo = vo < 0.f ? 0.f : vo;
    float dev = vo + vp - 2.f * cv + (mo - mp) * (mo - mp);         // mean squared miss of the motion prediction
    float al = vp > 4.f ? cv / vp : 0.f, res = vp > 4.f ? vo - cv * al : vo;   // residual around the best fixed line
    // snap to the usual overlays (inverted: -1, solid: 0, brightness offset: 1), else steps of 0.02, and take beta from the sample
    // means with that alpha: independent noisy alpha and beta add up to a visible error on a 1-2 px line
    if (al < -0.85f && al > -1.15f) al = -1.f; else if (al > -0.1f && al < 0.1f) al = 0.f; else if (al > 0.9f && al < 1.12f) al = 1.f;
    else al = (float)((int)(al * 50.f + (al < 0.f ? -0.5f : 0.5f))) * 0.02f;
    *alpha = al; *beta = mo - al * mp;
    if (dev < 120.f || res > 40.f || res > 0.15f * dev || al > 1.3f || al < -1.3f) return 0.f;
    float m = (n - 6.f) * (1.f / 3.f); return m > 1.f ? 1.f : m;
}
// mask from both detectors, kept alive over a one-pair dropout (decays over ~4 pairs when the evidence is gone); the function
// of a background-following overlay (alpha, beta) is kept with it
IC_HD void ic_ovl_mask_px(ic_u8* C, const short* fab, int bw, int bh, int w, int h, int x, int y) {
    ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + x;
    ic_u8* P = C + N; ic_u8* M = ic_ovl_mask(fab, bw, bh); const short* cells = ic_ovl_cells(fab, bw, bh, w, h);
    const int inS = ic_ovl_centre(w, h, x, y); const ic_sz so = inS ? ic_ovl_so(w, h, x, y) : 0; signed char none = 0; short none2 = 0;   // (alpha, beta: near the centre only)
    signed char* pAI = inS ? (signed char*)(C + ic_ovl_off_AI(w, h)) + so : &none; short* pBI = inS ? (short*)(C + ic_ovl_off_BI(w, h)) + so : &none2;
    const ic_u8* Q = C + 2 * N; float m1 = 0.f;
    if (Q[o] & 32) {                                               // solid overlay: a candidate with >= 2 candidate neighbours - lone specks and
        int nb = 0;                                                // pairs (a world pixel that happened to fit) are dropped, lines and shapes stay
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++)
            if ((dx | dy) && (Q[(ic_sz)ic_clampi(y + dy, 0, h - 1) * w + ic_clampi(x + dx, 0, w - 1)] & 32)) nb++;
        if (nb >= 1) m1 = 1.f;                                     // (lone specks and pairs are removed by the support rule in the commit pass)
    }
    float al = 0, be = 0, f = inS ? ic_ovl_fit(ic_ovl_S(C, w, h), ic_ovl_SN(w, h), ic_ovl_so(w, h, x, y), &al, &be) : 0.f;
    if (f > 0.f) {                                                 // a real crosshair is a connected shape with one function: >= 3 of the 8
        int agree = 0;                                             // neighbours must fit too, with about the same alpha (no lone pixels that
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {   // fit by chance in busy or blown-out scenery)
            if (!(dx | dy)) continue; int X = x + dx, Y = y + dy; if (X < 0 || Y < 0 || X >= w || Y >= h || !ic_ovl_centre(w, h, X, Y)) continue;
            float a2 = 0, b2 = 0; if (ic_ovl_fit(ic_ovl_S(C, w, h), ic_ovl_SN(w, h), ic_ovl_so(w, h, X, Y), &a2, &b2) > 0.f && ic_absf(a2 - al) <= 0.25f) agree++;
        }
        if (agree < 3) f = 0.f;
    }
    if (C[2 * N + o] & 2) { *pAI = 0; *pBI = 0; m1 = 0.f; P[o] = 0; }   // dropped this pair (see ic_ovl_count)
    float prev = (float)P[o] * ((C[2 * N + o] & 4 ? 1.f : (*pAI ? 0.7f : 0.f)) / 255.f), m = m1; int src = 0;   // solid: no carry-over
    // the crosshair's spot: a game draws its crosshair on top of everything, every frame - once found it is held (fading slowly),
    // through a colour change on a target or a player running behind it, and pasted from the nearest real frame
    // (off: a held mask at the centre kept stale copies of a desktop pointer)
    if (0 && ic_ovl_xhair(w, h, x, y) && !*pAI && P[o] >= 128) { const float hp = (float)P[o] * (0.97f / 255.f); prev = prev > hp ? prev : hp; }
    // a solid overlay pixel that changed this pair: something passed through it (a cone coming into a patch of flat sky the
    // detection had taken for HUD) - not carried over, else that thing was drawn as cut-out sharp pieces
    //  (except right at the screen centre: the crosshair lives there, and it changes colour on a hit or has noisy edges over busy
    //   scenery - dropping it there smeared the crosshair; a thing passing through it is gone again in a pair or two)
    if (!(Q[o] & 1) && !*pAI && m1 <= 0.f && !ic_ovl_xhair(w, h, x, y)) prev = 0.f;
    if (f > m) { m = f; src = 1; }
    if (prev > m) { m = prev; src = 2; }
    if (src == 1) {                                                // a pixel that follows the background (inverted, see-through) is drawn as
        int ai = (int)(al * 100.f + (al < 0 ? -0.5f : 0.5f)); if (ai > -10 && ai < 10) ai = 0;   // its function of the blurred background; a solid one
        int bi = (int)(be * 8.f + (be < 0 ? -0.5f : 0.5f));        // (alpha ~ 0) straight from the real frames (exact)
        *pAI = (signed char)ic_clampi(ai, -127, 127); *pBI = (short)ic_clampi(bi, -32000, 32000);
    } else if (src == 0 && m1 > 0.f) { *pAI = 0; *pBI = 0; }
    ic_u8 v = (ic_u8)(m * 255.f + 0.5f);
    // the HUD's edges (ic_hud_edge_px), where enough of them stand together (a pixel alone is chance): unchanged pixels are solid (254 in an edge's
    // first pair: see ic_ovl_merge2_px); changed ones and those right beside an edge are its soft rim (252): never taken for the picture
    // behind it, and drawn as that picture with the edge's own share of colour (ic_ovl_sharp_quad)
    if (v < 254 && !*pAI) { const ic_u8* T = (const ic_u8*)ic_hud_g(C, w, h) + 2 * N; if (!(Q[o] & 128) && T[o] > IC_HUD_T && v < 2) v = 2;   // 2: remembered, not to be seen in this pair
        if ((Q[o] & 128) && T[o] <= IC_HUD_T) ((ic_u8*)ic_hud_g(C, w, h))[2 * N + o] = IC_HUD_T + 1;   // (ic_hud_line_px)
        int n3 = 0, n5 = 0;
        if (x >= 2 && x + 2 < w) for (int r = 0; r < 5; r++) {         // (five pixels at a time)
            const unsigned long long m = (ic_px5(Q + (ic_sz)ic_clampi(y + r - 2, 0, h - 1) * w + x - 2) & 0x8080808080ull) >> 7; if (!m) continue;
            const int c5 = (int)(((m * 0x0101010101ull) >> 32) & 7ull); n5 += c5;
            if (r >= 1 && r <= 3) n3 += c5 - (int)(m & 1ull) - (int)(m >> 32);
        } else for (int k = 0; k < 25; k++) { const int dx = k % 5 - 2, dy = k / 5 - 2; if (!(Q[(ic_sz)ic_clampi(y + dy, 0, h - 1) * w + ic_clampi(x + dx, 0, w - 1)] & 128)) continue; n5++; if (ic_absi(dx) < 2 && ic_absi(dy) < 2) n3++; }
        if (n5 >= 6 && n3 >= 2) {
            const int own = Q[o] & 128, sp = ic_absi(cells[3 * ((y >> 5) * ic_ovl_tw(w) + (x >> 5)) + 2]);
            v = own && (Q[o] & 1) ? (((ic_u8*)ic_hud_g(C, w, h))[2 * N + o] <= sp + 1 ? 254 : 255) : 252; *pBI = 0;
        }
    }
    P[o] = v; M[o] = v; if (inS) { ic_ovl_al(fab, bw, bh, w, h)[so] = *pAI; ic_ovl_be(fab, bw, bh, w, h)[so] = *pBI; }
}
// big panels and changing HUD content: pixels enclosed by flagged ones on both sides (within 14 px, unbroken run) that are unchanged,
// or changed in a way the motion doesn't explain (a counter's new digit strokes, an icon swapping), belong to the overlay too: the
// element is then a clean mix of the two real frames instead of its changing strokes being dragged along with the scene
IC_HD void ic_ovl_fill_px(const ic_u8* C, ic_u8* M, const ic_u8* A, const ic_u8* B, int p, int w, int h, int x, int y) {
    ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + x;
    const ic_u8* P = C + N; const ic_u8* Q = C + 2 * N;
    if (!(Q[o] & 1) || P[o] >= 100) return;                        // unchanged pixels only
    { int tw = ic_ovl_tw(w), th = ic_ovl_th(h);                     // only near overlays known last pair (tile flags reach 16 px past them)
      if (!ic_ovl_pflags((ic_u8*)C, w, h)[ic_clampi(y >> 5, 0, th - 1) * tw + ic_clampi(x >> 5, 0, tw - 1)]) return; }
    int found[4];
    for (int d4 = 0; d4 < 4; d4++) {
        int dx = d4 == 0 ? 1 : (d4 == 1 ? -1 : 0), dy = d4 == 2 ? 1 : (d4 == 3 ? -1 : 0), f = 0;
        for (int s = 1; s <= 14; s++) {
            int X = x + dx * s, Y = y + dy * s; if (X < 0 || Y < 0 || X >= w || Y >= h) break;
            ic_sz q = (ic_sz)Y * w + X;
            if (P[q] >= 180) { f = P[q]; break; }
            if (!(Q[q] & 1)) break;                                // the run of unchanged pixels must be unbroken
        }
        found[d4] = f; if (!f && !(d4 & 1)) found[++d4] = 0;            // (nothing one way: the other doesn't matter)
    }
    int hh = found[0] < found[1] ? found[0] : found[1], vv = found[2] < found[3] ? found[2] : found[3], m = hh > vv ? hh : vv;
    // a changed pixel within 8 px of a confirmed overlay that, in one of the two frames, has that overlay's colour (a counter's new or
    // vanished digit stroke, an icon swapping): part of that element. Scenery appearing from behind a HUD edge rarely matches it.
    if (m) M[o] = 251;
}
// final mask (into the state, P: the next pair's prior; the pair's own M is a copy of it), with a 1 px rim round solid pieces (253)
IC_HD bool ic_ovl_sup(const ic_u8* M, int w, int h, int x, int y) {      // at least two of the eight round it are the overlay's too
    int n = 0; for (int b = -1; b <= 1; b++) for (int a = -1; a <= 1; a++) if ((a | b) && x + a >= 0 && y + b >= 0 && x + a < w && y + b < h && M[(ic_sz)(y + b) * w + x + a] >= 128) n++;
    return n >= 2; }
IC_HD void ic_ovl_commit_px(ic_u8* C, const short* fab, int bw, int bh, int w, int h, int x, int y) {
    const ic_u8* M = ic_ovl_mask(fab, bw, bh); const signed char* AL = ic_ovl_al(fab, bw, bh, w, h);
    ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + x;
    // supported = >= 2 of the 8 neighbours are overlay too. Lone specks and pairs (from either detector: a world pixel that fit by
    // chance) are dropped here, once, for both the render mask and next pair's prior; lines, text, icons and crosshairs stay.
    #define IC_SUP(X, Y) ic_ovl_sup(M, w, h, X, Y)
    // a line's end pixel has one neighbour: kept when that neighbour is itself well supported (part of a line / shape), so thin
    // crosshair lines don't erode from their ends pair by pair; an isolated pair still goes
    int sup = M[o] && IC_SUP(x, y);
    if (M[o] >= 128 && !sup) for (int b_ = -1; b_ <= 1 && !sup; b_++) for (int a_ = -1; a_ <= 1; a_++) {
        int X_ = x + a_, Y_ = y + b_; if (!(a_ | b_) || X_ < 0 || Y_ < 0 || X_ >= w || Y_ >= h) continue;
        if (M[(ic_sz)Y_ * w + X_] >= 128 && IC_SUP(X_, Y_)) { sup = 1; break; } }
    int v = sup || M[o] == 2 ? M[o] : 0;
    // 1 px ring around solid overlays, only on pixels that didn't change in this pair: fills detection holes in thin static lines
    // and a soft static fringe; scenery moving past the HUD always changes, so it never gets the ring (mixed ring pixels on moving
    // scenery showed as outlines around the HUD in turns)
    bool by = v < 253 && (C[2 * N + o] & 1);
    if (by && x > 0 && x + 1 < w) { unsigned long long m = 0; for (int dy = -1; dy <= 1; dy++) if (y + dy >= 0 && y + dy < h) m |= ic_px5(M + (ic_sz)(y + dy) * w + x - 1); by = (m & 0x808080ull) != 0; }   // (nothing of it near: nearly everywhere)
    if (by) for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
        int X = x + dx, Y = y + dy; if (X < 0 || Y < 0 || X >= w || Y >= h) continue;
        ic_sz q = (ic_sz)Y * w + X; if (M[q] >= 254 && v < 253 && !(ic_ovl_centre(w, h, X, Y) && AL[ic_ovl_so(w, h, X, Y)]) && IC_SUP(X, Y)) v = 253;
    }
    #undef IC_SUP
    C[N + o] = (ic_u8)v;
}
// the tiles within 16 px of any of the mask (F: the pair's, PF: for the next search). Only overlay pixels do work (writes of 1 only: no conflicts)
IC_HD void ic_ovl_scatter_px(const ic_u8* M, ic_u8* F, ic_u8* PF, int w, int h, int x, int y) {
    if (M[(ic_sz)y * w + x] < 3) return; const int tw = ic_ovl_tw(w), th = ic_ovl_th(h);
    for (int j = 0; j < 4; j++) { const int t = ic_clampi((y + (j & 2 ? 16 : -16)) >> 5, 0, th - 1) * tw + ic_clampi((x + (j & 1 ? 16 : -16)) >> 5, 0, tw - 1); F[t] = 1; PF[t] = 1; }
}

// ---- the same, eight pixels at a time (x = 8 * ox and on): nearly everywhere there's no HUD, and one look at eight pixels' worth says so
IC_HD unsigned long long ic_over8(unsigned long long v, int t) { const unsigned long long k = 0x0101010101010101ull; return (((v & 0x7f * k) + (unsigned long long)(127 - t) * k) | v) & 0x80 * k; }   // the bytes above t (< 127): their top bits
IC_HD void ic_ovl_count_oct(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, int bw, int bh, ic_u8* C, int ox, int y) { for (int x = 8 * ox; x < 8 * ox + 8 && x < w; x++) ic_ovl_count(A, B, p, w, h, fab, bw, bh, C, x, y); }
// three rows of ten pixels, from the one left of x on: a gradient from three words instead of eight pixels
struct ic_win8 { unsigned long long lo[3], hi[3]; };
IC_HD void ic_win_at(ic_win8* q, const ic_u8* F, int p, int x, int y) { for (int r = 0; r < 3; r++) { const ic_u8* f = F + (ic_sz)(y + r - 1) * p + x - 1; q->lo[r] = ic_px8(f); q->hi[r] = ic_px8(f + 4); } }
IC_HD void ic_win_grad(const ic_win8* q, int i, int* gx, int* gy) {
    const unsigned t = (unsigned)((i < 4 ? q->lo[0] : q->hi[0]) >> 8 * (i & 3)), m = (unsigned)((i < 4 ? q->lo[1] : q->hi[1]) >> 8 * (i & 3)), b = (unsigned)((i < 4 ? q->lo[2] : q->hi[2]) >> 8 * (i & 3));
    const int a0 = (int)(t & 255u), a1 = (int)(t >> 8 & 255u), a2 = (int)(t >> 16 & 255u), b0 = (int)(b & 255u), b1 = (int)(b >> 8 & 255u), b2 = (int)(b >> 16 & 255u);
    *gx = (a2 - a0 + 2 * ((int)(m >> 16 & 255u) - (int)(m & 255u)) + b2 - b0) / 4; *gy = (b0 - a0 + 2 * (b1 - a1) + b2 - a2) / 4;
}
IC_HD void ic_hud_edge_oct(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, int bw, int bh, ic_u8* C, int ox, int y) {
    const int x0 = 8 * ox; const ic_u8* T = (const ic_u8*)ic_hud_g(C, w, h) + 2 * (ic_sz)w * h + (ic_sz)y * w; const bool in = x0 >= 8 && x0 + 16 <= w && y > 0 && y + 1 < h; ic_win8 a, b; bool have = false; if (in) ic_win_at(&b, B, p, x0, y);
    for (int x = x0; x < x0 + 8 && x < w; x++) {
        int ax, ay, bx, by; if (in) ic_win_grad(&b, x - x0, &bx, &by); else ic_hud_grad(B, p, w, h, x, y, &bx, &by); if (T[x] == 0 && bx * bx + by * by < IC_HUD_G * IC_HUD_G) continue;
        if (in) { if (!have) { ic_win_at(&a, A, p, x0, y); have = true; } ic_win_grad(&a, x - x0, &ax, &ay); } else ic_hud_grad(A, p, w, h, x, y, &ax, &ay);
        if (T[x] == 0 && !ic_hud_same(ax, ay, bx, by)) continue;       // (an edge that wasn't there before: nearly all of them in a turn)
        ic_hud_edge_px(A, B, p, w, h, fab, bw, bh, C, x, y, ax, ay, bx, by);
    }
}
IC_HD void ic_hud_line_oct(const ic_u8* B, int p, int w, int h, ic_u8* C, int ox, int y) {
    const ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + 8 * ox; if (!(w & 7) && !ic_ld8((const ic_u8*)ic_hud_g(C, w, h) + 2 * N + o)) return;
    for (int x = 8 * ox; x < 8 * ox + 8 && x < w; x++) ic_hud_line_px(B, p, w, h, C, x, y);
}
IC_HD bool ic_ovl_mask_none(ic_u8* C, const short* fab, int bw, int bh, int w, int h, int ox, int y) {
    const int x0 = 8 * ox; const ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + x0; const unsigned long long k = 0x0101010101010101ull; const ic_u8* Q = C + 2 * N;
    if (!(w & 7) && x0 >= 8 && x0 + 16 <= w && !ic_ovl_centre(w, h, x0, y) && !ic_ovl_centre(w, h, x0 + 7, y) && !(ic_ld8(Q + o) & 0x24 * k) && !ic_over8(ic_ld8((const ic_u8*)ic_hud_g(C, w, h) + 2 * N + o), IC_HUD_T)) {
        unsigned long long e = 0; for (int r = -2; r <= 2; r++) { const ic_u8* q = Q + (ic_sz)ic_clampi(y + r, 0, h - 1) * w + x0; e |= ic_ld8(q) & 0x80 * k; e |= (unsigned long long)((q[-2] | q[-1] | q[8] | q[9]) & 0x80); }
        if (!e) { ic_st8(C + N + o, 0); ic_st44(ic_ovl_mask(fab, bw, bh) + o, 0); return true; }
    }
    return false;
}
IC_HD void ic_ovl_mask_oct(ic_u8* C, const short* fab, int bw, int bh, int w, int h, int ox, int y) {
    if (!ic_ovl_mask_none(C, fab, bw, bh, w, h, ox, y)) for (int x = 8 * ox; x < 8 * ox + 8 && x < w; x++) ic_ovl_mask_px(C, fab, bw, bh, w, h, x, y);
}
IC_HD void ic_ovl_fill_oct(const ic_u8* C, ic_u8* M, const ic_u8* A, const ic_u8* B, int p, int w, int h, int ox, int y) {
    const int tw = ic_ovl_tw(w), th = ic_ovl_th(h); if (!ic_ovl_pflags((ic_u8*)C, w, h)[ic_clampi(y >> 5, 0, th - 1) * tw + ic_clampi(ox >> 2, 0, tw - 1)]) return;
    for (int x = 8 * ox; x < 8 * ox + 8 && x < w; x++) ic_ovl_fill_px(C, M, A, B, p, w, h, x, y);
}
IC_HD bool ic_ovl_commit_none(ic_u8* C, const short* fab, int bw, int bh, int w, int h, int ox, int y) {
    const int x0 = 8 * ox; const ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + x0; const ic_u8* M = ic_ovl_mask(fab, bw, bh);
    if (!(w & 7) && x0 >= 8 && x0 + 16 <= w) { unsigned long long e = 0; for (int r = -1; r <= 1; r++) { const ic_u8* m = M + (ic_sz)ic_clampi(y + r, 0, h - 1) * w + x0; e |= ic_px8(m) | (unsigned long long)(m[-1] | m[8]); } if (!e) { ic_st8(C + N + o, 0); return true; } }
    return false;
}
IC_HD void ic_ovl_commit_oct(ic_u8* C, const short* fab, int bw, int bh, int w, int h, int ox, int y) {
    if (!ic_ovl_commit_none(C, fab, bw, bh, w, h, ox, y)) for (int x = 8 * ox; x < 8 * ox + 8 && x < w; x++) ic_ovl_commit_px(C, fab, bw, bh, w, h, x, y);
}
IC_HD void ic_ovl_scatter_oct(const ic_u8* M, ic_u8* F, ic_u8* PF, int w, int h, int ox, int y) {
    if (!(w & 7) && !ic_over8(ic_px8(M + (ic_sz)y * w + 8 * ox), 2)) return; for (int x = 8 * ox; x < 8 * ox + 8 && x < w; x++) ic_ovl_scatter_px(M, F, PF, w, h, x, y);
}

#if defined(__CUDA__) || defined(__CUDACC__) || defined(__HIP__)
#define IC_NOINL __device__ __attribute__((noinline))
#else
#define IC_NOINL static __attribute__((noinline))
#endif
#define IC_MAXSUB 64
// Entries of one A->B pair: a slice of time [t0, t1] between A (0) and B (1) - or an instant when t0 == t1 - with its Blur
// weight, and the cursor at both ends of the slice (from the full-rate track; spr 0 = don't draw).
#define IC_MIDS 4
struct ic_sublist {
    int n; float step;                                   // step: max on-screen distance between samples (px), 0 = one sample per entry
    int hq;                                              // high quality: test several candidate motions near moving objects
    int lin;                                             // blend luma as light: 0 stored values (Blur), 1 balanced, 2 full (see ic_lin)
    float t0[IC_MAXSUB], t1[IC_MAXSUB], w[IC_MAXSUB];
    ic_cursor c0[IC_MAXSUB], c1[IC_MAXSUB]; unsigned long long s0[IC_MAXSUB], s1[IC_MAXSUB];
    // streak copies of A and B (see ic_box_px): [0..4] along x, box 2/4/8/16/32 px; [5..9] along y. sbOk = present
    // (each only where the motion is long enough for it, else 0)
    // (Fast: [0] the strips along x, [1] along y; strips a bit for each level, 4 and 4: interp_lite.h)
    unsigned long long sA[10], sB[10]; int sbOk, strips;
    int wide;                                                // Fast: long smears are drawn a few quads at a time along x (1) or along y (2) (ic_lite_wide), 0: each on its own
    // dragged object (moves exactly with the mouse, see ic_warp_drag): shift A -> B (whole px), the area it sweeps (luma px,
    // inclusive-exclusive) and its pixel mask on A's grid (W x H, 255 = object)
    int drag; float dgx, dgy; int dbx0, dby0, dbx1, dby1; unsigned long long dmask;
    unsigned long long confA, confB;                         // per-block motion confidence (forward / backward field, 0..255), 0: none
    unsigned long long smA, smB;                             // the smoothed fields (the fallback motion where confidence is low)
    unsigned long long calm;                                 // per block: the picture moves as one here (ic_calm_block), 0: none
    // camera turn of this pair (the camera model, see camFinish): B = K R K^-1 A with R = exp([cw]x), focal cf, centre (ccx, ccy).
    // cam = 0: none. Where the picture follows it, every in-between moment is drawn from the turn itself (ic_warp_cam)
    int cam; float cw[3], cf, ccx, ccy, ch[6][9];            // ch: that turn for thirds of the way (1/3 2/3 1, then back), as one matrix each (ic_cam_mats)
    int sharp;                                           // sharp detail (ic_g_sharp): 1 bilinear, 2 bicubic across a streak only, 3 bicubic (0: not Smart Blur's)
    int pathDbg;                                         // debug: tint each pixel by how it was drawn (ic_path_tint)
    int liftO;                                           // the other frame of the entry is a neighbour of the same scene: real frames can take
                                                         // the background under their painted cursor from it
    float gvx, gvy;                                          // the picture's overall motion (median of the field): where nothing matches, the streak's direction
    unsigned long long fP, fN;                               // the neighbouring pairs' fields (0: none): the previous pair's backward field (on A's
                                                             // grid: where things in A came from) and the next pair's forward one (on B's grid: where
                                                             // things in B go) - a thing's path is a curve through all three (ic_objl)
    // Smart Blur Quality (ICQual): the narrowest streak copies from this many px on; copies up to this part of the way (along the turn / else);
    // from this many px on only so many samples a pixel; edge: 2 per-pixel motion at edges, 1 the best block's near by, 0 the blocks' blend
    float copyFrom, copyCam, copyPart, farFrom, farRate; int edge;
    float ea, eb;                                            // how fast the view was at A and at B (1: as fast as between them): the moments t are places along its way already (InterpEngine::easeOf)
    unsigned long long own;                                  // where something moves on its own in this pair (map S above), 0: none
    unsigned long long camB;                                 // per quad: does the picture follow the turn there (ic_cam_vote, for every other one each way; 0: not worked out)
    float smk;                                               // "Never show blocks": how far the motion is smoothed for this pair (0..1, ic_box_smooth_block)
    int rgbGamma; // manual mode only
    // the entries summed up once for all quads (ic_sub_sum; sum 0: not done, an entry is an instant): the weights of A and of B as they are (w0, w1)
    // and faded into each other (wa, wb), the time the rest covers, how much weight lies before each 64th of it, and where the pointer goes
    int sum; float w0, w1, wa, wb, tmin, tmax, cum[65], cbox[4];
    unsigned long long plan; int planNew;                    // Smart Blur: this pair's plan (ic_plan_quad), and whether it has to be made first
    unsigned long long cover;                                // where the HUD goes over the finished picture (ic_ovl_hold_px; 0: nowhere): what's under it whole isn't drawn
    unsigned long long hidA, hidB;                           // the two frames' blocks: how many of the 64 pixels the HUD hides (0: there's none; ic_hud_hid_block)
    // things that go their own way as one stiff piece (interp_turn.h, ic_way_go): the point they turn round, the angle A -> B (0: a plain shift, the next two), and where
    // they are in A and in B (x0 y0 x1 y1)
    // the recorded frame before A and the one after B, how the view got there (A -> before, B -> after) and what part of that way they are (0: there's none): what's covered
    // up in one direction is to be seen in the other
    unsigned long long nb[2]; float nbm[2][9], nz[2];
    int nth; float th[IC_WAYS - 1][13];
    int vk; float vh[2][9];                                // the view's way as the two small pictures say (interp_turn.h: A -> B, B -> A), where no turn was fitted
    int nm; float mt[IC_MIDS]; int mc[IC_MIDS][4]; unsigned long long mid[IC_MIDS];   // Fast, high frame rates: recorded frames between A and B, when (0..1 of the pair's way) and where the pointer is painted in each
    unsigned long long lite; int liteNew, liteFor;           // (liteFor: with a plan, the quads drawn that way, a bit for each reason: IC_LITE_LOW)                    // Fast: the pair's two layers (interp_lite.h; ~0: a real frame as it is, needs none), and whether they have to be worked out first
};
IC_HD bool ic_covered(const ic_sublist* sl, int w, int qx, int qy) {
    if (!sl->cover) return false; const ic_u8* H = (const ic_u8*)sl->cover + (ic_sz)(2 * qy) * w + 2 * qx; return (H[0] & H[1] & H[w] & H[w + 1]) == 255;
}
inline void ic_sub_sum(ic_sublist* s, bool cut) {
    s->sum = 0; s->w0 = s->w1 = s->wa = s->wb = 0.f; s->tmin = 2.f; s->tmax = -1.f; s->cbox[0] = s->cbox[1] = 1e9f; s->cbox[2] = s->cbox[3] = -1e9f; int nm = 0;
    for (int j = 0; j < s->n; j++) { const float t0 = s->t0[j], t1 = s->t1[j], w = s->w[j], tm = 0.5f * (t0 + t1);
        for (int k = 0; k < 2; k++) { const ic_cursor& c = k ? s->c1[j] : s->c0[j]; if (!c.vis || !(k ? s->s1[j] : s->s0[j])) continue;
            const float x0 = c.x - 3.f, y0 = c.y - 3.f, x1 = c.x + (float)c.sw + 3.f, y1 = c.y + (float)c.sh + 3.f;
            if (x0 < s->cbox[0]) s->cbox[0] = x0; if (y0 < s->cbox[1]) s->cbox[1] = y0; if (x1 > s->cbox[2]) s->cbox[2] = x1; if (y1 > s->cbox[3]) s->cbox[3] = y1; }
        if (cut || t1 <= 0.f) { if (cut && tm >= 0.5f) s->w1 += w; else s->w0 += w; continue; }
        if (t1 <= t0) return;
        if (t0 < s->tmin) s->tmin = t0; if (t1 > s->tmax) s->tmax = t1; s->wa += w * (1.f - tm); s->wb += w * tm; nm++; }
    if (nm) for (int i = 0; i <= 64; i++) { const double t = s->tmin + ((double)s->tmax - s->tmin) * i / 64.; double c = 0;
        for (int j = 0; j < s->n; j++) { const double t0 = s->t0[j], t1 = s->t1[j]; if (t1 <= 0.) continue; c += s->w[j] * (t <= t0 ? 0. : t >= t1 ? 1. : (t - t0) / (t1 - t0)); } s->cum[i] = (float)c; }
    s->sum = nm ? 2 : 1;
}
#define IC_GAMMA_SIZE 4097
IC_HD float ic_gamma_read(const float* table,float v){
    float x=ic_clampf(v,0.f,1.f)*(IC_GAMMA_SIZE-1);
    int i=ic_clampi((int)x,0,IC_GAMMA_SIZE-2);
    return table[i]+(table[i+1]-table[i])*(x-i);
}
// Manual gamma blending accumulates full resolution R, G, B separately.
// The lookup tables live past the cleared colour planes.
IC_HD void ic_gamma_add(float* r,float* gb,int w,int h,int qx,int qy,const float* y,const float* uv,float wt){
    int n=w*h;
    const float* table=gb+2*n;
    float u=(uv[0]-128.f)/224.f,v=(uv[1]-128.f)/224.f;
    for(int i=0;i<4;i++){
        int j=(qy*2+i/2)*w+qx*2+(i&1);
        float l=(y[i]-16.f)/219.f;
        r[j]+=wt*ic_gamma_read(table,l+1.5748f*v);
        gb[j]+=wt*ic_gamma_read(table,l-.187324f*u-.468124f*v);
        gb[n+j]+=wt*ic_gamma_read(table,l+1.8556f*u);
    }
}
// Streak copy of a frame: every pixel = the average of the (linearly interpolated) picture over a segment of b px centred on
// it, along x or y - exactly the line integral that b px of on-screen motion blur along that axis adds up. Sampling such a copy
// every b px gives the same continuous smear as sampling the frame every pixel, with b times fewer samples. NV12: luma half
// width b/2, chroma (half resolution, interleaved) b/4.
// The next wider copy from the previous one: a b px segment = two b/2 px segments side by side, so copy(b)(x) = the mean of
// copy(b/2) at x -+ b/4 (2 reads instead of b+1). Chroma: b = 4 straight from the frame (its half-width is 1 chroma sample),
// wider ones from the previous copy at -+ b/8.
IC_HD void ic_box_px(const ic_u8* S, ic_u8* D, int p, int w, int h, int b, int vert, int x, int y);
IC_HD void ic_box2_px(const ic_u8* F, const ic_u8* S, ic_u8* D, int p, int w, int h, int b, int vert, int x, int y) {
    int chroma = y >= h;
    if (chroma && b == 4) { ic_box_px(F, D, p, w, h, b, vert, x, y); return; }
    int ch = h / 2, cw = w / 2, rowBase = chroma ? h : 0, rows = chroma ? ch : h, ry = y - rowBase;
    int cols = chroma ? cw : w, cx = chroma ? x >> 1 : x, comp = chroma ? (x & 1) : 0, step = chroma ? 2 : 1, o = chroma ? b / 8 : b / 4;
    if (chroma && x >= 2 * cw) return;
    int a, c;
    if (vert) { a = S[(ic_clampi(ry - o, 0, rows - 1) + rowBase) * p + x]; c = S[(ic_clampi(ry + o, 0, rows - 1) + rowBase) * p + x]; }
    else { a = S[(rowBase + ry) * p + ic_clampi(cx - o, 0, cols - 1) * step + comp]; c = S[(rowBase + ry) * p + ic_clampi(cx + o, 0, cols - 1) * step + comp]; }
    D[y * p + x] = (ic_u8)((a + c + 1) >> 1);
}
IC_HD void ic_box_px(const ic_u8* S, ic_u8* D, int p, int w, int h, int b, int vert, int x, int y) {
    int chroma = y >= h, ch = h / 2, cw = w / 2;
    int rowBase = chroma ? h : 0, rows = chroma ? ch : h, ry = y - rowBase;
    int cols = chroma ? cw : w, cx = chroma ? x >> 1 : x, comp = chroma ? (x & 1) : 0, step = chroma ? 2 : 1;
    if (chroma && x >= 2 * cw) return;
    float hw = chroma ? b * 0.25f : b * 0.5f, sum = 0.f;
    #define IC_BX(k) (vert ? (float)S[(ic_clampi(ry + (k), 0, rows - 1) + rowBase) * p + x] : (float)S[(rowBase + ry) * p + ic_clampi(cx + (k), 0, cols - 1) * step + comp])
    if (hw < 1.f) sum = 0.75f * IC_BX(0) + 0.125f * (IC_BX(-1) + IC_BX(1));
    else { int H = (int)hw; for (int k = -H + 1; k <= H - 1; k++) sum += IC_BX(k); sum += 0.5f * (IC_BX(-H) + IC_BX(H)); sum /= (float)(2 * H); }
    #undef IC_BX
    D[y * p + x] = (ic_u8)(int)(sum + 0.5f);
}
// four of its bytes at once (the same ones: ic_box_px where prev is 0, else ic_box2_px): x4 the word of the row, away from the picture's sides
// without a multiplication. S: the picture, prev: the copy half as wide
IC_HD unsigned ic_word(const ic_u8* q) { return (unsigned)ic_px5(q); }
IC_HD void ic_box_word(const ic_u8* S, const ic_u8* prev, ic_u8* D, int p, int w, int h, int b, int vert, int x4, int y) {
    const int x = 4 * x4, chroma = y >= h, base = chroma ? h : 0, rows = chroma ? h / 2 : h, ry = y - base, cols = chroma ? w / 2 * 2 : w, st = chroma ? 2 : 1;
    const bool tri = !prev || (chroma && b == 4); const int o = tri ? 1 : chroma ? b / 8 : b / 4, dx = vert ? 0 : o * st, dy = vert ? o : 0;
    if ((p & 3) || x - dx < 0 || x + 3 + dx >= cols || (vert && (ry - dy < 0 || ry + dy >= rows)) || (tri && b > (chroma ? 4 : 2))) {
        for (int k = 0; k < 4 && x + k < w; k++) { if (prev) ic_box2_px(S, prev, D, p, w, h, b, vert, x + k, y); else ic_box_px(S, D, p, w, h, b, vert, x + k, y); }
        return;
    }
    const ic_u8* q = (tri ? S : prev) + (long long)y * p + x; const long long d = (long long)dy * p + dx; const unsigned a = ic_word(q - d), c = ic_word(q + d); unsigned v;
    if (!tri) v = (a | c) - (((a ^ c) >> 1) & 0x7f7f7f7fu);           // (a + c + 1) >> 1
    else {
        const unsigned m = ic_word(q), M = 0x00ff00ffu; const int f = chroma && b == 2 ? 3 : 2; const unsigned r = f == 3 ? 0x00040004u : 0x00020002u, k = f == 3 ? 6u : 2u;   // (6 m + a + c + 4) >> 3, (2 m + a + c + 2) >> 2
        v = ((((m & M) * k + (a & M) + (c & M) + r) >> f) & M) | (((((m >> 8) & M) * k + ((a >> 8) & M) + ((c >> 8) & M) + r) >> f) & M) << 8;
    }
    *(unsigned*)(D + (long long)y * p + x) = v;
}
// bilinear at (x, y), (x+1, y), (x, y+1), (x+1, y+1): the 4 pixels of a quad moved by one vector share their fraction,
// so 9 reads instead of 16 (same values as 4 ic_bilin calls; borders take the general path)
// Catmull-Rom weights for a fractional position t (they sum to 1; the curve passes through the samples, so a 1 px line stays a
// 1 px line at whole-pixel positions and loses ~1/3 less contrast than bilinear in between)
IC_HD void ic_cr_w(float t, float* k) {
    float t2 = t * t, t3 = t2 * t;
    k[0] = 0.5f * (-t3 + 2.f * t2 - t); k[1] = 0.5f * (3.f * t3 - 5.f * t2 + 2.f); k[2] = 0.5f * (-3.f * t3 + 4.f * t2 + t); k[3] = 0.5f * (t3 - t2);
}
// the 2x2 quad based at (x, y), bicubic: rows y0-1 .. y0+2 (+1 for the lower pair), columns x0-1 .. x0+3
IC_HD bool ic_bicub4(const ic_u8* p, int pitch, int w, int h, float x, float y, float* o) {
    if (!(x >= 1.f && y >= 1.f && x < (float)(w - 3) && y < (float)(h - 3))) return false;
    int x0 = (int)x, y0 = (int)y; float kx[4], ky[4]; ic_cr_w(x - x0, kx); ic_cr_w(y - y0, ky);
    float t0 = 0.f, t1 = 0.f, b0 = 0.f, b1 = 0.f;                     // the upper and the lower pair, row by row (nothing kept but the sums)
    for (int r = 0; r < 5; r++) {
        const unsigned long long v = ic_px5(p + (y0 - 1 + r) * pitch + x0 - 1);
        const float a = (float)((unsigned)v & 255u), b = (float)((unsigned)v >> 8 & 255u), c = (float)((unsigned)v >> 16 & 255u), d = (float)((unsigned)v >> 24), e = (float)((unsigned)(v >> 32) & 255u);
        const float h0 = kx[0] * a + kx[1] * b + kx[2] * c + kx[3] * d, h1 = kx[0] * b + kx[1] * c + kx[2] * d + kx[3] * e;   // interpolated at x and x+1
        if (r < 4) { t0 += ky[r] * h0; t1 += ky[r] * h1; }
        if (r > 0) { b0 += ky[r - 1] * h0; b1 += ky[r - 1] * h1; }
    }
    o[0] = ic_clampf(t0, 0.f, 255.f); o[1] = ic_clampf(t1, 0.f, 255.f); o[2] = ic_clampf(b0, 0.f, 255.f); o[3] = ic_clampf(b1, 0.f, 255.f);   // the curve overshoots a little at hard edges
    return true;
}
// the same for a sample of a streak along x (ax 0) or y (ax 1): bicubic across the streak only - along it the samples lie closer together than the
// pixels and are averaged, which sharpens nothing. Half the work
IC_HD bool ic_bicub4a(const ic_u8* p, int pitch, int w, int h, float x, float y, int ax, float* o) {
    if (!(x >= 1.f && y >= 1.f && x < (float)(w - 3) && y < (float)(h - 3))) return false;
    int x0 = (int)x, y0 = (int)y; float k[4]; ic_cr_w(ax ? x - x0 : y - y0, k); const float f = ax ? y - y0 : x - x0, g = 1.f - f;
    float t0 = 0.f, t1 = 0.f, b0 = 0.f, b1 = 0.f;
    if (ax) for (int r = 0; r < 3; r++) {
        const unsigned long long v = ic_px5(p + (y0 + r) * pitch + x0 - 1);
        const float a = (float)((unsigned)v & 255u), b = (float)((unsigned)v >> 8 & 255u), c = (float)((unsigned)v >> 16 & 255u), d = (float)((unsigned)v >> 24), e = (float)((unsigned)(v >> 32) & 255u);
        const float h0 = k[0] * a + k[1] * b + k[2] * c + k[3] * d, h1 = k[0] * b + k[1] * c + k[2] * d + k[3] * e;
        if (r < 2) { const float q = r ? f : g; t0 += q * h0; t1 += q * h1; }
        if (r > 0) { const float q = r > 1 ? f : g; b0 += q * h0; b1 += q * h1; }
    } else for (int r = 0; r < 5; r++) {
        const unsigned v = (unsigned)ic_px5(p + (y0 - 1 + r) * pitch + x0);
        const float a = (float)(v & 255u), b = (float)(v >> 8 & 255u), c = (float)(v >> 16 & 255u), h0 = g * a + f * b, h1 = g * b + f * c;
        if (r < 4) { t0 += k[r] * h0; t1 += k[r] * h1; }
        if (r > 0) { b0 += k[r - 1] * h0; b1 += k[r - 1] * h1; }
    }
    o[0] = ic_clampf(t0, 0.f, 255.f); o[1] = ic_clampf(t1, 0.f, 255.f); o[2] = ic_clampf(b0, 0.f, 255.f); o[3] = ic_clampf(b1, 0.f, 255.f);
    return true;
}
IC_HD void ic_bilin4(const ic_u8* p, int pitch, int w, int h, float x, float y, float* o, int ax = -1) {   // (ax 2: plain bilinear - to compare, not to draw)
    if (ic_g_sharp > 1 && ax >= 0 && ax < 2 && ic_bicub4a(p, pitch, w, h, x, y, ax, o)) return;
    if (ic_g_sharp > 2 && ax < 2 && ic_bicub4(p, pitch, w, h, x, y, o)) return;
    if (x >= 0.f && y >= 0.f && x < (float)(w - 2) && y < (float)(h - 2)) {
        int x0 = (int)x, y0 = (int)y; float fx = x - x0, fy = y - y0;
        const ic_u8* q = p + y0 * pitch + x0; const unsigned A = (unsigned)ic_px5(q), B = (unsigned)ic_px5(q + pitch), C = (unsigned)ic_px5(q + 2 * pitch);
        const float a0 = (float)(A & 255u), a1 = (float)(A >> 8 & 255u), a2 = (float)(A >> 16 & 255u), b0 = (float)(B & 255u), b1 = (float)(B >> 8 & 255u), b2 = (float)(B >> 16 & 255u), c0 = (float)(C & 255u), c1 = (float)(C >> 8 & 255u), c2 = (float)(C >> 16 & 255u);
        float t0 = a0 + (a1 - a0) * fx, t1 = a1 + (a2 - a1) * fx, m0 = b0 + (b1 - b0) * fx, m1 = b1 + (b2 - b1) * fx;
        float u0 = c0 + (c1 - c0) * fx, u1 = c1 + (c2 - c1) * fx;
        o[0] = t0 + (m0 - t0) * fy; o[1] = t1 + (m1 - t1) * fy; o[2] = m0 + (u0 - m0) * fy; o[3] = m1 + (u1 - m1) * fy;
        return;
    }
    for (int i = 0; i < 4; i++) o[i] = ic_bilin(p, pitch, w, h, x + (float)(i & 1), y + (float)(i >> 1));
}
// One warp along one motion vector (v): luma quad yv[4], chroma pair cv[2], and how badly A and B disagree after
// motion compensation (sum of the 4 luma differences; low = the vector explains the motion). Cursor lifted off.
// a side whose sample lies outside the picture (new scenery entering at the edge in a fast turn / pan) has nothing there - a
// clamped read would smear the edge pixels in: use the other side only (both outside: keep both)
IC_HD void ic_edge_k(int w, int h, int qx, int qy, float t, float vx, float vy, float* kA, float* kB) {
#ifdef IC_NO_EDGEK
    return;
#endif
    float cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f, s = 1.f - t;
    float ax = cx - t * vx, ay = cy - t * vy, bx = cx + s * vx, by = cy + s * vy;
    bool ia = ax >= -1.f && ay >= -1.f && ax <= (float)w && ay <= (float)h, ib = bx >= -1.f && by >= -1.f && bx <= (float)w && by <= (float)h;
    if (ia != ib) { if (!ia) *kA = 0.f; else *kB = 0.f; }
}
#ifndef IC_ACROSS2
#define IC_ACROSS2 8.f
#endif
IC_HD float ic_warp_dir(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, const ic_u8* bg, const ic_u8* BGuv,
                        int p, int w, int h, int qx, int qy, float t, float vx, float vy,
                        const ic_curpair* cp, const ic_u8* spA, const ic_u8* spB, float* yv, float* cv,
                        float kA = 1.f, float kB = 1.f) {
    int cw = w / 2, ch = h / 2; float s = 1.f - t, e = 0;
    ic_edge_k(w, h, qx, qy, t, vx, vy, &kA, &kB);
    float bs = s * kA, bt = t * kB, bn = bs + bt; bs /= bn; bt /= bn;   // mix weights: s/t, or one side only where the other is occluded
    float lx = 2.f * qx + 0.5f, ly = 2.f * qy + 0.5f;
    float A4[4], B4[4]; const int ax = ic_maxf(ic_absf(vx), ic_absf(vy)) >= IC_ACROSS2 ? ic_absf(vy) > ic_absf(vx) : -1;   // (a sample of a streak: see ic_bicub4a)
    ic_bilin4(A, p, w, h, 2.f * qx - t * vx, 2.f * qy - t * vy, A4, ax); ic_bilin4(B, p, w, h, 2.f * qx + s * vx, 2.f * qy + s * vy, B4, ax);
    for (int i = 0; i < 4; i++) {
        float x = (float)(2 * qx + (i & 1)), y = (float)(2 * qy + (i >> 1));
        float a = A4[i], b = B4[i]; int curRep = 0;
        if (cp) {                                                  // never smear the cursor: take the background from the other frame
            // under the cursor in one frame only: the other frame's clean value; in both: soft parts come off exactly (ic_unpaintY),
            // hidden in both: the last clean view of this pixel
            const int ca = ic_curA8(spA, cp->a, x - t * vx, y - t * vy), cb = ic_curA8(spB, cp->b, x + s * vx, y + s * vy);
            if (ca > 0 && cb <= 0) { a = b; curRep = 1; } else if (cb > 0 && ca <= 0) { b = a; curRep = 1; }
            else if (ca > 0) {                                     // under it in both frames
                const float ra = a, rb = b;                        // soft parts come off exactly: per source pixel, else nearest sprite pixel
                bool okA = ic_bilin_unpaint(A, p, w, h, spA, cp->a, x - t * vx, y - t * vy, &a), okB = ic_bilin_unpaint(B, p, w, h, spB, cp->b, x + s * vx, y + s * vy, &b);
                if (!okA) { a = ra; okA = ic_unpaintY(spA, cp->a, x - t * vx, y - t * vy, &a); }
                if (!okB) { b = rb; okB = ic_unpaintY(spB, cp->b, x + s * vx, y + s * vy, &b); }
                if (!okA && okB) a = b; else if (okA && !okB) b = a;
                if (bg) {                                          // the last clean view: exact where the background here stands still
                    const int xi = (int)x, yi = (int)y; const float g = (float)bg[yi * p + xi];
                    // stale if this very pixel is visible in A or B (not under the cursor there) and shows something else now
                    // (else: is the picture just beside the cursor still what the clean view remembers?)
                    bool stale = false;
                    if (ic_curA8(spA, cp->a, x, y) <= 0) stale = ic_absf((float)A[yi * p + xi] - g) > 6.f;
                    else if (ic_curA8(spB, cp->b, x, y) <= 0) stale = ic_absf((float)B[yi * p + xi] - g) > 6.f;
                    else {
                        const int px[4] = {(int)cp->a.x - 3, (int)cp->a.x + cp->a.sw + 2, xi, xi}, py[4] = {yi, yi, (int)cp->a.y - 3, (int)cp->a.y + cp->a.sh + 2};
                        for (int k = 0; k < 4; k++) if (px[k] >= 0 && py[k] >= 0 && px[k] < w && py[k] < h) {
                            stale = ic_absf((float)A[py[k] * p + px[k]] - (float)bg[py[k] * p + px[k]]) > 6.f; break; }
                    }
                    if (!stale) a = b = g;                         // motion vectors near the cursor can follow the cursor itself: the
                    else if (!okA && !okB) {                       // still pixel's clean view beats a displaced sample; where the
                        a = ic_cur_fill(A, p, w, h, spA, cp->a, x - t * vx, y - t * vy);   // picture there has changed since,
                        b = ic_cur_fill(B, p, w, h, spB, cp->b, x + s * vx, y + s * vy);   // what's around it in each frame
                    }
                } else if (!okA && !okB) {
                    a = ic_cur_fill(A, p, w, h, spA, cp->a, x - t * vx, y - t * vy); b = ic_cur_fill(B, p, w, h, spB, cp->b, x + s * vx, y + s * vy);
                }
                curRep = 1;
            }
        }
        e += ic_absf(a - b); yv[i] = bs * a + bt * b;
    }
    for (int c = 0; c < 2; c++) {
        float a = ic_bilinUV(Auv, p, cw, ch, (float)qx - t * vx * 0.5f, (float)qy - t * vy * 0.5f, c), b = ic_bilinUV(Buv, p, cw, ch, (float)qx + s * vx * 0.5f, (float)qy + s * vy * 0.5f, c);
        if (cp) {
            const int ca = ic_curA8uv(spA, cp->a, lx - t * vx, ly - t * vy), cb = ic_curA8uv(spB, cp->b, lx + s * vx, ly + s * vy);
            if (ca > 0 && cb <= 0) a = b; else if (cb > 0 && ca <= 0) b = a;
            else if (ca > 0 && BGuv && vx * vx + vy * vy < 0.25f) a = b = (float)BGuv[qy * p + 2 * qx + c];
            else if (ca > 0) {
                const bool okA = ic_unpaintUV(spA, cp->a, lx - t * vx, ly - t * vy, c, &a), okB = ic_unpaintUV(spB, cp->b, lx + s * vx, ly + s * vy, c, &b);
                if (!okA && okB) a = b; else if (okA && !okB) b = a; else if (!okA && BGuv) a = b = (float)BGuv[qy * p + 2 * qx + c];
            }
        }
        cv[c] = bs * a + bt * b;
    }
    return e;
}

#ifndef IC_CONF_E0
#define IC_CONF_E0 0.f                                     // >0: lean towards a cross-fade where the match is this bad (off: it softened tracked detail more than it helped)
#endif
#ifndef IC_OCC_ONE
#define IC_OCC_ONE 0.04f                                    // score of a motion seen on one side only (both sides: up to 1)
#endif
// Occlusion. Where a moving thing covers or uncovers the background, the two motion estimates at a pixel disagree (the
// background's and the mover's) and for part of the frame time only one side really has the pixel: covered background is
// only in A, uncovered background only in B. A warp along v is trusted on a side only if that side's motion field, at the
// spot the warp reads from, moves that way: A at x - t v must move by v (forward field), B at x + s v by -v (backward field).
// Each side's sample is weighted by that, and a motion seen on both sides (not occluded: in front) wins over a one-sided one.
// Without this the two warps just mixed by how well A and B agree - in the strip a window sweeps across, neither agrees for
// part of the time and the result was a flat half-mix with hard block edges (big squares in fast drags / 60 fps sources).
#ifndef IC_OCC_RAMP
#define IC_OCC_RAMP 1.f
#endif
struct ic_occ { const short* fab; const short* fba; int bw, bh, w, h; };
// how much the two motion estimates of a quad (A->B and B->A, dv apart) are two different motions: 0 one motion, 1 two. Within
// 1 px, or 10% of the speed, they're one (the estimates of fast motion are never closer than a few px); full at twice that.
IC_HD float ic_two_mv(float v1x, float v1y, float v2x, float v2y, float dv) {
    float a = ic_absf(v1x) > ic_absf(v1y) ? ic_absf(v1x) : ic_absf(v1y), b = ic_absf(v2x) > ic_absf(v2y) ? ic_absf(v2x) : ic_absf(v2y);
#ifndef IC_X_TWO
#define IC_X_TWO 0.1f
#endif
    float m = a > b ? a : b, thr = IC_X_TWO * m; thr = thr > 1.f ? thr : 1.f;
    float f = (dv - thr) * 2.f / thr; return f < 0.f ? 0.f : (f > 1.f ? 1.f : f);
}
IC_HD void ic_occ_valid(const ic_occ* o, int qx, int qy, float t, float vx, float vy, float* aA, float* aB) {
#ifdef IC_OCC_OFF
    *aA = *aB = 1.f; return;
#endif
    float cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f, s = 1.f - t, ax, ay, bx, by;
    ic_vec(o->fab, o->bw, o->bh, cx - t * vx, cy - t * vy, &ax, &ay);
    ic_vec(o->fba, o->bw, o->bh, cx + s * vx, cy + s * vy, &bx, &by); bx = -bx; by = -by;
    float m = ic_absf(vx) > ic_absf(vy) ? ic_absf(vx) : ic_absf(vy), tol = 1.f + 0.06f * m;
    float da = ic_absf(ax - vx) > ic_absf(ay - vy) ? ic_absf(ax - vx) : ic_absf(ay - vy);
    float db = ic_absf(bx - vx) > ic_absf(by - vy) ? ic_absf(bx - vx) : ic_absf(by - vy);
    float a = (IC_OCC_RAMP + 1.f - da / tol) * (1.f / IC_OCC_RAMP), b = (IC_OCC_RAMP + 1.f - db / tol) * (1.f / IC_OCC_RAMP);   // 1 up to tol, 0 from (1 + ramp) tol
    *aA = a < 0.f ? 0.f : (a > 1.f ? 1.f : a); *aB = b < 0.f ? 0.f : (b > 1.f ? 1.f : b);
    float kx = 1.f, ky = 1.f; ic_edge_k(o->w, o->h, qx, qy, t, vx, vy, &kx, &ky);   // a side outside the picture sees nothing
    if (kx == 0.f) *aA = 0.f; if (ky == 0.f) *aB = 0.f;
}
// side weights for a warp (0.02 floor: never fully divide by nothing) and the candidate's score (seen on both sides >> one side)
// ref: the best match quality among the pixel's own two estimates - match quality only ranks two-sided motions against each other
// (a thin, sharp object slightly off sub-pixel matches badly in absolute terms but is still the right motion)
#ifndef IC_WE
#define IC_WE 0.0625f
#endif
IC_HD float ic_occ_wE(float e) { return 1.f / (1.f + e * e * IC_WE); }
IC_HD float ic_occ_score(float aA, float aB, float e, float ref, float* kA, float* kB) {
    *kA = 0.02f + aA; *kB = 0.02f + aB;
    float both = aA * aB, one = aA + aB - 2.f * both, r = ic_occ_wE(e) / ref; r = r > 1.f ? 1.f : r;
    return both * r + IC_OCC_ONE * one + 0.002f;
}
// Neither estimate seen on both sides (score < IC_OCC_EXT): the spot is being covered/uncovered and the motion found there
// is junk (the vanished side has no match). The real motion of the background there isn't among the pixel's two estimates,
// so also try no motion and the dominant motions around (the 96x96 px neighbourhood's candidate list).
#ifndef IC_OCC_EXT
#define IC_OCC_EXT 0.5f
#endif
IC_HD int ic_occ_cands(const ic_occ* o, int qx, int qy, float v1x, float v1y, float v2x, float v2y, float* cx, float* cy) {
    int n = 0; cx[n] = 0.f; cy[n] = 0.f; n++;
    const short* T = ic_tiles_of(o->fab, o->bw, o->bh) + ((qy / (4 * IC_TILE)) * ic_tiles_w(o->bw) + (qx / (4 * IC_TILE))) * IC_TSTRIDE;
    for (int k = 0; k < T[0] && k < IC_TCAND; k++) {
        float x = (float)T[2 + 2 * k], y = (float)T[3 + 2 * k]; bool dup = false;
        if (ic_absf(x - v1x) <= 1.f && ic_absf(y - v1y) <= 1.f) dup = true;
        if (ic_absf(x - v2x) <= 1.f && ic_absf(y - v2y) <= 1.f) dup = true;
        for (int d = 0; d < n && !dup; d++) if (ic_absf(x - cx[d]) <= 1.f && ic_absf(y - cy[d]) <= 1.f) dup = true;
        if (!dup) { cx[n] = x; cy[n] = y; n++; }
    }
    if ((ic_absf(v1x) <= 1.f && ic_absf(v1y) <= 1.f) || (ic_absf(v2x) <= 1.f && ic_absf(v2y) <= 1.f)) { for (int d = 1; d < n; d++) { cx[d - 1] = cx[d]; cy[d - 1] = cy[d]; } n--; }
    return n;
}
// High quality mode, at motion boundaries (several motions near this pixel): halfway between two frames a thin or fast object
// sits where both real frames show background, so the pixel's own motion estimate misses it. Every nearby motion is tried:
// does the block it would come from (A at x - t v, B at x + s v) really move that way, and do A and B agree along it? The
// candidates are mixed smoothly by that score, which draws the object along its path instead of only where the frames have it.
// ic_side_k: which frames can show a pixel moving by v. The motion found where its sample lands in A (and in B) should be
// about v: where it's something else entirely - a still taskbar, title bar, hotbar or hand on screen, while the world moves
// under it - the content went under that layer in that frame and the sample there shows the layer, not the content. Like a
// sample past the frame's edge, that side is left out and the other frame shows the pixel alone (both sides off: no
// information - both kept). Loose on purpose (it only acts on clearly different motion, so a noisy field changes nothing).
IC_HD void ic_side_of(float m, float da, float db, float* kA, float* kB) {   // m: how far it goes, da / db: how far off v the motion found at either end is
    const float tol = 3.f + 0.3f * m; float a = 2.f - da / tol, b = 2.f - db / tol;   // 1 up to tol, 0 from 2 tol
    a = a < 0.f ? 0.f : (a > 1.f ? 1.f : a); b = b < 0.f ? 0.f : (b > 1.f ? 1.f : b);
    if (a + b < 0.05f) { *kA = *kB = 1.f; return; }
    *kA = 0.02f + a; *kB = 0.02f + b;
}
IC_HD void ic_side_k(const short* fab, const short* fba, int bw, int bh, int qx, int qy, float t, float vx, float vy, float* kA, float* kB) {
    float cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f, s = 1.f - t, ax, ay, bx, by;
    (void)ax; (void)ay; (void)bx; (void)by;
    float m = ic_absf(vx) > ic_absf(vy) ? ic_absf(vx) : ic_absf(vy);
    if (m < 4.f) { *kA = *kB = 1.f; return; }                      // slow: nothing goes far under anything
    float da = ic_dev_bil(fab, bw, bh, cx - t * vx, cy - t * vy, vx, vy, 1.f);
    float db = ic_dev_bil(fba, bw, bh, cx + s * vx, cy + s * vy, vx, vy, -1.f);
    ic_side_of(m, da, db, kA, kB);
}
// neither frame's side under anything the whole way (ic_side_k is 1, 1 at every moment): looked at every six pixels of the way, with room to spare
IC_HD bool ic_side_clear(const short* fab, const short* fba, int bw, int bh, int qx, int qy, float vx, float vy) {
    const float m = ic_maxf(ic_absf(vx), ic_absf(vy)); if (m < 4.f) return true;
    const float cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f, tol = 0.7f * (3.f + 0.3f * m); const int n = ic_clampi((int)(m * (1.f / 6.f)) + 1, 1, 12);
    for (int k = 0; k <= n; k++) { const float t = (float)k / (float)n, s = 1.f - t;
        if (ic_dev_bil(fab, bw, bh, cx - t * vx, cy - t * vy, vx, vy, 1.f) > tol || ic_dev_bil(fba, bw, bh, cx + s * vx, cy + s * vy, vx, vy, -1.f) > tol) return false; }
    return true;
}
#ifndef IC_WOOSH_SEL
#define IC_WOOSH_SEL 1
#endif
#ifndef IC_WOOSH_AT
#define IC_WOOSH_AT 1
#endif
#ifndef IC_OBJ_PROBE
#define IC_OBJ_PROBE 1
#endif
IC_HD float ic_mv_tol(float ax, float ay, float bx, float by) {
    float a = ic_absf(ax) > ic_absf(ay) ? ic_absf(ax) : ic_absf(ay), b = ic_absf(bx) > ic_absf(by) ? ic_absf(bx) : ic_absf(by), m = a > b ? a : b;
#ifndef IC_X_PICK
#define IC_X_PICK 0.2f
#endif
    float t = IC_X_PICK * m; return t > 2.f ? t : 2.f;
}
IC_HD bool ic_vec_near(const short* f, int bw, int bh, float x, float y, float vx, float vy) {
    const int x0 = (int)ic_floorf((x - 3.5f) * 0.125f), y0 = (int)ic_floorf((y - 3.5f) * 0.125f);
    for (int k = 0; k < 4; k++) {
        const int bx = ic_clampi(x0 + (k & 1), 0, bw - 1), by = ic_clampi(y0 + (k >> 1), 0, bh - 1);
        const float ux = (float)f[2 * (by * bw + bx)], uy = (float)f[2 * (by * bw + bx) + 1], tl = ic_mv_tol(ux, uy, vx, vy);
        if (ic_absf(ux - vx) <= tl && ic_absf(uy - vy) <= tl) return true;
    }
    return false;
}
// how much one motion counts for this quad at this moment (ic_warp_sel), and the quad drawn along it
IC_HD float ic_sel_w(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, const ic_u8* bg, const ic_u8* BGuv, int p, int w, int h, int qx, int qy, float t, float vx, float vy,
                     const short* fab, const short* fba, int bw, int bh, const ic_curpair* cp, const ic_u8* spA, const ic_u8* spB, float* ty, float* tc) {
    const float s = 1.f - t, cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f;
    float da, db; const float ca = ic_dev_bil2(fab, bw, bh, cx - t * vx, cy - t * vy, vx, vy, 1.f, &da), cb = ic_dev_bil2(fba, bw, bh, cx + s * vx, cy + s * vy, vx, vy, -1.f, &db), cons = ca < cb ? ca : cb;
    float kA = 1.f, kB = 1.f; { const float m = ic_maxf(ic_absf(vx), ic_absf(vy)); if (m >= 4.f) ic_side_of(m, da, db, &kA, &kB); }   // a side under a still layer is left out (ic_side_k)
    const float e = ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, vx, vy, cp, spA, spB, ty, tc, kA, kB), sc = e + 16.f * cons;
    return 1.f / (1.f + sc * sc * (1.f / 576.f));
}
// Most of the motions known around a quad (its tile's, the neighbour tiles') have nothing to do with it, yet each was drawn at every one of up
// to 96 samples - most of the time a blur takes. They're tried at a dozen moments first; only those that ever count go on (the rest was a
// few % of a % of the picture). One that passes fast counts for a moment only: kept wherever both its ends have it
IC_HD int ic_sel_prune(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, const ic_u8* bg, const ic_u8* BGuv, int p, int w, int h, int qx, int qy, float t0, float t1, float* cvx, float* cvy, int nc,
                       const short* fab, const short* fba, int bw, int bh, const ic_curpair* cp, const ic_u8* spA, const ic_u8* spB) {
    unsigned keep = 1u; const float cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f; const short* T0 = ic_tiles_of(fab, bw, bh) + ((qy / (4 * IC_TILE)) * ic_tiles_w(bw) + (qx / (4 * IC_TILE))) * IC_TSTRIDE;
    for (int m = 0; m < 12; m++) { const float t = t0 + (t1 - t0) * ((float)m + 0.5f) / 12.f; float wk[IC_TCAND + 8], ty[4], tc[2], W = 0.f;
        for (int k = 0; k < nc; k++) { wk[k] = ic_sel_w(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, cvx[k], cvy[k], fab, fba, bw, bh, cp, spA, spB, ty, tc); W += wk[k]; }
        for (int k = 0; k < nc; k++) if (wk[k] >= 0.06f * W) keep |= 1u << k; }
    for (int k = 0; k < nc; k++) { if ((keep >> k) & 1u) continue; const float vx = cvx[k], vy = cvy[k]; if (T0[0] > 0) { const float tl = ic_obj_tol(vx, vy, (float)T0[2], (float)T0[3]); if (ic_absf(vx - (float)T0[2]) <= tl && ic_absf(vy - (float)T0[3]) <= tl) continue; }
        const int N = ic_clampi((int)((t1 - t0) * ic_maxf(ic_absf(vx), ic_absf(vy)) * 0.25f) + 1, 1, 32);
        for (int m = 0; m <= N; m++) { const float t = t0 + (t1 - t0) * (float)m / (float)N, s = 1.f - t; if (ic_vec_near(fab, bw, bh, cx - t * vx, cy - t * vy, vx, vy) && ic_vec_near(fba, bw, bh, cx + s * vx, cy + s * vy, -vx, -vy)) { keep |= 1u << k; break; } } }
    int n = 0; for (int k = 0; k < nc; k++) if ((keep >> k) & 1u) { cvx[n] = cvx[k]; cvy[n] = cvy[k]; n++; }
    return n;
}
IC_HD void ic_warp_sel(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, const ic_u8* bg, const ic_u8* BGuv,
                       int p, int w, int h, int qx, int qy, float t, const float* cvx, const float* cvy, int nc,
                       const short* fab, const short* fba, int bw, int bh,
                       const ic_curpair* cp, const ic_u8* spA, const ic_u8* spB, float* yv, float* cv) {
    float s = 1.f - t, cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f, W = 0, ty[4], tc[2];
    float b1w = 0.f, b1x = 0.f, b1y = 0.f, b2w = 0.f, b2x = 0.f, b2y = 0.f;   // the two likeliest candidates (for the smear below)
    for (int i = 0; i < 4; i++) yv[i] = 0; cv[0] = cv[1] = 0;
    const short* T0 = ic_tiles_of(fab, bw, bh) + ((qy / (4 * IC_TILE)) * ic_tiles_w(bw) + (qx / (4 * IC_TILE))) * IC_TSTRIDE;
    for (int k = 0; k < nc; k++) {
        float vx = cvx[k], vy = cvy[k];
        float wk = ic_sel_w(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, vx, vy, fab, fba, bw, bh, cp, spA, spB, ty, tc);
        // a thing moving on its own, passing here right now: its motion found at both ends (where it is in A, where it is in B,
        // ic_vec_near) and unlike the motion here. It's in front of what it passes - the background behind matches too, but
        // is covered - so it wins: moved, a streak, not a half-see-through copy fading between its two places
        if (IC_OBJ_PROBE && nc >= 2 && T0[0] > 0 && ic_absi(T0[2]) <= IC_OBJ_BGMAX && ic_absi(T0[3]) <= IC_OBJ_BGMAX) {
            const float t1 = ic_obj_tol(vx, vy, (float)T0[2], (float)T0[3]);   // (not the area's own most common motion)
            if ((ic_absf(vx - (float)T0[2]) > t1 || ic_absf(vy - (float)T0[3]) > t1) &&
                ic_vec_near(fab, bw, bh, cx - t * vx, cy - t * vy, vx, vy) && ic_vec_near(fba, bw, bh, cx + s * vx, cy + s * vy, -vx, -vy)) wk = 50.f;   // (also when it turns on the way and matches itself poorly)
        }
        for (int i = 0; i < 4; i++) yv[i] += wk * ty[i];
        cv[0] += wk * tc[0]; cv[1] += wk * tc[1]; W += wk;
        if (wk > b1w) { b2w = b1w; b2x = b1x; b2y = b1y; b1w = wk; b1x = vx; b1y = vy; } else if (wk > b2w) { b2w = wk; b2x = vx; b2y = vy; }
    }
    float iw = 1.f / W; for (int i = 0; i < 4; i++) yv[i] *= iw; cv[0] *= iw; cv[1] *= iw;
    // the two likeliest motions far apart and neither clearly ahead (the edge of a hand turning, a weapon swinging, a scope
    // zooming): their warps are two sharp copies, a ghost outline in the blur. As far as it's undecided, smeared instead over
    // every motion between the two: one continuous streak (a camera's "woosh"), never layers
    const float ddx = ic_absf(b1x - b2x), ddy = ic_absf(b1y - b2y), dd = ddx > ddy ? ddx : ddy;
    if (IC_WOOSH_SEL && b2w > 0.f && dd >= 4.f) {
        const float p1 = b1w / (b1w + b2w), amb = 4.f * p1 * (1.f - p1);
        if (amb > 0.05f) {
            const int N = dd >= 16.f ? 4 : (int)(dd * 0.25f);
            float sy[4] = {0, 0, 0, 0}, scc[2] = {0, 0};
            for (int k = 0; k <= N; k++) {
                const float u = (float)k / (float)N, vx = b1x + (b2x - b1x) * u, vy = b1y + (b2y - b1y) * u;
                ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, vx, vy, cp, spA, spB, ty, tc, 1.f, 1.f);
                for (int i = 0; i < 4; i++) sy[i] += ty[i]; scc[0] += tc[0]; scc[1] += tc[1];
            }
            const float in = 1.f / (float)(N + 1), ka = amb > 1.f ? 1.f : amb;
            for (int i = 0; i < 4; i++) yv[i] += ka * (sy[i] * in - yv[i]);
            for (int c = 0; c < 2; c++) cv[c] += ka * (scc[c] * in - cv[c]);
        }
    }
}

// One in-between frame at time t for a 2x2 luma quad + its chroma pair. Everything here changes smoothly with the input,
// so nothing pops as motion speeds up or slows down:
//  - forward/backward motion estimates that agree (<= 1 px apart) -> one warp along their average; 1..1.5 px apart ->
//    a linear fade into the two-warp mix; further apart -> two warps, weighted by how well each explains the frames
//  - optional (IC_CONF_E0 > 0): lean smoothly towards a cross-fade of A and B where even the best match is bad
IC_HD void ic_warp_at(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, const ic_u8* bg, const ic_u8* BGuv,
                      int p, int w, int h, int qx, int qy, float t, float v1x, float v1y, float v2x, float v2y,
                      const ic_curpair* cp, const ic_u8* spA, const ic_u8* spB, float* yv, float* cv, const ic_occ* oc = 0) {
    float dx = ic_absf(v1x - v2x), dy = ic_absf(v1y - v2y), dv = dx > dy ? dx : dy;
    // 0: one warp, 1: two warps (real motion boundaries), linear in between. "Different" is relative to the speed (ic_two_mv): fast
    // motion always has its two estimates a few px apart, and weighting two warps per quad by their own match broke it into squares
    float f = ic_two_mv(v1x, v1y, v2x, v2y, dv);
    float e = 0, ya[4], ca[2]; bool haveA = false;                  // ya/ca: the one warp along the mean motion (also the fallback below)
    if (f < 1.f) {
        float kA = 1.f, kB = 1.f; if (oc) ic_side_k(oc->fab, oc->fba, oc->bw, oc->bh, qx, qy, t, 0.5f * (v1x + v2x), 0.5f * (v1y + v2y), &kA, &kB);
        e = ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, 0.5f * (v1x + v2x), 0.5f * (v1y + v2y), cp, spA, spB, yv, cv, kA, kB);
        for (int i = 0; i < 4; i++) ya[i] = yv[i]; ca[0] = cv[0]; ca[1] = cv[1]; haveA = true;
    }
    if (f > 0.f) {
        float y1[4], c1[2], y2[4], c2[2], w1, w2, e1, e2;
        if (oc) {
            float a1, b1, a2, b2, k1a, k1b, k2a, k2b;
            ic_occ_valid(oc, qx, qy, t, v1x, v1y, &a1, &b1); ic_occ_valid(oc, qx, qy, t, v2x, v2y, &a2, &b2);
            float n1a = 0.02f + a1, n1b = 0.02f + b1, n2a = 0.02f + a2, n2b = 0.02f + b2;
            e1 = ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, v1x, v1y, cp, spA, spB, y1, c1, n1a, n1b);
            e2 = ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, v2x, v2y, cp, spA, spB, y2, c2, n2a, n2b);
            float ref = ic_occ_wE(e1 < e2 ? e1 : e2);
            w1 = ic_occ_score(a1, b1, e1, ref, &k1a, &k1b); w2 = ic_occ_score(a2, b2, e2, ref, &k2a, &k2b);
            if (a1 * b1 < IC_OCC_EXT && a2 * b2 < IC_OCC_EXT) {
                float ex[1 + IC_TCAND], ey[1 + IC_TCAND]; int ne = ic_occ_cands(oc, qx, qy, v1x, v1y, v2x, v2y, ex, ey);
                if (ne) {
                    float ty[4], tc[2], ws0 = w1 + w2;
                    for (int i = 0; i < 4; i++) y1[i] = w1 * y1[i] + w2 * y2[i]; for (int c = 0; c < 2; c++) c1[c] = w1 * c1[c] + w2 * c2[c];
                    for (int k = 0; k < ne; k++) {
                        float a, b, ka, kb; ic_occ_valid(oc, qx, qy, t, ex[k], ey[k], &a, &b);
                        float ek = ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, ex[k], ey[k], cp, spA, spB, ty, tc, 0.02f + a, 0.02f + b);
                        float wk = ic_occ_score(a, b, ek, ref, &ka, &kb);
                        for (int i = 0; i < 4; i++) y1[i] += wk * ty[i]; for (int c = 0; c < 2; c++) c1[c] += wk * tc[c]; ws0 += wk;
                    }
                    for (int i = 0; i < 4; i++) y1[i] /= ws0; for (int c = 0; c < 2; c++) c1[c] /= ws0;
                    w1 = 1.f; w2 = 0.f;                            // y1/c1 now hold the whole mix
                }
            }
        } else {
            e1 = ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, v1x, v1y, cp, spA, spB, y1, c1);
            e2 = ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, v2x, v2y, cp, spA, spB, y2, c2);
            w1 = 1.f / (1.f + e1 * e1 * IC_WE); w2 = 1.f / (1.f + e2 * e2 * IC_WE);
        }
        float ws = w1 + w2;
        w1 /= ws; w2 /= ws;
        float ed = e1 < e2 ? e1 : e2;
        // neither motion clearly wins (an edge of something turning or changing shape - a hand, a scope, a weapon swing): the two
        // warps would stand as two sharp copies on top of each other, a ghost outline in the blur. As far as it's undecided, the
        // in-between is instead smeared over every motion between the two - one continuous streak from one copy to the other,
        // the "woosh" a camera's exposure would show, never two layers
        if (IC_WOOSH_AT && w2 > 0.f && dv >= 4.f) {
            const float amb = 4.f * w1 * w2;                            // 1: both equally likely, 0: one clearly wins
            if (amb > 0.05f) {
                const int N = dv >= 24.f ? 6 : (int)(dv * 0.25f);
                float sy2[4] = {0, 0, 0, 0}, sc2[2] = {0, 0}, ty[4], tc[2];
                for (int k = 0; k <= N; k++) {
                    const float u = (float)k / (float)N, vx = v1x + (v2x - v1x) * u, vy = v1y + (v2y - v1y) * u;
                    if (k == 0) { for (int i = 0; i < 4; i++) ty[i] = y1[i]; tc[0] = c1[0]; tc[1] = c1[1]; }
                    else if (k == N) { for (int i = 0; i < 4; i++) ty[i] = y2[i]; tc[0] = c2[0]; tc[1] = c2[1]; }
                    else ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, vx, vy, cp, spA, spB, ty, tc);
                    for (int i = 0; i < 4; i++) sy2[i] += ty[i]; sc2[0] += tc[0]; sc2[1] += tc[1];
                }
                const float in = 1.f / (float)(N + 1), ka = amb > 1.f ? 1.f : amb;
                for (int i = 0; i < 4; i++) { const float m = w1 * y1[i] + w2 * y2[i]; y1[i] = m + ka * (sy2[i] * in - m); y2[i] = y1[i]; }
                for (int c = 0; c < 2; c++) { const float m = w1 * c1[c] + w2 * c2[c]; c1[c] = m + ka * (sc2[c] * in - m); c2[c] = c1[c]; }
            }
        }
        if (f >= 1.f) { for (int i = 0; i < 4; i++) yv[i] = w1 * y1[i] + w2 * y2[i]; for (int c = 0; c < 2; c++) cv[c] = w1 * c1[c] + w2 * c2[c]; e = ed; }
        else {
            for (int i = 0; i < 4; i++) yv[i] += f * (w1 * y1[i] + w2 * y2[i] - yv[i]);
            for (int c = 0; c < 2; c++) cv[c] += f * (w1 * c1[c] + w2 * c2[c] - cv[c]);
            e += f * (ed - e);
        }
    }
    if (IC_CONF_E0 > 0.f) {
        float r = e / IC_CONF_E0, conf = 1.f / (1.f + r * r);
        if (conf < 0.999f) {                                       // cheap skip where the match is good (almost everywhere)
            // nothing matches well here. One motion (most of a fast turn / flick): keep streaking along it - the mean-motion warp,
            // which is what this quad already mostly is - rather than an unmoved mix of the two frames, which next to warped quads
            // showed as sharp-edged squares. Two motions (a real edge): the unmoved mix, as before.
            int cw = w / 2, ch = h / 2; float s = 1.f - t;
            const float m1 = ic_absf(v1x) > ic_absf(v1y) ? ic_absf(v1x) : ic_absf(v1y), m2 = ic_absf(v2x) > ic_absf(v2y) ? ic_absf(v2x) : ic_absf(v2y);
            if (!(haveA && f < 1.f) && oc && (m1 < m2 ? m1 : m2) >= 8.f &&        // both estimates fast (not a still gun / HUD edge)
                ic_tile_speed(oc->fab, oc->bw, oc->bh, 2.f * qx + 0.5f, 2.f * qy + 0.5f) >= 16.f) {   // and fast all around: streak too
                ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, 0.5f * (v1x + v2x), 0.5f * (v1y + v2y), cp, spA, spB, ya, ca); haveA = true; f = 0.f;
            }
            if (haveA && f < 1.f) {
                for (int i = 0; i < 4; i++) yv[i] = conf * yv[i] + (1.f - conf) * ya[i];
                for (int c = 0; c < 2; c++) cv[c] = conf * cv[c] + (1.f - conf) * ca[c];
            } else {
            // nothing explains it (a scope zooming in, an animation, something appearing): the two frames mixed - but smeared along
            // the motion over the whole step between them, so the old and the new picture run into each other as one streak
            // instead of standing as two sharp copies on top of each other (the double scope of a plain cross-fade)
            const float lx = ic_absf(v1x) + ic_absf(v1y) >= ic_absf(v2x) + ic_absf(v2y) ? v1x : v2x, ly = ic_absf(v1x) + ic_absf(v1y) >= ic_absf(v2x) + ic_absf(v2y) ? v1y : v2y;
            const float L = ic_absf(lx) > ic_absf(ly) ? ic_absf(lx) : ic_absf(ly);
            const int N = L < 2.f ? 1 : (L > 36.f ? 12 : (int)(L * (1.f / 3.f)) + 1);
            for (int i = 0; i < 4; i++) {
                const float x = (float)(2 * qx + (i & 1)), y = (float)(2 * qy + (i >> 1));
                float m = 0.f;
                for (int k = 0; k < N; k++) {
                    const float u = N > 1 ? ((float)k + 0.5f) / (float)N - 0.5f : 0.f;
                    m += s * ic_bilin(A, p, w, h, x + u * lx, y + u * ly) + t * ic_bilin(B, p, w, h, x + u * lx, y + u * ly);
                }
                yv[i] = conf * yv[i] + (1.f - conf) * (m / (float)N);
            }
            for (int c = 0; c < 2; c++) {
                float m = 0.f;
                for (int k = 0; k < N; k++) {
                    const float u = N > 1 ? ((float)k + 0.5f) / (float)N - 0.5f : 0.f;
                    const float ux = (float)qx + 0.5f * u * lx, uy = (float)qy + 0.5f * u * ly;
                    m += s * ic_bilinUV(Auv, p, cw, ch, ux, uy, c) + t * ic_bilinUV(Buv, p, cw, ch, ux, uy, c);
                }
                cv[c] = conf * cv[c] + (1.f - conf) * (m / (float)N);
            }
            }
        }
    }
}

IC_HD bool curNearAB(const ic_curpair* cp, float x, float y) {
    for (int k = 0; k < 2; k++) {
        const ic_cursor& c = k ? cp->b : cp->a;
        if (c.vis && x >= c.x - 3.f && x <= c.x + (float)c.sw + 3.f && y >= c.y - 3.f && y <= c.y + (float)c.sh + 3.f) return true;
    }
    return false;
}
// Blend light: video luma is gamma-encoded. Averaging the stored numbers (Blur) darkens every mix of bright and dark:
// bright-on-dark detail dims in fast turns. Averaging true light (a camera) brightens it: a dark object smeared over a
// bright sky turns into a light haze, lighter than the object looks. Stored values are close to how bright things look,
// so averaging them keeps each area's perceived brightness: that's the default (0). Optional: 1 balanced (power 1.5),
// 2 full (power 2, true light).
// Converted before mixing and back at the end; still areas come out bit-identical in every mode.
IC_HD float ic_lin(float y, int m) { float v = (y - 16.f) * (1.f / 219.f); v = v > 0.f ? v : 0.f; return m == 2 ? v * v : v * ic_sqrtf(v); }
IC_HD float ic_unlin(float a, int m) {
    a = a > 0.f ? a : 0.f;
    if (m == 2) return 16.f + 219.f * ic_sqrtf(a);
    float r = ic_sqrtf(a);                                         // a^(2/3) by Newton on r^1.5 = a
    for (int k = 0; k < 4 && r > 1e-6f; k++) { float sr = ic_sqrtf(r); r -= (r * sr - a) / (1.5f * sr); r = r > 0.f ? r : 0.f; }
    return 16.f + 219.f * r;
}
// The cursor over background value bgv, averaged over the part [f0, f1] of entry j's slice. Sub-sampled every 'step' px of
// cursor travel, so a fast cursor leaves a continuous streak instead of separate copies.
IC_HD float ic_cur_seg(float bgv, const ic_sublist* sl, int j, float f0, float f1, float x, float y, int plane) {
    const ic_u8* s0 = (const ic_u8*)sl->s0[j]; const ic_u8* s1 = (const ic_u8*)sl->s1[j];
    ic_cursor a = sl->c0[j], b = sl->c1[j];
    if (!s0) a.vis = 0; if (!s1) b.vis = 0;
    if (!a.vis && !b.vis) return bgv;
    const ic_cursor& p = a.vis ? a : b; const ic_cursor& q = b.vis ? b : a;   // quick reject: outside both ends' boxes + path
    float bx0 = (p.x < q.x ? p.x : q.x) - 1.f, by0 = (p.y < q.y ? p.y : q.y) - 1.f;
    float bx1 = (p.x > q.x ? p.x : q.x) + (float)(p.sw > q.sw ? p.sw : q.sw) + 1.f, by1 = (p.y > q.y ? p.y : q.y) + (float)(p.sh > q.sh ? p.sh : q.sh) + 1.f;
    if (x < bx0 || x > bx1 || y < by0 || y > by1) return bgv;
    // both ends known: a continuous streak along the path - also when the pointer's image changes on the way (arrow -> hand,
    // a software pointer re-read): the image switches halfway, the position never jumps (two separate images left a gap)
    bool line = a.vis && b.vis;
    int nc = 1;
    if (line) {                                                    // the cursor's path is known exactly: always a continuous streak,
        const float st = sl->step > 0.f && sl->step < 1.f ? sl->step : 1.f;   // samples <= 1 px apart (also with interpolation off)
        float dx = ic_absf(b.x - a.x) * (f1 - f0), dy = ic_absf(b.y - a.y) * (f1 - f0), d = dx > dy ? dx : dy;
        nc = (int)ic_floorf(d / st) + 1; if (nc > 96) nc = 96;
    }
    float acc = 0;
    for (int k = 0; k < nc; k++) {
        float f = f0 + (f1 - f0) * ((float)k + 0.5f) / (float)nc;
        ic_cursor c; const ic_u8* sp;
        if (line) { c = f < 0.5f || s0 == s1 ? a : b; c.x = a.x + (b.x - a.x) * f; c.y = a.y + (b.y - a.y) * f; sp = f < 0.5f || s0 == s1 ? s0 : s1; }
        else if (f < 0.5f) { c = a; sp = s0; } else { c = b; sp = s1; }
        acc += c.vis ? ic_cur_over(bgv, c, sp, x, y, plane) : bgv;
    }
    return acc / (float)nc;
}

// Blend all entries of one A->B pair into the accumulators, for one 2x2 quad.
// Sampling follows on-screen motion, not a fixed frame rate: consecutive samples are at most 'step' pixels apart along this
// quad's motion. Slow/still content merges neighbouring entries into one sample (weighted mean time, summed weight); fast
// content splits an entry's slice into up to 16 samples, so moving edges form a continuous smear with no gaps between copies.
// Weights always add up to exactly Blur's weights.
#ifndef IC_NCAP
#define IC_NCAP 48
#endif
// ---- dragged objects. Something dragged with the mouse (a window, an icon, a slider, an inventory item) moves exactly by the
// mouse's movement, in whole pixels, as one rigid piece. With the object's pixel mask (A's grid) and that shift the in-between
// frame is exact: the object moved by t * d over the background, the background taken from whichever frame shows it.
IC_HD float ic_dm(const ic_u8* M, int w, int h, int x, int y) { return (x < 0 || y < 0 || x >= w || y >= h) ? 0.f : (float)M[(long long)y * w + x] * (1.f / 255.f); }
IC_HD float ic_dm_bil(const ic_u8* M, int w, int h, float x, float y) {
    int x0 = (int)ic_floorf(x), y0 = (int)ic_floorf(y); float fx = x - x0, fy = y - y0;
    return (1.f - fy) * ((1.f - fx) * ic_dm(M, w, h, x0, y0) + fx * ic_dm(M, w, h, x0 + 1, y0)) + fy * ((1.f - fx) * ic_dm(M, w, h, x0, y0 + 1) + fx * ic_dm(M, w, h, x0 + 1, y0 + 1));
}
// F bilinear at (x, y) using only object pixels (mask read at (x - mox, y - moy)); *ws = their weight (0: no object pixel here)
IC_HD float ic_obj_bil(const ic_u8* F, int p, int w, int h, float x, float y, const ic_u8* M, int mox, int moy, float* ws) {
    int x0 = (int)ic_floorf(x), y0 = (int)ic_floorf(y); float fx = x - x0, fy = y - y0, a = 0, wsum = 0;
    for (int k = 0; k < 4; k++) {
        int xx = x0 + (k & 1), yy = y0 + (k >> 1); float wk = ((k & 1) ? fx : 1.f - fx) * ((k >> 1) ? fy : 1.f - fy);
        wk *= ic_dm(M, w, h, xx - mox, yy - moy); if (wk <= 0.f) continue;
        a += wk * (float)F[(long long)ic_clampi(yy, 0, h - 1) * p + ic_clampi(xx, 0, w - 1)]; wsum += wk;
    }
    *ws = wsum; return wsum > 0.f ? a / wsum : 0.f;
}
IC_HD float ic_obj_bil_uv(const ic_u8* Fuv, int p, int w, int h, float u, float v, int c, const ic_u8* M, int mox, int moy, float* ws) {
    int cw = w / 2, ch = h / 2, u0 = (int)ic_floorf(u), v0 = (int)ic_floorf(v); float fu = u - u0, fv = v - v0, a = 0, wsum = 0;
    for (int k = 0; k < 4; k++) {
        int uu = u0 + (k & 1), vv = v0 + (k >> 1); float wk = ((k & 1) ? fu : 1.f - fu) * ((k >> 1) ? fv : 1.f - fv);
        wk *= ic_dm_bil(M, w, h, 2.f * uu + 0.5f - (float)mox, 2.f * vv + 0.5f - (float)moy); if (wk <= 0.f) continue;
        a += wk * (float)Fuv[(long long)ic_clampi(vv, 0, ch - 1) * p + 2 * ic_clampi(uu, 0, cw - 1) + c]; wsum += wk;
    }
    *ws = wsum; return wsum > 0.f ? a / wsum : 0.f;
}
IC_HD void ic_warp_drag(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, const ic_u8* bg, const ic_u8* BGuv,
                        int p, int w, int h, int qx, int qy, float t, float dxf, float dyf, const ic_u8* M,
                        const ic_curpair* cp, const ic_u8* spA, const ic_u8* spB, float* yv, float* cv) {
    float s = 1.f - t; int dx = (int)ic_floorf(dxf + 0.5f), dy = (int)ic_floorf(dyf + 0.5f);
#ifdef IC_DRAG_WHOLEPX
    // the object sits at whole pixels at every instant, as on the real screen (Windows moves windows by whole pixels): no
    // sub-pixel softening across the motion; the blur along it comes from the many instants
    float ox = ic_floorf(t * dxf + 0.5f), oy = ic_floorf(t * dyf + 0.5f);
#else
    float ox = t * dxf, oy = t * dyf;
#endif
    for (int i = 0; i < 4; i++) {
        int x = ic_clampi(2 * qx + (i & 1), 0, w - 1), y = ic_clampi(2 * qy + (i >> 1), 0, h - 1);
        float ax = x - ox, ay = y - oy, bx = x + (float)dx - ox, by = y + (float)dy - oy;
        float cov = ic_dm_bil(M, w, h, ax, ay), val;
        float bA = (float)A[(long long)y * p + x], bB = (float)B[(long long)y * p + x];
        float wa = s * (1.f - ic_dm(M, w, h, x, y)), wb = t * (1.f - ic_dm(M, w, h, x - dx, y - dy));
        if (cp) { if (ic_curA8(spA, cp->a, (float)x, (float)y) > 0) wa = 0.f; if (ic_curA8(spB, cp->b, (float)x, (float)y) > 0) wb = 0.f; }
        float bgv = wa + wb > 1e-3f ? (wa * bA + wb * bB) / (wa + wb) : (cp ? s * ic_cur_fill(A, p, w, h, spA, cp->a, (float)x, (float)y) + t * ic_cur_fill(B, p, w, h, spB, cp->b, (float)x, (float)y)
                                                                         : bg ? (float)bg[(long long)y * p + x] : s * bA + t * bB);
        if (cov > 0.f) {
            float ws1, ws2, oA = ic_obj_bil(A, p, w, h, ax, ay, M, 0, 0, &ws1), oB = ic_obj_bil(B, p, w, h, bx, by, M, dx, dy, &ws2);
            float ka = s * (ws1 > 0.f ? 1.f : 0.f), kb = t * (ws2 > 0.f ? 1.f : 0.f);
            if (cp) {                                              // the painted cursor is not part of the object: off, or filled in
                const bool hA = ic_curA8(spA, cp->a, ax, ay) > 0, hB = ic_curA8(spB, cp->b, bx, by) > 0;
                if (hA && !hB && kb > 0.f) ka = 0.f; else if (hB && !hA && ka > 0.f) kb = 0.f;
                else if (hA && hB) {                               // hidden in both (it moves with the object): what's around it
                    float va = oA, vb = oB;
                    oA = ic_unpaintY(spA, cp->a, ax, ay, &va) ? va : ic_cur_fill(A, p, w, h, spA, cp->a, ax, ay);
                    oB = ic_unpaintY(spB, cp->b, bx, by, &vb) ? vb : ic_cur_fill(B, p, w, h, spB, cp->b, bx, by);
                }
            }
            if (ka + kb <= 0.f) { ka = ws1 > 0.f ? 1.f : 0.f; kb = ws2 > 0.f ? 1.f : 0.f; }
            float ob = ka + kb > 0.f ? (ka * oA + kb * oB) / (ka + kb) : bgv;
            val = cov * ob + (1.f - cov) * bgv;
        } else val = bgv;
        yv[i] = val;
    }
    int cw = w / 2, ch = h / 2, u = ic_clampi(qx, 0, cw - 1), v = ic_clampi(qy, 0, ch - 1);
    float lx = 2.f * qx + 0.5f, ly = 2.f * qy + 0.5f;
    float cov = ic_dm_bil(M, w, h, lx - ox, ly - oy);
    float wa = s * (1.f - ic_dm_bil(M, w, h, lx, ly)), wb = t * (1.f - ic_dm_bil(M, w, h, lx - dx, ly - dy));
    if (cp) { if (ic_curA8uv(spA, cp->a, lx, ly) > 0) wa = 0.f; if (ic_curA8uv(spB, cp->b, lx, ly) > 0) wb = 0.f; }
    for (int c = 0; c < 2; c++) {
        float bA = (float)Auv[(long long)v * p + 2 * u + c], bB = (float)Buv[(long long)v * p + 2 * u + c];
        float bgv = wa + wb > 1e-3f ? (wa * bA + wb * bB) / (wa + wb) : (BGuv ? (float)BGuv[(long long)v * p + 2 * u + c] : s * bA + t * bB);
        if (cov > 0.f) {
            float ws1, ws2;
            float oA = ic_obj_bil_uv(Auv, p, w, h, (float)qx - ox * 0.5f, (float)qy - oy * 0.5f, c, M, 0, 0, &ws1);
            float oB = ic_obj_bil_uv(Buv, p, w, h, (float)qx + ((float)dx - ox) * 0.5f, (float)qy + ((float)dy - oy) * 0.5f, c, M, dx, dy, &ws2);
            float ka = s * (ws1 > 0.f ? 1.f : 0.f), kb = t * (ws2 > 0.f ? 1.f : 0.f);
            if (ka + kb <= 0.f) { ka = ws1 > 0.f ? 1.f : 0.f; kb = ws2 > 0.f ? 1.f : 0.f; }
            float ob = ka + kb > 0.f ? (ka * oA + kb * oB) / (ka + kb) : bgv;
            cv[c] = cov * ob + (1.f - cov) * bgv;
        } else cv[c] = bgv;
    }
}

IC_HD float ic_warp_lean_e(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, int p, int w, int h, int qx, int qy,
                           float t, float vx, float vy, float* yv, float* cv, float kA = 1.f, float kB = 1.f, bool doC = true, int ax = -1) {
    float s = 1.f - t, A4[4], B4[4], e = 0; int cw = w / 2, ch = h / 2;
    ic_edge_k(w, h, qx, qy, t, vx, vy, &kA, &kB);
    float bs = s * kA, bt = t * kB, bn = bs + bt; bs /= bn; bt /= bn;
    ic_bilin4(A, p, w, h, 2.f * qx - t * vx, 2.f * qy - t * vy, A4, ax); ic_bilin4(B, p, w, h, 2.f * qx + s * vx, 2.f * qy + s * vy, B4, ax);
    for (int i = 0; i < 4; i++) { yv[i] = bs * A4[i] + bt * B4[i]; e += ic_absf(A4[i] - B4[i]); }
    if (doC) { float a2[2], b2[2]; ic_bilinUV2(Auv, p, cw, ch, (float)qx - t * vx * 0.5f, (float)qy - t * vy * 0.5f, a2); ic_bilinUV2(Buv, p, cw, ch, (float)qx + s * vx * 0.5f, (float)qy + s * vy * 0.5f, b2);
               for (int c = 0; c < 2; c++) cv[c] = bs * a2[c] + bt * b2[c]; }
    return e;
}
// how well a motion matches around a quad: the 4-px miss (ic_warp_lean_e, middle of the pair) of it and its 8 neighbour quads,
// averaged (6x6 px). The 4-px miss alone is noisy: decisions on it made neighbouring quads disagree - in squares along the
// 8x8 block grid of the fields
#ifndef IC_AREA6
#define IC_AREA6 1
#endif
IC_HD float ic_area_err(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, int p, int w, int h, int qx, int qy, float vx, float vy) {
    float yv[4], cv[2], e = 0.f;
    if (ic_g_sharp && IC_AREA6) {                                       // (Smart Blur: the 6x6 px in one go, plain bilinear - to compare, not to draw)
        const float x0 = (float)(2 * qx - 2), y0 = (float)(2 * qy - 2), ax = x0 - 0.5f * vx, ay = y0 - 0.5f * vy, bx = x0 + 0.5f * vx, by = y0 + 0.5f * vy, mx = (float)(w - 12), my = (float)(h - 8);
        if (qx > 0 && qy > 0 && ax >= 0.f && ay >= 0.f && bx >= 0.f && by >= 0.f && ax < mx && bx < mx && ay < my && by < my && qx < w / 2 - 1 && qy < h / 2 - 1) {
            const int iax = (int)ax, iay = (int)ay, ibx = (int)bx, iby = (int)by; const float fax = ax - iax, fay = ay - iay, fbx = bx - ibx, fby = by - iby;
            float pa[6], pb[6]; for (int k = 0; k < 6; k++) pa[k] = pb[k] = 0.f;
            for (int r = 0; r < 7; r++) {
                unsigned long long a = ic_px8(A + (long long)(iay + r) * p + iax), b = ic_px8(B + (long long)(iby + r) * p + ibx);
                float a0 = (float)((unsigned)a & 255u), b0 = (float)((unsigned)b & 255u);
                for (int k = 0; k < 6; k++) {
                    a >>= 8; b >>= 8; const float a1 = (float)((unsigned)a & 255u), b1 = (float)((unsigned)b & 255u), ha = a0 + (a1 - a0) * fax, hb = b0 + (b1 - b0) * fbx; a0 = a1; b0 = b1;
                    if (r) e += ic_absf(pa[k] + (ha - pa[k]) * fay - pb[k] - (hb - pb[k]) * fby);
                    pa[k] = ha; pb[k] = hb;
                }
            }
            return e * (1.f / 9.f);
        }
    }
    for (int oy = -1; oy <= 1; oy++) for (int ox = -1; ox <= 1; ox++)
        e += ic_warp_lean_e(A, B, Auv, Buv, p, w, h, ic_clampi(qx + ox, 0, w / 2 - 1), ic_clampi(qy + oy, 0, h / 2 - 1), 0.5f, vx, vy, yv, cv, 1.f, 1.f, false);
    return e * (1.f / 9.f);
}
IC_HD bool ic_in_drag(const ic_sublist* sl, int qx, int qy) {
    return sl->drag && 2 * qx + 1 >= sl->dbx0 && 2 * qx < sl->dbx1 && 2 * qy + 1 >= sl->dby0 && 2 * qy < sl->dby1;
}
// detection: per 8x8 block, SAD of A against B shifted by each candidate (the mouse's movement now and a frame or two earlier:
// a dragged window can lag the pointer) and unshifted (last value)
IC_HD void ic_drag_sad_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, int bw, int bx, int by, const int* c, int n, unsigned short* out) {
    int x0 = bx * 8, y0 = by * 8;
    for (int k = 0; k <= n; k++) {
        int dx = k < n ? c[2 * k] : 0, dy = k < n ? c[2 * k + 1] : 0, sum = 0;
        for (int yy = 0; yy < 8; yy++) for (int xx = 0; xx < 8; xx++) {
            int x = ic_clampi(x0 + xx, 0, w - 1), y = ic_clampi(y0 + yy, 0, h - 1), X = x + dx, Y = y + dy;
            int b = (X < 0 || Y < 0 || X >= w || Y >= h) ? 0 : (int)B[(long long)Y * p + X];
            if (X < 0 || Y < 0 || X >= w || Y >= h) { sum += 255; continue; }
            sum += ic_absi((int)A[(long long)y * p + x] - b);
        }
        out[(by * bw + bx) * (n + 1) + k] = (unsigned short)(sum > 65535 ? 65535 : sum);
    }
}
// pixel mask. A textured pixel decides itself: it moves with d (and doesn't stay put). A smooth or flat one can't (a smooth
// background matches itself shifted, so the strip the object is about to cover would join it): it belongs to the object only if
// it lies between textured pixels that move with d along the motion's main axis (its row for sideways moves, its column for
// up/down: a window's empty body lies between its leading and trailing edges; the background just ahead of it doesn't). ext: per row first/last such pixel (2 x h ints), then per column (2 x w).
IC_HD bool ic_drag_tm(const ic_u8* A, const ic_u8* B, int p, int w, int h, int dx, int dy, int x, int y, int* sdo, int* s0o, int* texo) {
    int sd = 0, s0 = 0, mn = 255, mx = 0;
    for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) {
        int xx = ic_clampi(x + i, 0, w - 1), yy = ic_clampi(y + j, 0, h - 1), X = ic_clampi(xx + dx, 0, w - 1), Y = ic_clampi(yy + dy, 0, h - 1);
        int a = A[(long long)yy * p + xx]; sd += ic_absi(a - (int)B[(long long)Y * p + X]); s0 += ic_absi(a - (int)B[(long long)yy * p + xx]);
        mn = a < mn ? a : mn; mx = a > mx ? a : mx;
    }
    *sdo = sd; *s0o = s0; *texo = mx - mn;
    return mx - mn >= 16 && sd <= 9 * 8 && sd <= s0 + 9;           // textured and explained by d
}
IC_HD void ic_drag_ext_line(const ic_u8* A, const ic_u8* B, int p, int w, int h, int dx, int dy, int i, int col, int bx0, int by0, int bx1, int by1, int* ext) {
    int f = 1 << 30, l = -1, n = col ? by1 - by0 : bx1 - bx0, sd, s0, tx;
    if ((col && (i < bx0 || i >= bx1)) || (!col && (i < by0 || i >= by1))) n = 0;
    for (int k = 0; k < n; k++) {
        int x = col ? i : bx0 + k, y = col ? by0 + k : i;
        if (ic_drag_tm(A, B, p, w, h, dx, dy, x, y, &sd, &s0, &tx)) { int v = col ? y : x; f = v < f ? v : f; l = v > l ? v : l; }
    }
    int* o = ext + (col ? 2 * h + 2 * i : 2 * i); o[0] = f; o[1] = l;
}
IC_HD void ic_drag_mask_px(const ic_u8* A, const ic_u8* B, int p, int w, int h, const ic_u8* R, int bw, int dx, int dy, ic_u8* M, int x, int y,
                           int bx0, int by0, int bx1, int by1, const int* ext) {
    int r = R[(y >> 3) * bw + (x >> 3)], v = 0;
    if (r == 3) v = 255;                                           // inside the dragged thing (all 8 neighbours its own): all of it moves with it, glass too
    else if (r) {
        int sd, s0, tex; bool tm = ic_drag_tm(A, B, p, w, h, dx, dy, x, y, &sd, &s0, &tex);
        bool inBox = x >= bx0 && x < bx1 && y >= by0 && y < by1;
        if (tex >= 16) v = (tm && (2 * sd + 18 < s0 || inBox)) ? 255 : 0;
        else {
            const int* er = ext + 2 * y; const int* ec = ext + 2 * h + 2 * x;
bool rowIn = x >= er[0] && x <= er[1], colIn = y >= ec[0] && y <= ec[1];
            v = (inBox && sd <= 9 * 8 && (ic_absi(dx) >= ic_absi(dy) ? rowIn : colIn)) ? 255 : 0;
        }
    }
    M[(long long)y * w + x] = (ic_u8)v;
}

#ifndef IC_CAM_MATCH
#define IC_CAM_MATCH 6.f                                    // mean abs luma difference two spots may have and still be one thing (+8% of detail)
#endif
// ---- a camera turn, drawn exactly. A turn moves the picture along curves, at a speed that changes along the way (perspective:
// at 20 degrees a frame - a 60 fps flick - the edges move 2.4x faster than the middle and a point's speed changes by half
// within the frame). Any straight-line motion vector misplaces the in-between moments by pixels; the vectors' block grid then
// shows as squares and doubled lines. With the turn known (the camera model), the pixel x at moment t shows the ray K R(t) K^-1:
// it came from A at K R(-t) K^-1 x and goes to B at K R(1-t) K^-1 x, R(a) = exp(a [w]x) - no vectors, no grid, exact.
IC_HD bool ic_cam_pt(const ic_sublist* sl, float x, float y, float a, float* ox, float* oy) {
    float wx = sl->cw[0] * a, wy = sl->cw[1] * a, wz = sl->cw[2] * a, th = ic_sqrtf(wx * wx + wy * wy + wz * wz);
    float dx = x - sl->ccx, dy = y - sl->ccy, dz = sl->cf;
    if (th > 1e-7f) {
        float kx = wx / th, ky = wy / th, kz = wz / th, c, s; ic_sincos_small(th, &s, &c); float kd = (kx * dx + ky * dy + kz * dz) * (1.f - c);
        float rx = dx * c + (ky * dz - kz * dy) * s + kx * kd, ry = dy * c + (kz * dx - kx * dz) * s + ky * kd, rz = dz * c + (kx * dy - ky * dx) * s + kz * kd;
        if (rz < 1e-3f * sl->cf) return false;
        dx = rx * sl->cf / rz; dy = ry * sl->cf / rz;
    }
    *ox = sl->ccx + dx; *oy = sl->ccy + dy; return true;
}
// ... for a third of the way, two thirds and all of it (i 0..2; 3..5 backwards): one matrix, worked out once for the pair
IC_HD bool ic_cam_at(const ic_sublist* sl, int i, float x, float y, float* ox, float* oy) {
    const float* m = sl->ch[i]; const float z = m[6] * x + m[7] * y + m[8]; if (z < 1e-3f) return false; const float r = 1.f / z; *ox = (m[0] * x + m[1] * y + m[2]) * r; *oy = (m[3] * x + m[4] * y + m[5]) * r; return true;
}
// does the picture here follow the turn? The field's motion (A's grid forward, B's grid backward) against the turn's - or, where
// the search got it wrong (strong perspective at the edges: things grow 20% between frames, the 8x8 search drifts), the picture
// itself: the 4x4 around the spot in one frame against the turn's spot in the other
IC_HD bool ic_cam_agree(float fx, float fy, float hx, float hy) {
    float l = ic_absf(hx) > ic_absf(hy) ? ic_absf(hx) : ic_absf(hy), tl = 2.f + 0.06f * l;
    return ic_absf(fx - hx) <= tl && ic_absf(fy - hy) <= tl;
}
IC_HD float ic_cam_agree_s(float fx, float fy, float hx, float hy) {   // the same, gradual: 1 within the tolerance, 0 at twice it
    float l = ic_absf(hx) > ic_absf(hy) ? ic_absf(hx) : ic_absf(hy), tl = 2.f + 0.06f * l;
    float d = ic_absf(fx - hx) > ic_absf(fy - hy) ? ic_absf(fx - hx) : ic_absf(fy - hy);
    return ic_clampf(2.f - d / tl, 0.f, 1.f);
}
#ifndef IC_CMPAX
#define IC_CMPAX 2
#endif
IC_HD float ic_cam_err(const ic_u8* X, const ic_u8* Y, int p, int w, int h, float xx, float xy, float yx, float yy, float* rng) {   // 4x4 mean abs difference
    float a4[4], b4[4], e = 0.f, lo = 255.f, hi = 0.f;
    for (int k = 0; k < 4; k++) {
        float ox = (float)((k & 1) * 2 - 1), oy = (float)((k >> 1) * 2 - 1);
        ic_bilin4(X, p, w, h, xx - 0.5f + ox, xy - 0.5f + oy, a4, IC_CMPAX); ic_bilin4(Y, p, w, h, yx - 0.5f + ox, yy - 0.5f + oy, b4, IC_CMPAX);
        for (int i = 0; i < 4; i++) { e += ic_absf(a4[i] - b4[i]); lo = a4[i] < lo ? a4[i] : lo; hi = a4[i] > hi ? a4[i] : hi; }
    }
    *rng = hi - lo; return e * (1.f / 16.f);
}
// the field's motion f here vs the turn's h: the turn wins where the picture matches along it at least as well as along the field
// (clearly better if they're far apart: a still HUD panel, the gun match perfectly along their own motion - they stay theirs; a
// plain pan the turn only approximates stays with the field)
IC_HD bool ic_cam_side(const ic_u8* X, const ic_u8* Y, int p, int w, int h, float cx, float cy, float fx, float fy, float hx, float hy) {
    if (ic_absf(fx - hx) <= 1.f && ic_absf(fy - hy) <= 1.f) return true;   // the same motion (within the field's rounding)
    float r, rf, ec = ic_cam_err(X, Y, p, w, h, cx, cy, cx + hx, cy + hy, &r), ef = ic_cam_err(X, Y, p, w, h, cx, cy, cx + fx, cy + fy, &rf);
#ifndef IC_X_SIDE
#define IC_X_SIDE 0
#endif
    if (ec > IC_CAM_MATCH + 0.08f * r && (!IC_X_SIDE || ef <= ec || (ic_absf(fx) <= 2.f && ic_absf(fy) <= 2.f))) return false;   // (never over something the field holds still: gun, HUD)      // the turn doesn't fit here (and the field does no worse). Where the
                                                                      // field fits worse still (peak turn speed: its vectors are lost), the turn
    if (ic_cam_agree(fx, fy, hx, hy)) return ec <= ef + 0.75f;         // near: at least as good
    if (ef > ec + 1.5f) return true;                                  // far: clearly better,
    return ef >= ec - 0.5f && (ic_absf(fx) > 2.f || ic_absf(fy) > 2.f);   // or a tie (flat: any motion fits) - unless the field says still
}
// yes: the turn's motion here replaces the field's (v1: A's grid forward, v2: B's grid, as A -> B) - sample counts and streak
// boxes then fit the real travel (the field can be far off at the edges, which leaves gaps between samples)
// how far this spot counts as smoothed: the pair's, but not where something moves on its own (fades over a block)
#ifndef IC_X_OWNHARD
#define IC_X_OWNHARD 0
#endif
#ifndef IC_X_OWNMIX
#define IC_X_OWNMIX 0
#endif
IC_HD float ic_smk_at(const ic_sublist* sl, int bw, int bh, float cx, float cy) {
    if (!IC_X_OWNHARD || sl->smk <= 0.f || !sl->own) return sl->smk;
    const float k = sl->smk * (1.f - ic_conf_at((const ic_u8*)sl->own, bw, bh, cx, cy)); return k < 0.02f ? 0.f : k;
}
#ifndef IC_SUREV
#define IC_SUREV 4
#endif
#define IC_CAM_ALLV(sl) ((sl)->camB != 0)
// one spot's own check, forward (2) and backward (4); 1: there is one. Found once for every four quads (k_cam_vote): the ones round it ask for the same
IC_HD int ic_cam_vote(const ic_sublist* sl, const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, float px, float py, bool fwd = true, bool back = true) {
    float bx, by, ax, ay, fx, fy; int v = 1;
    if (!ic_cam_at(sl, 2, px, py, &bx, &by) || !ic_cam_at(sl, 5, px, py, &ax, &ay)) return 0;
    if (fwd) { ic_vec(fab, bw, bh, px, py, &fx, &fy); if (ic_cam_side(A, B, p, w, h, px, py, fx, fy, bx - px, by - py)) v |= 2; else if (back && !IC_CAM_ALLV(sl)) return v; }
    if (back) { ic_vec(fba, bw, bh, px, py, &fx, &fy); if (ic_cam_side(B, A, p, w, h, px, py, fx, fy, ax - px, ay - py)) v |= 4; }
    return v;
}
IC_HD bool ic_cam_quad(const ic_sublist* sl, const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, float cx, float cy,
                       float* v1x, float* v1y, float* v2x, float* v2y) {
    if (!sl->cam) return false;
    float bx, by, ax, ay;
    if (!ic_cam_at(sl, 2, cx, cy, &bx, &by) || !ic_cam_at(sl, 5, cx, cy, &ax, &ay)) return false;
    bool inB = bx >= 1.f && by >= 1.f && bx <= w - 2.f && by <= h - 2.f, inA = ax >= 1.f && ay >= 1.f && ax <= w - 2.f && ay <= h - 2.f;
    if (!inA && !inB) return false;
    // follows the turn: this spot's own check, and - so single spots don't break out of a turning area as specks of wrong motion
    // (where the search's vectors are lost) - the majority of it and its 4 neighbours 4 px away. Never where the field holds the
    // spot still (the gun, a HUD piece: they keep their own motion)
    { float gx, gy; ic_vec(fab, bw, bh, cx, cy, &gx, &gy); if (ic_absf(gx) <= 2.f && ic_absf(gy) <= 2.f) {
          float g2x, g2y; ic_vec(fba, bw, bh, cx, cy, &g2x, &g2y);
          if (ic_absf(g2x) <= 2.f && ic_absf(g2y) <= 2.f && !(ic_absf(bx - cx) <= 2.f && ic_absf(by - cy) <= 2.f)) return false; } }
    int votes = 0;
    for (int k = 0; k < 5; k++) {
        const float ox = k == 1 ? -4.f : k == 2 ? 4.f : 0.f, oy = k == 3 ? -4.f : k == 4 ? 4.f : 0.f, px = cx + ox, py = cy + oy;
        const int nx = ((int)cx >> 1) + (k == 1 ? -2 : k == 2 ? 2 : 0), ny = ((int)cy >> 1) + (k == 3 ? -2 : k == 4 ? 2 : 0);
        const int v = sl->camB && nx >= 0 && ny >= 0 && nx < w / 2 && ny < h / 2 ? ((const ic_u8*)sl->camB)[(ny & ~1) * (w / 2) + (nx & ~1)] : ic_cam_vote(sl, A, B, p, w, h, fab, fba, bw, bh, px, py, inB, inA);
        if ((v & 1) && (!inB || (v & 2)) && (!inA || (v & 4))) votes += k == 0 ? 2 : 1;   // own check counts double
    }
    // graded, not on / off: every spot round agreeing (6 votes) draws the turn exactly (ic_warp_cam); fewer pull the spot's
    // motion part of the way onto the turn (3 votes a third ... 5 all of it) and the normal warps draw it. Switching the
    // turn on and off quad by quad left seams round each patch that followed it; now it fades in and out.
    // (a fast moment - "Never show blocks" smoothing: no exact-turn quads either. Drawn by a different warp than the quads beside
    //  them - the spikes of an effect, a glow - they stood out as blocks in a flick; pulled fully onto the turn instead, every quad
    //  is drawn the same way and the turn still sets the motion)
    //  - but not where the frames bear the turn out (cam 2): then it is where every such spot goes, along its true curve)
    if (sl->cam > 1 ? votes >= IC_SUREV : votes >= 6 && ic_smk_at(sl, bw, bh, cx, cy) < 0.5f) { *v1x = bx - cx; *v1y = by - cy; *v2x = cx - ax; *v2y = cy - ay; return true; }
    if (votes >= 6) { *v1x = bx - cx; *v1y = by - cy; *v2x = cx - ax; *v2y = cy - ay; return false; }
    const float c = votes <= 2 ? 0.f : (float)(votes - 2) * (1.f / 3.f);
    if (c > 0.f) {
        const float k = c > 1.f ? 1.f : c;
        *v1x += k * ((bx - cx) - *v1x); *v1y += k * ((by - cy) - *v1y); *v2x += k * ((cx - ax) - *v2x); *v2y += k * ((cy - ay) - *v2y);
    }
    return false;
}
// one moment of a quad that follows the turn. Both source spots alike: the plain mix. Else one of them is something else (the
// gun, a HUD piece, a moving object covering it): the side whose field follows the turn there draws alone. Off the picture on
// one side (entering / leaving at the edges): the other side alone. false: neither (the normal warps take over). Dn: overlay
// reach mask (0: none) - a side whose spot is near an overlay doesn't count.
#ifdef IC_CAMDBG
#define IC_CAMDBG_PAINT(yv) do { if (sl->cam) for (int i_ = 0; i_ < 4; i_++) (yv)[i_] = 255.f; } while (0)
#else
#define IC_CAMDBG_PAINT(yv) do {} while (0)
#endif
#ifndef IC_SPX
#define IC_SPX 6.f
#endif
// where a spot is t of the way back to A / on to B: a cubic through four exact places (off by a tenth of a pixel in the middle of a 20 degree
// turn at most), for the samples of a streak - each place is a rotation and a projection
struct ic_campath { int ok; float a[6], b[6]; };                        // a x + b x^2 + c x^3, x and y
#ifndef IC_CAM_BEND
#define IC_CAM_BEND .5f
#endif
IC_HD void ic_cam_path(const ic_sublist* sl, float cx, float cy, ic_campath* q, bool straight = false) {   // (straight: a short way, whose bend is nothing)
    q->ok = 0; if (sl->cw[0] * sl->cw[0] + sl->cw[1] * sl->cw[1] + sl->cw[2] * sl->cw[2] > IC_CAM_BEND) return;
    if (straight) { for (int s = 0; s < 2; s++) { float* o = s ? q->b : q->a; float x, y; if (!ic_cam_at(sl, s ? 2 : 5, cx, cy, &x, &y)) return; o[0] = x - cx; o[3] = y - cy; o[1] = o[2] = o[4] = o[5] = 0.f; } q->ok = 1; return; }
    for (int s = 0; s < 2; s++) { float* o = s ? q->b : q->a; float x[3], y[3];
        for (int k = 0; k < 3; k++) { if (!ic_cam_at(sl, s ? k : 3 + k, cx, cy, &x[k], &y[k])) return; x[k] -= cx; y[k] -= cy; }
        for (int c = 0; c < 2; c++) { const float* v = c ? y : x; float* e = o + 3 * c; e[0] = 9.f * v[0] - 4.5f * v[1] + v[2]; e[1] = -22.5f * v[0] + 18.f * v[1] - 4.5f * v[2]; e[2] = 13.5f * v[0] - 13.5f * v[1] + 4.5f * v[2]; } }
    q->ok = 1;
}
// 2: both spots there and alike
IC_HD int ic_warp_cam(const ic_sublist* sl, const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, const short* fab, const short* fba,
                       int bw, int bh, int p, int w, int h, int qx, int qy, float t, float* yv, float* cv, bool doC, int ax = -1, const ic_campath* cq = 0) {
    float cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f, pax, pay, pbx, pby, fx, fy; int all = 1;
    if (cq && cq->ok) { const float u = 1.f - t; const float* a = cq->a; const float* b = cq->b;
        pax = cx + t * (a[0] + t * (a[1] + t * a[2])); pay = cy + t * (a[3] + t * (a[4] + t * a[5])); pbx = cx + u * (b[0] + u * (b[1] + u * b[2])); pby = cy + u * (b[3] + u * (b[4] + u * b[5])); }
    else if (!ic_cam_pt(sl, cx, cy, -t, &pax, &pay) || !ic_cam_pt(sl, cx, cy, 1.f - t, &pbx, &pby)) return 0;
    float ex = pbx - pax, ey = pby - pay, dax = pax - cx, day = pay - cy, dbx = pbx - cx, dby = pby - cy;
    bool okA = pax >= -0.5f && pay >= -0.5f && pax <= w - 0.5f && pay <= h - 0.5f, okB = pbx >= -0.5f && pby >= -0.5f && pbx <= w - 0.5f && pby <= h - 0.5f;
    float A4[4] = {0, 0, 0, 0}, B4[4] = {0, 0, 0, 0}, kA = 1.f, kB = 1.f;
    if (okA) ic_bilin4(A, p, w, h, 2.f * qx + dax, 2.f * qy + day, A4, ax);
    if (okB) ic_bilin4(B, p, w, h, 2.f * qx + dbx, 2.f * qy + dby, B4, ax);
    if (okA && okB) {
        float e = 0.f, lo = 255.f, hi = 0.f;
        for (int i = 0; i < 4; i++) { e += ic_absf(A4[i] - B4[i]); lo = A4[i] < lo ? A4[i] : lo; hi = A4[i] > hi ? A4[i] : hi; }
        if (e * 0.25f <= IC_SPX + 0.08f * (hi - lo)) all = 2;
        if (e * 0.25f > IC_CAM_MATCH + 0.08f * (hi - lo) + 4.f) {   // the two spots differ: which one follows the turn?
            ic_vec(fab, bw, bh, pax, pay, &fx, &fy); bool fa = ic_cam_agree(fx, fy, ex, ey); const float sA = ic_cam_agree_s(fx, fy, ex, ey);
            ic_vec(fba, bw, bh, pbx, pby, &fx, &fy); bool fb = ic_cam_agree(fx, fy, -ex, -ey); const float sB = ic_cam_agree_s(fx, fy, -ex, -ey);
            if (fa && fb) { kA = sA; kB = sB; }                       // both follow it: the mix, each side by how closely (gradual)
            else if (fa || fb) { kA = fa ? 1.f : sA; kB = fb ? 1.f : sB; }   // one side: the other fades out with its agreement, not off at once
            if (!fa && !fb) {
                // neither field follows the turn here. Something holding still covers one side (the gun, a HUD piece: its field ~0):
                // the normal warps. Otherwise the fields are just lost (peak turn speed) and the turn is still the best guess -
                // keep it (falling back made specks of wrong motion all through the streaks)
                float gx, gy, hx2, hy2; ic_vec(fab, bw, bh, pax, pay, &gx, &gy); ic_vec(fba, bw, bh, pbx, pby, &hx2, &hy2);
                const bool stillA = ic_absf(gx) <= 2.f && ic_absf(gy) <= 2.f, stillB = ic_absf(hx2) <= 2.f && ic_absf(hy2) <= 2.f;
#ifndef IC_X_LOST
#define IC_X_LOST 1
#endif
                // Both fields can disagree with the camera yet agree with one another:
                // an independently moving foreground, not a failed pan estimate.
                bool reciprocal = ic_cam_agree(gx,gy,-hx2,-hy2);
                if (stillA || stillB || reciprocal || !IC_X_LOST) return 0;
                fa = fb = true;
            }
            okA = fa; okB = fb;
        }
    }
    else if (okA != okB) {                                            // one side only (the other off the picture or by an overlay):
        if (okA) ic_vec(fab, bw, bh, pax, pay, &fx, &fy); else ic_vec(fba, bw, bh, pbx, pby, &fx, &fy);   // not if its spot holds
        float hx = okA ? ex : -ex, hy = okA ? ey : -ey;                // still (the gun, a HUD panel: it covers the background there)
        if (!ic_cam_agree(fx, fy, hx, hy)) {
            if (ic_absf(fx) <= 2.f && ic_absf(fy) <= 2.f) return 0;
            // A one-sided edge vector with a real, matching endpoint inside
            // the other image is evidence for a foreground occluder.
            float tx=(okA?pax:pbx)+fx, ty=(okA?pay:pby)+fy;
            if (tx>=1.f && ty>=1.f && tx<w-2 && ty<h-2) {
                float rx,ry;
                ic_vec(okA?fba:fab,bw,bh,tx,ty,&rx,&ry);
                if (ic_cam_agree(rx,ry,-fx,-fy)) return 0;
            }
        }
    }
    if (!okA && !okB) return 0;
    float wa = okA ? (1.f - t) * kA : 0.f, wb = okB ? t * kB : 0.f, wn = wa + wb; if (wn <= 1e-6f) { wa = okA ? 1.f : 0.f; wb = okB ? 1.f : 0.f; wn = 1.f; }
    wa /= wn; wb /= wn;
    for (int i = 0; i < 4; i++) yv[i] = wa * A4[i] + wb * B4[i];
    if (doC) { int cw2 = w / 2, ch2 = h / 2;
        for (int c = 0; c < 2; c++) cv[c] = (wa > 0.f ? wa * ic_bilinUV(Auv, p, cw2, ch2, (float)qx + dax * 0.5f, (float)qy + day * 0.5f, c) : 0.f)
                                          + (wb > 0.f ? wb * ic_bilinUV(Buv, p, cw2, ch2, (float)qx + dbx * 0.5f, (float)qy + dby * 0.5f, c) : 0.f); }
    return all;
}
// the quad's confidence (both fields, the weaker) and its fallback: the warp along the smoothed motion (ic_smooth_block)
// and where even that doesn't explain the picture (a sudden change: a menu or flash popping up, a teleport, a screen switching
// - nothing in A is anywhere in B) the still mix: A fading into B in place. That is what such a frame really averages to (the
// old picture for part of the frame time, the new one for the rest) - no motion invented, so nothing to tear into squares.
// ks: how much of the fallback is the smoothed warp (vs the still mix), from how well each explains A -> B mid-pair.
#ifndef IC_X_KSSMK
#define IC_X_KSSMK 1
#endif
struct ic_cf { float c, cmax, vx, vy, ks; const ic_u8 *A, *B, *Auv, *Buv; int p, w, h, qx, qy; };
IC_HD void ic_cf_init(ic_cf* q, const ic_sublist* sl, const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, int p, int w, int h, int bw, int bh, int qx, int qy, const short* fab = 0) {
    q->c = 1.f; q->cmax = 1.f;
    if (!sl->confA || !sl->confB || !sl->smA || !sl->smB) return;
    float cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f;
    float a = ic_conf_at((const ic_u8*)sl->confA, bw, bh, cx, cy), b = ic_conf_at((const ic_u8*)sl->confB, bw, bh, cx, cy);
    q->c = a < b ? a : b; q->cmax = a > b ? a : b;
    if (q->c >= 0.999f) { q->c = 1.f; return; }
    float ax, ay, bx, by;
    ic_vec((const short*)sl->smA, bw, bh, cx, cy, &ax, &ay); ic_vec((const short*)sl->smB, bw, bh, cx, cy, &bx, &by);
    q->vx = 0.5f * (ax - bx); q->vy = 0.5f * (ay - by);
    {   // nothing matches here and the smoothed motion is far slower than the picture's (flat sky, a HUD's still blocks round it):
        // the picture's own motion is the better guess for the streak - else the "still mix" laid the old and new view of
        // whatever passed (a cone near the edge) on top of each other as two copies
        const float gm = ic_maxf(ic_absf(sl->gvx), ic_absf(sl->gvy)), sm = ic_maxf(ic_absf(q->vx), ic_absf(q->vy));
        if (gm >= 6.f && sm < 0.5f * gm) { const float k = 1.f - sm / (0.5f * gm); q->vx += k * (sl->gvx - q->vx); q->vy += k * (sl->gvy - q->vy); }
    }
    q->A = A; q->B = B; q->Auv = Auv; q->Buv = Buv; q->p = p; q->w = w; q->h = h; q->qx = qx; q->qy = qy;
#ifndef IC_X_KSAREA
#define IC_X_KSAREA 0
#endif
    float yv[4], cv[2];
    float es = IC_X_KSAREA ? ic_area_err(A, B, Auv, Buv, p, w, h, qx, qy, q->vx, q->vy) : ic_warp_lean_e(A, B, Auv, Buv, p, w, h, qx, qy, 0.5f, q->vx, q->vy, yv, cv, 1.f, 1.f, false, IC_CMPAX);
    float e0 = IC_X_KSAREA ? ic_area_err(A, B, Auv, Buv, p, w, h, qx, qy, 0.f, 0.f) : ic_warp_lean_e(A, B, Auv, Buv, p, w, h, qx, qy, 0.5f, 0.f, 0.f, yv, cv, 1.f, 1.f, false, IC_CMPAX);   // (4 px sums, averaged over 3x3 quads)
    q->ks = e0 < 32.f ? 1.f : ic_clampf((0.75f * e0 - es) / (0.25f * e0), 0.f, 1.f);   // flat (no change to explain), or clearly better than still (<= half its miss)
    if (q->vx == 0.f && q->vy == 0.f) q->ks = 1.f;
    { // fast motion here (a turn, a flick, something flying by): streak along it. The still mix is for things that appear in place
      // (a menu, a flash); decided per 2x2 quad it switched on and off across a fast turn and showed as unmoved squares
      float sp = ic_absf(q->vx) > ic_absf(q->vy) ? ic_absf(q->vx) : ic_absf(q->vy), ts = ic_tile_speed(fab, bw, bh, cx, cy);
      (void)ts;                                                     // (only the motion here: next to a still gun / HUD the area around is fast, but that is still)
      float kf = ic_clampf((sp - 6.f) * 0.1f, 0.f, 1.f);
#ifndef IC_X_KS
#define IC_X_KS 0
#endif
      if (IC_X_KS) q->ks = q->ks > kf ? q->ks : kf;
      // the picture moving fast (a turn): streak, never the still mix - two sharp copies of what moved are the layered-frames look
      { const float gm = ic_maxf(ic_absf(sl->gvx), ic_absf(sl->gvy)), kg = ic_clampf((gm - 6.f) * 0.1f, 0.f, 1.f); q->ks = q->ks > kg ? q->ks : kg; } }
    { float hx = 0.5f * ic_absf(q->vx) + 4.f, hy = 0.5f * ic_absf(q->vy) + 4.f;   // a side off the picture (entering / leaving at the edges): can't judge
      if (cx - hx < 0.f || cy - hy < 0.f || cx + hx > (float)w || cy + hy > (float)h) q->ks = 1.f; }
    if (IC_X_KSSMK && sl->smk > q->ks) q->ks = ic_maxf(q->ks, ic_smk_at(sl, bw, bh, cx, cy));            // "Never show blocks" smoothing (a fast moment): streak, not the unmoved mix
#ifdef IC_CF_NOSTILL
    q->ks = 1.f;
#endif
}
// the still mix, smeared: A fading into B, each spread along the motion around here over the whole step (at least a few px
// every way where nothing moves) - so what changed shape or popped up (a scope zooming in, a flash, an animation) blurs into
// one soft streak instead of two sharp copies standing on top of each other
IC_HD void ic_still_smear(const ic_cf* q, float t, float* sy, float* sc, bool doC) {
    const float s = 1.f - t, lx = q->vx, ly = q->vy;
    const float L = ic_absf(lx) > ic_absf(ly) ? ic_absf(lx) : ic_absf(ly);
    const int cw = q->w / 2, ch = q->h / 2;
    // taps: along the motion (its length, at most 12) - or, standing still, a small cross (radius 2)
    float ox[13], oy[13]; int n = 0;
    if (L >= 3.f) {
        const int N = L > 36.f ? 12 : (int)(L * (1.f / 3.f)) + 1;
        for (int k = 0; k < N; k++) { const float u = ((float)k + 0.5f) / (float)N - 0.5f; ox[n] = u * lx; oy[n] = u * ly; n++; }
    } else {
        const float d[5][2] = {{0, 0}, {-2, 0}, {2, 0}, {0, -2}, {0, 2}};
        for (int k = 0; k < 5; k++) { ox[n] = d[k][0]; oy[n] = d[k][1]; n++; }
    }
    const float in = 1.f / (float)n;
    for (int i = 0; i < 4; i++) {
        const float x = (float)(2 * q->qx + (i & 1)), y = (float)(2 * q->qy + (i >> 1));
        float m = 0.f;
        for (int k = 0; k < n; k++) m += s * ic_bilin(q->A, q->p, q->w, q->h, x + ox[k], y + oy[k]) + t * ic_bilin(q->B, q->p, q->w, q->h, x + ox[k], y + oy[k]);
        sy[i] = m * in;
    }
    if (doC) for (int c = 0; c < 2; c++) {
        float m = 0.f;
        for (int k = 0; k < n; k++) { const float ux = (float)q->qx + 0.5f * ox[k], uy = (float)q->qy + 0.5f * oy[k];
            m += s * ic_bilinUV(q->Auv, q->p, cw, ch, ux, uy, c) + t * ic_bilinUV(q->Buv, q->p, cw, ch, ux, uy, c); }
        sc[c] = m * in;
    }
}
IC_HD void ic_cf_mix(const ic_cf* q, float t, float* yv, float* cv, bool doC) {
    if (q->c >= 1.f) return;
    float k = 1.f - q->c, fy[4], fc[2] = {0, 0};
    ic_warp_lean_e(q->A, q->B, q->Auv, q->Buv, q->p, q->w, q->h, q->qx, q->qy, t, q->vx, q->vy, fy, fc, 1.f, 1.f, doC);
    if (q->ks < 1.f) {                                                 // blend toward the still mix
        float sy[4], sc[2] = {0, 0}, k0 = 1.f - q->ks;
        ic_still_smear(q, t, sy, sc, doC);
        for (int i = 0; i < 4; i++) fy[i] += k0 * (sy[i] - fy[i]);
        if (doC) for (int c = 0; c < 2; c++) fc[c] += k0 * (sc[c] - fc[c]);
    }
    for (int i = 0; i < 4; i++) yv[i] += k * (fy[i] - yv[i]);
    if (doC) for (int c = 0; c < 2; c++) cv[c] += k * (fc[c] - cv[c]);
}
// At a motion edge the four blocks around a pixel disagree, and the blend of their motions (ic_vec) fits nothing: a small fast
// thing (an ejected casing, a particle) inside one block gets its motion averaged with the background around it and its quads
// move by different amounts - it tears into blocky pieces. There each quad tries the four block motions (and the blend) at the
// middle of the pair and keeps the one under which A and B agree best. sg: +1 forward field, -1 backward (negated).
// two motion estimates are "the same motion" when within 2 px or within 20% of the speed there. A fixed 2 px made a fast camera turn
// (near and far ground move a little differently: 60 vs 66 px) count as many motions: each pixel then snapped to one of them and
// the streaks broke into squares. Real boundaries (a gun still against a background moving 60 px) stay far apart.
// one smooth motion right around (cx, cy): the 2x2 nearest blocks of both fields (backward negated) all agree, relative to the speed
// (ic_mv_tol). Then a stray odd vector elsewhere in the tile (a flat patch of sky, a noisy block) doesn't make this a motion edge.
IC_HD bool ic_local_smooth(const short* fab, const short* fba, int bw, int bh, float cx, float cy) {
    float fx = ic_clampf((cx - 3.5f) * 0.125f, 0.f, (float)(bw - 1)), fy = ic_clampf((cy - 3.5f) * 0.125f, 0.f, (float)(bh - 1));
    int x0 = (int)fx, y0 = (int)fy, x1 = x0 + 1 < bw ? x0 + 1 : x0, y1 = y0 + 1 < bh ? y0 + 1 : y0;
    int ix[4] = {x0, x1, x0, x1}, iy[4] = {y0, y0, y1, y1};
    float lx = 1e9f, hx = -1e9f, ly = 1e9f, hy = -1e9f;
    for (int f = 0; f < 2; f++) for (int k = 0; k < 4; k++) {
        const short* q = (f ? fba : fab) + 2 * (iy[k] * bw + ix[k]); float vx = f ? -q[0] : q[0], vy = f ? -q[1] : q[1];
        lx = vx < lx ? vx : lx; hx = vx > hx ? vx : hx; ly = vy < ly ? vy : ly; hy = vy > hy ? vy : hy;
    }
    const float tol = ic_mv_tol(lx, ly, hx, hy);
    return hx - lx <= tol && hy - ly <= tol;
}
// how many distinct motions the 2x2 nearest blocks of both fields hold (backward negated; "the same" as in ic_mv_tol). 2: a clean
// edge between two things (a window over the desktop, the gun over the scene) - the occlusion-aware warps draw it sharp. 3+: the
// search is lost there (speed, repeating texture) - the overlapped mix (ic_obmc) smears it instead of tearing it into squares
IC_HD int ic_local_kinds(const short* fab, const short* fba, int bw, int bh, float cx, float cy) {
    float fx = ic_clampf((cx - 3.5f) * 0.125f, 0.f, (float)(bw - 1)), fy = ic_clampf((cy - 3.5f) * 0.125f, 0.f, (float)(bh - 1));
    int x0 = (int)fx, y0 = (int)fy, x1 = x0 + 1 < bw ? x0 + 1 : x0, y1 = y0 + 1 < bh ? y0 + 1 : y0;
    const int ix[4] = {x0, x1, x0, x1}, iy[4] = {y0, y0, y1, y1};
    float kx[8], ky[8]; int n = 0;
    for (int f = 0; f < 2; f++) for (int k = 0; k < 4; k++) {
        const short* q = (f ? fba : fab) + 2 * (iy[k] * bw + ix[k]); float vx = f ? -q[0] : q[0], vy = f ? -q[1] : q[1];
        int d = 0; for (; d < n; d++) { float t = ic_mv_tol(kx[d], ky[d], vx, vy); if (ic_absf(kx[d] - vx) <= t && ic_absf(ky[d] - vy) <= t) break; }
        if (d == n) { kx[n] = vx; ky[n] = vy; n++; }
    }
    return n;
}
IC_HD void ic_vec_pick(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, int p, int w, int h, const short* f, int bw, int bh,
                       int qx, int qy, float sg, float* vx, float* vy) {
    float cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f, fx = (cx - 3.5f) * 0.125f, fy = (cy - 3.5f) * 0.125f;
    fx = ic_clampf(fx, 0.f, (float)(bw - 1)); fy = ic_clampf(fy, 0.f, (float)(bh - 1));
    int x0 = (int)fx, y0 = (int)fy, x1 = x0 + 1 < bw ? x0 + 1 : x0, y1 = y0 + 1 < bh ? y0 + 1 : y0;
    int ix[4] = {x0, x1, x0, x1}, iy[4] = {y0, y0, y1, y1}; float cvx[4], cvy[4], lo = 1e9f, hi = -1e9f, lo2 = 1e9f, hi2 = -1e9f;
    for (int k = 0; k < 4; k++) { const short* q = f + 2 * (iy[k] * bw + ix[k]); cvx[k] = sg * q[0]; cvy[k] = sg * q[1];
        lo = cvx[k] < lo ? cvx[k] : lo; hi = cvx[k] > hi ? cvx[k] : hi; lo2 = cvy[k] < lo2 ? cvy[k] : lo2; hi2 = cvy[k] > hi2 ? cvy[k] : hi2; }
#ifdef IC_NO_PICK
    return;
#endif
    { const float tol = ic_mv_tol(lo, lo2, hi, hi2);                 // smooth motion here (relative to its speed): the blend is right
      if (hi - lo <= tol && hi2 - lo2 <= tol) return; }
#ifndef IC_X_PICKAREA
#define IC_X_PICKAREA 1
#endif
    float yv[4], cv[2];
#define IC_PERR(ux, uy) (IC_X_PICKAREA ? ic_area_err(A, B, Auv, Buv, p, w, h, qx, qy, ux, uy) : ic_warp_lean_e(A, B, Auv, Buv, p, w, h, qx, qy, 0.5f, ux, uy, yv, cv, 1.f, 1.f, false))
    // Soft pick: every candidate (the blend and the 4 block motions) is weighted by how well it explains this spot, falling off
    // smoothly with its extra error. A hard pick flips whole patches between neighbouring blocks' motions wherever their errors are
    // close (look-alike texture, blur, fast swings) - that flipping is what draws squares. With weights, close calls give an
    // in-between motion that changes gradually from pixel to pixel; a clearly better motion still wins outright.
    float ex[5], ey[5], ee[5]; int n = 0; ex[0] = *vx; ey[0] = *vy; ee[0] = IC_PERR(*vx, *vy); n = 1; float emin = ee[0];
    for (int k = 0; k < 4; k++) {
        bool dup = false; for (int j = 0; j < k; j++) if (cvx[j] == cvx[k] && cvy[j] == cvy[k]) dup = true; if (dup) continue;
        ex[n] = cvx[k]; ey[n] = cvy[k]; ee[n] = IC_PERR(cvx[k], cvy[k]); emin = ee[n] < emin ? ee[n] : emin; n++;
    }
    const float sc = 1.f / (0.12f * emin + 3.f);
    float sw = 0.f, ax = 0.f, ay = 0.f;
    for (int k = 0; k < n; k++) { float d = (ee[k] - emin) * sc; if (d > 6.f) continue; float wk = 1.f / (1.f + d * d * d); sw += wk; ax += wk * ex[k]; ay += wk * ey[k]; }
    *vx = ax / sw; *vy = ay / sw;
}
// ---- debug view: how each pixel was drawn. The quad's colour is replaced (its brightness kept, so the picture stays readable):
// grey = normal motion, green = the camera turn drawn exactly, yellow = low-confidence fallback along the smoothed motion,
// orange = still mix (nothing matched: a sudden change), red = two motions (occlusion edge, motion boundary), blue = dragged
// object locked to the mouse, ac holds this pass's chroma sum, whose weight is
// the pass's total weight.
IC_HD void ic_path_tint(const ic_sublist* sl, int label, float* ac) {
    float W = 0.f; for (int k = 0; k < sl->n; k++) if (sl->t1[k] > 0.f) W += sl->w[k];
    const float U[7] = {128.f, 72.f, 40.f, 60.f, 96.f, 220.f, 196.f}, V[7] = {128.f, 72.f, 150.f, 200.f, 236.f, 104.f, 212.f};
    int l = label < 0 ? 0 : (label > 6 ? 6 : label);
    ac[0] = W * U[l]; ac[1] = W * V[l];
}
// Static picture (HUD, crosshair, scoreboard, any UI). A pixel that is the same in both frames while the motion found around it
// does NOT explain it, is still: every instant in between shows that same value, so the in-between frame takes it as it is (A
// fading into B in place). This is why plain frame blending (and Blur/SVP, which falls back to it) never smears UI: it never
// moves a pixel that didn't change. Per 2x2 pixels:
//  - S: how much the four pixels changed in place (each within IC_STATIC_TOL - the encoder's noise on a still image)
//  - M: how well the motion here explains them (B at x vs A where the motion says it came from, best of the two estimates)
//  - still if M > 2 S + IC_STATIC_GAP: in place fits clearly better than moving. A moving surface that happens to repeat
//    (flat areas, a scrolled list) is explained by its motion just as well, so it keeps its motion - no false freezes, and
//    a thin thing crossing a flat area between two frames still gets its streak.
#ifndef IC_STATIC_TOL
#define IC_STATIC_TOL 3
#endif
#ifndef IC_STATIC_GAP
#define IC_STATIC_GAP 48.f
#endif
// something passes through this spot between the frames along v: the same thing at A's x - t v and at B's x + (1 - t) v (a cone in
// a flick crossing a patch of sky that is black in both frames), unlike what stands here. Then the spot isn't still - it's
// crossed - and keeping it as it is punched holes the thing's shape into its own streak.
IC_HD bool ic_passes(const ic_u8* A, const ic_u8* B, int p, int w, int h, float cx, float cy, float vx, float vy) {
    if (ic_maxf(ic_absf(vx), ic_absf(vy)) < 6.f) return false;
    const float s0 = 0.5f * (ic_bilin(A, p, w, h, cx, cy) + ic_bilin(B, p, w, h, cx, cy));
    for (int j = 1; j <= 7; j++) {
        const float t = 0.125f * (float)j, ax = cx - t * vx, ay = cy - t * vy, bx = cx + (1.f - t) * vx, by = cy + (1.f - t) * vy;
        if (ax < 0.f || ay < 0.f || bx < 0.f || by < 0.f || ax > (float)(w - 1) || bx > (float)(w - 1) || ay > (float)(h - 1) || by > (float)(h - 1)) continue;
        const float a = ic_bilin(A, p, w, h, ax, ay), b = ic_bilin(B, p, w, h, bx, by);
        if (ic_absf(a - b) <= 16.f && ic_absf(0.5f * (a + b) - s0) > 24.f) return true;
    }
    return false;
}
IC_HD bool ic_static_quad(const ic_u8* A, const ic_u8* B, int p, int w, int h, int qx, int qy, float v1x, float v1y, float v2x, float v2y,
                          const short* fab = 0, int bw = 0, int bh = 0) {
    if (ic_absf(v1x) + ic_absf(v1y) < 0.5f && ic_absf(v2x) + ic_absf(v2y) < 0.5f) return false;   // no motion here anyway
    // fast motion all around (a turn, a flick): bits of the scene that happen to look the same in place (sky between leaves,
    // a flat patch) passed this test and stayed sharp in the middle of the streaks - specks and squares. Then the area around
    // (10x10 px) must be unchanged too: UI sits on unchanged pixels; a speck between moving leaves doesn't. (HUDs over a
    // moving game are kept sharp by the overlay detection anyway.)
#ifndef IC_STATIC_STRICT
#define IC_STATIC_STRICT 1
#endif
    for (int i = 0; i < 4; i++) {                                    // (nearly every moving quad ends here)
        const long long o = (long long)ic_clampi(2 * qy + (i >> 1), 0, h - 1) * p + ic_clampi(2 * qx + (i & 1), 0, w - 1);
        if (ic_absi((int)A[o] - (int)B[o]) > IC_STATIC_TOL) return false;
    }
    if (IC_STATIC_STRICT && fab && ic_tile_speed(fab, bw, bh, 2.f * qx + 0.5f, 2.f * qy + 0.5f) >= 12.f)
        for (int yy = -4; yy <= 5; yy++) for (int xx = -4; xx <= 5; xx++) {
            int x = ic_clampi(2 * qx + xx, 0, w - 1), y = ic_clampi(2 * qy + yy, 0, h - 1);
            if (ic_absi((int)A[y * p + x] - (int)B[y * p + x]) > IC_STATIC_TOL) return false;
        }
    float S = 0, M1 = 0, M2 = 0;
    for (int i = 0; i < 4; i++) {
        int x = ic_clampi(2 * qx + (i & 1), 0, w - 1), y = ic_clampi(2 * qy + (i >> 1), 0, h - 1);
        int d = ic_absi((int)A[y * p + x] - (int)B[y * p + x]); if (d > IC_STATIC_TOL) return false; S += (float)d;
        float b = (float)B[y * p + x];
        M1 += ic_absf(ic_bilin(A, p, w, h, (float)x - v1x, (float)y - v1y) - b); M2 += ic_absf(ic_bilin(A, p, w, h, (float)x - v2x, (float)y - v2y) - b);
    }
    const ic_u8* Auv = A + p * h; const ic_u8* Buv = B + p * h;
    for (int c = 0; c < 2; c++) if (ic_absi((int)Auv[qy * p + 2 * qx + c] - (int)Buv[qy * p + 2 * qx + c]) > IC_STATIC_TOL) return false;
    float M = M1 < M2 ? M1 : M2;
    if (!(M > 2.f * S + IC_STATIC_GAP)) return false;
    const float cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f;
    return !ic_passes(A, B, p, w, h, cx, cy, v1x, v1y) && !ic_passes(A, B, p, w, h, cx, cy, v2x, v2y);
}
// ---- overlapped motion: where the block motions around a spot disagree (a motion edge, or the search lost at speed), no single
// one is picked. The spot is drawn with every motion of the 2x2 nearest blocks of both fields (up to 8, the same ones merged), and
// the results are mixed, each weighted by
//  - how near its block is (bilinear: fades from one block to the next),
//  - its block's confidence (one value per block, so it too changes smoothly over the picture),
//  - softly, how well it matches at this spot (only clearly wrong motions are pushed down).
// Every weight changes gradually across the picture, so no hard edge can form between spots - wrong guesses come out as a soft
// smear (like SVP's overlapped blocks), never as squares. Where the motions agree this isn't used (the plain warp is the same).
#ifndef IC_OBMC_SIG
#define IC_OBMC_SIG 40.f
#endif
struct ic_obmc { int n; float vx[8], vy[8], wt[8]; };
IC_HD void ic_obmc_init(ic_obmc* o, const ic_sublist* sl, const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, int p, int w, int h,
                        const short* fab, const short* fba, int bw, int bh, int qx, int qy) {
    o->n = 0;
    const float cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f;
    float fx = ic_clampf((cx - 3.5f) * 0.125f, 0.f, (float)(bw - 1)), fy = ic_clampf((cy - 3.5f) * 0.125f, 0.f, (float)(bh - 1));
    int x0 = (int)fx, y0 = (int)fy, x1 = x0 + 1 < bw ? x0 + 1 : x0, y1 = y0 + 1 < bh ? y0 + 1 : y0; float ax = fx - x0, ay = fy - y0;
    const int ix[4] = {x0, x1, x0, x1}, iy[4] = {y0, y0, y1, y1}; const float bwt[4] = {(1 - ax) * (1 - ay), ax * (1 - ay), (1 - ax) * ay, ax * ay};
    const ic_u8* CA = (const ic_u8*)(unsigned long long)sl->confA; const ic_u8* CB = (const ic_u8*)(unsigned long long)sl->confB;
    for (int f = 0; f < 2; f++) for (int k = 0; k < 4; k++) {
        const int bi = iy[k] * bw + ix[k]; const short* q = (f ? fba : fab) + 2 * bi;
        const float vx = f ? -(float)q[0] : (float)q[0], vy = f ? -(float)q[1] : (float)q[1];
        const ic_u8* C = f ? CB : CA; const float c = C ? C[bi] * (1.f / 255.f) : 1.f;
        const float wk = (bwt[k] + 0.02f) * (0.05f + c) * (0.05f + c);
        int d = 0; for (; d < o->n; d++) if (ic_absf(o->vx[d] - vx) <= 0.5f && ic_absf(o->vy[d] - vy) <= 0.5f) { o->wt[d] += wk; break; }
        if (d == o->n) { o->vx[o->n] = vx; o->vy[o->n] = vy; o->wt[o->n] = wk; o->n++; }
    }
    float yv[4], cv[2];
    for (int d = 0; d < o->n; d++) {                                  // soft match at this spot (4 px, middle of the pair)
        const float e = ic_area_err(A, B, Auv, Buv, p, w, h, qx, qy, o->vx[d], o->vy[d]) * (1.f / IC_OBMC_SIG); (void)yv; (void)cv;
        o->wt[d] *= 1.f / (1.f + e * e);
    }
    float s = 0.f; for (int d = 0; d < o->n; d++) s += o->wt[d];
    if (s <= 1e-9f) { for (int d = 0; d < o->n; d++) o->wt[d] = 1.f / (float)o->n; }
    else for (int d = 0; d < o->n; d++) o->wt[d] /= s;
}
IC_HD void ic_warp_obmc(const ic_obmc* o, const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, int p, int w, int h, int qx, int qy,
                        float t, float* yv, float* cv, bool doC) {
    for (int i = 0; i < 4; i++) yv[i] = 0.f; cv[0] = cv[1] = 0.f;
    float y4[4], c2[2] = {0, 0};
    for (int d = 0; d < o->n; d++) {
        if (o->wt[d] < 1e-4f) continue;
        ic_warp_lean_e(A, B, Auv, Buv, p, w, h, qx, qy, t, o->vx[d], o->vy[d], y4, c2, 1.f, 1.f, doC);
        for (int i = 0; i < 4; i++) yv[i] += o->wt[d] * y4[i];
        if (doC) for (int c = 0; c < 2; c++) cv[c] += o->wt[d] * c2[c];
    }
}
#ifndef IC_JUMP_K
#define IC_JUMP_K 1.f                                       // the motion-jump guard in ic_synth_quad (0: off)
#endif
// ---- per-pixel motion (auto blur). The motion search works on 8x8 blocks; blended between block centres, a block's motion
// leaks over its neighbour's pixels at every motion edge (a hand's motion over the wall beside it, the wall's over the hand)
// and the edge of what moves follows the block grid - squares. Here each 2x2 quad takes the motions of the 3x3 blocks round
// it, weighted by distance and by how much the block looks like this pixel (its brightness in the same frame): a pixel of the
// hand follows the hand's blocks, a pixel of the wall the wall's, so motion edges follow the picture's own outlines, not the
// grid (a joint bilateral filter of the field, guided by the frame). Smooth everywhere else, exactly like the plain blend.
#ifndef IC_PERPX
#define IC_PERPX 1
#endif
IC_HD void ic_vec_jb(const ic_u8* F, int p, int w, int h, const short* f, int bw, int bh, float cx, float cy, float* vx, float* vy) {
    const int qx = ic_clampi((int)cx, 0, w - 2), qy = ic_clampi((int)cy, 0, h - 2);
    const float I = 0.25f * ((float)F[qy * p + qx] + (float)F[qy * p + qx + 1] + (float)F[(qy + 1) * p + qx] + (float)F[(qy + 1) * p + qx + 1]);
    // the 4x4 blocks round the pixel, weighted down to nothing 12 px away: a block leaves the window only where its weight
    // is already 0 (16 px), so the result changes smoothly from pixel to pixel - no seam at block borders
    const int bx = (int)ic_floorf((cx - 3.5f) * 0.125f), by = (int)ic_floorf((cy - 3.5f) * 0.125f);
    float sx = 0.f, sy = 0.f, sw = 0.f, mn = 1e9f, mx = -1e9f;
    for (int dy = -1; dy <= 2; dy++) for (int dx = -1; dx <= 2; dx++) {
        const int x = bx + dx, y = by + dy; if (x < 0 || y < 0 || x >= bw || y >= bh) continue;
        const float bxc = (float)(x * 8) + 3.5f, byc = (float)(y * 8) + 3.5f, d2 = (bxc - cx) * (bxc - cx) + (byc - cy) * (byc - cy);
        const float dl = ic_sqrtf(d2); if (dl >= 12.f) continue;
        float Ib = 0.f;                                               // the block's brightness (4 points)
        for (int k = 0; k < 4; k++) { const int px = ic_clampi(x * 8 + 2 + 3 * (k & 1), 0, w - 1), py = ic_clampi(y * 8 + 2 + 3 * (k >> 1), 0, h - 1); Ib += (float)F[py * p + px]; }
        Ib *= 0.25f;
        const float ws = 1.f - dl * (1.f / 12.f), dI = (I - Ib) * (1.f / 14.f), wr = 1.f / (1.f + dI * dI);
        const float wt = ws * ws * wr * wr;
        const float ux = (float)f[2 * (y * bw + x)], uy = (float)f[2 * (y * bw + x) + 1];
        sx += wt * ux; sy += wt * uy; sw += wt;
        mn = ux < mn ? ux : mn; mx = ux > mx ? ux : mx;
    }
    if (sw > 0.f) { *vx = sx / sw; *vy = sy / sw; }
    (void)mn; (void)mx;
}
// A small thing moving on its own passes through this quad at some time between the frames: a motion of the neighbourhood's
// candidates (ic_tiles_block) that, followed back from here, lands on blocks of A that move that way AND, followed forward,
// lands on blocks of B that move that way. The blocks right here then show only the background (the thing is 15 px away in
// both frames), so the quad must still try that motion - else the thing isn't moved at all and fades between its two places
// like layered frames. Checked a quarter, half and three quarters of the way.
#ifndef IC_OBJ_MINREL
#define IC_OBJ_MINREL 40.f
#endif
#ifndef IC_OBJ_SHOWS
#define IC_OBJ_SHOWS 6
#endif
// is there anything at all: where it is in A and in B, the area's own motion doesn't bring the same picture (levels). On a plain wall the motion found wanders
// from block to block, and every step in it looked like something passing
IC_HD bool ic_obj_shows(const ic_u8* A, const ic_u8* B, int p, int w, int h, float ax, float ay, float bx, float by, float gx, float gy) {
    const int GX = (int)ic_floorf(gx + 0.5f), GY = (int)ic_floorf(gy + 0.5f);
    for (int k = 0; k < 9; k++) {
        const int ox = 3 * (k % 3) - 3, oy = 3 * (k / 3) - 3, x = (int)ic_floorf(ax + 0.5f) + ox, y = (int)ic_floorf(ay + 0.5f) + oy, X = (int)ic_floorf(bx + 0.5f) + ox, Y = (int)ic_floorf(by + 0.5f) + oy;
        if (x >= 0 && y >= 0 && x < w && y < h && x + GX >= 0 && y + GY >= 0 && x + GX < w && y + GY < h && ic_absi((int)A[(long long)y * p + x] - (int)B[(long long)(y + GY) * p + x + GX]) > IC_OBJ_SHOWS) return true;
        if (X >= 0 && Y >= 0 && X < w && Y < h && X - GX >= 0 && Y - GY >= 0 && X - GX < w && Y - GY < h && ic_absi((int)B[(long long)Y * p + X] - (int)A[(long long)(Y - GY) * p + X - GX]) > IC_OBJ_SHOWS) return true;
    }
    return false;
}
// 1: something that moves on its own is there, 2: flying past - 64 px a frame against what's round it, or more: a casing, no part of a hand or a gun
IC_HD int ic_obj_probe(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, int qx, int qy, float cx, float cy, float v1x, float v1y, float v2x, float v2y) {
    const short* T = ic_tiles_of(fab, bw, bh) + ((qy / (4 * IC_TILE)) * ic_tiles_w(bw) + (qx / (4 * IC_TILE))) * IC_TSTRIDE;
    if (T[0] <= 0) return 0;
    const float dx0 = (float)T[2], dy0 = (float)T[3];
    if (ic_absf(dx0) > (float)IC_OBJ_LBGMAX || ic_absf(dy0) > (float)IC_OBJ_LBGMAX) return 0;   // past even a fast turn's things: the turn's own logic
    const bool fastT = ic_absf(dx0) > (float)IC_OBJ_BGMAX || ic_absf(dy0) > (float)IC_OBJ_BGMAX;   // (a fast turn: things that move a lot only)
    float cvx[2 + IC_TCAND], cvy[2 + IC_TCAND]; int nc = 0;
    cvx[nc] = v1x; cvy[nc] = v1y; nc++; cvx[nc] = v2x; cvy[nc] = v2y; nc++;
    for (int k = 1; k < T[0] && k < IC_TCAND; k++) { cvx[nc] = (float)T[2 + 2 * k]; cvy[nc] = (float)T[3 + 2 * k]; nc++; }
    for (int k = 0; k < nc; k++) {
        const float vx = cvx[k], vy = cvy[k], tol = ic_obj_tol(vx, vy, dx0, dy0);
        if (ic_absf(vx - dx0) <= tol && ic_absf(vy - dy0) <= tol) continue;
        if (fastT && (ic_maxf(ic_absf(vx), ic_absf(vy)) < 16.f || ic_maxf(ic_absf(vx - dx0), ic_absf(vy - dy0)) < IC_OBJ_MINREL)) continue;
        for (int j = 1; j <= 7; j++) {                              // (any of the 2x2 blocks nearest each end: the thing covers
            const float t = 0.125f * (float)j, s = 1.f - t;           //  parts of blocks, and only some of them found its motion)
            if (ic_vec_near(fab, bw, bh, cx - t * vx, cy - t * vy, vx, vy) && ic_vec_near(fba, bw, bh, cx + s * vx, cy + s * vy, -vx, -vy) &&
                ic_obj_shows(A, B, p, w, h, cx - t * vx, cy - t * vy, cx + s * vx, cy + s * vy, dx0, dy0)) return ic_maxf(ic_absf(vx - dx0), ic_absf(vy - dy0)) >= 64.f ? 2 : 1;
        }
    }
    return 0;
}
// ---- the object layer. Things moving on their own (a casing, a marker over a player) are drawn from their own pixels along
// the straight line between where they are in A and where they are in B - one continuous streak, like a camera's exposure -
// and the background behind them from whichever frame shows it there. Per pixel, per instant, no field coverage needed:
//  - g: the area's motion (its tile's most common one). A pixel of A "is the thing" where g doesn't explain it (A(y) vs
//    B(y + g)); a pixel of B likewise (B(z) vs A(z - g)).
//  - background: the plain warp along g, but a side that "is the thing" (it was there in A / is there in B, gone in the other)
//    is left out - that half-see-through copy at the old / new place is exactly the layered-frames look.
//  - the thing: for each motion of its own the neighbourhood found (ic_tiles_block, after ic_obj_search_block), the pixel is
//    covered at this instant when A at x - t v and B at x + (1 - t) v are both "the thing" and alike (a turning casing shows a
//    slightly different side: alike within 48). Covered: the two views mixed by time, over everything else.
#ifndef IC_OBJ_LAYER
#define IC_OBJ_LAYER 1
#endif
#ifndef IC_OBJ_QUIET
#define IC_OBJ_QUIET 16.f                                   // ... in front of something that stands still
#endif
#define IC_OBJ_T 18.f
#ifndef IC_OBJ_MINREL
#define IC_OBJ_MINREL 40.f
#endif
struct ic_objl { int n; float gx, gy, vx[6], vy[6], m0x[6], m0y[6], m1x[6], m1y[6]; const short* fab; const short* fba; int bw, bh; bool each; };   // each: asked for every pixel, not once a quad (without Smart Blur)
IC_HD void ic_objl_init(ic_objl* o, const short* fab, const short* fba, int bw, int bh, int qx, int qy, bool quiet=false) {
    o->n = -1; o->fab = fab; o->fba = fba; o->bw = bw; o->bh = bh; o->each = false;
    const int TQ = 4 * IC_TILE, ntw = ic_tiles_w(bw), nth = (bh + IC_TILE - 1) / IC_TILE, tx = qx / TQ, ty = qy / TQ;
    const short* T = ic_tiles_of(fab, bw, bh) + (ty * ntw + tx) * IC_TSTRIDE;
    if (T[0] <= 0) return;
    o->gx = (float)T[2]; o->gy = (float)T[3];
    // (in a fast turn too - a cone the view flies past, a casing during a flick - up to IC_OBJ_LBGMAX; there, though, a thing
    //  standing still on screen is the HUD's job, not a thing of its own, so candidates that hardly move are left out)
    if (ic_absf(o->gx) > (float)IC_OBJ_LBGMAX || ic_absf(o->gy) > (float)IC_OBJ_LBGMAX) return;
    const bool fastT = ic_absf(o->gx) > (float)IC_OBJ_BGMAX || ic_absf(o->gy) > (float)IC_OBJ_BGMAX;
    o->n = 0;
    for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) {   // this tile and the 8 around (a fast thing crosses tiles)
        const int x = tx + i, y = ty + j; if (x < 0 || y < 0 || x >= ntw || y >= nth) continue;
        const short* U = ic_tiles_of(fab, bw, bh) + (y * ntw + x) * IC_TSTRIDE;
        for (int k = 0; k < U[0] && k < IC_TCAND && o->n < 6; k++) {
            const float vx = (float)U[2 + 2 * k], vy = (float)U[3 + 2 * k], tl = ic_obj_tol(vx, vy, o->gx, o->gy);
            if (ic_absf(vx - o->gx) <= tl && ic_absf(vy - o->gy) <= tl) continue;
            // only things flying fast past what's behind them (a casing, a marker over a running player): a hand or a weapon swinging
            // moves less against its surroundings and the normal warps draw it well - the layer's block-wise masks drew squares on it
            if (ic_maxf(ic_absf(vx - o->gx), ic_absf(vy - o->gy)) < (quiet && ic_maxf(ic_absf(o->gx),ic_absf(o->gy))<4.f ? IC_OBJ_QUIET : IC_OBJ_MINREL)) continue;
            if (fastT && ic_maxf(ic_absf(vx), ic_absf(vy)) < 16.f) continue;
            bool dup = false; for (int q = 0; q < o->n; q++) if (ic_absf(o->vx[q] - vx) <= 3.f && ic_absf(o->vy[q] - vy) <= 3.f) dup = true;
            if (!dup) { o->vx[o->n] = vx; o->vy[o->n] = vy; o->m0x[o->n] = o->m1x[o->n] = vx; o->m0y[o->n] = o->m1y[o->n] = vy; o->n++; }
        }
    }
}
// The thing's motion in the neighbouring pairs (the one most like this one round where it is: things thrown or pushed by a hand
// change speed and direction smoothly, never at once) makes its path a curve: the tangents at A and B are the averages of the
// motions either side (Catmull-Rom), and the path from A to B the cubic Hermite through them - a casing's arc, a flick's
// ease-in and out - instead of a straight line with a kink at every frame.
IC_HD bool ic_objl_nb(const short* f, int bw, int bh, float x, float y, float vx, float vy, float* ox, float* oy) {
    const int x0 = (int)ic_floorf(x * 0.125f), y0 = (int)ic_floorf(y * 0.125f); float bd = 1e9f;
    const float lim = 0.6f * ic_maxf(ic_absf(vx), ic_absf(vy)) + 6.f;  // (at most this far from this pair's: else not the same thing)
    for (int k = 0; k < 25; k++) {
        const int bx = ic_clampi(x0 + k % 5 - 2, 0, bw - 1), by = ic_clampi(y0 + k / 5 - 2, 0, bh - 1);
        const float ux = (float)f[2 * (by * bw + bx)], uy = (float)f[2 * (by * bw + bx) + 1], d = ic_maxf(ic_absf(ux - vx), ic_absf(uy - vy));
        if (d < bd) { bd = d; *ox = ux; *oy = uy; }
    }
    return bd <= lim;
}
IC_HD void ic_objl_curve(ic_objl* o, const short* fP, const short* fN, int qx, int qy, float ea, float eb) {
    const float cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f;
    for (int k = 0; k < o->n; k++) {
        const float vx = o->vx[k], vy = o->vy[k]; float px = vx, py = vy, nx = vx, ny = vy, ux, uy;
        if (fP && ic_objl_nb(fP, o->bw, o->bh, cx - 0.5f * vx, cy - 0.5f * vy, -vx, -vy, &ux, &uy)) { px = -ux; py = -uy; }   // (backward: negated)
        if (fN && ic_objl_nb(fN, o->bw, o->bh, cx + 0.5f * vx, cy + 0.5f * vy, vx, vy, &ux, &uy)) { nx = ux; ny = uy; }
        const float ka = 0.5f / ic_maxf(ea, 0.34f), kb = 0.5f / ic_maxf(eb, 0.34f);   // (t runs along the view's way, not the clock's)
        o->m0x[k] = ka * (px + vx); o->m0y[k] = ka * (py + vy); o->m1x[k] = kb * (vx + nx); o->m1y[k] = kb * (vy + ny);
    }
}
// how far along its path the thing is at t (0 at A, v at B)
IC_HD void ic_objl_d(const ic_objl* o, int k, float t, float* dx, float* dy) {
    const float t2 = t * t, t3 = t2 * t, h10 = t3 - 2.f * t2 + t, h01 = -2.f * t3 + 3.f * t2, h11 = t3 - t2;
    *dx = h10 * o->m0x[k] + h01 * o->vx[k] + h11 * o->m1x[k]; *dy = h10 * o->m0y[k] + h01 * o->vy[k] + h11 * o->m1y[k];
}
// Compact, continuous support around measured block centres. At the edge of
// the search stencil a leaving block has zero influence, even on a flat wall.
IC_HD float ic_obj_support(const short* f,int bw,int bh,float x,float y,float vx,float vy) {
    const float u=(x-3.5f)*.125f, v=(y-3.5f)*.125f;
    const int bx=(int)ic_floorf(u+.5f), by=(int)ic_floorf(v+.5f);
    float best=0.f;
    for(int j=-1;j<=1;j++) for(int i=-1;i<=1;i++){
        int X=bx+i,Y=by+j;
        if(X<0 || X>=bw || Y<0 || Y>=bh) continue;
        int idx=2*(Y*bw+X);
        float a=f[idx],b=f[idx+1],tol=ic_mv_tol(a,b,vx,vy);
        float e=ic_maxf(ic_absf(a-vx),ic_absf(b-vy));
        if(e>=tol) continue;
        float dx=u-X,dy=v-Y;
        float k=ic_clampf((2.25f-dx*dx-dy*dy)*.65f,0.f,1.f)*ic_clampf(2.f-2.f*e/tol,0.f,1.f);
        best=ic_maxf(best,k);
    }
    return best*best*(3.f-2.f*best);
}
#ifndef IC_OBJ_MOST
#define IC_OBJ_MOST 3
#endif
// Reject a tile candidate unless both fields support its path near this pixel.
IC_HD void ic_obj_paths(ic_objl* o,int qx,int qy,const ic_sublist* sl,int w,int h) {
    int keep=0;
    for(int k=0;k<o->n;k++) {
        float vx=o->vx[k],vy=o->vy[k];
        // The dominant pan can become the minority vector inside HUD tiles.
        // Neither screen-fixed pixels nor the camera itself is a foreground track.
        if (ic_maxf(ic_absf(vx),ic_absf(vy))<5.f) continue;
        // At the edges, projective motion can differ significantly from
        // the centre pan. Reject local camera paths before foreground voting.
        if (sl->cam) {
            float x=2.f*qx+.5f,y=2.f*qy+.5f,ax,ay,bx,by;
            if (ic_cam_pt(sl,x,y,-.5f,&ax,&ay) && ic_cam_pt(sl,x,y,.5f,&bx,&by)
                && ic_cam_agree(vx,vy,bx-ax,by-ay)) continue;
        }
        if (ic_maxf(ic_absf(vx-sl->gvx),ic_absf(vy-sl->gvy)) <
            ic_maxf(8.f,ic_mv_tol(vx,vy,sl->gvx,sl->gvy))) continue;
        int steps=ic_clampi((int)(ic_maxf(ic_absf(vx),ic_absf(vy))*.125f)+1,2,20);
        for(int j=0;j<=steps;j++){
            float t=(float)j/steps,x=2.f*qx+.5f-t*vx,y=2.f*qy+.5f-t*vy;
            if(x<2 || y<2 || x>w-3 || y>h-3 || x+vx<2 || y+vy<2 || x+vx>w-3 || y+vy>h-3) continue;
            if(ic_obj_support(o->fab,o->bw,o->bh,x,y,vx,vy)<=0.f ||
               ic_obj_support(o->fba,o->bw,o->bh,x+vx,y+vy,-vx,-vy)<=0.f) continue;
            o->vx[keep]=o->m0x[keep]=o->m1x[keep]=vx;
            o->vy[keep]=o->m0y[keep]=o->m1y[keep]=vy;
            keep++; break;
        }
    }
    o->n=keep>IC_OBJ_MOST ? 0 : keep;                                 // (more than that crossing one spot is smoke, sparks, an explosion: a picture that changes, drawn as one - and each costs as much as ten quads)
}
// how far value c is from what O shows at (x, y), give or take half a pixel along the way (motions are whole pixels: a thin thing's edge is
// off by the rest, and that isn't another colour)
IC_HD float ic_objl_res(float c, const ic_u8* O, int p, int w, int h, float x, float y, float vx, float vy) {
    const float m = ic_bilin(O, p, w, h, x, y), d = ic_absf(c - m); if (d <= 4.f) return d;
    const float k = .5f / ic_maxf(ic_maxf(ic_absf(vx), ic_absf(vy)), 1.f), a = ic_bilin(O, p, w, h, x + k * vx, y + k * vy), b = ic_bilin(O, p, w, h, x - k * vx, y - k * vy), lo = ic_minf(m, ic_minf(a, b)), hi = ic_maxf(m, ic_maxf(a, b));
    return c < lo ? lo - c : c > hi ? c - hi : 0.f;
}
// how much a pixel of A (sg = 1) / B (sg = -1) is the thing moving by v: the area's motion g doesn't explain it (ic_objl_k, the same for every
// thing), v does (ic_objl_fit), and the field found v round it (ic_obj_support: the pixels alone can't tell on a flat wall - wall matches wall
// everywhere). The three multiplied, each 0..1; the costly last one only where the first two leave something
struct ic_objk { float k, e, c; };
// how far apart the colours are there (once for a quad's four pixels: they share it)
IC_HD float ic_objl_uv(const ic_objl* o, const ic_u8* S, const ic_u8* O, int p, int w, int h, float x, float y, int sg) {
    const int cw = w / 2, ch = h / 2; const ic_u8* Su = S + (long long)p * h; const ic_u8* Ou = O + (long long)p * h; const float ox = x + (float)sg * o->gx, oy = y + (float)sg * o->gy; float e = 0.f;
    for (int c = 0; c < 2; c++) e = ic_maxf(e, 2.5f * ic_absf(ic_bilinUV(Su, p, cw, ch, 0.5f * x, 0.5f * y, c) - ic_bilinUV(Ou, p, cw, ch, 0.5f * ox, 0.5f * oy, c)));
    return e;
}
IC_HD ic_objk ic_objl_k(const ic_objl* o, const ic_u8* S, const ic_u8* O, int p, int w, int h, float x, float y, int sg, float mx, float my, float* uv) {   // (mx, my: the quad's middle there; uv: ic_objl_uv, < 0: not asked yet)
    ic_objk r = {0.f, 0.f, 0.f}; if (x < 0.f || y < 0.f || x > (float)(w - 1) || y > (float)(h - 1)) return r;
    const float ox = x + (float)sg * o->gx, oy = y + (float)sg * o->gy;
    if(ox<0.f || oy<0.f || ox>w-1 || oy>h-1) return r;
    r.c = ic_bilin(S, p, w, h, x, y); float e = ic_absf(r.c - ic_bilin(O, p, w, h, ox, oy));
    if (e <= IC_OBJ_T * 2.f) {                                        // colour too: a grey casing on a brown wall of the same brightness
        if (*uv < 0.f) *uv = ic_objl_uv(o, S, O, p, w, h, mx, my, sg);
        e = ic_maxf(e, *uv);
    }
    r.e = e; r.k = ic_clampf((e - IC_OBJ_T) / IC_OBJ_T, 0.f, 1.f); return r;
}
IC_HD float ic_objl_fit(const ic_objk& q, const ic_u8* O, int p, int w, int h, float x, float y, float vx, float vy, int sg) {
    if (q.k <= 0.f) return 0.f;
    float tx=x+sg*vx,ty=y+sg*vy;
    if(tx<0.f || ty<0.f || tx>w-1 || ty>h-1) return 0.f;
    return q.k * ic_clampf((q.e-ic_objl_res(q.c,O,p,w,h,tx,ty,vx,vy)-4.f)/14.f,0.f,1.f);
}
// a pixel that both the thing's motion and the area's explain: how surely it can be the thing (the field found v there, and it matches)
IC_HD float ic_objl_amb(const ic_objl* o, const ic_u8* S, const ic_u8* O, int p, int w, int h, float x, float y, float vx, float vy, int sg, float sup) {
    const float tx = x + sg * vx, ty = y + sg * vy;
    if (x < 0.f || y < 0.f || x > w - 1 || y > h - 1 || tx < 0.f || ty < 0.f || tx > w - 1 || ty > h - 1) return 0.f;
    const float r = ic_objl_res(ic_bilin(S, p, w, h, x, y), O, p, w, h, tx, ty, vx, vy), k = ic_clampf((IC_OBJ_T - r) / 10.f, 0.f, 1.f);
    return k * sup;
}
IC_HD void ic_objl_apply(const ic_objl* o, const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, int p, int w, int h, int qx, int qy, float t, float* yv, float* cv) {
    // Forward along each thing's motion: at this instant the thing seen in A has moved t of the way (A's pixel at x - t v lands
    // here), the thing seen in B is (1 - t) short of where B shows it (B's pixel at x + (1 - t) v lands here). Each covers this
    // pixel as far as that pixel "is the thing" (ic_objl_m), weighted by time like the frames themselves - so over the
    // exposure the thing sweeps from its place in A to its place in B as one streak, whatever it does on the way (a casing
    // turning shows its sides blending). Under it: the background from the frame that shows it here (the other frame's copy
    // of the thing is exactly what made the layered look).
    if (o->n <= 0 || !o->fab || !o->fba) return;
    const float s = 1.f - t, gx = o->gx, gy = o->gy; const int cw = w / 2, ch = h / 2;
    float sumBg = 0.f, sideBg = 0.f, sumOb = 0.f; float obx = 0.f, oby = 0.f, obw = 0.f, odx = 0.f, ody = 0.f;
    const bool gm = ic_absf(gx) > 2.f || ic_absf(gy) > 2.f;
    // what the field found (ic_obj_support) changes over blocks, not pixels, and colour has one sample a quad: asked once for the quad, when first needed
    float mx = 2.f * qx + 0.5f, my = 2.f * qy + 0.5f; const int nk = ic_min2(o->n, 6); float sgA[6], sgB[6], svA[6], svB[6], uvA[6], uvB[6], uA = -1.f, uB = -1.f;
    for (int k = 0; k < nk; k++) sgA[k] = sgB[k] = svA[k] = svB[k] = uvA[k] = uvB[k] = -1.f;
    #define IC_SUP(c, f, X, Y, VX, VY) ((c) < 0.f ? ((c) = ic_obj_support((f), o->bw, o->bh, (X), (Y), (VX), (VY))) : (c))
    for (int i = 0; i < 4; i++) {
        const float x = (float)(2 * qx + (i & 1)), y = (float)(2 * qy + (i >> 1));
        if (o->each && i) { uA = uB = -1.f; for (int k = 0; k < nk; k++) sgA[k] = sgB[k] = svA[k] = svB[k] = uvA[k] = uvB[k] = -1.f; }
        if (o->each) { mx = x; my = y; }
        // the HUD and the crosshair are never touched: a pixel the overlay detection marked, or one that stays the same in both
        // frames while the area behind moves (a still thing in front of the turn)
        { const long long pi = (long long)(2 * qy + (i >> 1)) * p + 2 * qx + (i & 1); if (gm && ic_absf((float)A[pi] - (float)B[pi]) <= 6.f) continue; }
        // what's behind: the sample of a frame that shows a thing here is left out
        float oa = 0.f, ob = 0.f;
        { const float ax = x - t * gx, ay = y - t * gy, bx = x + s * gx, by = y + s * gy; const ic_objk ka = ic_objl_k(o, A, B, p, w, h, ax, ay, 1, mx - t * gx, my - t * gy, &uA), kb = ic_objl_k(o, B, A, p, w, h, bx, by, -1, mx + s * gx, my + s * gy, &uB);
          for (int k = 0; k < o->n && ka.k > oa; k++) { const float f = ic_objl_fit(ka, B, p, w, h, ax, ay, o->vx[k], o->vy[k], 1); if (f > oa) oa = ic_maxf(oa, f * IC_SUP(sgA[k], o->fab, mx - t * gx, my - t * gy, o->vx[k], o->vy[k])); }
          for (int k = 0; k < o->n && kb.k > ob; k++) { const float f = ic_objl_fit(kb, A, p, w, h, bx, by, o->vx[k], o->vy[k], -1); if (f > ob) ob = ic_maxf(ob, f * IC_SUP(sgB[k], o->fba, mx + s * gx, my + s * gy, -o->vx[k], -o->vy[k])); } }
        if (oa != ob) {
            const float a0 = ic_bilin(A, p, w, h, x - t * gx, y - t * gy), b0 = ic_bilin(B, p, w, h, x + s * gx, y + s * gy);
            const float k = ic_absf(oa - ob); yv[i] += k * ((oa > ob ? b0 : a0) - yv[i]); sumBg += k; sideBg += oa > ob ? k : -k;
        }
        // the thing, on top
        float cov = 0.f, col = 0.f, wv = 0.f, cvx = 0.f, cvy = 0.f, cdx = 0.f, cdy = 0.f;
        for (int k = 0; k < o->n && cov < 1.f; k++) {
            const float vx = o->vx[k], vy = o->vy[k]; float dx, dy; ic_objl_d(o, k, t, &dx, &dy);   // along its curve
            const float ax = x - dx, ay = y - dy, bx = x + vx - dx, by = y + vy - dy;
            float mA = ic_objl_fit(ic_objl_k(o, A, B, p, w, h, ax, ay, 1, mx - dx, my - dy, &uvA[k]), B, p, w, h, ax, ay, vx, vy, 1), mB = ic_objl_fit(ic_objl_k(o, B, A, p, w, h, bx, by, -1, mx + vx - dx, my + vy - dy, &uvB[k]), A, p, w, h, bx, by, vx, vy, -1);
            if (ic_maxf(mA, mB) <= cov) continue;                      // (can't cover more than what's there)
            if (mA > 0.f) mA *= IC_SUP(svA[k], o->fab, mx - dx, my - dy, vx, vy); if (mB > 0.f) mB *= IC_SUP(svB[k], o->fba, mx + vx - dx, my + vy - dy, -vx, -vy);
            if (ic_maxf(mA, mB) <= cov) continue;
            // (a thing that overlaps its own old place - larger than its step, evenly coloured: its pixels in the overlap are explained
            //  by what's behind too, "unchanged". The other view is surely the thing and this one lies on its path: covered - left
            //  out, the middle of a flat square was painted over with background, its old and new place showing through)
            if (mA > 0.f && mB < mA) mB = ic_maxf(mB, ic_minf(mA, ic_objl_amb(o, B, A, p, w, h, bx, by, vx, vy, -1, IC_SUP(svB[k], o->fba, mx + vx - dx, my + vy - dy, -vx, -vy))));
            else if (mB > 0.f && mA < mB) mA = ic_maxf(mA, ic_minf(mB, ic_objl_amb(o, A, B, p, w, h, ax, ay, vx, vy, 1, IC_SUP(svA[k], o->fab, mx - dx, my - dy, vx, vy))));
            const float wa = s * mA, wb = t * mB;
            if (wa + wb <= 0.f) continue;
            // both views land here: covered. One only (an edge that the turning thing shows in one frame and not the other): as far
            // as that frame carries this instant
            if (!(mA > 0.f && mB > 0.f)) continue;                     // (one view only: left to the normal warps - drawn from one side, the
                                                                         //  block-wise support showed through as squares on hands and knives)
            const float cc = ic_minf(mA, mB);
            if (cc > cov) {
                cov = cc; cvx = vx; cvy = vy;
                col = (wa * ic_bilin(A, p, w, h, ax, ay) + wb * ic_bilin(B, p, w, h, bx, by)) / (wa + wb);
                wv = wa / (wa + wb); cdx = dx; cdy = dy;
            }
        }
        if (cov > 0.f) { cov = ic_minf(cov, 1.f); yv[i] += cov * (col - yv[i]); sumOb += cov; obx += cov * cvx; oby += cov * cvy; obw += cov * wv; odx += cov * cdx; ody += cov * cdy; }
    }
    if (sumBg > 0.f) {                                                // chroma follows the luma
        const bool fromB = sideBg > 0.f; const float k = ic_minf(1.f, ic_absf(sideBg) * 0.25f);
        const float ux = (float)qx + 0.5f * (fromB ? s * gx : -t * gx), uy = (float)qy + 0.5f * (fromB ? s * gy : -t * gy);
        for (int c = 0; c < 2; c++) cv[c] += k * (ic_bilinUV(fromB ? Buv : Auv, p, cw, ch, ux, uy, c) - cv[c]);
    }
    if (sumOb > 0.f) {
        const float vx = obx / sumOb, vy = oby / sumOb, wa = obw / sumOb, dx = odx / sumOb, dy = ody / sumOb, k = ic_minf(1.f, sumOb * 0.25f);
        for (int c = 0; c < 2; c++) {
            const float a = ic_bilinUV(Auv, p, cw, ch, (float)qx - 0.5f * dx, (float)qy - 0.5f * dy, c);
            const float b = ic_bilinUV(Buv, p, cw, ch, (float)qx + 0.5f * (vx - dx), (float)qy + 0.5f * (vy - dy), c);
            cv[c] += k * (wa * a + (1.f - wa) * b - cv[c]);
        }
    }
}
// ---- small things (a bullet, a casing, a spark, a kill marker): found and followed as things, not as blocks. A block's motion is
// what most of its 64 pixels do, so a thing a few pixels across gets none, or a look-alike's, and the field's own cleanup takes even a
// right answer away again (one odd block among still ones). Instead, per pair:
//   ic_trk_desc   per block of A (and of B): the compact patch of pixels there that the area's motion g doesn't explain AND that
//                 stands out from what's round it in this frame - not the hole it leaves in the other. One block owns it: the one its
//                 centre is in. {pixels found, centre in the block (3+3 bits), half size (5+5 bits)}
//   ic_trk_match  the patch of B that looks like it: centre on centre, then +-3 px; it must fit well, and no other patch of A may fit
//                 that one better
//   ic_trk_tile   every 32 px tile lists the (up to IC_TRK) things whose way from A to B crosses it
//   ic_trk_apply  drawing: the thing along its way, over the background taken from the frame that shows it
#define IC_TRK_W 32                                         // the window a patch is looked for in (px, sampled every 2nd): up to ~24 px across
#define IC_TRK_R 32                                         // blocks: as far as it can go in one frame (256 px at 1080p)
#ifndef IC_TRK_ACC
#define IC_TRK_ACC 0.45f                                    // 0 = the same, 1 = nothing in common
#endif
IC_HD int ic_maxi(int a, int b) { return a > b ? a : b; }
IC_HD int ic_mini(int a, int b) { return a < b ? a : b; }
struct ic_trkw { short d[256]; int n, own, left; };     // own / left: how far the patch stands out here / the same pixels still do in the other frame
// d: S minus what's behind (0 where nothing stands out); x0, y0: the window's corner. False: more changing than standing still here
IC_HD bool ic_trk_win(const ic_u8* S, const ic_u8* O, int p, int w, int h, int gx, int gy, int x0, int y0, ic_trkw* q) {
    int ms = 0, mo = 0, nb = 0; q->n = q->own = q->left = 0;
    for (int k = 0; k < 256; k++) {
        const int x = x0 + 2 * (k & 15), y = y0 + 2 * (k >> 4); q->d[k] = 0;
        if (x < 0 || y < 0 || x >= w || y >= h) continue;
        const int X = ic_clampi(x + gx, 0, w - 1), Y = ic_clampi(y + gy, 0, h - 1), a = S[(long long)y * p + x], b = O[(long long)Y * p + X];
        if (ic_absi(a - b) > IC_SMALL_T) q->d[k] = (short)(a * 256 + b + 1 - 32768); else { ms += a; mo += b; nb++; }
    }
    if (nb < 128) return false;
    ms /= nb; mo /= nb;
    for (int k = 0; k < 256; k++) if (q->d[k]) {
        const int c = q->d[k] - 1 + 32768, a = c >> 8, b = c & 255;
        if (ic_absi(a - ms) > ic_absi(b - mo) + 4) { q->d[k] = (short)(a - b); q->n++; q->own += ic_absi(a - ms); q->left += ic_absi(b - mo); } else q->d[k] = 0;
    }
    return true;
}
IC_HD void ic_trk_desc(const ic_u8* S, const ic_u8* O, int p, int w, int h, const short* tiles, int sg, short* out, int bw, int bh, int bx, int by) {
    const int i = 2 * (by * bw + bx); out[i] = 0; out[i + 1] = 0;
    const short* T = tiles + ((by / IC_TILE) * ic_tiles_w(bw) + bx / IC_TILE) * IC_TSTRIDE;
    if (T[0] <= 0) return;
    const int gx = sg * T[2], gy = sg * T[3];
    if (ic_absi(gx) > IC_OBJ_BGMAX || ic_absi(gy) > IC_OBJ_BGMAX) return;
    int c = 0;                                                     // (nearly every block ends here: 16 pixels)
    for (int k = 0; k < 16; k++) {
        const int x = ic_clampi(bx * 8 + 2 * (k & 3), 0, w - 1), y = ic_clampi(by * 8 + 2 * (k >> 2), 0, h - 1);
        c += ic_absi((int)S[(long long)y * p + x] - (int)O[(long long)ic_clampi(y + gy, 0, h - 1) * p + ic_clampi(x + gx, 0, w - 1)]) > IC_SMALL_T;
    }
    if (c < 1) return;
    ic_trkw q; const int x0 = bx * 8 + 4 - IC_TRK_W / 2, y0 = by * 8 + 4 - IC_TRK_W / 2;
    if (!ic_trk_win(S, O, p, w, h, gx, gy, x0, y0, &q) || q.n < 4) return;
    if (q.left * 5 > q.own * 2) return;                              // still there in the other frame, brighter or dimmer: an icon fading, not a thing gone
    int sx = 0, sy = 0, lx = 16, ly = 16, ux = -1, uy = -1, rim = 0, rs[4] = {0, 0, 0, 0};
    for (int k = 0; k < 256; k++) if (q.d[k]) {
        const int x = k & 15, y = k >> 4; sx += x; sy += y; lx = x < lx ? x : lx; ux = x > ux ? x : ux; ly = y < ly ? y : ly; uy = y > uy ? y : uy;
        rim += x == 0 || y == 0 || x == 15 || y == 15; rs[0] += x == 0; rs[1] += x == 15; rs[2] += y == 0; rs[3] += y == 15;
    }
    if (rim * 8 > q.n) return;                                      // reaches out of the window: part of something larger
    for (int k = 0; k < 4; k++) if (rs[k] && 2 * rs[k] * (k < 2 ? ux - lx + 1 : uy - ly + 1) >= q.n) return;   // (a pole, a blade: only its two ends do, but as wide as it is)
    if ((ux - lx + 1) * (uy - ly + 1) > 5 * q.n) return;             // scattered specks (texture that nearly fits), not a thing
    // the end of something larger that partly stayed over its old place (a turning bar, an arm): beside the patch goes on what it is
    // made of. A thing of its own has what's behind it all round
    int side = 0, same = 0;
    for (int k = 0; k < 256; k++) if (q.d[k]) for (int j = 0; j < 4; j++) {
        const int dx = j == 0 ? -1 : j == 1 ? 1 : 0, dy = j == 2 ? -1 : j == 3 ? 1 : 0, u = (k & 15) + dx, v = (k >> 4) + dy;
        if (u < 0 || v < 0 || u > 15 || v > 15 || q.d[v * 16 + u]) continue;
        const int X = ic_clampi(x0 + 2 * u, 0, w - 1), Y = ic_clampi(y0 + 2 * v, 0, h - 1), a = S[(long long)ic_clampi(y0 + 2 * (k >> 4), 0, h - 1) * p + ic_clampi(x0 + 2 * (k & 15), 0, w - 1)];
        side++; same += 3 * ic_absi(a - (int)S[(long long)Y * p + X]) < ic_absi((int)q.d[k]);
    }
    if (same * 6 > side) return;
    const int cx = (2 * sx + q.n / 2) / q.n - (IC_TRK_W / 2 - 4), cy = (2 * sy + q.n / 2) / q.n - (IC_TRK_W / 2 - 4);
    if (cx < 0 || cy < 0 || cx > 7 || cy > 7) return;               // another block owns it
    const int gx0 = IC_TRK_W / 2 - 4 + cx, gy0 = IC_TRK_W / 2 - 4 + cy;
    const int hx = ic_maxi(gx0 - 2 * lx, 2 * ux - gx0) + 1, hy = ic_maxi(gy0 - 2 * ly, 2 * uy - gy0) + 1;
    out[i] = (short)q.n; out[i + 1] = (short)(cx | (cy << 3) | (ic_mini(hx, 31) << 6) | (ic_mini(hy, 31) << 11)) ;
}
// how unlike the patch in window a (of A) and what's at that window + v in B are, 0..1; lim: give up past it
IC_HD float ic_trk_cost(const ic_trkw* a, const ic_u8* B, const ic_u8* A, int p, int w, int h, int gx, int gy, int x0, int y0, float lim) {
    ic_trkw b; if (!ic_trk_win(B, A, p, w, h, -gx, -gy, x0, y0, &b)) return 1.f;
    int e = 0, m = 0;
    for (int k = 0; k < 256; k++) { const int u = a->d[k], v = b.d[k]; if (!u && !v) continue; const int d = ic_absi(u - v), n = ic_absi(u) + ic_absi(v); e += d; m += n; }
    return m > 0 ? (float)e / (float)m : 1.f;
}
IC_HD void ic_trk_at(const short* D, int bw, int bx, int by, int* n, int* cx, int* cy, int* hx, int* hy) {
    const int i = 2 * (by * bw + bx), q = (int)D[i + 1] & 0xffff; *n = D[i]; *cx = bx * 8 + (q & 7); *cy = by * 8 + ((q >> 3) & 7); *hx = (q >> 6) & 31; *hy = (q >> 11) & 31;
}
// the best partner in the other frame of the patch block (bx, by) owns. LB: the other frame's blocks with a patch, in any order (LB[0]: how many. 0, or more than
// cap: every block round there is looked at) - there are a few dozen in 4000 blocks
#define IC_TRK_TRY 24
IC_HD int ic_trk_ring(int dx, int dy) {                              // where a block comes, nearest first, ring by ring
    const int r = ic_max2i(ic_absi(dx), ic_absi(dy)); return !r ? 0 : 512 * r + (dy == -r && dx < r ? dx + r : dx == r && dy < r ? 2 * r + dy + r : dy == r && dx > -r ? 4 * r + r - dx : 6 * r + r - dy);
}
IC_HD float ic_trk_best(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* tiles, int sg, const short* DA, const short* DB, int bw, int bh, int bx, int by, int* ox, int* oy, const unsigned* LB, int cap) {
    int n, cx, cy, hx, hy; ic_trk_at(DA, bw, bx, by, &n, &cx, &cy, &hx, &hy); if (n <= 0) return 1.f;
    const short* T = tiles + ((by / IC_TILE) * ic_tiles_w(bw) + bx / IC_TILE) * IC_TSTRIDE; const int gx = sg * T[2], gy = sg * T[3];
    ic_trkw a; if (!ic_trk_win(A, B, p, w, h, gx, gy, cx - IC_TRK_W / 2, cy - IC_TRK_W / 2, &a)) return 1.f;
    float best = 1.f; int tried = 0;
    if (LB && LB[0] <= (unsigned)cap) {
        int key[IC_TRK_TRY], at[IC_TRK_TRY], m = 0;                  // the nearest that will do, in order
        for (unsigned j = 1; j <= LB[0]; j++) {
            const int q = (int)LB[j], qx = q % bw, qy = q / bw, k = ic_trk_ring(qx - bx, qy - by); if (k >= 512 * (IC_TRK_R + 1) || (m == IC_TRK_TRY && k >= key[m - 1])) continue;
            int c, ux, uy, kx, ky; ic_trk_at(DB, bw, qx, qy, &c, &ux, &uy, &kx, &ky); if (c * 5 < n * 2 || n * 5 < c * 2 || (ic_absi(ux - cx - gx) <= 3 && ic_absi(uy - cy - gy) <= 3)) continue;
            int i = m < IC_TRK_TRY ? m++ : m - 1; for (; i > 0 && key[i - 1] > k; i--) { key[i] = key[i - 1]; at[i] = at[i - 1]; } key[i] = k; at[i] = q;
        }
        for (int i = 0; i < m; i++) { int c, ux, uy, kx, ky; ic_trk_at(DB, bw, at[i] % bw, at[i] / bw, &c, &ux, &uy, &kx, &ky);
            const float e = ic_trk_cost(&a, B, A, p, w, h, gx, gy, ux - IC_TRK_W / 2, uy - IC_TRK_W / 2, best) + 0.15f * (float)(key[i] >> 9) / (float)IC_TRK_R; if (e < best) { best = e; *ox = ux - cx; *oy = uy - cy; } }
        return best;
    }
    for (int r = 0; r <= IC_TRK_R && tried < IC_TRK_TRY; r++) for (int k = 0; k < (r ? 8 * r : 1) && tried < IC_TRK_TRY; k++) {   // nearest first, ring by ring
        const int e = r ? k / (2 * r) : 0, f = r ? k % (2 * r) : 0, dx = !r ? 0 : e == 0 ? -r + f : e == 1 ? r : e == 2 ? r - f : -r, dy = !r ? 0 : e == 0 ? -r : e == 1 ? -r + f : e == 2 ? r : r - f;
        const int qx = bx + dx, qy = by + dy; if (qx < 0 || qy < 0 || qx >= bw || qy >= bh || DB[2 * (qy * bw + qx)] <= 0) continue;
        int m, ux, uy, kx, ky; ic_trk_at(DB, bw, qx, qy, &m, &ux, &uy, &kx, &ky);
        if (m * 5 < n * 2 || n * 5 < m * 2) continue;                // (much larger or smaller: another thing)
        const int vx = ux - cx, vy = uy - cy;
        if (ic_absi(vx - gx) <= 3 && ic_absi(vy - gy) <= 3) continue;   // goes with what's behind it
        tried++;
        const float c = ic_trk_cost(&a, B, A, p, w, h, gx, gy, ux - IC_TRK_W / 2, uy - IC_TRK_W / 2, best) + 0.15f * (float)r / (float)IC_TRK_R;
        if (c < best) { best = c; *ox = vx; *oy = vy; }
    }
    return best;
}
IC_HD void ic_trk_match(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* tiles, const short* DA, const short* DB, short* out, int bw, int bh, int bx, int by, const unsigned* LA = 0, const unsigned* LB = 0, int cap = 0) {
    const int i = 2 * (by * bw + bx); out[i] = 0; out[i + 1] = 0;
    if (DA[i] <= 0) return;
    int vx = 0, vy = 0, rx = 0, ry = 0; const float c = ic_trk_best(A, B, p, w, h, tiles, 1, DA, DB, bw, bh, bx, by, &vx, &vy, LB, cap);
    if (c > IC_TRK_ACC + 0.1f) return;
    int n, cx, cy, hx, hy; ic_trk_at(DA, bw, bx, by, &n, &cx, &cy, &hx, &hy);
    const int qx = (cx + vx) >> 3, qy = (cy + vy) >> 3;
    if (ic_trk_best(B, A, p, w, h, tiles, -1, DB, DA, bw, bh, qx, qy, &rx, &ry, LA, cap) > 1.f || ic_absi(rx + vx) > 1 || ic_absi(ry + vy) > 1) return;   // its partner prefers another
    // to the pixel: the centres are rounded, and a turning thing's shifts a little
    const short* T = tiles + ((by / IC_TILE) * ic_tiles_w(bw) + bx / IC_TILE) * IC_TSTRIDE; const int gx = T[2], gy = T[3];
    ic_trkw a; if (!ic_trk_win(A, B, p, w, h, gx, gy, cx - IC_TRK_W / 2, cy - IC_TRK_W / 2, &a)) return;
    float best = 2.f; int wx = vx, wy = vy;
    for (int k = 0; k < 49; k++) {
        const int dx = k % 7 - 3, dy = k / 7 - 3; const float e = ic_trk_cost(&a, B, A, p, w, h, gx, gy, cx + vx + dx - IC_TRK_W / 2, cy + vy + dy - IC_TRK_W / 2, best) + 0.002f * (float)(dx * dx + dy * dy);
        if (e < best) { best = e; wx = vx + dx; wy = vy + dy; }
    }
    if (best > IC_TRK_ACC) return;
    // still over its old place (larger than its step): the field follows that
    if (ic_absi(wx - gx) < 2 * hx - 1 && ic_absi(wy - gy) < 2 * hy - 1) return;
    out[i] = (short)wx; out[i + 1] = (short)wy;
}
// distance from a pixel to the segment (ax, ay) + u (vx, vy), u in 0..1, less the box half size
IC_HD bool ic_trk_near(float x, float y, float ax, float ay, float vx, float vy, float hx, float hy) {
    float lo = 0.f, hi = 1.f; const float d[2] = {x - ax, y - ay}, v[2] = {vx, vy}, r[2] = {hx, hy};
    for (int k = 0; k < 2; k++) {                                    // the stretch of its way during which the box covers (x, y)
        if (ic_absf(v[k]) < 0.01f) { if (ic_absf(d[k]) > r[k]) return false; continue; }
        float a = (d[k] - r[k]) / v[k], b = (d[k] + r[k]) / v[k]; if (a > b) { const float t = a; a = b; b = t; }
        lo = ic_maxf(lo, a); hi = ic_minf(hi, b);
    }
    return lo <= hi;
}
IC_HD void ic_trk_tile(const short* V, const short* DA, short* tiles, int bw, int bh, int tx, int ty) {
    short* o = tiles + (ty * ic_tiles_w(bw) + tx) * IC_TSTRIDE + IC_TRK0; o[0] = 0; o[1] = 0; int n = 0; if (!V) return;
    const int TP = 8 * IC_TILE; const float mx = (float)(tx * TP) + 0.5f * (float)TP, my = (float)(ty * TP) + 0.5f * (float)TP;
    for (int by = ty * IC_TILE - IC_TRK_R - 3; by < ty * IC_TILE + IC_TILE + IC_TRK_R + 3 && n < IC_TRK; by++) {
        if (by < 0 || by >= bh) continue;
        for (int bx = tx * IC_TILE - IC_TRK_R - 3; bx < tx * IC_TILE + IC_TILE + IC_TRK_R + 3 && n < IC_TRK; bx++) {
            if (bx < 0 || bx >= bw) continue;
            const short* v = V + 2 * (by * bw + bx); if (!v[0] && !v[1]) continue;
            int m, cx, cy, hx, hy; ic_trk_at(DA, bw, bx, by, &m, &cx, &cy, &hx, &hy);
            const float r = 0.5f * (float)TP + 13.f;
            if (!ic_trk_near(mx, my, (float)cx, (float)cy, (float)v[0], (float)v[1], (float)hx + r, (float)hy + r)) continue;
            short* q = o + 2 + 6 * n; q[0] = (short)cx; q[1] = (short)cy; q[2] = v[0]; q[3] = v[1]; q[4] = (short)hx; q[5] = (short)hy; n++;
        }
    }
    o[0] = (short)n;
}
struct ic_trk { int n; float gx, gy, ax[IC_TRK], ay[IC_TRK], vx[IC_TRK], vy[IC_TRK], hx[IC_TRK], hy[IC_TRK]; };
// the small things whose way passes this quad (also a little beside it: the field round them is unsure, see ic_trk_apply)
IC_HD void ic_trk_init(ic_trk* o, const short* fab, int bw, int bh, int qx, int qy) {
    const short* T = ic_tiles_of(fab, bw, bh) + ((qy / (4 * IC_TILE)) * ic_tiles_w(bw) + (qx / (4 * IC_TILE))) * IC_TSTRIDE; const short* q = T + IC_TRK0;
    o->n = 0; if (q[0] <= 0) return;
    o->gx = (float)T[2]; o->gy = (float)T[3];
    for (int k = 0; k < q[0] && k < IC_TRK; k++) {
        const short* e = q + 2 + 6 * k;
        if (!ic_trk_near(2.f * qx + 0.5f, 2.f * qy + 0.5f, (float)e[0], (float)e[1], (float)e[2], (float)e[3], (float)e[4] + 13.f, (float)e[5] + 13.f)) continue;
        const int i = o->n++; o->ax[i] = (float)e[0]; o->ay[i] = (float)e[1]; o->vx[i] = (float)e[2]; o->vy[i] = (float)e[3]; o->hx[i] = (float)e[4]; o->hy[i] = (float)e[5];
    }
}
IC_HD bool ic_trk_any(const short* fab, int bw, int bh, int qx, int qy) {
    const short* q = ic_tiles_of(fab, bw, bh) + ((qy / (4 * IC_TILE)) * ic_tiles_w(bw) + (qx / (4 * IC_TILE))) * IC_TSTRIDE + IC_TRK0;
    for (int k = 0; k < q[0] && k < IC_TRK; k++) { const short* e = q + 2 + 6 * k;
        if (ic_trk_near(2.f * qx + 0.5f, 2.f * qy + 0.5f, (float)e[0], (float)e[1], (float)e[2], (float)e[3], (float)e[4] + 13.f, (float)e[5] + 13.f)) return true; }
    return false;
}
// 1 inside a box of half size (hx, hy) + in, down to 0 at + out
IC_HD float ic_trk_box(float x, float y, float cx, float cy, float hx, float hy, float in, float out) {
    const float d = ic_maxf(ic_absf(x - cx) - hx, ic_absf(y - cy) - hy); return ic_clampf((out - d) / (out - in), 0.f, 1.f);
}
// how much pixel (x, y) of S is the thing in the box round (cx, cy): what's behind doesn't explain it
IC_HD float ic_trk_m(const ic_u8* S, const ic_u8* O, int p, int w, int h, float x, float y, float gx, float gy, float cx, float cy, float hx, float hy) {
    const float b = ic_trk_box(x, y, cx, cy, hx, hy, 1.f, 4.f); if (b <= 0.f) return 0.f;
    float e = ic_absf(ic_bilin(S, p, w, h, x, y) - ic_bilin(O, p, w, h, x + gx, y + gy));
    if (e < 16.f) {
        const int cw = w / 2, ch = h / 2; const ic_u8* Su = S + (long long)p * h; const ic_u8* Ou = O + (long long)p * h;
        for (int c = 0; c < 2; c++) e = ic_maxf(e, 2.f * ic_absf(ic_bilinUV(Su, p, cw, ch, 0.5f * x, 0.5f * y, c) - ic_bilinUV(Ou, p, cw, ch, 0.5f * (x + gx), 0.5f * (y + gy), c)));
    }
    return b * ic_clampf((e - 6.f) * 0.1f, 0.f, 1.f);
}
IC_HD void ic_trk_apply(const ic_trk* o, const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, int p, int w, int h, int qx, int qy, float t, float* yv, float* cv) {
    const float s = 1.f - t, gx = o->gx, gy = o->gy; const int cw = w / 2, ch = h / 2;
    float kc = 0.f, wac = 0.f, ko = 0.f, wo = 0.f, odx = 0.f, ody = 0.f, ovx = 0.f, ovy = 0.f;
    for (int i = 0; i < 4; i++) {
        const float x = (float)(2 * qx + (i & 1)), y = (float)(2 * qy + (i >> 1)), xa = x - t * gx, ya = y - t * gy, xb = x + s * gx, yb = y + s * gy;
        // behind: round its place in A and in B the field is unsure (its own blocks) - there the area's motion, from the frame(s) that
        // don't show the thing at this spot
        float kb = 0.f, oa = 0.f, ob = 0.f;
        for (int k = 0; k < o->n; k++) {
            const float bx = o->ax[k] + o->vx[k], by = o->ay[k] + o->vy[k];
            kb = ic_maxf(kb, ic_maxf(ic_trk_box(xa, ya, o->ax[k], o->ay[k], o->hx[k], o->hy[k], 3.f, 13.f), ic_trk_box(xb, yb, bx, by, o->hx[k], o->hy[k], 3.f, 13.f)));
            oa = ic_maxf(oa, ic_trk_m(A, B, p, w, h, xa, ya, gx, gy, o->ax[k], o->ay[k], o->hx[k], o->hy[k])); ob = ic_maxf(ob, ic_trk_m(B, A, p, w, h, xb, yb, -gx, -gy, bx, by, o->hx[k], o->hy[k]));
        }
        if (kb > 0.f) {
            const float wa = ic_maxf(s, 0.01f) * (1.01f - oa), wb = ic_maxf(t, 0.01f) * (1.01f - ob), a = wa / (wa + wb);
            yv[i] += kb * (a * ic_bilin(A, p, w, h, xa, ya) + (1.f - a) * ic_bilin(B, p, w, h, xb, yb) - yv[i]); kc += kb; wac += kb * a;
        }
        // the thing: A's view moved t of the way, B's (1 - t) back - as much of each as its time
        for (int k = 0; k < o->n; k++) {
            const float dx = t * o->vx[k], dy = t * o->vy[k], ax = x - dx, ay = y - dy, bx = x + s * o->vx[k], by = y + s * o->vy[k];
            const float mA = ic_trk_m(A, B, p, w, h, ax, ay, gx, gy, o->ax[k], o->ay[k], o->hx[k], o->hy[k]), mB = ic_trk_m(B, A, p, w, h, bx, by, -gx, -gy, o->ax[k] + o->vx[k], o->ay[k] + o->vy[k], o->hx[k], o->hy[k]);
            const float wa = s * mA, wb = t * mB, c = wa + wb; if (c <= 0.f) continue;
            yv[i] += c * ((wa * ic_bilin(A, p, w, h, ax, ay) + wb * ic_bilin(B, p, w, h, bx, by)) / c - yv[i]);
            ko += c; wo += wa; odx += c * dx; ody += c * dy; ovx += c * o->vx[k]; ovy += c * o->vy[k];
        }
    }
    if (kc > 0.f) {                                                 // colour follows brightness
        const float a = wac / kc, k = 0.25f * kc;
        for (int c = 0; c < 2; c++) cv[c] += k * (a * ic_bilinUV(Auv, p, cw, ch, (float)qx - 0.5f * t * gx, (float)qy - 0.5f * t * gy, c) + (1.f - a) * ic_bilinUV(Buv, p, cw, ch, (float)qx + 0.5f * s * gx, (float)qy + 0.5f * s * gy, c) - cv[c]);
    }
    if (ko > 0.f) {
        const float a = wo / ko, dx = odx / ko, dy = ody / ko, vx = ovx / ko, vy = ovy / ko, k = ic_minf(1.f, 0.25f * ko);
        for (int c = 0; c < 2; c++) cv[c] += k * (a * ic_bilinUV(Auv, p, cw, ch, (float)qx - 0.5f * dx, (float)qy - 0.5f * dy, c) + (1.f - a) * ic_bilinUV(Buv, p, cw, ch, (float)qx + 0.5f * (vx - dx), (float)qy + 0.5f * (vy - dy), c) - cv[c]);
    }
}
#ifndef IC_PDBG_OBJ
#define IC_PDBG_OBJ 0
#endif
#ifndef IC_BND_SMK
#define IC_BND_SMK 0.f
#endif
#ifndef IC_HUD_EDGE
#define IC_HUD_EDGE 1
#endif
#ifndef IC_X_STQSMK
#define IC_X_STQSMK 1   // "Never show blocks" smoothing (a fast moment): no still quads - in a fast turn the dark gaps of a changing effect
                         // (spikes, sparks) matched in place and stood still as sharp dark specks inside the streak
#endif
// ---- plan and draw (Smart Blur). Drawing a quad is two jobs: working out how it moves (per-pixel motion, the camera's turn, what
// stands still, how far the smoothed motion is trusted ...), which depends only on the pair of frames, and taking the samples along it,
// which depends on the shutter. Done together, every GPU thread carried both jobs' registers (255, all there are: two groups of threads
// per scheduler, waiting for memory most of the time), and a pair shared by two output frames was worked out twice. So:
//   ic_plan_quad   once per pair: 16 floats per quad (IC_PLAN), kept while the pair is in use
//   ic_draw_quad   per output frame: reads them and samples - nine quads in ten
//   ic_synth_quad  everything else (a small thing flying by, two motions meeting, an overlay or the pointer in reach), as before
// The plan is ic_synth_quad's own code up to where the samples start, so both draw the same picture, bit for bit.
//   [0..2] its motion (px, A -> B) and the length of the longer of the two estimates   [3] first layer that shows
//   [4 + 3k ..] three more layers, each the picture moved along another motion, mixed over what's before: how much, x, y
//      k = 0 where the motion isn't trusted: the smoothed one   1 where neighbours scatter: the smoothed one   2 the jump guard's
//   [13] unsmoothed, and the two estimates agree within 1 px (streak copies may be used)
//   [15] 1 plain, 5 follows the camera's turn; 0, 3, 4: ic_synth_quad (and why: motion edge or a change in place, pointer, dragged object)
#define IC_PLAN 16
#ifndef IC_SAME2
#define IC_SAME2 3.f                                       // two motions that bring the same picture (levels)
#endif
IC_HD bool ic_streak(const ic_sublist* sl, int vert, int k) { const int i = (vert ? 5 : 0) + k - 1; return sl->sA[i] && sl->sB[i]; }
// ---- where the picture moves as one. Between two frames of a 240, 360 or 480 fps clip nearly all of it does: a few pixels, the same in every
// block around. Nothing the plan weighs there - edges of motion, lost blocks, small things flying by, one estimate against the other - can
// come out any way but one, so such a block is marked once and its quads are planned with its motion alone. A block is calm when, in the 7x7
// blocks round it (as far as any of those questions look, and as far as the picture under it comes from), both fields agree within what
// counts as one motion everywhere (1 px, or a tenth of the speed), the search is sure of all it found, and no small thing passes.
IC_HD void ic_calm_block(const short* fab, const short* fba, const ic_u8* cA, const ic_u8* cB, int bw, int bh, ic_u8* out, int bx, int by) {
    const int i = by * bw + bx; out[i] = 0;
    int lx = 1 << 20, hx = -(1 << 20), ly = lx, hy = hx;
    for (int dy = -3; dy <= 3; dy++) for (int dx = -3; dx <= 3; dx++) {
        const int k = ic_clampi(by + dy, 0, bh - 1) * bw + ic_clampi(bx + dx, 0, bw - 1);
        if (dy >= -1 && dy <= 1 && dx >= -1 && dx <= 1 && (cA[k] != 255 || cB[k] != 255)) return;
        const int ux = fab[2 * k], uy = fab[2 * k + 1], vx = -fba[2 * k], vy = -fba[2 * k + 1];
        lx = ic_min2(lx, ic_min2(ux, vx)); hx = ic_max2i(hx, ic_max2i(ux, vx)); ly = ic_min2(ly, ic_min2(uy, vy)); hy = ic_max2i(hy, ic_max2i(uy, vy));
    }
    const int m = ic_max2i(ic_max2i(ic_absi(lx), ic_absi(hx)), ic_max2i(ic_absi(ly), ic_absi(hy))), tol = ic_max2i(1, m / 10);
    if (hx - lx > tol || hy - ly > tol) return;
    const short* T = ic_tiles_of(fab, bw, bh) + ((by / IC_TILE) * ic_tiles_w(bw) + bx / IC_TILE) * IC_TSTRIDE;
    if (T[0] > 0) {
        const float gx = (float)T[2], gy = (float)T[3];
        for (int k = 0; k < T[0] && k < IC_TCAND; k++) {             // (ic_obj_probe)
            const float vx = k ? (float)T[2 + 2 * k] : (float)fab[2 * i], vy = k ? (float)T[3 + 2 * k] : (float)fab[2 * i + 1], tl = ic_obj_tol(vx, vy, gx, gy);
            if (ic_absf(vx - gx) > tl || ic_absf(vy - gy) > tl) return;
        }
        ic_objl o; ic_objl_init(&o, fab, fba, bw, bh, bx * 4 + 2, by * 4 + 2, true); if (o.n > 0) return;
    }
    const short* q = T + IC_TRK0;
    for (int k = 0; k < q[0] && k < IC_TRK; k++) { const short* e = q + 2 + 6 * k;
        if (ic_trk_near((float)(8 * bx) + 3.5f, (float)(8 * by) + 3.5f, (float)e[0], (float)e[1], (float)e[2], (float)e[3], (float)e[4] + 19.f, (float)e[5] + 19.f)) return; }
    out[i] = m <= 16 ? 2 : 1;                                        // 2: and so does the picture wherever it comes from (ic_side_k)
}
// why a quad has no plan (the full kernel's work, or interp_lite.h's): 0 other, 3 the pointer, 4 dragged, 6 what's there moves on its own, 7 something flies by, 8 a small thing is followed
// there, 9 by the picture's edge, 10 its blocks don't agree, 11 fades in place, 12 between two motions, 13 as 6, flying (a casing). Which of them interp_lite.h draws at least as well (measured: test/fps_matrix),
// at up to 100 fps and above - there a pair's motion is short, and what moves on its own better found pixel by pixel
#ifndef IC_LITE_LOW
#define IC_LITE_LOW (1 << 6 | 1 << 7 | 1 << 9)
#define IC_LITE_HIGH (1 << 7 | 1 << 9)
#endif
#define IC_SLIM(c, k) do { if (PLAN && (c)) { pl[15] = (float)(k); return (k); } } while (0)
#ifndef IC_X_CTOP
#define IC_X_CTOP 4
#endif
#ifndef IC_ACROSS
#define IC_ACROSS 1
#endif
#ifndef IC_CLEAR
#define IC_CLEAR 1
#endif
#ifndef IC_PLANSEL
#define IC_PLANSEL 1
#endif
template <bool PLAN> IC_HD int ic_synth_quad_t(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh,
                         int cut, const ic_sublist* sl, float* accY, float* accUV, int qx, int qy,
                         const ic_curpair* cp, const ic_u8* spA, const ic_u8* spB, const ic_u8* bg, float* pl = 0) {
    const ic_u8* Auv = A + p * h; const ic_u8* Buv = B + p * h; const ic_u8* BGuv = bg ? bg + p * h : 0;
    float cxp = 2.f * qx + 0.5f, cyp = 2.f * qy + 0.5f;            // quad centre in luma pixels
    float lx = 2.f * qx + 0.5f, ly = 2.f * qy + 0.5f;              // chroma sample position in luma pixels
    const float smk = IC_X_OWNHARD && !cut ? ic_smk_at(sl, bw, bh, cxp, cyp) : sl->smk;
    const float ownK = IC_X_OWNMIX && !cut && sl->own ? 1.f - ic_conf_at((const ic_u8*)sl->own, bw, bh, cxp, cyp) : 1.f;   // 0: something verified to move on its own - nothing of the picture's smoothed motion is mixed in
    float v1x = 0, v1y = 0, v2x = 0, v2y = 0;
    bool camQ = false;                                                // follows the camera turn: drawn from the turn (ic_warp_cam)
    const int calm = PLAN && sl->calm && smk <= 0.f && !sl->drag ? ((const ic_u8*)sl->calm)[ic_min2(qy >> 2, bh - 1) * bw + ic_min2(qx >> 2, bw - 1)] : 0;
    if (calm) {
        ic_vec(fab, bw, bh, cxp, cyp, &v1x, &v1y); ic_vec(fba, bw, bh, cxp, cyp, &v2x, &v2y); v2x = -v2x; v2y = -v2y;
        camQ = ic_cam_quad(sl, A, B, p, w, h, fab, fba, bw, bh, cxp, cyp, &v1x, &v1y, &v2x, &v2y);
    } else if (!cut && sl->camB && ic_cam_quad(sl, A, B, p, w, h, fab, fba, bw, bh, cxp, cyp, &v1x, &v1y, &v2x, &v2y)) camQ = true;   // (follows the turn: nothing else is looked for)
    else if (!cut) { ic_vec(fab, bw, bh, cxp, cyp, &v1x, &v1y); ic_vec(fba, bw, bh, cxp, cyp, &v2x, &v2y); v2x = -v2x; v2y = -v2y;
                if (sl->hq && IC_PERPX && sl->edge > 1 && smk < 1.f) {     // per-pixel motion (auto blur): edge-aware, see ic_vec_jb
                    // per moment: full where the motion is calm enough for edges to matter, fading out as a fast turn takes over
                    // (there the smooth turn matters more than keeping each edge's own motion - kept, it fought the streak)
                    float jx1, jy1, jx2, jy2; const float kj = 1.f - smk;
                    ic_vec_jb(A, p, w, h, fab, bw, bh, cxp, cyp, &jx1, &jy1);
                    ic_vec_jb(B, p, w, h, fba, bw, bh, cxp, cyp, &jx2, &jy2); jx2 = -jx2; jy2 = -jy2;
                    v1x += kj * (jx1 - v1x); v1y += kj * (jy1 - v1y); v2x += kj * (jx2 - v2x); v2y += kj * (jy2 - v2y);
                }
                if (!sl->hq || sl->edge > 0) {   // ("Never show blocks": the per-quad pick fades out with the smoothing - a hard pick per 2x2 quad, jumping between
                    // candidates inside a fast streak, drew dark specks with jagged edges along it)
                    const float p1x = v1x, p1y = v1y, p2x = v2x, p2y = v2y, ks = smk;
                    if (ks < 1.f) { ic_vec_pick(A, B, Auv, Buv, p, w, h, fab, bw, bh, qx, qy, 1.f, &v1x, &v1y); ic_vec_pick(A, B, Auv, Buv, p, w, h, fba, bw, bh, qx, qy, -1.f, &v2x, &v2y); }
                    if (ks > 0.f) { v1x += ks * (p1x - v1x); v1y += ks * (p1y - v1y); v2x += ks * (p2x - v2x); v2y += ks * (p2y - v2y); }
                }
                camQ = ic_cam_quad(sl, A, B, p, w, h, fab, fba, bw, bh, cxp, cyp, &v1x, &v1y, &v2x, &v2y);   // (last: the turn, where it holds, over the picks)
            }
    const bool drg = !cut && ic_in_drag(sl, qx, qy);                  // dragged object in reach: its exact shift (ic_warp_drag)
    IC_SLIM(drg, 4);
    const ic_u8* dM = drg ? (const ic_u8*)(unsigned long long)sl->dmask : 0;
    if (smk > 0.f && !cut && !camQ) {                           // "Never show blocks": one motion here, not two to choose between
        const float mx_ = 0.5f * (v1x + v2x), my_ = 0.5f * (v1y + v2y), k_ = smk;
        v1x += k_ * (mx_ - v1x); v1y += k_ * (my_ - v1y); v2x += k_ * (mx_ - v2x); v2y += k_ * (my_ - v2y);
    }
    if (drg) { v1x = v2x = sl->dgx; v1y = v2y = sl->dgy; }
    // (not in a fast moment: a still spot there is the dark gap of a changing effect, it stood as specks)
    const bool stq = !cut && !drg && !(IC_X_STQSMK && smk >= 0.25f) && ic_static_quad(A, B, p, w, h, qx, qy, v1x, v1y, v2x, v2y, fab, bw, bh);   // unchanged in both frames: still, taken as it is
    // a sharp still edge in front of motion: all four pixels the same in both frames, at least one on a strong edge (a letter's
    // stroke, the crosshair's arm, a HUD digit), while the motion found here moves. Moving content can't keep a sharp edge on the
    // same pixels in both frames; a HUD can. Taken as it is - text and crosshairs the overlay detection missed stay crisp
    bool hudq = false;
    if (!cut && !drg && !stq && IC_HUD_EDGE && ic_maxf(ic_maxf(ic_absf(v1x), ic_absf(v1y)), ic_maxf(ic_absf(v2x), ic_absf(v2y))) >= 3.f) {
        bool same = true; int edge = 0;
        for (int i = 0; i < 4 && same; i++) {
            const int x = ic_clampi(2 * qx + (i & 1), 0, w - 2), y = ic_clampi(2 * qy + (i >> 1), 0, h - 2); const long long o = (long long)y * p + x;
            same = ic_absi((int)A[o] - (int)B[o]) <= 5;
            const int g = ic_absi((int)A[o + 1] - (int)A[o]) > ic_absi((int)A[o + p] - (int)A[o]) ? ic_absi((int)A[o + 1] - (int)A[o]) : ic_absi((int)A[o + p] - (int)A[o]);
            edge = g > edge ? g : edge;
        }
        // and the motion doesn't explain those pixels just as well: an edge sliding along itself (a cone's side as the view
        // moves up it) also keeps its pixels - left in place it stood as dotted lines on the moving thing
        if (same && edge >= 40) {
            const float mx = 0.5f * (v1x + v2x), my = 0.5f * (v1y + v2y); int unexpl = 0;
            for (int i = 0; i < 4; i++) {
                const float x = (float)(2 * qx + (i & 1)), y = (float)(2 * qy + (i >> 1));
                unexpl += ic_absf(ic_bilin(A, p, w, h, x, y) - ic_bilin(B, p, w, h, x + mx, y + my)) > 16.f;
            }
            hudq = unexpl >= 2 && !ic_passes(A, B, p, w, h, 2.f * qx + 0.5f, 2.f * qy + 0.5f, v1x, v1y) && !ic_passes(A, B, p, w, h, 2.f * qx + 0.5f, 2.f * qy + 0.5f, v2x, v2y);
        }
    }
    if (stq || hudq) { v1x = v1y = v2x = v2y = 0.f; camQ = false; }
#ifndef IC_NO_OBMC
#ifndef IC_OBMC_CONF
#define IC_OBMC_CONF 0.6f
#endif
    // the motions around disagree AND the search isn't sure of them (low confidence: lost at speed, repeating texture). A clean
    // edge between two well-found motions (a dragged window, a gun) keeps the occlusion-aware warps, which draw it sharp
    const int objQ = IC_OBJ_PROBE && !cut && !calm && sl->hq && smk <= 0.f && !drg ? ic_obj_probe(A, B, p, w, h, fab, fba, bw, bh, qx, qy, cxp, cyp, v1x, v1y, v2x, v2y) : 0;
    const bool obm = !cut && !calm && !drg && !stq && !camQ && !objQ && ic_local_kinds(fab, fba, bw, bh, cxp, cyp) >= 3 &&
                     (!sl->confA || !sl->confB || ic_conf_at((const ic_u8*)sl->confA, bw, bh, cxp, cyp) < IC_OBMC_CONF || ic_conf_at((const ic_u8*)sl->confB, bw, bh, cxp, cyp) < IC_OBMC_CONF);
#else
    const bool obm = false;
#endif
    IC_SLIM(objQ && !IC_PLANSEL, objQ > 1 ? 13 : 6);
    ic_obmc obq; obq.n = 0;
    // high quality: this pixel's two estimates + the distinct motions of its tile neighbourhood (>= 2 px apart)
    float kvx[IC_TCAND + 8], kvy[IC_TCAND + 8]; int nk = 0; float mvMax = 0;
#ifndef IC_X_LOCAL
#define IC_X_LOCAL 1
#endif
    if (!cut && !calm && sl->hq && !drg && (!stq || objQ) && (objQ || !(IC_X_LOCAL && ic_local_smooth(fab, fba, bw, bh, cxp, cyp)))) {
        const short* T = ic_tiles_of(fab, bw, bh) + ((qy / (4 * IC_TILE)) * ic_tiles_w(bw) + (qx / (4 * IC_TILE))) * IC_TSTRIDE;
        float all[2 * (IC_TCAND + 2 + 6)]; int na = 0;
        all[na++] = v1x; all[na++] = v1y; all[na++] = v2x; all[na++] = v2y;
        for (int k = 0; k < T[0] && k < IC_TCAND; k++) { all[na++] = (float)T[2 + 2 * k]; all[na++] = (float)T[3 + 2 * k]; }
        {   // the strongest two candidates of the tiles beside this quad's nearest tile borders (one across, one down, one diagonal):
            // a motion one tile had and its neighbour didn't made a square edge right on the border across the streak
            const int TQ = 4 * IC_TILE, ntw = ic_tiles_w(bw), nth = (bh + IC_TILE - 1) / IC_TILE, tx = qx / TQ, ty = qy / TQ;
            const int ox = (qx % TQ) < TQ / 2 ? -1 : 1, oy = (qy % TQ) < TQ / 2 ? -1 : 1;
            const int nbs[3][2] = {{ox, 0}, {0, oy}, {ox, oy}};
            for (int j = 0; j < 3; j++) {
                const int nx = tx + nbs[j][0], ny = ty + nbs[j][1];
                if (nx < 0 || ny < 0 || nx >= ntw || ny >= nth) continue;
                const short* U = ic_tiles_of(fab, bw, bh) + (ny * ntw + nx) * IC_TSTRIDE;
                for (int k = 0; k < U[0] && k < 2; k++) { all[na++] = (float)U[2 + 2 * k]; all[na++] = (float)U[3 + 2 * k]; }
            }
        }
        for (int a = 0; a < na; a += 2) {
            int d = 0; for (; d < nk; d++) { const float tol = ic_mv_tol(kvx[d], kvy[d], all[a], all[a + 1]); if (ic_absf(kvx[d] - all[a]) <= tol && ic_absf(kvy[d] - all[a + 1]) <= tol) break; }
            if (d == nk) { kvx[nk] = all[a]; kvy[nk] = all[a + 1]; nk++; }
            float m = all[a] * all[a] + all[a + 1] * all[a + 1]; mvMax = m > mvMax ? m : mvMax;
        }
    }
    bool boundary = nk >= 2 && (smk <= IC_BND_SMK || objQ);         // (any smoothing - a fast moment or its ease-out: no per-quad picking, it drew blocks)                      // ("Never show blocks": no per-quad picking between motions)
#ifdef IC_X_NOBND
    boundary = false;
#endif
    // the cursor only matters to samples that can reach it (within the fastest motion here): elsewhere skip its per-sample checks
    const ic_curpair* cpw = 0;
    if (cp && (cp->a.vis || cp->b.vis)) {
        float m1 = v1x * v1x + v1y * v1y, m2 = v2x * v2x + v2y * v2y, mm = m1 > m2 ? m1 : m2; mm = mm > mvMax ? mm : mvMax;
        float R = ic_sqrtf(mm) + 3.f;
        for (int k = 0; k < 2 && !cpw; k++) {
            const ic_cursor& c = k ? cp->b : cp->a;
            if (c.vis && cxp + 1.5f + R >= c.x && cxp - 1.5f - R <= c.x + (float)c.sw && cyp + 1.5f + R >= c.y && cyp - 1.5f - R <= c.y + (float)c.sh) cpw = cp;
        }
    }
    IC_SLIM(cpw != 0, 3);
    // which of the motions round here ever count (ic_sel_prune): found once for the pair, for every output frame that draws it. One left: one motion
    if (PLAN && IC_PLANSEL) { pl[1] = 0.f;
        if (boundary && nk > 2 && !camQ && !obm && sl->step > 0.f && mvMax >= 256.f) {
            float ox[IC_TCAND + 8], oy[IC_TCAND + 8]; for (int k = 0; k < nk; k++) { ox[k] = kvx[k]; oy[k] = kvy[k]; }
            const int n0 = nk; nk = ic_sel_prune(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, 0.f, 1.f, kvx, kvy, nk, fab, fba, bw, bh, 0, spA, spB);
            unsigned m = 0; for (int k = 0, j = 0; k < n0 && j < nk; k++) if (ox[k] == kvx[j] && oy[k] == kvy[j]) { m |= 1u << k; j++; }
            pl[1] = (float)m; } }
    IC_SLIM(objQ, objQ > 1 ? 13 : 6);
    ic_occ occ; occ.fab = fab; occ.fba = fba; occ.bw = bw; occ.bh = bh; occ.w = w; occ.h = h;
    const ic_u8 *wA = A, *wB = B, *wAuv = Auv, *wBuv = Buv;         // what the warps read: the frames, or their streak copies
    // motion confidence fallback (ic_conf_block): not with the pointer around (the plain mix would show its painted copies), not
    // at occlusion boundaries (two motions, one side legitimately unmatched - handled by the occlusion-aware warps)
    ic_cf cfq; cfq.c = cfq.cmax = 1.f; if (!calm) ic_cf_init(&cfq, sl, A, B, Auv, Buv, p, w, h, bw, bh, qx, qy, fab);
    bool cfOn = false;                                              // set below, once the pointer's reach is known
    #define IC_WARP0(tt, yv, cv) do { if (jrK >= 1.f) {} else if (cover) ic_warp_lean_e(coq.A, coq.B, coq.Auv, coq.Buv, p, w, h, qx, qy, (tt), coq.vx, coq.vy, (yv), (cv), 1.f, 1.f, true); else if (camF && ic_warp_cam(sl, wA, wB, wAuv, wBuv, fab, fba, bw, bh, p, w, h, qx, qy, (tt), (yv), (cv), true)) {} else if (drg) ic_warp_drag(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, (tt), sl->dgx, sl->dgy, dM, cp, spA, spB, (yv), (cv)); else if (obm && !cpw && obq.n) { ic_warp_obmc(&obq, wA, wB, wAuv, wBuv, p, w, h, qx, qy, (tt), (yv), (cv), true); if (cfOn) ic_cf_mix(&cfq, (tt), (yv), (cv), true); if (coK > 0.f) ic_cf_mix(&coq, (tt), (yv), (cv), true); } else if (boundary) { ic_warp_sel(wA, wB, wAuv, wBuv, bg, BGuv, p, w, h, qx, qy, (tt), kvx, kvy, nk, fab, fba, bw, bh, cpw, spA, spB, (yv), (cv)); if (coK > 0.f) ic_cf_mix(&coq, (tt), (yv), (cv), true); } \
                                     else { ic_warp_at(wA, wB, wAuv, wBuv, bg, BGuv, p, w, h, qx, qy, (tt), v1x, v1y, v2x, v2y, cpw, spA, spB, (yv), (cv), &occ); IC_CAMDBG_PAINT(yv); if (cfOn) ic_cf_mix(&cfq, (tt), (yv), (cv), true); if (coK > 0.f) ic_cf_mix(&coq, (tt), (yv), (cv), true); } } while (0)
    #define IC_WARP(tt, yv, cv) do { IC_WARP0((tt), (yv), (cv)); if (jrK >= 1.f) ic_warp_lean_e(A, B, Auv, Buv, p, w, h, qx, qy, (tt), jvx, jvy, (yv), (cv), 1.f, 1.f, true); else if (jrK > 0.f) { float sy_[4], sc_[2]; \
        ic_warp_lean_e(A, B, Auv, Buv, p, w, h, qx, qy, (tt), jvx, jvy, sy_, sc_, 1.f, 1.f, true); \
        for (int i_ = 0; i_ < 4; i_++) (yv)[i_] += jrK * (sy_[i_] - (yv)[i_]); (cv)[0] += jrK * (sc_[0] - (cv)[0]); (cv)[1] += jrK * (sc_[1] - (cv)[1]); } \
        if (objL.n > 0) ic_objl_apply(&objL, A, B, Auv, Buv, p, w, h, qx, qy, (tt), (yv), (cv)); \
        if (trk.n > 0) ic_trk_apply(&trk, A, B, Auv, Buv, p, w, h, qx, qy, (tt), (yv), (cv)); } while (0)
    ic_objl objL; objL.n = 0;
    if (IC_OBJ_LAYER && !cut && !calm && !drg && !cpw && smk <= 0.f) {   // (also over the turn and near the HUD: recorded mouse moves turn the
                                                                         //  camera model on almost everywhere; the HUD is put back sharp afterwards)
        // Never reintroduce an unsmoothed field during a camera turn.
        bool quiet=sl->hq && ic_maxf(ic_absf(sl->gvx),ic_absf(sl->gvy))<4.f;
        ic_objl_init(&objL, fab, fba, bw, bh, qx, qy, quiet);
        objL.each = !sl->hq; if(objL.n>0) ic_obj_paths(&objL,qx,qy,sl,w,h);
        if (objL.n > 0) ic_objl_curve(&objL, (const short*)sl->fP, (const short*)sl->fN, qx, qy, sl->ea, sl->eb); }
    ic_trk trk; trk.n = 0; if (IC_OBJ_LAYER && !cut && !calm && !drg && !cpw && sl->hq) ic_trk_init(&trk, fab, bw, bh, qx, qy);   // small things passing here
    IC_SLIM(objL.n > 0 || trk.n > 0, trk.n > 0 ? 8 : 7);
    if (PLAN && IC_PLANSEL && boundary && nk == 1 && pl[1] > 0.f) { boundary = false; v1x = v2x = kvx[0]; v1y = v2y = kvy[0]; cfq.c = cfq.cmax = 1.f; }
    float ay[4], ac[2];
    for (int i = 0; i < 4; i++) ay[i] = 0; ac[0] = ac[1] = 0;
    const int lin = sl->lin;
    #define IC_L(v) (lin ? ic_lin((v), lin) : (v))
    // which entries' cursor paths come near this quad (checked once, not per sample and value)
    unsigned long long curNear = 0;
    if (!PLAN) for (int j = 0; j < sl->n; j++) {
        const ic_cursor& a = sl->c0[j]; const ic_cursor& b = sl->c1[j];
        bool va = a.vis && sl->s0[j], vb = b.vis && sl->s1[j];
        if (!va && !vb) continue;
        const ic_cursor& p0 = va ? a : b; const ic_cursor& p1 = vb ? b : a;
        float bx0 = (p0.x < p1.x ? p0.x : p1.x) - 2.f, by0 = (p0.y < p1.y ? p0.y : p1.y) - 2.f;
        float bx1 = (p0.x > p1.x ? p0.x : p1.x) + (float)(p0.sw > p1.sw ? p0.sw : p1.sw) + 2.f, by1 = (p0.y > p1.y ? p0.y : p1.y) + (float)(p0.sh > p1.sh ? p0.sh : p1.sh) + 2.f;
        if (cxp + 1.5f >= bx0 && cxp - 1.5f <= bx1 && cyp + 1.5f >= by0 && cyp - 1.5f <= by1) curNear |= 1ull << j;
    }
    cfOn = cfq.c < 1.f && !drg && !curNear && !cpw && !stq && !objQ;   // (a small thing passing: the candidates' warps move it)
#ifdef IC_CF_NOBOTH
    if (cfOn && (ic_absf(v1x - v2x) > 1.f || ic_absf(v1y - v2y) > 1.f)) cfOn = false;
#endif
    if (cfOn && (ic_absf(v1x - v2x) > 1.f || ic_absf(v1y - v2y) > 1.f)) {   // two motions here: an occlusion edge has one side
        cfq.c = cfq.cmax; cfOn = cfq.c < 1.f;                          // legitimately unmatched (the occlusion-aware warps handle it) -
    }                                                                 // only where both fail (nothing matches: a sudden change) the fallback
    const bool camF = camQ && !drg && !curNear && !cpw;   // the turn, exactly (ic_warp_cam)
    // ---- coherence prior: where the motion found around this pixel is scattered - neighbouring blocks each matched something
    // different (a look-alike, a repeated texture, a fast blurry swing the search lost) - every choice made per block or per quad
    // (the picks, the two-motion selection) puts a sharp-edged patch of a differently moved picture next to the one beside it:
    // squares. Real motion is smooth almost everywhere, so there the result is blended toward the smoothed motion field
    // (confidence-weighted, ic_smooth_block), as far as the scatter goes. Matching errors can't referee this: in blurred, fast
    // footage the scattered look-alikes often match A -> B better than the true motion does, so they'd keep winning. The scatter
    // measure changes continuously across the picture (bilinear field samples on a ring), so the blend can't form an edge itself.
    float coK = 0.f; ic_cf coq; coq.c = 1.f; coq.cmax = 1.f; coq.ks = 1.f;
#ifndef IC_X_COT0
#define IC_X_COT0 0.5f
#endif
#ifndef IC_X_COTS
#define IC_X_COTS 1.f
#endif
#ifndef IC_X_NOCO
    if (!cut && !calm && !drg && !stq && !objQ && !camQ && !curNear && !cpw && sl->smA && sl->smB) {
#else
    if (false) {
#endif
        float vcx, vcy; ic_vec(fab, bw, bh, cxp, cyp, &vcx, &vcy);
        const float tol = ic_mv_tol(vcx, vcy, v2x, v2y);
        float dmax = ic_absf(v1x - v2x) > ic_absf(v1y - v2y) ? ic_absf(v1x - v2x) : ic_absf(v1y - v2y);   // the two directions disagree
        const float rr = 12.f, cs[8] = {1.f, .7071f, 0.f, -.7071f, -1.f, -.7071f, 0.f, .7071f};
        for (int k = 0; k < 8; k++) {
            float ux, uy; ic_vec(fab, bw, bh, cxp + rr * cs[k], cyp + rr * cs[(k + 2) & 7], &ux, &uy);
            float d = ic_absf(ux - vcx) > ic_absf(uy - vcy) ? ic_absf(ux - vcx) : ic_absf(uy - vcy); dmax = d > dmax ? d : dmax;
        }
        const float inc = ic_clampf((dmax / tol - IC_X_COT0) * IC_X_COTS, 0.f, 1.f);
        if (inc > 0.f) {
            float ax, ay2, bx, by;
            ic_vec((const short*)sl->smA, bw, bh, cxp, cyp, &ax, &ay2); ic_vec((const short*)sl->smB, bw, bh, cxp, cyp, &bx, &by);
            const float svx = 0.5f * (ax - bx), svy = 0.5f * (ay2 - by);
            // Something standing still (or nearly) where the motion around it is fast - a HUD piece, a fixed overlay, an object
            // the camera follows - is real, not scatter: the smoothed field (dominated by the moving surroundings) would drag it.
            const float m1 = ic_maxf(ic_maxf(ic_absf(v1x), ic_absf(v1y)), ic_maxf(ic_absf(v2x), ic_absf(v2y)));
            const float ms = ic_maxf(ic_absf(svx), ic_absf(svy));
            float still = ms > 2.f ? ic_clampf((m1 / ms - 0.15f) * 5.f, 0.f, 1.f) : 1.f;
            if (still < 1.f) {                                          // only if standing still really fits better than moving along
                const float e0 = ic_area_err(A, B, Auv, Buv, p, w, h, qx, qy, 0.f, 0.f), eS = ic_area_err(A, B, Auv, Buv, p, w, h, qx, qy, svx, svy);
                const float fit = ic_clampf((eS - 1.5f * e0 - 8.f) * (1.f / 16.f), 0.f, 1.f);   // 1: clearly still
                still = 1.f - fit * (1.f - still);
            }
            coK = inc * still * ownK;
            if (coK > 0.f) { coq.c = 1.f - coK; coq.vx = svx; coq.vy = svy; coq.A = A; coq.B = B; coq.Auv = Auv; coq.Buv = Buv; coq.p = p; coq.w = w; coq.h = h; coq.qx = qx; coq.qy = qy; }
        }
    }
    // ---- no squares, by construction. A square in the blur is a piece warped with a different motion than the picture around
    // it, where nothing in the picture separates the two: a real motion boundary always runs along an outline (a hand against
    // the wall, a gun against the sky); a jump in the motion through plain or textured area is a wrong match, wherever it came
    // from (a look-alike block, a tile's candidate, a pick between two motions). So: where the motion of the blocks round this
    // quad jumps, and neither frame has an outline here (at either end of the motion), every sample is moved - smoothly, by
    // how sure that is - onto a streak along the smoothed motion, which has no jumps and so can't make an edge. A wrong
    // guess there becomes a soft "woosh" instead of a block.
    float jrK = 0.f, jvx = 0.f, jvy = 0.f;
    if (!cut && !calm && !drg && !camF && !objQ && !cpw && IC_JUMP_K > 0.f) {
        // the risk is worked out per block (its motion against its 8 neighbours, the outlines over the block) and blended
        // between block centres like the motion itself: it fades in and out smoothly, so the guard can't make an edge either
        const float fx = ic_clampf((cxp - 3.5f) * 0.125f, 0.f, (float)(bw - 1)), fy = ic_clampf((cyp - 3.5f) * 0.125f, 0.f, (float)(bh - 1));
        const int bx0 = (int)fx, by0 = (int)fy; const float ax = fx - (float)bx0, ay2 = fy - (float)by0;
        float jump[4]; bool any = false;
        for (int k = 0; k < 4; k++) {
            const int bx = ic_clampi(bx0 + (k & 1), 0, bw - 1), by = ic_clampi(by0 + (k >> 1), 0, bh - 1);
            const int vx = fab[2 * (by * bw + bx)], vy = fab[2 * (by * bw + bx) + 1]; int J = 0, M = ic_absi(vx) > ic_absi(vy) ? ic_absi(vx) : ic_absi(vy);
            for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
                const int nx = ic_clampi(bx + dx, 0, bw - 1), ny = ic_clampi(by + dy, 0, bh - 1);
                const int ux = fab[2 * (ny * bw + nx)], uy = fab[2 * (ny * bw + nx) + 1], d = ic_absi(ux - vx) > ic_absi(uy - vy) ? ic_absi(ux - vx) : ic_absi(uy - vy);
                J = d > J ? d : J;
            }
            const float tol = 3.f + 0.25f * (float)M;
            jump[k] = ic_clampf((float)J / tol - 1.f, 0.f, 1.f); any = any || jump[k] > 0.f;
        }
        if (any) {
            if (sl->smA && sl->smB) { float sax, say, sbx, sby; ic_vec((const short*)sl->smA, bw, bh, cxp, cyp, &sax, &say); ic_vec((const short*)sl->smB, bw, bh, cxp, cyp, &sbx, &sby); jvx = 0.5f * (sax - sbx); jvy = 0.5f * (say - sby); }
            else ic_vec(fab, bw, bh, cxp, cyp, &jvx, &jvy);
            float rk[4];
            for (int k = 0; k < 4; k++) {
                if (jump[k] <= 0.f) { rk[k] = 0.f; continue; }
                // an outline over this block in either frame, here or where the motion carries it: then the jump may be real
                const int bx = ic_clampi(bx0 + (k & 1), 0, bw - 1), by = ic_clampi(by0 + (k >> 1), 0, bh - 1);
                float G = 0.f;
                const float pts[3][2] = {{0.f, 0.f}, {-0.5f * jvx, -0.5f * jvy}, {0.5f * jvx, 0.5f * jvy}};
                for (int q = 0; q < 3; q++) for (int f = 0; f < 2; f++) {
                    const ic_u8* F = f ? B : A; const int x0 = bx * 8 + (int)pts[q][0], y0 = by * 8 + (int)pts[q][1];
                    for (int yy = 0; yy < 8; yy += 2) for (int xx = 0; xx < 8; xx += 2) {
                        const int x = ic_clampi(x0 + xx, 0, w - 2), y = ic_clampi(y0 + yy, 0, h - 2);
                        const int a0 = F[y * p + x], g = ic_absi(a0 - (int)F[y * p + x + 1]) + ic_absi(a0 - (int)F[(y + 1) * p + x]);
                        G = (float)g > G ? (float)g : G;
                    }
                }
                rk[k] = jump[k] * ic_clampf(1.f - (G - 16.f) / 32.f, 0.f, 1.f);
            }
            jrK = ownK * IC_JUMP_K * ((rk[0] * (1.f - ax) + rk[1] * ax) * (1.f - ay2) + (rk[2] * (1.f - ax) + rk[3] * ax) * ay2);
        }
    }
    // a layer that covers all (nearly everything the search lost in a fast turn): nothing under it is ever seen - nor worked out
    const bool cover = jrK >= 1.f || (coK >= 1.f && !camF);
    if (PLAN) {
        const float m1_ = v1x * v1x + v1y * v1y, m2_ = v2x * v2x + v2y * v2y;
        // the motion found from here to there and the one back differ, but both bring the same picture: a plain wall, where neither can be sure. One does then.
        // (Two are ten times the work, and a slow walk past plain walls had a seventh of its picture drawn that way)
        bool two = !calm && !cover && !camF && ic_two_mv(v1x, v1y, v2x, v2y, ic_maxf(ic_absf(v1x - v2x), ic_absf(v1y - v2y))) > 0.f;
        if (two && !obm && !boundary) {
            float e = 0.f;
            for (int k = 0; k < 6 && e <= IC_SAME2; k++) {
                const float t = 0.25f * (float)(1 + k % 3), u = 1.f - t, x = cxp + ((k & 1) ? 1.5f : -1.5f), y = cyp + ((k & 2) ? 1.5f : -1.5f);
                e = ic_maxf(e, ic_absf(ic_bilin(A, p, w, h, x - t * v1x, y - t * v1y) - ic_bilin(A, p, w, h, x - t * v2x, y - t * v2y)));
                e = ic_maxf(e, ic_absf(ic_bilin(B, p, w, h, x + u * v1x, y + u * v1y) - ic_bilin(B, p, w, h, x + u * v2x, y + u * v2y)));
                if (k & 1) for (int c = 0; c < 2; c++) e = ic_maxf(e, ic_maxf(ic_absf(ic_bilinUV(Auv, p, w / 2, h / 2, 0.5f * (cxp - t * v1x) - 0.25f, 0.5f * (cyp - t * v1y) - 0.25f, c) - ic_bilinUV(Auv, p, w / 2, h / 2, 0.5f * (cxp - t * v2x) - 0.25f, 0.5f * (cyp - t * v2y) - 0.25f, c)),
                    ic_absf(ic_bilinUV(Buv, p, w / 2, h / 2, 0.5f * (cxp + u * v1x) - 0.25f, 0.5f * (cyp + u * v1y) - 0.25f, c) - ic_bilinUV(Buv, p, w / 2, h / 2, 0.5f * (cxp + u * v2x) - 0.25f, 0.5f * (cyp + u * v2y) - 0.25f, c))));
            }
            two = e > IC_SAME2;
        }
        // the turn: is it there all the way (else its own picture isn't all there is), and the same in both frames all the way (then the streak
        // copies stand for its samples: nothing passes in front of it that they'd smear in)
        bool same = camF;
        if (camF) for (int k = 0; k < 3 && !two; k++) {
            float y_[4], c_[2]; const int g = ic_warp_cam(sl, A, B, Auv, Buv, fab, fba, bw, bh, p, w, h, qx, qy, 0.5f * (float)k, y_, c_, false, IC_CMPAX); two = !g; same = same && g > 1;
        }
        IC_SLIM(!cover && (obm || boundary || two || (cfOn && cfq.ks < 1.f)), obm ? 10 : boundary ? 9 : two ? 12 : 11);   // (the last: fading in place - rare, and many samples each)
        pl[0] = 0.5f * (v1x + v2x); pl[1] = 0.5f * (v1y + v2y); pl[2] = ic_sqrtf(m1_ > m2_ ? m1_ : m2_);
        pl[4] = cfOn ? 1.f - cfq.c : 0.f; pl[5] = cfOn ? cfq.vx : 0.f; pl[6] = cfOn ? cfq.vy : 0.f;
        pl[7] = coK > 0.f ? 1.f - (1.f - coK) : 0.f; pl[8] = coK > 0.f ? coq.vx : 0.f; pl[9] = coK > 0.f ? coq.vy : 0.f; pl[10] = jrK; pl[11] = jvx; pl[12] = jvy;
        pl[3] = jrK >= 1.f ? 3.f : pl[7] >= 1.f && !camF ? 2.f : pl[4] >= 1.f && !camF ? 1.f : 0.f;   // (a layer that covers all: nothing under it is drawn)
        pl[13] = smk <= 0.f && ic_absf(v1x - v2x) <= 1.f && ic_absf(v1y - v2y) <= 1.f ? 1.f : 0.f; pl[14] = camF ? (same ? 1.f : 0.f) : calm > 1 || (IC_CLEAR && pl[3] <= 0.f && ic_side_clear(fab, fba, bw, bh, qx, qy, pl[0], pl[1])) ? 1.f : 0.f; pl[15] = camF ? 5.f : 1.f;
        return 1;
    }
    // add value set (yv, cv) with weight wt, the cursor composited over it for the part [f0, f1] of entry k
    #define IC_ADD(yv, cv, wt, k, f0, f1) do { \
        if(sl->rgbGamma){ic_gamma_add(accY,accUV,w,h,qx,qy,(yv),(cv),(wt));break;} \
        if (!((curNear >> (k)) & 1ull)) { for (int i_ = 0; i_ < 4; i_++) ay[i_] += (wt) * IC_L((yv)[i_]); ac[0] += (wt) * (cv)[0]; ac[1] += (wt) * (cv)[1]; break; } \
        for (int i_ = 0; i_ < 4; i_++) ay[i_] += (wt) * IC_L(ic_cur_seg((yv)[i_], sl, (k), (f0), (f1), (float)(2 * qx + (i_ & 1)), (float)(2 * qy + (i_ >> 1)), 0)); \
        for (int c_ = 0; c_ < 2; c_++) ac[c_] += (wt) * ic_cur_seg((cv)[c_], sl, (k), (f0), (f1), lx, ly, 1 + c_); } while (0)
    if (obm && !cover) ic_obmc_init(&obq, sl, A, B, Auv, Buv, p, w, h, fab, fba, bw, bh, qx, qy);
    float tmin = 2.f, tmax = -1.f; int nm = 0;
    for (int j = 0; j < sl->n; j++) {
        float t0 = sl->t0[j], t1 = sl->t1[j], wt = sl->w[j];
        if (cut || t1 <= 0.f) {                                    // a real frame as it is (hard cut: the nearer one)
            const ic_u8* S = (cut && 0.5f * (t0 + t1) >= 0.5f) ? B : A; const ic_u8* Suv = S == B ? Buv : Auv;
            float yv[4], cv[2];
            for (int i = 0; i < 4; i++) { int x = ic_clampi(2 * qx + (i & 1), 0, w - 1), y = ic_clampi(2 * qy + (i >> 1), 0, h - 1); yv[i] = S[y * p + x]; }
            cv[0] = Suv[qy * p + 2 * qx]; cv[1] = Suv[qy * p + 2 * qx + 1];
            if (cp && (sl->c0[j].vis || sl->c1[j].vis)) {              // the cursor is redrawn on its path: take the painted one off first
                const bool sb = S == B && A != B; const ic_cursor& cS = sb ? cp->b : cp->a; const ic_cursor& cO = sb ? cp->a : cp->b;
                const ic_u8* spS = sb ? spB : spA; const ic_u8* spO = sb ? spA : spB; const ic_u8* O = sb ? A : B; const ic_u8* Ouv = sb ? Auv : Buv;
                // the other frame / the clean view hold what's under it only if the picture round the cursor stands still
                bool still = true;
                { const int px[4] = {(int)cS.x - 3, (int)cS.x + cS.sw + 2, (int)cS.x + cS.sw / 2, (int)cS.x + cS.sw / 2}, py[4] = {(int)cS.y + cS.sh / 2, (int)cS.y + cS.sh / 2, (int)cS.y - 3, (int)cS.y + cS.sh + 2};
                  for (int k = 0; k < 4 && still; k++) if (px[k] >= 0 && py[k] >= 0 && px[k] < w && py[k] < h) {
                      const float sv = (float)S[py[k] * p + px[k]];
                      if (O != S && ic_absf(sv - (float)O[py[k] * p + px[k]]) > 6.f) still = false;
                      if (O == S && bg && ic_absf(sv - (float)bg[py[k] * p + px[k]]) > 6.f) still = false; } }
                const bool useO = sl->liftO && O != S && still;
                for (int i = 0; i < 4; i++) {                          // soft parts exactly; hidden pixels: the neighbour frame, else last clean view
                    int x = ic_clampi(2 * qx + (i & 1), 0, w - 1), y = ic_clampi(2 * qy + (i >> 1), 0, h - 1);
                    if (ic_unpaintY(spS, cS, (float)x, (float)y, &yv[i])) continue;
                    float o = useO ? (float)O[y * p + x] : 0.f;
                    if (useO && ic_unpaintY(spO, cO, (float)x, (float)y, &o)) yv[i] = o;
                    else if (bg && still) yv[i] = bg[y * p + x];
                    else yv[i] = ic_cur_fill(S, p, w, h, spS, cS, (float)x, (float)y);   // (moving: what's around it here)
                }
                for (int c = 0; c < 2; c++) {
                    if (ic_unpaintUV(spS, cS, lx, ly, c, &cv[c])) continue;
                    float o = useO ? (float)Ouv[qy * p + 2 * qx + c] : 0.f;
                    if (useO && ic_unpaintUV(spO, cO, lx, ly, c, &o)) cv[c] = o;
                    else if (BGuv) cv[c] = BGuv[qy * p + 2 * qx + c];
                }
            }
            IC_ADD(yv, cv, wt, j, 0.f, 1.f);
            continue;
        }
        tmin = t0 < tmin ? t0 : tmin; tmax = t1 > tmax ? t1 : tmax; nm++;
    }
    if (nm && objL.n<=0 && trk.n<=0 && !sl->rgbGamma && !boundary && v1x == 0.f && v1y == 0.f && v2x == 0.f && v2y == 0.f && !(cp && (cp->a.vis || cp->b.vis) && curNearAB(cp, cxp, cyp))) {
        // still area (HUD, static UI, unchanged background): every in-between frame is just a mix of A and B at this pixel,
        // so the whole blend is  A * sum(w (1 - t)) + B * sum(w t)  - two reads instead of a warp per sample
        float WA = 0, WB = 0;
        for (int j = 0; j < sl->n; j++) { if (sl->t1[j] <= 0.f) continue; float tm = 0.5f * (sl->t0[j] + sl->t1[j]); WA += sl->w[j] * (1.f - tm); WB += sl->w[j] * tm; }
        if (!curNear) {
            for (int i = 0; i < 4; i++) { int x = ic_clampi(2 * qx + (i & 1), 0, w - 1), y = ic_clampi(2 * qy + (i >> 1), 0, h - 1); ay[i] += WA * IC_L((float)A[y * p + x]) + WB * IC_L((float)B[y * p + x]); }
            for (int c = 0; c < 2; c++) ac[c] += WA * Auv[qy * p + 2 * qx + c] + WB * Buv[qy * p + 2 * qx + c];
        } else {
            for (int j = 0; j < sl->n; j++) {
                if (sl->t1[j] <= 0.f) continue;
                float tm = 0.5f * (sl->t0[j] + sl->t1[j]), yv[4], cv[2];
                for (int i = 0; i < 4; i++) { int x = ic_clampi(2 * qx + (i & 1), 0, w - 1), y = ic_clampi(2 * qy + (i >> 1), 0, h - 1); yv[i] = (1.f - tm) * A[y * p + x] + tm * B[y * p + x]; }
                for (int c = 0; c < 2; c++) cv[c] = (1.f - tm) * Auv[qy * p + 2 * qx + c] + tm * Buv[qy * p + 2 * qx + c];
                IC_ADD(yv, cv, sl->w[j], j, 0.f, 1.f);
            }
        }
        nm = 0;
    }
    if (nm) {
        float m1 = v1x * v1x + v1y * v1y, m2 = v2x * v2x + v2y * v2y, mv = ic_sqrtf(m1 > m2 ? m1 : m2);
#ifndef IC_X_NOPRUNE
        if (boundary && nk > 2 && !camF && !drg && !(obm && !cpw && obq.n) && sl->step > 0.f && (tmax - tmin) * ic_sqrtf(mvMax) >= 16.f) {
            const float* pk = IC_PLANSEL && !cpw && sl->plan && sl->plan != ~0ull ? (const float*)(unsigned long long)sl->plan + ((long long)qy * (w / 2) + qx) * IC_PLAN : 0;
            if (pk && pk[15] == 0.f && pk[1] > 0.f) { const unsigned m = (unsigned)pk[1]; int n = 0; for (int k = 0; k < nk; k++) if ((m >> k) & 1u) { kvx[n] = kvx[k]; kvy[n] = kvy[k]; n++; } nk = n; }
            else
            nk = ic_sel_prune(wA, wB, wAuv, wBuv, bg, BGuv, p, w, h, qx, qy, tmin, tmax, kvx, kvy, nk, fab, fba, bw, bh, cpw, spA, spB);
            mvMax = mv * mv; for (int k = 0; k < nk; k++) mvMax = ic_maxf(mvMax, kvx[k] * kvx[k] + kvy[k] * kvy[k]); }
#endif
        if (boundary) mv = ic_sqrtf(mvMax);                        // the fastest motion here sets the sample spacing
        for(int k=0;k<objL.n;k++) mv=ic_maxf(mv,ic_sqrtf(objL.vx[k]*objL.vx[k]+objL.vy[k]*objL.vy[k]));
        for(int k=0;k<trk.n;k++) mv=ic_maxf(mv,ic_sqrtf(trk.vx[k]*trk.vx[k]+trk.vy[k]*trk.vy[k]));
        float step = sl->step;
        if (step <= 0.f) {                                         // one sample per entry, at its middle
            for (int j = 0; j < sl->n; j++) {
                if (sl->t1[j] <= 0.f) continue;
                float yv[4], cv[2]; IC_WARP(0.5f * (sl->t0[j] + sl->t1[j]), yv, cv); IC_ADD(yv, cv, sl->w[j], j, 0.f, 1.f);
            }
        } else {
            // One continuous time range for the whole pair, cut into exactly as many equal bins as the motion needs (samples at
            // most 'step' px apart along it) - no more. Each bin is sampled once at its middle and carries exactly the Blur weight
            // of the time it covers; the cursor is still composited per entry over the part of the entry inside the bin.
            // Budget 64 per pair: in a long streak each copy adds only a sliver, so wider spacing there is invisible.
            // Long streaks: full spacing for the first 24 px, then a sample every 4 px (each copy of a long streak adds only a sliver,
            // so wider spacing there doesn't show) - the GPU time of fast turns roughly follows this count
            float L = (tmax - tmin) * mv / step; if (L > 24.f && !drg && ((objL.n<=0 && trk.n<=0) || sl->hq)) L = 24.f + (L - 24.f) * 0.25f;   // dragged objects: full spacing (sharp, rigid: thin copies would show)
            // The old random offset was constant over a 2x2 quad. Use centred
            // samples with tighter spacing instead of a new block pattern every frame.
            if(sl->hq) { const float px=(tmax-tmin)*mv; L=ic_maxf(ic_maxf(L,px<sl->farFrom ? px : sl->farFrom+(px-sl->farFrom)*sl->farRate),ic_minf(2.f*px,4.f)); }
            int N=ic_clampi((int)ic_floorf(L+.999f),1,sl->hq ? 96 : (drg ? 64 : IC_NCAP));
            for (int k = 0; k < sl->n; k++)                        // instants (t0 == t1): each sampled once, at its own time
                if (sl->t1[k] > 0.f && sl->t1[k] == sl->t0[k]) { float iy[4], ic[2]; IC_WARP(sl->t0[k], iy, ic); IC_ADD(iy, ic, sl->w[k], k, 0.f, 1.f); }
            // Streak copies: one motion here (the two estimates within 1 px), no overlay / cursor / boundary in reach, stored-value
            // blending: sample a copy box-filtered b px along the motion's main axis, every b px. b <= a quarter of the travel (at
            // least 4 samples) and small enough that the step across the main axis stays <= 1 px (diagonal motion)
            if (objL.n<=0 && trk.n<=0 && sl->sbOk && smk <= 0.f && !cpw && !boundary && !lin && !curNear && !drg && step > 0.f) {   // (not while "Never show blocks" smooths: switching between copies and plain samples per quad drew seams)
                float dx = ic_absf(v1x - v2x), dy = ic_absf(v1y - v2y);
                if (dx <= 1.f && dy <= 1.f) {
                    float vx = ic_absf(0.5f * (v1x + v2x)), vy = ic_absf(0.5f * (v1y + v2y));
                    int vert = vy > vx; float maj = vert ? vy : vx, mnr = vert ? vx : vy;
                    float Lm = (tmax - tmin) * maj, r = mnr > 1e-3f ? maj / mnr : 1e9f;
                    int k = 0; for (int kk = 4; kk >= 1; kk--) { float b = (float)(1 << kk); if (b <= 0.25f * Lm && b <= r && ic_streak(sl, vert, kk)) { k = kk; break; } }
                    if (k) {
                        int ix = (vert ? 5 : 0) + k - 1;
                        wA = (const ic_u8*)(unsigned long long)sl->sA[ix]; wB = (const ic_u8*)(unsigned long long)sl->sB[ix];
                        wAuv = wA + p * h; wBuv = wB + p * h;
                        int Nb = (int)ic_floorf(Lm / (float)(1 << k) + 0.999f); N = Nb < 1 ? 1 : (Nb > IC_NCAP ? IC_NCAP : Nb);
                    }
                }
            }
            float bwid = (tmax - tmin) / (float)N;
            float jit = (!sl->hq && wA == A && bwid * mv > 1.5f && !drg) ? ic_jit(qx, qy, tmin) : 0.5f;   // staggered samples where they're far apart
            int js = 0;
            for (int b = 0; b < N; b++) {
                float lo = tmin + (float)b * bwid, hi = b == N - 1 ? tmax : tmin + (float)(b + 1) * bwid;
                while (js < sl->n && (sl->t1[js] <= 0.f || (sl->t1[js] < lo && sl->t1[js] > sl->t0[js]) || (sl->t1[js] == sl->t0[js] && sl->t0[js] < lo))) js++;
                float yv[4], cv[2]; bool have = false;
                for (int k = js; k < sl->n && sl->t0[k] <= hi; k++) {
                    float t0 = sl->t0[k], t1 = sl->t1[k];
                    if (t1 <= 0.f) continue;
                    float wk, f0 = 0.f, f1 = 1.f;
                    if (t1 > t0) {
                        float a = t0 > lo ? t0 : lo, e = t1 < hi ? t1 : hi;
                        if (e <= a) continue;
                        f0 = (a - t0) / (t1 - t0); f1 = (e - t0) / (t1 - t0); wk = sl->w[k] * (f1 - f0);
                    } else continue;                               // instants were done above
                    if (!have) { IC_WARP(N == 1 && bwid <= 0.f ? tmin : lo + jit * (hi - lo), yv, cv); have = true; }
                    IC_ADD(yv, cv, wk, k, f0, f1);
                }
            }
        }
    }
    if (sl->pathDbg) ic_path_tint(sl, (IC_PDBG_OBJ == 1 && objQ) || (IC_PDBG_OBJ == 2 && objL.n > 0) ? 5 : drg ? 5 : camF ? 1 : (cfOn && cfq.c < 0.6f) ? (cfq.ks < 0.5f ? 3 : 2)
                                       : (boundary || ic_two_mv(v1x, v1y, v2x, v2y, ic_absf(v1x - v2x) > ic_absf(v1y - v2y) ? ic_absf(v1x - v2x) : ic_absf(v1y - v2y)) > 0.f) ? 4 : 0, ac);
    #undef IC_ADD
    #undef IC_WARP
    #undef IC_WARP0
    #undef IC_L
    // gamma blending has added everything already, to full-size R, G, B planes: adding the (zero) sums here would write into other
    // quads' green while they add to it - lost additions, speckles
    if (sl->rgbGamma) return 1;
    for (int i = 0; i < 4; i++) { int x = 2 * qx + (i & 1), y = 2 * qy + (i >> 1); if (x < w && y < h) accY[y * w + x] += ay[i]; }
    accUV[qy * w + 2 * qx] += ac[0]; accUV[qy * w + 2 * qx + 1] += ac[1];
    return 1;
}
IC_HD void ic_synth_quad(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, int cut, const ic_sublist* sl, float* accY, float* accUV, int qx, int qy,
                         const ic_curpair* cp, const ic_u8* spA, const ic_u8* spB, const ic_u8* bg) { ic_synth_quad_t<false>(A, B, p, w, h, fab, fba, bw, bh, cut, sl, accY, accUV, qx, qy, cp, spA, spB, bg); }
IC_HD void ic_plan_quad(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, const ic_sublist* sl, int qx, int qy, const ic_curpair* cp, float* plan) {
    ic_synth_quad_t<true>(A, B, p, w, h, fab, fba, bw, bh, 0, sl, 0, 0, qx, qy, cp, 0, 0, 0, plan + ((long long)qy * (w / 2) + qx) * IC_PLAN);
}
// Most of the picture moves as one: a quad's plan is what lies between its neighbours'. Every other quad each way is planned first (ic_plan_quad on
// the even ones); the ones between take the mean of the planned ones round them where those are the same but for a hair (false: they aren't)
#ifndef IC_FILL_V
#define IC_FILL_V 4.f
#define IC_FILL_W .2f
#endif
IC_HD bool ic_plan_fill(int w, int h, int qx, int qy, float* plan) {
    const int W = w / 2, x0 = qx & ~1, y0 = qy & ~1, x1 = qx & 1 ? x0 + 2 : x0, y1 = qy & 1 ? y0 + 2 : y0; if (x1 >= W || y1 >= h / 2) return false;
    const float *a = plan + ((ic_sz)y0 * W + x0) * IC_PLAN, *b = plan + ((ic_sz)y0 * W + x1) * IC_PLAN, *c = plan + ((ic_sz)y1 * W + x0) * IC_PLAN, *d = plan + ((ic_sz)y1 * W + x1) * IC_PLAN;
    const float k = a[15]; if (b[15] != k || c[15] != k || d[15] != k || (k != 1.f && k != 5.f)) return false;
    const float* q[3] = {b, c, d};
    for (int i = 0; i < 3; i++) { const float* e = q[i]; if (e[3] != a[3] || e[13] != a[13] || e[14] != a[14]) return false;
        if (ic_absf(e[0] - a[0]) > IC_FILL_V || ic_absf(e[1] - a[1]) > IC_FILL_V) return false;
        for (int l = 4; l <= 10; l += 3) if (e[l] != a[l] ? ic_absf(e[l] - a[l]) > IC_FILL_W || e[l] * a[l] <= 0.f || ic_absf(e[l + 1] - a[l + 1]) > IC_FILL_V || ic_absf(e[l + 2] - a[l + 2]) > IC_FILL_V : a[l] > 0.f && (ic_absf(e[l + 1] - a[l + 1]) > IC_FILL_V || ic_absf(e[l + 2] - a[l + 2]) > IC_FILL_V)) return false; }
    float* o = plan + ((ic_sz)qy * W + qx) * IC_PLAN; for (int i = 0; i < 13; i++) o[i] = .25f * (a[i] + b[i] + c[i] + d[i]);
    o[3] = a[3]; o[13] = a[13]; o[14] = a[14]; o[15] = k; return true;
}
#ifndef IC_X_KTOP
#define IC_X_KTOP 2
#endif
// the way through both frames stays inside the picture, m px and more from its edges (past them a sample is left out: a streak copy has the
// edge's own pixels smeared in)
IC_HD bool ic_inside(int w, int h, float x, float y, float vx, float vy, float t0, float t1, float m) {
    const float ax = ic_minf(-t1 * vx, ic_minf(-t0 * vx, ic_minf((1.f - t0) * vx, (1.f - t1) * vx))), bx = ic_maxf(-t1 * vx, ic_maxf(-t0 * vx, ic_maxf((1.f - t0) * vx, (1.f - t1) * vx)));
    const float ay = ic_minf(-t1 * vy, ic_minf(-t0 * vy, ic_minf((1.f - t0) * vy, (1.f - t1) * vy))), by = ic_maxf(-t1 * vy, ic_maxf(-t0 * vy, ic_maxf((1.f - t0) * vy, (1.f - t1) * vy)));
    return x + ax >= m && y + ay >= m && x + bx <= (float)w - 1.f - m && y + by <= (float)h - 1.f - m;
}
// draws a planned quad; returns 1, or why not (then ic_synth_quad has to). cut: the pair is a hard cut or a single real frame: no plan
// CAM: the quads that follow the camera's turn (a kernel of their own: the turn's warp is as big as all the rest)
template <bool CAM> IC_HD int ic_draw_quad(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, int cut, const ic_sublist* sl, const float* plan,
                       float* accY, float* accUV, int qx, int qy, const ic_curpair* cp) {
    if (ic_covered(sl, w, qx, qy)) return 1;
    const float* pl = cut ? plan : plan + ((long long)qy * (w / 2) + qx) * IC_PLAN;                 // (a cut has none)
    const int kind = cut ? 1 : (int)pl[15]; if (kind != (CAM ? 5 : 1)) return kind;
    const float cxp = 2.f * qx + 0.5f, cyp = 2.f * qy + 0.5f;
    if (cut && cp) for (int k = 0; k < 2; k++) { const ic_cursor& c = k ? cp->b : cp->a;                 // (a pointer painted here comes off first)
        if (c.vis && cxp + 4.5f >= c.x && cxp - 4.5f <= c.x + (float)c.sw && cyp + 4.5f >= c.y && cyp - 4.5f <= c.y + (float)c.sh) return 3; }
    if (!sl->sum || (cxp + 1.5f >= sl->cbox[0] && cxp - 1.5f <= sl->cbox[2] && cyp + 1.5f >= sl->cbox[1] && cyp - 1.5f <= sl->cbox[3])) for (int j = 0; j < sl->n; j++) {   // the pointer's path during this shutter near: drawn there
        const ic_cursor& a = sl->c0[j]; const ic_cursor& b = sl->c1[j]; const bool va = a.vis && sl->s0[j], vb = b.vis && sl->s1[j]; if (!va && !vb) continue;
        const ic_cursor& p0 = va ? a : b; const ic_cursor& p1 = vb ? b : a;
        if (cxp + 1.5f >= ic_minf(p0.x, p1.x) - 2.f && cxp - 1.5f <= ic_maxf(p0.x, p1.x) + (float)(p0.sw > p1.sw ? p0.sw : p1.sw) + 2.f &&
            cyp + 1.5f >= ic_minf(p0.y, p1.y) - 2.f && cyp - 1.5f <= ic_maxf(p0.y, p1.y) + (float)(p0.sh > p1.sh ? p0.sh : p1.sh) + 2.f) return 3;
    }
    const ic_u8* Auv = A + p * h; const ic_u8* Buv = B + p * h;
    float ay[4] = {0, 0, 0, 0}, ac[2] = {0, 0}, tmin = 2.f, tmax = -1.f, WA = 0.f, WB = 0.f; int nm = 0;
    if (sl->sum) {
        for (int f = 0; f < 2; f++) { const float wt = f ? sl->w1 : sl->w0; if (wt <= 0.f) continue; const ic_u8* S = f ? B : A; const ic_u8* Suv = f ? Buv : Auv;
            for (int i = 0; i < 4; i++) ay[i] += wt * (float)S[ic_clampi(2 * qy + (i >> 1), 0, h - 1) * p + ic_clampi(2 * qx + (i & 1), 0, w - 1)];
            for (int c = 0; c < 2; c++) ac[c] += wt * (float)Suv[qy * p + 2 * qx + c]; }
        tmin = sl->tmin; tmax = sl->tmax; WA = sl->wa; WB = sl->wb; nm = sl->sum - 1;
    } else for (int j = 0; j < sl->n; j++) {
        const float t0 = sl->t0[j], t1 = sl->t1[j], wt = sl->w[j];
        if (cut || t1 <= 0.f) {                                        // a real frame as it is (hard cut: the nearer one)
            const ic_u8* S = (cut && 0.5f * (t0 + t1) >= 0.5f) ? B : A; const ic_u8* Suv = S == B ? Buv : Auv;
            for (int i = 0; i < 4; i++) ay[i] += wt * (float)S[ic_clampi(2 * qy + (i >> 1), 0, h - 1) * p + ic_clampi(2 * qx + (i & 1), 0, w - 1)];
            for (int c = 0; c < 2; c++) ac[c] += wt * (float)Suv[qy * p + 2 * qx + c];
            continue;
        }
        tmin = t0 < tmin ? t0 : tmin; tmax = t1 > tmax ? t1 : tmax; nm++;
        const float tm = 0.5f * (t0 + t1); WA += wt * (1.f - tm); WB += wt * tm;
    }
    if (nm) {
        const float vx = pl[0], vy = pl[1], mv = pl[2], step = sl->step;
        if (mv == 0.f) {                                              // still: a mix of A and B
            for (int i = 0; i < 4; i++) { const int o = ic_clampi(2 * qy + (i >> 1), 0, h - 1) * p + ic_clampi(2 * qx + (i & 1), 0, w - 1); ay[i] += WA * (float)A[o] + WB * (float)B[o]; }
            for (int c = 0; c < 2; c++) ac[c] += WA * Auv[qy * p + 2 * qx + c] + WB * Buv[qy * p + 2 * qx + c];
        } else {
            const ic_u8 *wA = A, *wB = B; int N = 0, lay = 0; float bwid = 0.f;
            if (step > 0.f) {
                float L = (tmax - tmin) * mv / step; if (L > 24.f) L = 24.f + (L - 24.f) * 0.25f; { const float px = (tmax - tmin) * mv; L = ic_maxf(ic_maxf(L, px < sl->farFrom ? px : sl->farFrom + (px - sl->farFrom) * sl->farRate), ic_minf(2.f * px, 4.f)); }   // (one a pixel is as good as two - on a long way fewer, each counts for so little; where it goes a few pixels in all, two)
                N = ic_clampi((int)ic_floorf(L + .999f), 1, 96);
                // streak copies (see ic_synth_quad). Where the motion is being smoothed too (a fast turn), as long as there's one layer: along
                // short stretches only - a copy is the same sum as the samples it stands for, off by its slant across the motion
                const int one = pl[3] > 0.f ? (int)pl[3] : (CAM ? pl[14] > 0.f : pl[4] <= 0.f && pl[7] <= 0.f) && pl[10] <= 0.f ? 0 : -1;
                if (sl->sbOk && (CAM ? one >= 0 : pl[13] > 0.f || one >= 0)) {
                    const float mx = one > 0 ? pl[2 + 3 * one] : vx, my = one > 0 ? pl[3 + 3 * one] : vy, ax = ic_absf(mx), az = ic_absf(my); lay = one > 0 ? one : 0; const int top = pl[13] > 0.f || CAM ? IC_X_CTOP : IC_X_KTOP; const int vert = az > ax; const float maj = vert ? az : ax, mnr = vert ? ax : az, Lm = (tmax - tmin) * maj, r = mnr > 1e-3f ? maj / mnr : 1e9f;
                    int k = 0; for (int kk = top; kk >= 1; kk--) { const float b = (float)(1 << kk); if ((b <= (CAM ? sl->copyCam : sl->copyPart) * Lm || (kk == 1 && Lm >= sl->copyFrom)) && b <= r && ic_streak(sl, vert, kk)) { k = kk; break; } }
                    if (k && !ic_inside(w, h, cxp, cyp, mx, my, tmin, tmax, (float)(1 << k) * 0.5f + 2.f + (CAM ? 0.1f * maj : 0.f))) k = 0;
                    if (k) { const int ix = (vert ? 5 : 0) + k - 1; wA = (const ic_u8*)(unsigned long long)sl->sA[ix]; wB = (const ic_u8*)(unsigned long long)sl->sB[ix];
                             const int Nb = (int)ic_floorf(Lm / (float)(1 << k) + 0.999f); N = Nb < 1 ? 1 : (Nb > IC_NCAP ? IC_NCAP : Nb); }
                }
                bwid = (tmax - tmin) / (float)N;
            }
            // the samples, one after the other in one loop: the entries that are instants (or, without a step, every entry at its middle),
            // then N equal slices of [tmin, tmax], each with the weight of the entries it covers
            int js = 0; const int M = sl->n + N, S0 = sl->sum && N ? sl->n : 0; float cu = 0.f; const bool streak = IC_ACROSS && N >= 4; ic_campath cq; cq.ok = 0; if (CAM && pl[3] <= 0.f && N >= 4) ic_cam_path(sl, cxp, cyp, &cq);
            for (int it = S0; it < M; it++) {
                float t, W = 0.f;
                if (S0) {                                              // (all of them slices: their weights from the sums)
                    const int b = it - S0; const float u = 64.f * (float)(b + 1) / (float)N; const int i = ic_clampi((int)u, 0, 63); const float c = b == N - 1 ? sl->cum[64] : sl->cum[i] + (sl->cum[i + 1] - sl->cum[i]) * (u - (float)i);
                    W = c - cu; cu = c; if (W <= 0.f) continue;
                    t = bwid <= 0.f ? tmin : tmin + ((float)b + 0.5f) * bwid;
                } else if (it < sl->n) {
                    const float t0 = sl->t0[it], t1 = sl->t1[it]; if (t1 <= 0.f || (N && t0 != t1)) continue;
                    t = 0.5f * (t0 + t1); if (N) t = t0; W = sl->w[it];
                } else {
                    const int b = it - sl->n; const float lo = tmin + (float)b * bwid, hi = b == N - 1 ? tmax : tmin + (float)(b + 1) * bwid;
                    while (js < sl->n && (sl->t1[js] <= 0.f || (sl->t1[js] < lo && sl->t1[js] > sl->t0[js]) || (sl->t1[js] == sl->t0[js] && sl->t0[js] < lo))) js++;
                    for (int k = js; k < sl->n && sl->t0[k] <= hi; k++) {
                        const float t0 = sl->t0[k], t1 = sl->t1[k]; if (t1 <= 0.f || t1 <= t0) continue;
                        const float a = t0 > lo ? t0 : lo, e = t1 < hi ? t1 : hi; if (e > a) W += sl->w[k] * ((e - a) / (t1 - t0));
                    }
                    if (W <= 0.f) continue;
                    t = N == 1 && bwid <= 0.f ? tmin : lo + 0.5f * (hi - lo);
                }
                float yv[4] = {0, 0, 0, 0}, cv[2] = {0, 0}; int l = (int)pl[3];
                if (CAM && l == 0 && ic_warp_cam(sl, wA, wB, wA + p * h, wB + p * h, fab, fba, bw, bh, p, w, h, qx, qy, t, yv, cv, true, streak ? ic_absf(vy) > ic_absf(vx) : -1, &cq)) l = 3;   // (the turn's own picture; only the jump guard goes over it)
                for (; l < 4; l++) {
                    const float k = l ? pl[1 + 3 * l] : 1.f; if (k <= 0.f) continue;
                    float fy[4], fc[2], kA = 1.f, kB = 1.f; const float ux = l ? pl[2 + 3 * l] : vx, uy = l ? pl[3 + 3 * l] : vy; const ic_u8* sA = l == lay ? wA : A; const ic_u8* sB = l == lay ? wB : B;
                    if (!l && pl[14] <= 0.f) ic_side_k(fab, fba, bw, bh, qx, qy, t, ux, uy, &kA, &kB);
                    ic_warp_lean_e(sA, sB, sA + p * h, sB + p * h, p, w, h, qx, qy, t, ux, uy, fy, fc, kA, kB, true, streak ? ic_absf(uy) > ic_absf(ux) : -1);
                    for (int i = 0; i < 4; i++) yv[i] += k * (fy[i] - yv[i]); for (int c = 0; c < 2; c++) cv[c] += k * (fc[c] - cv[c]);
                }
                for (int i = 0; i < 4; i++) ay[i] += W * yv[i]; ac[0] += W * cv[0]; ac[1] += W * cv[1];
            }
        }
    }
    if (sl->pathDbg) ic_path_tint(sl, kind == 5 ? 1 : (!cut && pl[4] > 0.4f) ? 2 : 0, ac);
    for (int i = 0; i < 4; i++) { const int x = 2 * qx + (i & 1), y = 2 * qy + (i >> 1); if (x < w && y < h) accY[y * w + x] += ay[i]; }
    accUV[qy * w + 2 * qx] += ac[0]; accUV[qy * w + 2 * qx + 1] += ac[1];
    return 1;
}

// One warp, nothing special (no overlay, cursor or boundary): the plain part of ic_warp_dir
IC_HD void ic_warp_lean(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, int p, int w, int h, int qx, int qy,
                        float t, float vx, float vy, float* yv, float* cv) {
    float s = 1.f - t, A4[4], B4[4]; int cw = w / 2, ch = h / 2;
    ic_bilin4(A, p, w, h, 2.f * qx - t * vx, 2.f * qy - t * vy, A4); ic_bilin4(B, p, w, h, 2.f * qx + s * vx, 2.f * qy + s * vy, B4);
    for (int i = 0; i < 4; i++) yv[i] = s * A4[i] + t * B4[i];
    for (int c = 0; c < 2; c++) cv[c] = s * ic_bilinUV(Auv, p, cw, ch, (float)qx - t * vx * 0.5f, (float)qy - t * vy * 0.5f, c) + t * ic_bilinUV(Buv, p, cw, ch, (float)qx + s * vx * 0.5f, (float)qy + s * vy * 0.5f, c);
}
// ic_warp_at without overlay / cursor: one warp where the two estimates agree (<= 1 px), two warps weighted by how well each
// explains the frames where they don't (1.5+ px), a linear fade in between (f). Same math as ic_warp_at.
IC_HD void ic_warp_lean_at(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, int p, int w, int h, int qx, int qy,
                           float t, float f, float v1x, float v1y, float v2x, float v2y, float* yv, float* cv, bool doC = true) {
    // lean: one warp, or (motion boundary without occlusion - see ic_synth_fast) two mixed by how well A and B agree
    if (f < 1.f) ic_warp_lean_e(A, B, Auv, Buv, p, w, h, qx, qy, t, 0.5f * (v1x + v2x), 0.5f * (v1y + v2y), yv, cv, 1.f, 1.f, doC);
    if (f > 0.f) {
        float y1[4], c1[2] = {0, 0}, y2[4], c2[2] = {0, 0};
        float e1 = ic_warp_lean_e(A, B, Auv, Buv, p, w, h, qx, qy, t, v1x, v1y, y1, c1, 1.f, 1.f, doC), e2 = ic_warp_lean_e(A, B, Auv, Buv, p, w, h, qx, qy, t, v2x, v2y, y2, c2, 1.f, 1.f, doC);
        float w1 = 1.f / (1.f + e1 * e1 * IC_WE), w2 = 1.f / (1.f + e2 * e2 * IC_WE), ws = w1 + w2; w1 /= ws; w2 /= ws;
        if (f >= 1.f) { for (int i = 0; i < 4; i++) yv[i] = w1 * y1[i] + w2 * y2[i]; for (int c = 0; c < 2; c++) cv[c] = w1 * c1[c] + w2 * c2[c]; }
        else { for (int i = 0; i < 4; i++) yv[i] += f * (w1 * y1[i] + w2 * y2[i] - yv[i]); for (int c = 0; c < 2; c++) cv[c] += f * (w1 * c1[c] + w2 * c2[c] - cv[c]); }
    }
}
// Fast path of ic_synth_quad for the common quad: one motion (estimates within 1 px), no overlay or cursor in reach, no high
// quality / light blending, no cut. Same result as ic_synth_quad for those quads, from a small kernel (few registers: many more
// quads in flight on the GPU). Returns 0 (nothing done) for any other quad, which then goes through ic_synth_quad.
IC_HD int ic_synth_fast(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh,
                        int cut, const ic_sublist* sl, float* accY, float* accUV, int qx, int qy, const ic_curpair* cp) {
    if (cut || sl->rgbGamma || sl->hq || sl->lin) return 2;
    if (ic_in_drag(sl, qx, qy)) return 4;
    if (sl->smk > 0.f && ic_smk_at(sl, bw, bh, 2.f * qx + 0.5f, 2.f * qy + 0.5f) < sl->smk) return 0;   // something moving on its own through a smoothed moment
    if (IC_OBJ_LAYER && sl->hq && ic_trk_any(fab, bw, bh, qx, qy)) return 0;
    if (IC_OBJ_LAYER && sl->smk <= 0.f) { ic_objl o; ic_objl_init(&o, fab, fba, bw, bh, qx, qy, sl->hq && ic_maxf(ic_absf(sl->gvx), ic_absf(sl->gvy)) < 4.f); if (o.n > 0) return 0; }   // a thing moving on its own near: the full path draws it (ic_objl)
    const ic_u8* Auv = A + p * h; const ic_u8* Buv = B + p * h;
    float cxp = 2.f * qx + 0.5f, cyp = 2.f * qy + 0.5f, v1x, v1y, v2x, v2y;
    ic_vec(fab, bw, bh, cxp, cyp, &v1x, &v1y); ic_vec(fba, bw, bh, cxp, cyp, &v2x, &v2y); v2x = -v2x; v2y = -v2y;
    bool camQ = ic_cam_quad(sl, A, B, p, w, h, fab, fba, bw, bh, cxp, cyp, &v1x, &v1y, &v2x, &v2y);   // follows the camera turn: drawn from the turn (ic_warp_cam)
    if (!camQ) { ic_vec_pick(A, B, Auv, Buv, p, w, h, fab, bw, bh, qx, qy, 1.f, &v1x, &v1y);   // at motion edges: the block motion that fits
                 ic_vec_pick(A, B, Auv, Buv, p, w, h, fba, bw, bh, qx, qy, -1.f, &v2x, &v2y); }
    if (ic_static_quad(A, B, p, w, h, qx, qy, v1x, v1y, v2x, v2y, fab, bw, bh)) { v1x = v1y = v2x = v2y = 0.f; camQ = false; }   // unchanged in both frames: still (ic_static_quad)
#ifndef IC_NO_OBMC
    else if (!camQ && ic_local_kinds(fab, fba, bw, bh, cxp, cyp) >= 3 && (!sl->confA || !sl->confB || ic_conf_at((const ic_u8*)sl->confA, bw, bh, cxp, cyp) < IC_OBMC_CONF ||
             ic_conf_at((const ic_u8*)sl->confB, bw, bh, cxp, cyp) < IC_OBMC_CONF)) return 0;   // disagreeing and unsure: the full path's overlapped motion
#endif
    float dvx = ic_absf(v1x - v2x), dvy = ic_absf(v1y - v2y), dv = dvx > dvy ? dvx : dvy;
    float fw = ic_two_mv(v1x, v1y, v2x, v2y, dv);                   // 0: one warp, 1: two (as ic_warp_at)
    float m1 = v1x * v1x + v1y * v1y, m2 = v2x * v2x + v2y * v2y, mv = ic_sqrtf(m1 > m2 ? m1 : m2);
    if (fw > 0.f && !camQ) {                                          // a motion boundary: covered/uncovered background? (a round trip
        float rx, ry, sx, sy, tl = 2.f + 0.1f * mv;                   // A -> B -> A, or B -> A -> B, that misses) -> the full path's
        ic_vec_nn(fba, bw, bh, cxp + v1x, cyp + v1y, &rx, &ry);       // occlusion-aware warps; else the plain mix here
        ic_vec_nn(fab, bw, bh, cxp - v2x, cyp - v2y, &sx, &sy);
        if (ic_absf(v1x + rx) > tl || ic_absf(v1y + ry) > tl || ic_absf(sx - v2x) > tl || ic_absf(sy - v2y) > tl) return 0;
    }
    if (cp && (cp->a.vis || cp->b.vis)) {
        float R = mv + 3.f;
        for (int k = 0; k < 2; k++) { const ic_cursor& c = k ? cp->b : cp->a;
            if (c.vis && cxp + 1.5f + R >= c.x && cxp - 1.5f - R <= c.x + (float)c.sw && cyp + 1.5f + R >= c.y && cyp - 1.5f - R <= c.y + (float)c.sh) return 3; }
    }
    for (int j = 0; j < sl->n; j++) {                                // cursor drawn by any entry near this quad
        const ic_cursor& a = sl->c0[j]; const ic_cursor& b = sl->c1[j];
        bool va = a.vis && sl->s0[j], vb = b.vis && sl->s1[j]; if (!va && !vb) continue;
        const ic_cursor& p0 = va ? a : b; const ic_cursor& p1 = vb ? b : a;
        float bx0 = (p0.x < p1.x ? p0.x : p1.x) - 2.f, by0 = (p0.y < p1.y ? p0.y : p1.y) - 2.f;
        float bx1 = (p0.x > p1.x ? p0.x : p1.x) + (float)(p0.sw > p1.sw ? p0.sw : p1.sw) + 2.f, by1 = (p0.y > p1.y ? p0.y : p1.y) + (float)(p0.sh > p1.sh ? p0.sh : p1.sh) + 2.f;
        if (cxp + 1.5f >= bx0 && cxp - 1.5f <= bx1 && cyp + 1.5f >= by0 && cyp - 1.5f <= by1) return 3;
    }
    float ay[4] = {0, 0, 0, 0}, ac[2] = {0, 0}, tmin = 2.f, tmax = -1.f; int nm = 0;
    for (int j = 0; j < sl->n; j++) {
        float t0 = sl->t0[j], t1 = sl->t1[j], wt = sl->w[j];
        if (t1 <= 0.f) {                                             // a real frame as it is
            for (int i = 0; i < 4; i++) { int x = ic_clampi(2 * qx + (i & 1), 0, w - 1), y = ic_clampi(2 * qy + (i >> 1), 0, h - 1); ay[i] += wt * (float)A[y * p + x]; }
            ac[0] += wt * (float)Auv[qy * p + 2 * qx]; ac[1] += wt * (float)Auv[qy * p + 2 * qx + 1];
            continue;
        }
        tmin = t0 < tmin ? t0 : tmin; tmax = t1 > tmax ? t1 : tmax; nm++;
    }
    float vx = 0.5f * (v1x + v2x), vy = 0.5f * (v1y + v2y), yv[4], cv[2];
    ic_cf cfq; ic_cf_init(&cfq, sl, A, B, Auv, Buv, p, w, h, bw, bh, qx, qy, fab);   // motion confidence (ic_conf_block)
    // one sample
    #define IC_LSAMP(SA, SB, SAuv, SBuv, tt, yv_, cv_) do { float t_ = (tt); \
        if (camQ && ic_warp_cam(sl, (SA), (SB), (SAuv), (SBuv), fab, fba, bw, bh, p, w, h, qx, qy, t_, (yv_), (cv_), true)) {} \
        else { ic_warp_lean_at((SA), (SB), (SAuv), (SBuv), p, w, h, qx, qy, t_, fw, v1x, v1y, v2x, v2y, (yv_), (cv_)); IC_CAMDBG_PAINT(yv_); \
        ic_cf_mix(&cfq, t_, (yv_), (cv_), true); } } while (0)
    #define IC_LSAMP2(SA, SB, SAuv, SBuv, tt, yv_, cv_, dc_) do { float t_ = (tt); \
        if (camQ && ic_warp_cam(sl, (SA), (SB), (SAuv), (SBuv), fab, fba, bw, bh, p, w, h, qx, qy, t_, (yv_), (cv_), (dc_))) {} \
        else { ic_warp_lean_at((SA), (SB), (SAuv), (SBuv), p, w, h, qx, qy, t_, fw, v1x, v1y, v2x, v2y, (yv_), (cv_), (dc_)); IC_CAMDBG_PAINT(yv_); \
        ic_cf_mix(&cfq, t_, (yv_), (cv_), (dc_)); } } while (0)
    if (nm && v1x == 0.f && v1y == 0.f && v2x == 0.f && v2y == 0.f) {   // still: a mix of A and B
        float WA = 0, WB = 0;
        for (int j = 0; j < sl->n; j++) { if (sl->t1[j] <= 0.f) continue; float tm = 0.5f * (sl->t0[j] + sl->t1[j]); WA += sl->w[j] * (1.f - tm); WB += sl->w[j] * tm; }
        for (int i = 0; i < 4; i++) { int x = ic_clampi(2 * qx + (i & 1), 0, w - 1), y = ic_clampi(2 * qy + (i >> 1), 0, h - 1); ay[i] += WA * (float)A[y * p + x] + WB * (float)B[y * p + x]; }
        for (int c = 0; c < 2; c++) ac[c] += WA * Auv[qy * p + 2 * qx + c] + WB * Buv[qy * p + 2 * qx + c];
    } else if (nm && sl->step <= 0.f) {
        for (int j = 0; j < sl->n; j++) { if (sl->t1[j] <= 0.f) continue;
            IC_LSAMP(A, B, Auv, Buv, 0.5f * (sl->t0[j] + sl->t1[j]), yv, cv);
            for (int i = 0; i < 4; i++) ay[i] += sl->w[j] * yv[i]; ac[0] += sl->w[j] * cv[0]; ac[1] += sl->w[j] * cv[1]; }
    } else if (nm) {
        float L = (tmax - tmin) * mv / sl->step; if (L > 24.f) L = 24.f + (L - 24.f) * 0.25f;
        int N = (int)ic_floorf(L + 0.999f); N = N < 1 ? 1 : (N > IC_NCAP ? IC_NCAP : N);
        const ic_u8 *wA = A, *wB = B, *wAuv = Auv, *wBuv = Buv;
        for (int k = 0; k < sl->n; k++)
            if (sl->t1[k] > 0.f && sl->t1[k] == sl->t0[k]) { IC_LSAMP(A, B, Auv, Buv, sl->t0[k], yv, cv);
                for (int i = 0; i < 4; i++) ay[i] += sl->w[k] * yv[i]; ac[0] += sl->w[k] * cv[0]; ac[1] += sl->w[k] * cv[1]; }
        if (sl->sbOk) {                                    // streak copies (see ic_synth_quad)
            float ax = ic_absf(vx), az = ic_absf(vy); int vert = az > ax; float maj = vert ? az : ax, mnr = vert ? ax : az;
            float Lm = (tmax - tmin) * maj, r = mnr > 1e-3f ? maj / mnr : 1e9f;
            if (fw > 0.f) for (int k2 = 0; k2 < 2; k2++) {           // two warps: each vector must suit the same box (same main axis, shallow)
                float ux = ic_absf(k2 ? v2x : v1x), uy = ic_absf(k2 ? v2y : v1y), mj = vert ? uy : ux, mn = vert ? ux : uy;
                if (mn > mj) r = 0.f; else if (mn > 1e-3f && mj / mn < r) r = mj / mn;
            }
            int k = 0; for (int kk = 5; kk >= 1; kk--) { float bb = (float)(1 << kk); if ((bb <= 0.25f * Lm || (kk == 1 && Lm >= IC_SB2_MIN)) && bb <= r && ic_streak(sl, vert, kk)) { k = kk; break; } }   // the 2 px copy from 4 px of travel (few samples, small box)
            if (k) { int ix = (vert ? 5 : 0) + k - 1;
                wA = (const ic_u8*)(unsigned long long)sl->sA[ix]; wB = (const ic_u8*)(unsigned long long)sl->sB[ix]; wAuv = wA + p * h; wBuv = wB + p * h;
                int Nb = (int)ic_floorf(Lm / (float)(1 << k) + 0.999f); N = Nb < 1 ? 1 : (Nb > IC_NCAP ? IC_NCAP : Nb); }
        }
        float bwid = (tmax - tmin) / (float)N; int js = 0; float cPend = 0.f;
        float jit = (wA == A && bwid * mv > 1.5f) ? ic_jit(qx, qy, tmin) : 0.5f;   // staggered samples where they're far apart
        for (int bI = 0; bI < N; bI++) {
            float lo = tmin + (float)bI * bwid, hi = bI == N - 1 ? tmax : tmin + (float)(bI + 1) * bwid, wsum = 0.f;
            while (js < sl->n && (sl->t1[js] <= 0.f || (sl->t1[js] < lo && sl->t1[js] > sl->t0[js]) || (sl->t1[js] == sl->t0[js] && sl->t0[js] < lo))) js++;
            for (int k = js; k < sl->n && sl->t0[k] <= hi; k++) {
                float t0 = sl->t0[k], t1 = sl->t1[k]; if (t1 <= 0.f || t1 <= t0) continue;
                float a = t0 > lo ? t0 : lo, e = t1 < hi ? t1 : hi; if (e <= a) continue;
                wsum += sl->w[k] * ((e - a) / (t1 - t0));
            }
            if (wsum <= 0.f) continue;
            // chroma is half size: one chroma sample per two bins (their weights together) is still one per chroma pixel
            cPend += wsum; bool doC = (bI & 1) || bI == N - 1 || bwid * mv > 2.f;
            IC_LSAMP2(wA, wB, wAuv, wBuv, N == 1 && bwid <= 0.f ? tmin : lo + jit * (hi - lo), yv, cv, doC);
            for (int i = 0; i < 4; i++) ay[i] += wsum * yv[i];
            if (doC) { ac[0] += cPend * cv[0]; ac[1] += cPend * cv[1]; cPend = 0.f; }
        }
        if (cPend > 0.f) { IC_LSAMP(wA, wB, wAuv, wBuv, tmax, yv, cv); ac[0] += cPend * cv[0]; ac[1] += cPend * cv[1]; }
    }
    #undef IC_LSAMP
    #undef IC_LSAMP2
    if (sl->pathDbg) ic_path_tint(sl, camQ ? 1 : (cfq.c < 0.6f ? (cfq.ks < 0.5f ? 3 : 2) : (fw > 0.f ? 4 : 0)), ac);
    for (int i = 0; i < 4; i++) { int x = 2 * qx + (i & 1), y = 2 * qy + (i >> 1); if (x < w && y < h) accY[y * w + x] += ay[i]; }
    accUV[qy * w + 2 * qx] += ac[0]; accUV[qy * w + 2 * qx + 1] += ac[1];
    return 1;
}

// Eight pixels at once: nearly everywhere there's no HUD, and a thread each to find that out cost more than the HUD itself. The same results.
// (w a multiple of 8: every plane they read then starts its rows on one)
// ---- the HUD at one moment. A shutter spans several recorded frames; what's drawn over the picture and changes meanwhile (a digit, a
// line popping in, a subtitle going) came out as a mix of its states: half see-through for a frame. It's shown whole instead, as it stands
// in the real frame nearest the shutter's middle (N): there one frame, gone the next. H = 255 where N has a piece of it:
//  - a pair near N (2 further than the shutter reaches: a new piece is known 2 pairs late) saw a solid overlay there with N's own value
//  - its soft fringe (253: the ring round a piece), when at least two pairs saw it
//  - (64: a crosshair that follows what's behind it - inverted, see-through - drawn as its own function of the blurred picture)
//  - in a still picture: a pixel that switches once and holds before and after (a digit, an icon, a menu) - nothing there has a streak to lose
#define IC_HOLD_N 8
struct ic_hold { int n, still, at; unsigned long long A[IC_HOLD_N + 1], f[IC_HOLD_N], L[IC_HOLD_N + 1]; };   // pairs in time order: A[i] -> A[i + 1] (N is A[at]), where f[i] is 0 the two aren't neighbours; L: the frames without their HUD
IC_HD int ic_hold_off(const ic_hold* q, int i, int j, int at, ic_sz c) { const ic_u8 *a = (const ic_u8*)q->A[i], *b = (const ic_u8*)q->A[j]; const int d = ic_absi((int)a[at] - (int)b[at]), u = ic_absi((int)a[c] - (int)b[c]), v = ic_absi((int)a[c + 1] - (int)b[c + 1]); return ic_max2i(d, ic_max2i(u, v)); }
IC_HD void ic_ovl_hold_px(const ic_u8* N, const ic_hold* q, int p, int w, int h, int bw, int bh, ic_u8* H, int x, int y) {
    const long long o = (long long)y * w + x; const int tw = ic_ovl_tw(w), t = ic_clampi(y >> 5, 0, ic_ovl_th(h) - 1) * tw + ic_clampi(x >> 5, 0, tw - 1);
    const int v = N[y * p + x], mid = ic_ovl_centre(w, h, x, y); int ring = 0, on = 0, soft = 0;
    for (int i = 0; i < q->n && !on; i++) {
        const short* f = (const short*)q->f[i]; if (!f || !ic_ovl_flags(f, bw, bh, w, h)[t]) continue;
        const int m = ic_ovl_mask(f, bw, bh)[o], own = i == q->at || i + 1 == q->at; if (m < 3) continue;
        if (mid && ic_ovl_al(f, bw, bh, w, h)[ic_ovl_so(w, h, x, y)]) { if (own) { H[o] = 64; return; } continue; }
        if (m == 252) { if (own) soft = 1; continue; }
        if (own) { on = 1; break; }                                // (it was taken out of N's copy, sure or not yet: ic_hud_plate_quad - what isn't put back is a hole, a crosshair's arm half gone in a slow turn)
        if (m < 251) continue;
        if (ic_absi(v - (int)((const ic_u8*)q->A[i])[y * p + x]) <= (m <= 253 ? 8 : 12)) { if (m <= 253) ring++; else on = 1; }
    }
    // seen over the whole shutter, not one pair: at 240 fps and up the picture right beside a piece moves so little from one frame to the next
    // that a soft spot of it looks unchanged, and stood sharp in the streak as a line along the piece. The HUD keeps its value or
    // changes in a step (a digit ticking); what wanders over the shutter is picture, or a rim it shines through. And a pixel at the
    // very edge that keeps its value all along is the piece itself, whole
    if ((on || soft) && q->n >= 4) {
        int lo = v, hi = v, st = 0, u = ((const ic_u8*)q->A[0])[y * p + x];
        for (int i = 0; i <= q->n; i++) { const int c = ((const ic_u8*)q->A[i])[y * p + x]; st = ic_max2i(st, ic_absi(c - u)); u = c; lo = ic_min2(lo, c); hi = ic_max2i(hi, c); }
        if (on && hi - lo >= 16 && 5 * st < 3 * (hi - lo)) {         // (beside a piece that keeps its value, that is: a note fading out changes all over)
            const short *f0 = q->at > 0 ? (const short*)q->f[q->at - 1] : 0, *f1 = q->at < q->n ? (const short*)q->f[q->at] : 0; bool by = false;
            for (int k = 0; k < 25 && !by; k++) {
                const int X = ic_clampi(x + k % 5 - 2, 0, w - 1), Y = ic_clampi(y + k / 5 - 2, 0, h - 1); const ic_sz z = (ic_sz)Y * w + X;
                if (k == 12 || !((f0 && ic_ovl_mask(f0, bw, bh)[z] >= 251) || (f1 && ic_ovl_mask(f1, bw, bh)[z] >= 251))) continue;
                const int c = N[Y * p + X]; by = true; for (int i = 0; i <= q->n && by; i++) by = ic_absi((int)((const ic_u8*)q->A[i])[Y * p + X] - c) <= 8;
            }
            if (by) { on = 0; ring = 0; soft = 1; }
        }
        else if (!on && hi - lo <= 6) on = 1;
    }
    if (!on && ring < 2 && q->still && q->n >= 3) {                 // one step, steady on both sides, and nothing moving around but, at most, in the step itself (a line of text popping in "comes" from the one above)
        const ic_sz c = (ic_sz)p * h + (ic_sz)(y >> 1) * p + (x & ~1);
        if (ic_hold_off(q, 0, q->n, y * p + x, c) >= 16) {
            int at = -1; for (int i = 0; i < q->n && at > -2; i++) { const int d = ic_hold_off(q, i, i + 1, y * p + x, c); if (d >= 16) at = at < 0 ? i : -2; else if (d > 8) at = -2; }
            if (at >= 0) { on = 1; const int bx = ic_clampi(x >> 3, 0, bw - 1), by = ic_clampi(y >> 3, 0, bh - 1);
                for (int i = 0; i < q->n && on; i++) { const short* f = (const short*)q->f[i]; if (!f || ic_ovl_cells(f, bw, bh, w, h)[3 * t + 2] > 0) { on = 0; break; } if (i == at) continue;   // (nor most of the picture: a plain wall coming in with a turn has no motion to be found either)
                   
                    for (int k = 0; k < 9; k++) { const int j = 2 * (ic_clampi(by + k / 3 - 1, 0, bh - 1) * bw + ic_clampi(bx + k % 3 - 1, 0, bw - 1)); if (f[j] | f[j + 1]) { on = 0; break; } } } }
        }
    }
    // (200: seen as whole, but another value in the frame before and in the one after: a see-through panel's rim, or the very edge of a piece, with
    // the picture passing behind. A digit ticking over keeps the one or the other)
    int d0 = 99, d1 = 99; if (on && q->n) { if (q->at > 0) d0 = ic_absi(v - (int)((const ic_u8*)q->A[q->at - 1])[y * p + x]); if (q->at < q->n) d1 = ic_absi(v - (int)((const ic_u8*)q->A[q->at + 1])[y * p + x]); if (q->at <= 0) d0 = d1; if (q->at >= q->n) d1 = d0; }
    const bool pass = on && q->n && ic_min2(d0, d1) >= 3 && ic_max2i(d0, d1) >= 6;
    H[o] = on || ring >= 2 ? (pass ? 200 : 255) : soft ? 128 : 0;   // 128: the soft rim of a piece in N itself
    // How much of the picture shows through it: the frames of the shutter tell. What's behind changes from one to the next, and the pixel with it by
    // its share (0: solid, keeps its value; 1: a glow added on top). Known, it's drawn as it was with that share of what the blur changed behind
    // it - right for a thin white ring at a quarter's strength as for a letter's edge. (Such a ring was drawn as recorded: a row of dark and bright dots,
    // each its own piece of the unblurred picture.) Together with the pixels of the piece beside it: one pixel's few values are too noisy
    if (H[o] && H[o] != 255 && q->n >= 2) {
        float suu = 0.f, suv = 0.f, svv = 0.f, own = 0.f, back = 0.f; int solid = 0; bool step = false;   // step: it changed once, and stood before and after (a row of text moving up): solid
        for (int k = 0; k < 9; k++) { const int X = x + k % 3 - 1, Y = y + k / 3 - 1; if (X < 0 || Y < 0 || X >= w || Y >= h) continue; const long long z = (long long)Y * w + X;
            if (k != 4) { bool in = false; for (int i = q->at - 1; i <= q->at && !in; i++) if (i >= 0 && i < q->n && q->f[i]) in = ic_ovl_mask((const short*)q->f[i], bw, bh)[z] >= 251; if (!in) continue; }
            float u[IC_HOLD_N + 1], g[IC_HOLD_N + 1], mu = 0.f, mg = 0.f; for (int i = 0; i <= q->n; i++) { u[i] = (float)((const ic_u8*)q->L[i])[Y * p + X]; g[i] = (float)((const ic_u8*)q->A[i])[Y * p + X]; mu += u[i]; mg += g[i]; }
            const float in = 1.f / (float)(q->n + 1), wt = k == 4 ? 2.f : 1.f; mu *= in; mg *= in; float ow = 0.f, bk = 0.f; for (int i = 0; i <= q->n; i++) { suu += wt * (u[i] - mu) * (u[i] - mu); suv += wt * (u[i] - mu) * (g[i] - mg); svv += wt * (g[i] - mg) * (g[i] - mg); ow += (g[i] - mg) * (g[i] - mg); bk += (u[i] - mu) * (u[i] - mu); }
            if (k == 4) { own = ow; back = bk; float top = 0.f, next = 0.f; for (int i = 1; i <= q->n; i++) { const float d = ic_absf(g[i] - g[i - 1]); if (d > top) { next = top; top = d; } else if (d > next) next = d; } step = top >= 12.f && next <= 3.f; } else if (ow <= 4.f * (float)(q->n + 1) && bk >= 8.f * ow) solid = 1; }
        const float all = (float)(q->n + 1); if (step) H[o] = 255; else if (own <= 4.f * all) { if (back >= 60.f * all) H[o] = 255; }            // (keeps its own value whatever goes by behind. Right beside one that does - a letter's edge - its share is told by that one's colour, ic_ovl_sharp_quad: a few noisy values know less)
        else if (!solid && suu >= 60.f * all) { const float sl = suv / suu, left = svv - sl * suv; if (sl >= 0.12f && left <= 0.6f * svv) H[o] = (ic_u8)(130 + (int)(63.f * ic_clampf(sl, 0.f, 1.f) + 0.5f)); else if (svv <= 9.f * all) H[o] = 255; }
    }
}
IC_HD void ic_ovl_hold_oct(const ic_u8* N, const ic_hold* q, int p, int w, int h, int bw, int bh, ic_u8* H, int ox, int y) {
    const int x0 = 8 * ox;
    if (!(w & 7) && !(q->still && q->n >= 3)) {                      // no pair saw any of the HUD near: nothing (what's still is asked pixel by pixel)
        const int t = ic_clampi(y >> 5, 0, ic_ovl_th(h) - 1) * ic_ovl_tw(w) + (x0 >> 5); bool any = false;
        for (int i = 0; i < q->n && !any; i++) any = q->f[i] && ic_ovl_flags((const short*)q->f[i], bw, bh, w, h)[t];
        if (!any) { ic_st8(H + (ic_sz)y * w + x0, 0); return; }
    }
    for (int x = x0; x < x0 + 8 && x < w; x++) ic_ovl_hold_px(N, q, p, w, h, bw, bh, H, x, y);
}
// ---- the picture without its HUD. Everything that moves pixels (the search's clean-ups, the turn, every way of drawing) works on this copy of
// a frame: where the pairs before and after it found the HUD, the picture behind it - from the frame after or before, where the turn has
// brought it out from behind; hidden there too: carried in from around. Inside a panel (hud_regions.h) the picture as it was before the panel
// coloured it. So nothing of the HUD can be dragged along, whatever draws.
// what a pair found holds for the pair before it too, as far as it was there already: known late (a turn begins, a panel's rim passes something
// bright at last), but nothing new. fq gets fn's, where fq's own two frames A and B show it standing. Goes back through every pair still to
// be drawn, so a shutter never mixes frames with and without a piece of the HUD
IC_HD void ic_hud_back_px(const ic_u8* A, const ic_u8* B, short* fq, const short* fn, int p, int w, int h, int bw, int bh, int x, int y) {
    const ic_sz o = (ic_sz)y * w + x; const int v = ic_ovl_mask(fn, bw, bh)[o]; if (v < 251) return;
    ic_u8* M = ic_ovl_mask(fq, bw, bh) + o; if (*M >= 251) return;
    bool on = v != 252 && ic_absi((int)A[y * p + x] - (int)B[y * p + x]) <= 8;
    for (int k = 0; k < 9 && !on; k++) { if (v != 252 && k != 4) continue; int ax, ay, cx, cy; const int X = x + k % 3 - 1, Y = y + k / 3 - 1; ic_hud_grad(A, p, w, h, X, Y, &ax, &ay); ic_hud_grad(B, p, w, h, X, Y, &cx, &cy); on = ic_hud_same(ax, ay, cx, cy); }
    if (!on) return; *M = (ic_u8)(v == 254 ? 255 : v); const int tw = ic_ovl_tw(w), th = ic_ovl_th(h); ic_u8* F = ic_ovl_flags(fq, bw, bh, w, h);
    for (int j = 0; j < 4; j++) { const int X = x + (j & 1 ? 16 : -16), Y = y + (j & 2 ? 16 : -16); F[ic_clampi(Y >> 5, 0, th - 1) * tw + ic_clampi(X >> 5, 0, tw - 1)] = 1; }
}
IC_HD void ic_hud_back_oct(const ic_u8* A, const ic_u8* B, short* fq, const short* fn, int p, int w, int h, int bw, int bh, int ox, int y) {
    const int x0 = 8 * ox; if (!ic_ovl_flags(fn, bw, bh, w, h)[(y >> 5) * ic_ovl_tw(w) + (x0 >> 5)]) return;   // (none of its mask near)
    for (int x = x0; x < x0 + 8 && x < w; x++) ic_hud_back_px(A, B, fq, fn, p, w, h, bw, bh, x, y);
}
// the small map the panels are worked out from: per 4x4 pixels the mean colour of those that aren't the HUD's edges, and how many are; after it
// the mean brightness of all sixteen (a byte each)
IC_HD void ic_hud_cell4(const ic_u8* F, const short* f, int p, int w, int h, int bw, int bh, ic_u8* out, int cx, int cy) {
    int s = 0, n = 0, m = 0, g = 0, u = 0, v = 0, c = 0, a = 0, all = 0;
    for (int k = 0; k < 16; k++) { const int x = 4 * cx + (k & 3), y = 4 * cy + (k >> 2); if (x >= w || y >= h) continue; const int e = ic_ovl_mask(f, bw, bh)[(ic_sz)y * w + x]; m += e >= 252 || e == 2; g += e == 2; a += F[y * p + x]; all++; if (e < 3) { s += F[y * p + x]; n++; } }
    for (int k = 0; k < 4; k++) { const int x = 2 * cx + (k & 1), y = 2 * cy + (k >> 1); if (2 * x >= w || 2 * y >= h) continue; const ic_u8* q = F + p * h + y * p + 2 * x; u += q[0]; v += q[1]; c++; }
    ic_u8* o = out + 4 * (cy * ic_ovl_b4w(w) + cx); if (all) out[4 * (ic_sz)ic_ovl_b4w(w) * ic_ovl_b4h(h) + cy * ic_ovl_b4w(w) + cx] = (ic_u8)((a + all / 2) / all); o[0] = n ? (ic_u8)((s + n / 2) / n) : 0; o[1] = c ? (ic_u8)((u + c / 2) / c) : 128; o[2] = c ? (ic_u8)((v + c / 2) / c) : 128; o[3] = m ? (ic_u8)(g == m ? m + 16 : m) : n ? 0 : 255;   // 17..32: edges remembered only, none to be seen now; 255: nothing to see here, though not an edge
}
// what the CPU sends back: per 4x4 pixels which panel (0 none, 255 a cell with edges in it), and per panel {a, b of Y, U, V}; a = 0: solid
#define IC_HUD_OPAQUE 0.25f
#define IC_HUD_BOX 254                                      // (HudRegions::switches)
IC_HD ic_sz ic_hud_reg_bytes(int w, int h) { return ic_al16((ic_sz)ic_ovl_b4w(w) * ic_ovl_b4h(h)) + 256 * 16; }
struct ic_hudreg { const ic_u8 *R, *F, *m0, *m1; int p, w, h; };   // m0, m1: the masks of the pairs before and after (0: none)
IC_HD const float* ic_hud_tab(const ic_hudreg* q, int lab) { return (const float*)(q->R + ic_al16((ic_sz)ic_ovl_b4w(q->w) * ic_ovl_b4h(q->h))) + 4 * lab; }
IC_HD int ic_hud_edge(const ic_hudreg* q, int x, int y) { const ic_sz o = (ic_sz)y * q->w + x; return (q->m0 && q->m0[o] >= 3) || (q->m1 && q->m1[o] >= 3); }
IC_HD int ic_hud_lab(const ic_hudreg* q, int x, int y) {           // the panel a pixel lies in (one that isn't an edge itself): in a cell with edges, the nearest clear cell's on its side of them
    if (!q->R) return 0; const int W4 = ic_ovl_b4w(q->w); const int l = q->R[(y >> 2) * W4 + (x >> 2)]; if (l != 255) return l;
    int open = 15; for (int k = 1; k <= 8 && open; k++) for (int d = 0; d < 4; d++) { if (!(open >> d & 1)) continue; const int X = x + k * ((d == 0) - (d == 1)), Y = y + k * ((d == 2) - (d == 3));
        if (X < 0 || Y < 0 || X >= q->w || Y >= q->h || ic_hud_edge(q, X, Y)) { open &= ~(1 << d); continue; } const int m = q->R[(Y >> 2) * W4 + (X >> 2)]; if (m != 255) return m; }
    // shut in between edges (a digit and its plate's rim): the side of them that looks like it
    int best = 48, lab = 0; for (int d = 0; d < 4; d++) for (int k = 2; k <= 14; k++) { const int X = x + k * ((d == 0) - (d == 1)), Y = y + k * ((d == 2) - (d == 3)); if (X < 0 || Y < 0 || X >= q->w || Y >= q->h) break;
        const int m = q->R[(Y >> 2) * W4 + (X >> 2)]; if (m == 255) continue; const int e = ic_absi((int)q->F[Y * q->p + X] - (int)q->F[y * q->p + x]) + k; if (e < best) { best = e; lab = m; } break; }
    return lab;
}
// where the picture behind the HUD in an 8x8 block of S is to be found in the neighbour O: the motion, of those around, under which what can be
// seen around the block fits best there. {x, y}, x = 32767: none does. sg: 1 O is the later frame, -1 the earlier; both raw
#define IC_HUD_NOVEC 32767
// V (ic_hud_see_word; 0: not known yet): only blocks with something hidden in them are asked, and what's hidden isn't compared
IC_HD void ic_hud_vec_block(const ic_u8* S, const ic_u8* O, const short* f, const ic_u8* V, int sg, int p, int w, int h, int bw, int bh, short* out, int bx, int by) {
    short* v = out + 2 * (by * bw + bx); v[0] = IC_HUD_NOVEC; v[1] = 0; const int t = (by >> 2) * ic_ovl_tw(w) + (bx >> 2);
    if (V) { bool any = false; for (int y = 8 * by; y < 8 * by + 8 && y < h && !any; y++) for (int x = 8 * bx; x < 8 * bx + 8 && x < w; x++) any = any || !V[(ic_sz)y * w + x]; if (!any) return; }
    else if (!ic_ovl_flags(f, bw, bh, w, h)[t]) return;
    const ic_u8* M = ic_ovl_mask(f, bw, bh); const short* c = ic_ovl_cells(f, bw, bh, w, h) + 3 * t; const short* tl = ic_tiles_of(f, bw, bh) + IC_TSTRIDE * (ic_clampi(by / IC_TILE, 0, (bh + IC_TILE - 1) / IC_TILE - 1) * ic_tiles_w(bw) + ic_clampi(bx / IC_TILE, 0, ic_tiles_w(bw) - 1));
    float best = 1e9f; int still = 0, sn = 0;
    for (int k = -2; k < IC_TCAND && k < tl[0]; k++) {
        const int vx = sg * (k == -2 ? 0 : k == -1 ? c[0] : tl[2 + 2 * k]), vy = sg * (k == -2 ? 0 : k == -1 ? c[1] : tl[3 + 2 * k]); if (k > -2 && !vx && !vy) continue; if (k == -1 && !c[2]) continue;
        int e = 0, n = 0;
        for (int j = 0; j < 144; j++) {                             // every 3rd pixel of 36x36 around it
            const int x = 8 * bx + 4 + 3 * (j % 12) - 17, y = 8 * by + 4 + 3 * (j / 12) - 17, X = x + vx, Y = y + vy; if (x < 0 || y < 0 || x >= w || y >= h || X < 0 || Y < 0 || X >= w || Y >= h) continue;
            if (M[y * w + x] >= 3 || M[Y * w + X] >= 3) continue; e += ic_min2(ic_absi((int)S[y * p + x] - (int)O[Y * p + X]), 40); n++;
        }
        if (k == -2) { still = e; sn = n; continue; }                // (not moving isn't an answer, only the measure: it's no use looking behind something that never moves)
        if (n < 16) continue; const float q = (float)e / (float)n; if (q < best) { best = q; v[0] = (short)vx; v[1] = (short)vy; }
    }
    if (best > 10.f && !(sn >= 16 && best * 2.f < (float)still / (float)sn)) v[0] = IC_HUD_NOVEC;
}
// a value no picture could give through this panel is something on it (an icon's inside), not the picture
IC_HD int ic_hud_through(const float* g, int v) { const float t = ((float)v - g[1]) / g[0]; return t >= -12.f && t <= 267.f; }
// how many bytes of eight are 0 before the first that isn't (8 .. : none is), and the same from the other end, + 1
IC_HD int ic_first8(unsigned long long v) { if (!v) return 8; int n = 0; if (!(v & 0xffffffffull)) { n += 4; v >>= 32; } if (!(v & 0xffffull)) { n += 2; v >>= 16; } return v & 0xffull ? n : n + 1; }
IC_HD int ic_last8(unsigned long long v) { if (!v) return 9; int n = 1; if (!(v >> 32)) { n += 4; v <<= 32; } if (!(v >> 48)) { n += 2; v <<= 16; } return v >> 56 ? n : n + 1; }
// where there's picture to be seen, for every pixel once: 0 hidden by the HUD, else 1 + the panel it's seen through (1: none). Four pixels at a
// time: nearly everywhere there's nothing near. (ic_hud_plate_quad asked it anew for every pixel it looked at on its way to clear ones, up to
// 200 times over: a quarter of all the time a blur took)
IC_HD void ic_hud_see_word(const ic_u8* S, const short* f0, const short* f1, const ic_u8* R, int p, int w, int h, int bw, int bh, ic_u8* V, int x4, int y) {
    const int x0 = 4 * x4, tw = ic_ovl_tw(w), t = (y >> 5) * tw + (x0 >> 5), cell = R ? R[(y >> 2) * ic_ovl_b4w(w) + x4] : 0; ic_u8* o = V + (ic_sz)y * w + x0;
    if (!cell && !(f0 && ic_ovl_flags(f0, bw, bh, w, h)[t]) && !(f1 && ic_ovl_flags(f1, bw, bh, w, h)[t])) { for (int i = 0; i < 4 && x0 + i < w; i++) o[i] = 1; return; }
    ic_hudreg q; q.R = R; q.F = S; q.m0 = f0 ? ic_ovl_mask(f0, bw, bh) : 0; q.m1 = f1 ? ic_ovl_mask(f1, bw, bh) : 0; q.p = p; q.w = w; q.h = h;
    for (int i = 0; i < 4 && x0 + i < w; i++) { const int x = x0 + i; if (ic_hud_edge(&q, x, y)) { o[i] = 0; continue; } const int l = ic_hud_lab(&q, x, y); if (!l) { o[i] = 1; continue; } const float* g = ic_hud_tab(&q, l); o[i] = g[0] > 0.f && ic_hud_through(g, S[y * p + x]) ? (ic_u8)(1 + l) : 0; }
}
// ... per 8x8 block, after the copy's own picture (ic_hud_tail, 4 bytes each): how many of its pixels are hidden, and (+128: seen through a panel, some of it) what the others show on average (Y, U, V, the
// panels' colour off). Then once more: what a hidden block may show, from the nearest open ones each way
IC_HD ic_sz ic_hud_tail(int bw, int bh) { return (ic_sz)bw * bh * 8; }
IC_HD float ic_hud_off(const float* T, float v, int l, int c) { if (l < 2) return v; const float* g = T + 4 * (l - 1); if (g[0] == 1.f && g[1 + c] == 0.f) return v; return ic_clampf((v - g[1 + c]) / g[0], 0.f, 255.f); }
IC_HD bool ic_hud_plain(const float* z) { return z[0] == 1.f && z[1] == 0.f && z[2] == 0.f && z[3] == 0.f; }
IC_HD void ic_hud_take(const ic_u8* V, const ic_u8* S, const float* T, int p, int w, float* sum, float* n, int* J, int X, int Y, int j) {
    const int z = V[(ic_sz)Y * w + X]; const float u = 1.f / (float)(j * j); *sum += u * (z == 1 ? (float)S[Y * p + X] : ic_clampf(((float)S[Y * p + X] - T[4 * z - 3]) / T[4 * z - 4], 0.f, 255.f)); *n += u; *J = ic_min2(*J, 4 * j); }
IC_HD int ic_hud_quad(const ic_u8* V, int w, int X, int Y) { const ic_u8* z = V + (ic_sz)Y * w + X; return z[0] && z[1] && z[w] && z[w + 1] ? z[0] : 0; }
IC_HD void ic_hud_hid_block(const ic_u8* S, const ic_u8* V, ic_u8* D, const ic_u8* R, int p, int w, int h, int bw, int bh, int bx, int by) {
    const float* T = R ? (const float*)(R + ic_al16((ic_sz)ic_ovl_b4w(w) * ic_ovl_b4h(h))) : 0; int n = 0, m = 0, c = 0, pan = 0; float a = 0.f, u = 0.f, v = 0.f;
    for (int y = 8 * by; y < 8 * by + 8 && y < h; y++) for (int x = 8 * bx; x < 8 * bx + 8 && x < w; x++) { const int l = V[(ic_sz)y * w + x]; if (!l) { n++; continue; } pan |= l > 1; m++; a += ic_hud_off(T, S[y * p + x], l, 0); }
    if (m) for (int y = 4 * by; y < 4 * by + 4 && y < h / 2; y++) for (int x = 4 * bx; x < 4 * bx + 4 && x < w / 2; x++) { const ic_u8* z = V + (ic_sz)(2 * y) * w + 2 * x; const int l = z[0]; if (!l || !z[1] || !z[w] || !z[w + 1]) continue; const ic_u8* q = S + p * h + y * p + 2 * x; u += ic_hud_off(T, q[0], l, 1); v += ic_hud_off(T, q[1], l, 2); c++; }
    ic_u8* o = D + (ic_sz)p * h * 3 / 2 + 4 * ((ic_sz)by * bw + bx); if (m && !c) { m = 0; if (n < 64) n = 64 - 1; }
    o[0] = (ic_u8)(n | pan << 7); o[1] = m ? (ic_u8)(a / m + .5f) : 0; o[2] = m ? (ic_u8)(u / c + .5f) : 128; o[3] = m ? (ic_u8)(v / c + .5f) : 128;
}
IC_HD void ic_hud_fill_block(ic_u8* D, int p, int h, int bw, int bh, int bx, int by) {
    const ic_u8* M = D + (ic_sz)p * h * 3 / 2; const ic_u8* m = M + 4 * ((ic_sz)by * bw + bx); ic_u8* o = D + (ic_sz)p * h * 3 / 2 + 4 * ((ic_sz)(bh + by) * bw + bx); if ((m[0] & 127) < 48) { o[0] = m[0] & 127; o[1] = m[1]; o[2] = m[2]; o[3] = m[3]; return; }
    float s[3] = {0.f, 0.f, 0.f}, n = 0.f; int J = 16;
    for (int k = 0; k < 8; k++) { const int dx = k == 0 || k == 1 || k == 7 ? 1 : k >= 3 && k <= 5 ? -1 : 0, dy = k >= 1 && k <= 3 ? 1 : k >= 5 ? -1 : 0;
        for (int j = 1; j <= J; j++) { const int X = bx + j * dx, Y = by + j * dy; if (X < 0 || Y < 0 || X >= bw || Y >= bh) break; const ic_u8* q = M + 4 * ((ic_sz)Y * bw + X); if ((q[0] & 127) >= 48) continue; const float e = 1.f / (float)(j * j * (dx && dy ? 2 : 1)); s[0] += e * q[1]; s[1] += e * q[2]; s[2] += e * q[3]; n += e; J = ic_min2(J, 4 * j); break; } }
    o[0] = n > 0.f ? 64 : 255; for (int c = 0; c < 3; c++) o[1 + c] = n > 0.f ? (ic_u8)(s[c] / n + .5f) : c ? 128 : 0;
}
// ... at (x, y), component c; -1: nothing is known round there
IC_HD float ic_hud_fill_at(const ic_u8* D, int p, int h, int bw, int bh, float x, float y, int c) {
    const ic_u8* F = D + (ic_sz)p * h * 3 / 2 + 4 * (ic_sz)bh * bw; float fx = ic_clampf((x - 3.5f) * .125f, 0.f, (float)(bw - 1)), fy = ic_clampf((y - 3.5f) * .125f, 0.f, (float)(bh - 1)); const int x0 = (int)fx, y0 = (int)fy; fx -= x0; fy -= y0; float s = 0.f, n = 0.f;
    for (int k = 0; k < 4; k++) { const int X = ic_min2(x0 + (k & 1), bw - 1), Y = ic_min2(y0 + (k >> 1), bh - 1); const ic_u8* q = F + 4 * ((ic_sz)Y * bw + X); if (q[0] == 255) continue; const float e = (k & 1 ? fx : 1.f - fx) * (k & 2 ? fy : 1.f - fy) + 1e-4f; s += e * q[1 + c]; n += e; }
    return n > 0.f ? s / n : -1.f;
}
// S: the frame, D: the copy; V: ic_hud_see_word; V0/V1: ic_hud_vec_block towards O0/O1; f0/O0: the pair before it and that pair's first frame, f1/O1: the pair after it and its second (0: none; both without their HUD already ; how: 1 O1 is as recorded, its panels' colour still on it; 4 O0 is; 2 quick - what's hidden deep in the HUD comes from the blocks round it: ic_hud_fill_block; 8 four ways looked, not eight (Fast))
IC_HD void ic_hud_plate_quad(const ic_u8* S, ic_u8* D, const ic_u8* V, const ic_u8* O0, const ic_u8* O1, const short* V0, const short* V1, const ic_u8* R, int how, int p, int w, int h, int bw, int bh, int qx, int qy) {
    const bool raw = (how & 1) != 0, quick = (how & 2) != 0, raw0 = (how & 4) != 0, four = (how & 8) != 0;
    const int x0 = 2 * qx, y0 = 2 * qy; const ic_u8* Suv = S + p * h; ic_u8* Duv = D + p * h; int all = 1;
    for (int i = 0; i < 4 && all; i++) { const int x = x0 + (i & 1), y = y0 + (i >> 1); if (x < w && y < h) all = V[(ic_sz)y * w + x] == 1; }
    if (all) { for (int i = 0; i < 4; i++) { const int x = x0 + (i & 1), y = y0 + (i >> 1); if (x < w && y < h) D[y * p + x] = S[y * p + x]; } Duv[qy * p + x0] = Suv[qy * p + x0]; Duv[qy * p + x0 + 1] = Suv[qy * p + x0 + 1]; return; }   // (the picture as it is)
    const int bi = 2 * (ic_clampi(qy >> 2, 0, bh - 1) * bw + ic_clampi(qx >> 2, 0, bw - 1)); const short* c1 = V1 && V1[bi] != IC_HUD_NOVEC ? V1 + bi : 0; const short* c0 = V0 && V0[bi] != IC_HUD_NOVEC ? V0 + bi : 0;
    const float* T = R ? (const float*)(R + ic_al16((ic_sz)ic_ovl_b4w(w) * ic_ovl_b4h(h))) : 0;
    // the picture behind, at (x, y) of plane F, component c of the panel's line (0 luma)
    const int kx = ic_clampi(qx >> 2, 0, bw - 1), ky = ic_clampi(qy >> 2, 0, bh - 1); const ic_u8* hm = D + (ic_sz)p * h * 3 / 2; bool deep = quick && (hm[4 * (ky * bw + kx)] & 127) >= 64;   // (well inside: nothing open within reach)
    for (int k = 0; k < 9 && deep; k++) deep = (hm[4 * (ic_clampi(ky + k / 3 - 1, 0, bh - 1) * bw + ic_clampi(kx + k % 3 - 1, 0, bw - 1))] & 127) >= 64;
    int l4[4], hid = 0;
    for (int i = 0; i < 4; i++) {
        const int x = x0 + (i & 1), y = y0 + (i >> 1); l4[i] = -1; if (x >= w || y >= h) continue;
        const int l = V[(ic_sz)y * w + x]; l4[i] = l; if (l) { D[y * p + x] = l == 1 ? S[y * p + x] : (ic_u8)(ic_hud_off(T, S[y * p + x], l, 0) + 0.5f); continue; }
        hid++; float sum = 0.f, n = 0.f;
        if (c1) { const int X = x + c1[0], Y = y + c1[1]; if (X >= 0 && Y >= 0 && X < w && Y < h && V[(ic_sz)Y * w + X]) { sum += raw ? ic_hud_off(T, O1[Y * p + X], V[(ic_sz)Y * w + X], 0) : (float)O1[Y * p + X]; n += 1.f; } }
        if (c0) { const int X = x + c0[0], Y = y + c0[1]; if (X >= 0 && Y >= 0 && X < w && Y < h && V[(ic_sz)Y * w + X]) { sum += raw0 ? ic_hud_off(T, O0[Y * p + X], V[(ic_sz)Y * w + X], 0) : (float)O0[Y * p + X]; n += 1.f; } }
        if (n <= 0.f) {
            // (the first clear one to the right and to the left out of eight looked at at once, then up and down (and slantwise) no further than counts)
            int J = 8; if (quick && !deep) { const ic_u8* o = V + (ic_sz)y * w + x; if (x + 11 < w) { const int j = ic_first8(ic_px8(o + 1)) + 1; if (j <= 8) ic_hud_take(V, S, T, p, w, &sum, &n, &J, x + j, y, j); } if (x >= 8) { const int j = ic_last8(ic_px8(o - 8)); if (j <= 8) ic_hud_take(V, S, T, p, w, &sum, &n, &J, x - j, y, j); }
                for (int k = 0; k < (four ? 2 : 6); k++) for (int j = 1; j <= J; j++) { const int X = k < 2 ? x : k & 2 ? x + j : x - j, Y = k & 1 ? y + j : y - j; if (X < 0 || Y < 0 || X >= w || Y >= h) break; if (V[(ic_sz)Y * w + X]) { ic_hud_take(V, S, T, p, w, &sum, &n, &J, X, Y, j); break; } } }
            if (!quick) { int open = 255; J = 64; for (int j = 1; j <= J && open; j += j < 8 ? 1 : j < 16 ? 2 : 4) for (int k = 0; k < 8; k++) {   // from around: the first clear pixel each way, the near ones most (one much further off than the nearest wouldn't count; far off, not every pixel is looked at)
            if (!(open >> k & 1)) continue; const int X = x + j * ((k & 1) ? (k < 4 ? 1 : -1) : (k == 0 ? 1 : k == 4 ? -1 : 0)), Y = y + j * ((k & 1) ? (k == 1 || k == 7 ? 1 : -1) : (k == 2 ? 1 : k == 6 ? -1 : 0));
            if (X < 0 || Y < 0 || X >= w || Y >= h) { open &= ~(1 << k); continue; } const int z = V[(ic_sz)Y * w + X]; if (!z) continue;
            const float u = 1.f / (float)(j * j); sum += u * (z == 1 ? (float)S[Y * p + X] : ic_clampf(((float)S[Y * p + X] - T[4 * z - 3]) / T[4 * z - 4], 0.f, 255.f)); n += u; open &= ~(1 << k); J = ic_min2(J, 4 * j); } }
            const float e = 1.f / 100.f, z = quick ? ic_hud_fill_at(D, p, h, bw, bh, (float)x, (float)y, 0) : -1.f; if (z >= 0.f) { sum += e * z; n += e; } }   // (further off: from the open blocks)
        D[y * p + x] = n > 0.f ? (ic_u8)(sum / n + 0.5f) : S[y * p + x];
    }
    if (hid < 4 && hid * 2 <= 4) {                                   // enough of the quad is picture: its colour, off the panel's
        int l = 1; for (int i = 0; i < 4; i++) if (l4[i] > 0) l = l4[i];
        for (int c = 0; c < 2; c++) { const float v = Suv[qy * p + x0 + c]; const float* g = l > 1 ? T + 4 * (l - 1) : 0; Duv[qy * p + x0 + c] = !g || (g[0] == 1.f && g[2 + c] == 0.f) ? Suv[qy * p + x0 + c] : (ic_u8)(ic_clampf((v - g[2 + c]) / g[0], 0.f, 255.f) + 0.5f); }
        if (!hid) return;
    }
    float u = 0.f, v = 0.f, n = 0.f;
    if (c1) { const int X = (x0 + c1[0]) & ~1, Y = (y0 + c1[1]) & ~1; if (X >= 0 && Y >= 0 && X + 1 < w && Y + 1 < h && ic_hud_quad(V, w, X, Y)) { const ic_u8* z = O1 + p * h + (Y / 2) * p + X; const int l = raw ? ic_hud_quad(V, w, X, Y) : 0; u += l ? ic_hud_off(T, z[0], l, 1) : (float)z[0]; v += l ? ic_hud_off(T, z[1], l, 2) : (float)z[1]; n += 1.f; } }
    if (c0) { const int X = (x0 + c0[0]) & ~1, Y = (y0 + c0[1]) & ~1; if (X >= 0 && Y >= 0 && X + 1 < w && Y + 1 < h && ic_hud_quad(V, w, X, Y)) { const ic_u8* z = O0 + p * h + (Y / 2) * p + X; const int l = raw0 ? ic_hud_quad(V, w, X, Y) : 0; u += l ? ic_hud_off(T, z[0], l, 1) : (float)z[0]; v += l ? ic_hud_off(T, z[1], l, 2) : (float)z[1]; n += 1.f; } }
    if (n <= 0.f) { int open = deep ? 0 : 15, J = quick ? 6 : 32; for (int j = 1; j <= J && open; j += j < 8 ? 1 : j < 16 ? 2 : 4) for (int k = 0; k < 4; k++) {
        if (!(open >> k & 1)) continue; const int X = x0 + 2 * j * ((k == 0) - (k == 1)), Y = y0 + 2 * j * ((k == 2) - (k == 3)); if (X < 0 || Y < 0 || X + 1 >= w || Y + 1 >= h) { open &= ~(1 << k); continue; }
        const int l = ic_hud_quad(V, w, X, Y); if (!l) continue; const float e = 1.f / (float)(j * j); const ic_u8* z = Suv + (Y / 2) * p + X; u += e * ic_hud_off(T, z[0], l, 1); v += e * ic_hud_off(T, z[1], l, 2); n += e; open &= ~(1 << k); J = ic_min2(J, 4 * j); }
        const float e = 1.f / 36.f, zu = quick ? ic_hud_fill_at(D, p, h, bw, bh, x0 + .5f, y0 + .5f, 1) : -1.f; if (zu >= 0.f) { u += e * zu; v += e * ic_hud_fill_at(D, p, h, bw, bh, x0 + .5f, y0 + .5f, 2); n += e; } }
    Duv[qy * p + x0] = n > 0.f ? (ic_u8)(u / n + 0.5f) : Suv[qy * p + x0]; Duv[qy * p + x0 + 1] = n > 0.f ? (ic_u8)(v / n + 0.5f) : Suv[qy * p + x0 + 1];
}
IC_HD bool ic_hud_plate_all(const ic_u8* S, ic_u8* D, const ic_u8* V, int p, int w, int h, int ox, int qy) {
    const int x0 = 8 * ox, y0 = 2 * qy; const unsigned long long one = 0x0101010101010101ull;
    if (!(w & 7) && y0 + 1 < h && ic_ld8(V + (ic_sz)y0 * w + x0) == one && ic_ld8(V + (ic_sz)(y0 + 1) * w + x0) == one) {   // (the picture as it is)
        ic_st8(D + (ic_sz)y0 * p + x0, ic_ld8(S + (ic_sz)y0 * p + x0)); ic_st8(D + (ic_sz)(y0 + 1) * p + x0, ic_ld8(S + (ic_sz)(y0 + 1) * p + x0));
        const ic_sz c = (ic_sz)(h + qy) * p + x0; ic_st8(D + c, ic_ld8(S + c)); return true; }
    return false;
}
IC_HD void ic_hud_plate_oct(const ic_u8* S, ic_u8* D, const ic_u8* V, const ic_u8* O0, const ic_u8* O1, const short* V0, const short* V1, const ic_u8* R, int how, int p, int w, int h, int bw, int bh, int ox, int qy) {
    if (!ic_hud_plate_all(S, D, V, p, w, h, ox, qy)) for (int qx = 4 * ox; qx < 4 * ox + 4 && qx < w / 2; qx++) ic_hud_plate_quad(S, D, V, O0, O1, V0, V1, R, how, p, w, h, bw, bh, qx, qy);
}
// is there open picture right beside it (a clear pixel within 3 px, on no panel)
IC_HD int ic_hud_open(const ic_hudreg* q, int x, int y) {
    for (int d = 0; d < 4; d++) for (int k = 1; k <= 3; k++) { const int X = x + k * ((d == 0) - (d == 1)), Y = y + k * ((d == 2) - (d == 3)); if (X < 0 || Y < 0 || X >= q->w || Y >= q->h) break; if (ic_hud_edge(q, X, Y)) continue; if (!ic_hud_lab(q, X, Y)) return 1; break; }
    return 0;
}
// a pixel on the rim between two see-through panels, or a panel and the picture: its share of each (from where F stands between the nearest clear
// pixels on both sides) over what lies behind it now (bl). Drawn as recorded such a rim stood sharp in the blur, a thin line of the frame all
// round the panel. 0: something else is there (a border of its own colour). *pg, *share: the panel and how much of the pixel is its
IC_HD int ic_hud_rim(const ic_hudreg* q, float bl, int x, int y, float* out, const float** pg, float* share) {
    if (!q->R) return 0; const int W4 = ic_ovl_b4w(q->w), f = q->F[y * q->p + x]; const float* g[2] = {0, 0}; int at[2] = {99, 99}, v[2] = {0, 0};
    for (int d = 0; d < 4; d++) for (int k = 1; k <= 4; k++) { const int X = x + k * ((d == 0) - (d == 1)), Y = y + k * ((d == 2) - (d == 3)); if (X < 0 || Y < 0 || X >= q->w || Y >= q->h) break; if (ic_hud_edge(q, X, Y)) continue;
        const int m = q->R[(Y >> 2) * W4 + (X >> 2)], l = m == 255 ? ic_hud_lab(q, X, Y) : m; const float* t = ic_hud_tab(q, l); int s = -1;
        for (int j = 0; j < 2 && s < 0; j++) if (!g[j] || (g[j][0] == t[0] && g[j][1] == t[1] && g[j][2] == t[2] && g[j][3] == t[3])) s = j;
        if (s >= 0 && k < at[s]) { g[s] = t; at[s] = k; v[s] = q->F[Y * q->p + X]; } break; }
    if (!g[1]) return 0; const int lo = ic_min2(v[0], v[1]), hi = ic_max2i(v[0], v[1]); if (f < lo - 10 || f > hi + 10) return 0;
    float b[2]; for (int j = 0; j < 2; j++) b[j] = g[j][0] > 0.f ? ic_clampf(g[j][0] * bl + g[j][1], 0.f, 255.f) : (float)v[j];
    const float t = hi - lo >= 8 ? ic_clampf((float)(f - v[1]) / (float)(v[0] - v[1]), 0.f, 1.f) : at[0] < at[1] ? 1.f : at[0] > at[1] ? 0.f : 0.5f;
    *out = b[1] + t * (b[0] - b[1]);
    const int j = ic_hud_plain(g[0]) || g[0][0] <= 0.f ? 1 : 0; if (!ic_hud_plain(g[j]) && g[j][0] > 0.f) { *pg = g[j]; *share = j ? 1.f - t : t; } return 1;
}
// the HUD into the blurred frame: the whole pixels of H from the frame itself (F), exactly as recorded; a panel's colour back over the picture
// behind it; what's soft or see-through on its own (anti-aliased rims, glows, a note fading) as its share of its colour over what lies behind
// it now. That share: where F's pixel stands between what lies behind it in F (L: F without its HUD) and the HUD pixel next to it that
// stands out most.
IC_HD void ic_ovl_sharp_quad(float* accY, float* accUV, const ic_u8* F, const ic_u8* L, const ic_u8* H, const ic_u8* R, const short* f0, const short* f1, int p, int w, int h, int bw, int bh, int lin, int dbg, int qx, int qy) {
    const int x0 = 2 * qx, y0 = 2 * qy, cell = R ? R[(y0 >> 2) * ic_ovl_b4w(w) + (x0 >> 2)] : 0; bool any = cell != 0; for (int i = 0; i < 4 && !any; i++) any = H[(y0 + i / 2) * w + x0 + (i & 1)] != 0; if (!any) return;
    if (cell == IC_HUD_BOX) {                                           // a piece of the HUD that has only just come, or is about to go: as recorded, all of it
        for (int i = 0; i < 4; i++) { const int x = x0 + (i & 1), y = y0 + i / 2; if (x < w && y < h) accY[y * w + x] = lin ? ic_lin((float)F[y * p + x], lin) : (float)F[y * p + x]; }
        for (int c = 0; c < 2; c++) accUV[qy * w + 2 * qx + c] = (float)F[(ic_sz)p * h + qy * p + 2 * qx + c]; return; }
    float mq = 0.f, sq = 0.f, pq = 0.f, tq = 0.f, ts = 0.f; const float* pg = 0; const ic_u8* Fuv = F + p * h; ic_hudreg q; q.R = R; q.F = F; q.m0 = f0 ? ic_ovl_mask(f0, bw, bh) : 0; q.m1 = f1 ? ic_ovl_mask(f1, bw, bh) : 0; q.p = p; q.w = w; q.h = h;
    for (int i = 0; i < 4; i++) {
        const int x = x0 + (i & 1), y = y0 + i / 2, at = y * w + x; const int hv = H[at]; const float v = F[y * p + x];
        if (hv >= 130 && hv <= 193) { float s = (float)(hv - 130) * (1.f / 63.f); const float b0 = lin ? ic_unlin(accY[at], lin) : accY[at], lf = (float)L[y * p + x];
            s = ic_minf(s, v >= lf ? (263.f - v) / (263.f - lf) : (v + 8.f) / (lf + 8.f)); const float o = ic_clampf(v + s * (b0 - lf), 0.f, 255.f);   // (its own colour is one there is)
            accY[at] = lin ? ic_lin(o, lin) : o; tq += .25f; ts += .25f * s; continue; }
        if (hv == 200 || hv == 128) { float o; const float* g = 0; float t = 0.f; if (ic_hud_rim(&q, lin ? ic_unlin(accY[at], lin) : accY[at], x, y, &o, &g, &t)) { accY[at] = lin ? ic_lin(o, lin) : o; if (g) { pg = g; pq += .25f * t; } continue; } }
        if (hv == 255) { accY[at] = lin ? ic_lin(v, lin) : v; mq += ic_ovl_xhair(w, h, x, y) ? 1.f : .25f; continue; }
        if (hv == 64) { const short* f = f1 && ic_ovl_al(f1, bw, bh, w, h)[ic_ovl_so(w, h, x, y)] ? f1 : f0; if (!f) continue; const ic_sz so = ic_ovl_so(w, h, x, y); const int al = ic_ovl_al(f, bw, bh, w, h)[so]; if (!al) continue;   // its function of the picture behind it
            { const float lf = L[y * p + x], miss = ic_absf(ic_clampf((float)al * 0.01f * lf + (float)ic_ovl_be(f, bw, bh, w, h)[so] * 0.125f, 0.f, 255.f) - v); if (miss > 32.f && ic_absf(v - lf) + 16.f < miss) continue; }   // (this very frame looks like the picture without it, and nothing like it: not there)
            const float b0 = lin ? ic_unlin(accY[at], lin) : accY[at], m = (float)ic_ovl_mask(f, bw, bh)[(ic_sz)y * w + x] * (1.f / 255.f), o = b0 + m * (ic_clampf((float)al * 0.01f * b0 + (float)ic_ovl_be(f, bw, bh, w, h)[so] * 0.125f, 0.f, 255.f) - b0); accY[at] = lin ? ic_lin(o, lin) : o; mq += .25f * m; continue; }
        const int l = cell ? ic_hud_lab(&q, x, y) : 0; const float* g = R ? ic_hud_tab(&q, l) : 0; float bl = lin ? ic_unlin(accY[at], lin) : accY[at];
        if (g && !hv && (g[0] <= 0.f || !ic_hud_through(g, F[y * p + x]))) { accY[at] = lin ? ic_lin(v, lin) : v; mq += .25f; continue; }                                         // a solid panel: as recorded
        const bool panel = g && g[0] > 0.f && !(g[0] == 1.f && g[1] == 0.f && g[2] == 0.f && g[3] == 0.f);
        if (hv == 200 && (panel || !ic_hud_open(&q, x, y))) { accY[at] = lin ? ic_lin(v, lin) : v; mq += .25f; continue; }                // (on a panel: letters on it that change)
        float back = L[y * p + x]; if (panel) { bl = ic_clampf(g[0] * bl + g[1], 0.f, 255.f); back = g[0] * back + g[1]; pg = g; pq += .25f; }
        if (hv) {
            float best = ic_absf(v - back), c = v; for (int k = 0; k < 9; k++) { const int X = x + k % 3 - 1, Y = y + k / 3 - 1; if (X < 0 || Y < 0 || X >= w || Y >= h || !H[Y * w + X]) continue; const float u = F[Y * p + X], d = ic_absf(u - back); if (d > best) { best = d; c = u; } }
            if (best >= 8.f && ic_absf(v - back) >= 8.f && (v - back) * (c - back) < 0.f) c = v;   // (the other way than its neighbours - a dark rim round bright letters: a colour of its own)
            const float a = best < 8.f ? 0.f : ic_clampf((v - back) / (c - back), 0.f, 1.f); bl += a * (c - bl); sq += .25f * a;
        } else if (!panel) continue;
        accY[at] = lin ? ic_lin(bl, lin) : bl;
    }
    mq = ic_minf(mq, 1.f); sq = ic_minf(sq, 1.f - mq);
    for (int c = 0; c < 2; c++) { float u = accUV[qy * w + 2 * qx + c]; const float v = Fuv[qy * p + 2 * qx + c]; if (tq > 0.f) u += tq * (v - u) + ts * (u - (float)L[(ic_sz)p * h + qy * p + 2 * qx + c]); if (pg) u += pq * (ic_clampf(pg[0] * u + pg[2 + c], 0.f, 255.f) - u); if (mq + sq > 0.f) u += (mq + sq) * (v - u); accUV[qy * w + 2 * qx + c] = u; }
    if (dbg && mq + sq + pq > 0.f) { float t[2] = {accUV[qy * w + 2 * qx], accUV[qy * w + 2 * qx + 1]}; const float d = ic_minf(1.f, mq + sq + pq); for (int c = 0; c < 2; c++) accUV[qy * w + 2 * qx + c] = t[c] + d * ((mq > 0.f ? 212.f : pq > 0.f ? 60.f : 180.f) - t[c]); }   // ("clipper debug overlay": what was taken for the HUD)
}
IC_HD void ic_ovl_sharp_oct(float* accY, float* accUV, const ic_u8* F, const ic_u8* L, const ic_u8* H, const ic_u8* R, const short* f0, const short* f1, int p, int w, int h, int bw, int bh, int lin, int dbg, int ox, int qy) {
    const int x0 = 8 * ox, y0 = 2 * qy;
    if (!(w & 7) && y0 + 1 < h && !ic_ld8(H + (ic_sz)y0 * w + x0) && !ic_ld8(H + (ic_sz)(y0 + 1) * w + x0) && !(R && (R[(ic_sz)(y0 >> 2) * ic_ovl_b4w(w) + (x0 >> 2)] | R[(ic_sz)(y0 >> 2) * ic_ovl_b4w(w) + (x0 >> 2) + 1]))) return;
    for (int qx = 4 * ox; qx < 4 * ox + 4 && qx < w / 2; qx++) ic_ovl_sharp_quad(accY, accUV, F, L, H, R, f0, f1, p, w, h, bw, bh, lin, dbg, qx, qy);
}
// ---- clean-background memory: copy one 2x2 quad of a frame into bg unless the cursor covers any of it
IC_HD void ic_bg_quad(const ic_u8* F, ic_u8* bg, int p, int w, int h, const ic_rect2* ex, int qx, int qy) {
    int x0 = 2 * qx, y0 = 2 * qy;
    for (int k = 0; ex && k < ex->n; k++) if (x0 + 1 >= ex->x0[k] && x0 < ex->x1[k] && y0 + 1 >= ex->y0[k] && y0 < ex->y1[k]) return;
    for (int i = 0; i < 4; i++) { int x = x0 + (i & 1), y = y0 + (i >> 1); if (x < w && y < h) bg[y * p + x] = F[y * p + x]; }
    bg[p * h + qy * p + 2 * qx] = F[p * h + qy * p + 2 * qx]; bg[p * h + qy * p + 2 * qx + 1] = F[p * h + qy * p + 2 * qx + 1];
}

// ---- accumulators -> NV12 (+ Blur "filters": brightness / contrast / saturation), one quad
IC_HD ic_u8 ic_rnd8(float v) { v = ic_clampf(v + 0.5f, 0.f, 255.f); return (ic_u8)(int)v; }
// Dither against banding. The accumulators hold fractions of a level; rounding a slow gradient (sky, fog, a vignette) turns it into
// steps many pixels wide. Interleaved gradient noise (Jimenez), -0.49 .. +0.49: neighbouring pixels differ as much as they can, so
// the eye averages it away, its mean is zero (the average level is kept), and it's the same in every frame (nothing flickers).
// Whole numbers - everything that isn't blurred - come out unchanged. Only where steps would show: full where one level lasts 8 pixels
// and more (the four pixels 3 away within 0.375 levels of this one, not all the same), fading out to none at 4 pixels a level.
// Steeper than that rounding is closer to the truth and there is no step to see.
IC_HD float ic_ign(int x, int y) { float f = 0.06711056f * (float)x + 0.00583715f * (float)y; f -= ic_floorf(f); f *= 52.9829189f; f -= ic_floorf(f); return (f - 0.5f) * 0.98f; }
IC_HD float ic_dither(const float* a, int w, int h, int x, int y, int step) {   // step: 1 luma, 2 interleaved chroma (w in samples)
    const float v = a[y * w + x]; const int x0 = x - 3 * step, x1 = x + 3 * step;
    if (x0 < 0 || x1 >= w || y < 3 || y + 3 >= h) return 0.f;
    const float p = ic_absf(a[y * w + x0] - v), q = ic_absf(a[y * w + x1] - v), r = ic_absf(a[(y - 3) * w + x] - v), s = ic_absf(a[(y + 3) * w + x] - v);
    const float m = ic_maxf(ic_maxf(p, q), ic_maxf(r, s));
    return m > 0.01f && m < 0.75f ? ic_ign(x, y) * ic_minf(1.f, 2.f - m * (1.f / 0.375f)) : 0.f;
}
// ---- 4:4:4 -> 4:2:0, one chroma sample of plane S at (cx, cy). 4:2:0's samples sit on the left column of their 2x2 pixels, halfway
// between the two rows (HEVC / H.264 chroma type 0, what players assume): 1 2 1 across around that column, 1 1 down. The weights add
// up to 8 / 8: no shift, no change of the average colour, and none of the colour shimmer that taking every second sample gives.
IC_HD ic_u8 ic_c444(const ic_u8* S, int p, int w, int h, int cx, int cy) {
    const int x = ic_clampi(2 * cx, 0, w - 1), l = x > 0 ? x - 1 : 0, r = x + 1 < w ? x + 1 : x, y0 = ic_clampi(2 * cy, 0, h - 1), y1 = y0 + 1 < h ? y0 + 1 : y0;
    const ic_u8* a = S + (long long)y0 * p; const ic_u8* b = S + (long long)y1 * p;
    return (ic_u8)((a[l] + 2 * a[x] + a[r] + b[l] + 2 * b[x] + b[r] + 4) >> 3);
}
IC_HD void ic_final_quad(const float* accY, const float* accUV, ic_u8* out, int p, int w, int h, int filt, float bright, float cont, float sat, int qx, int qy) {
    ic_u8* ouv = out + p * h;
    if(filt&8){
        int n=w*h;
        const float* table=accUV+2*n+IC_GAMMA_SIZE;
        float u=0.f,v=0.f;
        for(int i=0;i<4;i++){
            int x=qx*2+(i&1),y=qy*2+i/2,j=y*w+x;
            float red=ic_gamma_read(table,accY[j]),green=ic_gamma_read(table,accUV[j]),blue=ic_gamma_read(table,accUV[n+j]);
            float l=.2126f*red+.7152f*green+.0722f*blue;
            u+=(blue-l)/1.8556f; v+=(red-l)/1.5748f;
            out[y*p+x]=ic_rnd8(16.f+219.f*((filt&1)?l*cont+bright:l));
        }
        float scale=56.f*((filt&1)?sat:1.f);
        ouv[qy*p+2*qx]=ic_rnd8(128.f+scale*u);
        ouv[qy*p+2*qx+1]=ic_rnd8(128.f+scale*v);
        return;
    }
    for (int i = 0; i < 4; i++) {
        int x = 2 * qx + (i & 1), y = 2 * qy + (i >> 1); if (x >= w || y >= h) continue;
        float v = accY[y * w + x];
        if (filt & 6) v = ic_unlin(v, (filt >> 1) & 3);            // back from the blending light space
        if (filt & 1) v = ((v - 16.f) / 219.f * cont + bright) * 219.f + 16.f;
        if ((filt & 22) == 16) v += ic_dither(accY, w, h, x, y, 1);   // (16: dither; not with light spaces, whose accumulators aren't levels)
        out[y * p + x] = ic_rnd8(v);
    }
    for (int c = 0; c < 2; c++) {
        float v = accUV[qy * w + 2 * qx + c];
        if (filt & 1) v = (v - 128.f) * sat + 128.f;
        if (filt & 16) v += ic_dither(accUV, w & ~1, h / 2, 2 * qx + c, qy, 2);
        ouv[qy * p + 2 * qx + c] = ic_rnd8(v);
    }
}

// ---- mean-abs-difference of one sampled row (dedup / cut detection). Pixels under the cursor (in either frame) are
// skipped, so a moving cursor over a frozen picture still counts as a duplicate (the cursor is redrawn from its own track).
IC_HD unsigned ic_rowdiff(const ic_u8* A, const ic_u8* B, int p, int w, int row, const ic_rect2* ex, int* shift = nullptr) {
    unsigned s = 0;
    int signedSum=0;
    int sx0[2] = {0, 0}, sx1[2] = {0, 0};
    for (int k = 0; k < 2; k++) if (ex && k < ex->n && row >= ex->y0[k] && row < ex->y1[k]) { sx0[k] = ex->x0[k]; sx1[k] = ex->x1[k]; }
    for (int x = 0; x < w; x += 2) {
        if ((x >= sx0[0] && x < sx1[0]) || (x >= sx0[1] && x < sx1[1])) continue;
        int d=(int)A[row * p + x] - (int)B[row * p + x];
        signedSum+=d; s+=(unsigned)ic_absi(d);
    }
    if(shift) *shift=signedSum;
    return s;
}
