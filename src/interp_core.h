// interp_core.h - motion-compensated frame interpolation + Blur-style accumulation.
// Every function here is compiled three ways: as plain C++ (CPU backend / tests), as CUDA device code (NVIDIA: PTX) and as HIP
// device code (AMD: code objects for each Radeon generation).
// NV12 frames: Y plane (w x h, pitch p), then interleaved UV plane (w x h/2, pitch p) at Y + p*h.
#pragma once
#if defined(__CUDA__) || defined(__CUDACC__) || defined(__HIP__)
#define IC_HD __device__
#else
#define IC_HD inline
#include <cstdint>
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

IC_HD int ic_clampi(int v, int a, int b) { return v < a ? a : v > b ? b : v; }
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
// [C u8 constant-overlay evidence][P u8 last mask][Q u8 flat unchanged candidate][AI s8 alpha*100][BI s16 beta*8]
// [S 6 float planes: least-squares sums][context: 3 short per 8x8 block][flags: 1 byte per 32x32 tile]
IC_HD ic_sz ic_ovl_off_S(int w, int h) { return ic_al16((ic_sz)w * h * 6); }
IC_HD ic_sz ic_ovl_off_ctx(int w, int h) { return ic_ovl_off_S(w, h) + (ic_sz)w * h * 24; }
IC_HD ic_sz ic_ovl_off_pf(int w, int h) { return ic_al16(ic_ovl_off_ctx(w, h) + (ic_sz)((w + 7) / 8) * ((h + 7) / 8) * 6); }
IC_HD ic_sz ic_ovl_state_bytes(int w, int h) { return ic_al16(ic_ovl_off_pf(w, h) + (ic_sz)ic_ovl_tw(w) * ic_ovl_th(h)); }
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
IC_HD int ic_sad8(const ic_u8* A, const ic_u8* B, int p, int w, int h, int x0, int y0, int vx, int vy, int best) {
    int s = 0;
    bool inside = x0 + vx >= 0 && y0 + vy >= 0 && x0 + vx + 8 <= w && y0 + vy + 8 <= h && x0 + 8 <= w && y0 + 8 <= h;
    for (int yy = 0; yy < 8; yy++) {
        if (inside) {
            const ic_u8* a = A + (y0 + yy) * p + x0; const ic_u8* b = B + (y0 + yy + vy) * p + x0 + vx;
            for (int xx = 0; xx < 8; xx++) s += ic_absi((int)a[xx] - (int)b[xx]);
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
IC_HD void ic_me_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* par, int pbw, int pbh,
                       short* out, int bw, int bx, int by, int R, int lambda,
                       const short* tf, int tbw, int tbh, int ls, float ts, int still, const ic_u8* ovl) {
    const int wideOk = R >> 8; R &= 255;                             // the wide search is asked for in R's high bits (low frame-rate sources)
    int x0 = bx * 8, y0 = by * 8; const ic_u8* M = ic_ovl_prior(ovl, w, h, bx, by);
    // mostly overlay: it stays put - if it really is unchanged in place (a see-through HUD panel with a cone passing behind it,
    // or the detection's margin round a panel, is not: forced still, that thing tore into squares at the panel)
    if (M && ic_masked_frac(M, w, h, x0, y0) >= 38 && (!IC_OVL_STILLCHK || ic_sad8(A, B, p, w, h, x0, y0, 0, 0, 1 << 30) <= 64 * 6)) { out[2 * (by * bw + bx)] = 0; out[2 * (by * bw + bx) + 1] = 0; return; }
    int cx[7], cy[7], nc = 0;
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
    cx[nc] = 0; cy[nc] = 0; nc++;
    // unchanged block with no motion around it (coarse estimate ~0): still - skip the search. Both tests matter: a block
    // can look the same in A and B while something passes through it in between (its trail needs the motion vector)
    if (still > 0 && par && ic_absi(px) <= 1 && ic_absi(py) <= 1 && IC_SADX(0, 0, still + 1) <= still) {
        out[2 * (by * bw + bx)] = 0; out[2 * (by * bw + bx) + 1] = 0; return;
    }
    int bvx = 0, bvy = 0, bcost = 0x7fffffff;
    for (int i = 0; i < nc; i++) {
        int pen = lambda * (ic_absi(cx[i] - px) + ic_absi(cy[i] - py));
        if (pen >= bcost) continue;
        int c = IC_SADX(cx[i], cy[i], bcost - pen) + pen;
        if (c < bcost) { bcost = c; bvx = cx[i]; bvy = cy[i]; }
    }
    int sx = bvx, sy = bvy;
    for (int dy = -R; dy <= R; dy++) for (int dx = -R; dx <= R; dx++) {
        int vx = sx + dx, vy = sy + dy;
        int pen = lambda * (ic_absi(vx - px) + ic_absi(vy - py));
        if (pen >= bcost) continue;
        int c = IC_SADX(vx, vy, bcost - pen) + pen;
        if (c < bcost) { bcost = c; bvx = vx; bvy = vy; }
    }
    // coarsest level, no good match near the predictor: the motion may be bigger than the search reaches (a window flung
    // across the screen, a 60 fps clip of a fast turn: hundreds of px per frame). Look wide (every 4th position up to
    // IC_WIDE_R coarse px = 8x that at full size), take it only if it matches clearly better, then settle it to the pixel.
    if (!par && R > 0 && wideOk) {
        int bsad = bcost - lambda * (ic_absi(bvx - px) + ic_absi(bvy - py));
        if (bsad > IC_WIDE_SAD) {
            // must beat half the local best, and be unique: repeating content (text rows, tiles, fences) matches equally well
            // at several places, and a far guess there is a coin toss - the second best match 4+ coarse px away must be clearly worse
            int wx = bvx, wy = bvy, wc = bcost, w2 = bcost, lim = bcost / 2;
            for (int dy = -IC_WIDE_R; dy <= IC_WIDE_R; dy += IC_WIDE_STEP) for (int dx = -IC_WIDE_R; dx <= IC_WIDE_R; dx += IC_WIDE_STEP) {
                if (ic_absi(dx - sx) <= R && ic_absi(dy - sy) <= R) continue;         // already searched
                int pen = lambda * (ic_absi(dx - px) + ic_absi(dy - py));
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
                    int vx = cx0 + dx, vy = cy0 + dy, pen = lambda * (ic_absi(vx - px) + ic_absi(vy - py));
                    if (pen >= bcost) continue;
                    int c = IC_SADX(vx, vy, bcost - pen) + pen;
                    if (c < bcost) { bcost = c; bvx = vx; bvy = vy; }
                }
            }
        }
    }
    out[2 * (by * bw + bx)] = (short)bvx; out[2 * (by * bw + bx) + 1] = (short)bvy;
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
    for (int oy = -1; oy <= 1; oy++) for (int ox = -1; ox <= 1; ox++) {
        float fx = vx + 0.5f * ox, fy = vy + 0.5f * oy, sad = 0;
        for (int yy = 0; yy < 8; yy++) for (int xx = 0; xx < 8; xx++) {
            int x = ic_clampi(bx * 8 + xx, 0, w - 1), y = ic_clampi(by * 8 + yy, 0, h - 1);
            sad += ic_absf((float)A[(long long)y * p + x] - ic_bilin(B, p, w, h, x + fx, y + fy));
            if (sad >= best) break;
        }
        best = sad < best ? sad : best;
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
IC_HD int ic_min2(int a, int b) { return a < b ? a : b; }
IC_HD int ic_sad32(const ic_u8* A, const ic_u8* B, int p, int w, int h, int cx, int cy, int vx, int vy, int best) {
    int s = 0;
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
    auto add = [&](int x, int y) { for (int k = 0; k < nc; k++) if (cvx[k] == x && cvy[k] == y) return; if (nc < 24) { cvx[nc] = x; cvy[nc] = y; nc++; } };
    add(ox, oy);
    for (int r = 0; r <= 4; r += 2) {                                 // the region's and the picture's motion, and a little around them
        add(medx + r, medy); add(medx - r, medy); add(medx, medy + r); add(medx, medy - r);
        add(gvx + r, gvy); add(gvx - r, gvy); add(gvx, gvy + r); add(gvx, gvy - r);
    }
    {   // the backward field where this block lands: its reverse
        const int tx = ic_clampi((bx * 8 + 4 + ox) / 8, 0, bw - 1), ty = ic_clampi((by * 8 + 4 + oy) / 8, 0, bh - 1);
        add(-other[2 * (ty * bw + tx)], -other[2 * (ty * bw + tx) + 1]);
    }
    const int nb[4][2] = {{-3, 0}, {3, 0}, {0, -3}, {0, 3}};
    for (int k = 0; k < 4; k++) { const int xx = ic_clampi(bx + nb[k][0], 0, bw - 1), yy = ic_clampi(by + nb[k][1], 0, bh - 1); add(in[2 * (yy * bw + xx)], in[2 * (yy * bw + xx) + 1]); }
    const int cx = bx * 8 + 4, cy = by * 8 + 4;
    // the match over 32x32 plus a pull towards the region's motion: a jump to another copy of the pattern costs as much as a
    // clearly worse match, so the region stays in one piece; real separate motion (an edge, a mob) still wins by its match
    // a block of the picture never takes its content from the bars round it (a taskbar, a window border): that's the smear
    // of dark blobs dragged into the game along the bottom
    const bool inside = cx >= vx0 && cx < vx1 && cy >= vy0 && cy < vy1;
    auto cost = [&](int vx, int vy, int lim) {
        if (inside && (cx + vx < vx0 - 2 || cx + vx >= vx1 + 2 || cy + vy < vy0 - 2 || cy + vy >= vy1 + 2)) return lim;
        const int dev = ic_min2(ic_absi(vx - medx) + ic_absi(vy - medy), ic_absi(vx - gvx) + ic_absi(vy - gvy));
        const int pen = 12 * ic_min2(dev, 64);
        return pen >= lim ? lim : pen + ic_sad32(A, B, p, w, h, cx, cy, vx, vy, lim - pen);
    };
    int best = cost(ox, oy, (1 << 30) - 1), bvx = ox, bvy = oy;
    if (best == (1 << 30) - 1) { bvx = medx; bvy = medy; best = cost(medx, medy, (1 << 30) - 1); if (best == (1 << 30) - 1) { bvx = 0; bvy = 0; } }
    for (int k = 1; k < nc; k++) { const int c = cost(cvx[k], cvy[k], best); if (c < best) { best = c; bvx = cvx[k]; bvy = cvy[k]; } }
    out[2 * i] = (short)bvx; out[2 * i + 1] = (short)bvy;
}
IC_HD int ic_max2i(int a, int b) { return a > b ? a : b; }
// ---- the screen's edges follow the camera. Turning, the strip at the edge is new picture (it wasn't in the last frame) or
// a tall thing whose shape changes fast (a mountain growing and shrinking at the border); the motion search there finds
// nothing real and picks something wrong (a mountain "sliding down" while everything turns sideways). A block in the
// edge band takes the motion of the picture just inside the band (the median of a few blocks along its row / column,
// beside it on the inner side), unless its own motion fits clearly better - something there really moving on its own
// (a player, a projectile) keeps it.
IC_HD void ic_edge_cam_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, short* out, int bw, int bh, int bx, int by,
                             int vx0, int vy0, int vx1, int vy1) {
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
    auto take = [&](int xx, int yy) { if (n < 32 && xx >= l && xx < r && yy >= t && yy < b) { sx[n] = in[2 * (yy * bw + xx)]; sy[n] = in[2 * (yy * bw + xx) + 1]; n++; } };
    for (int k = 0; k < 4; k++) for (int d = -3; d <= 3; d += 2) {
        if (inL) take(l + bandX + 2 * k, by + d);
        if (inR) take(r - 1 - bandX - 2 * k, by + d);
        if (inT) take(bx + d, t + bandY + 2 * k);
        if (inB) take(bx + d, b - 1 - bandY - 2 * k);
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
    out[2 * i] = (short)cx; out[2 * i + 1] = (short)cy;
}
// ---- "Never show blocks". A square in the blur needs the motion to jump from one block to the next; a field without jumps
// can't make one. For fast moments (or always, when asked) the field is averaged over 5x5 blocks - k of the way - so it
// changes only gradually everywhere: a wrong guess bends and smears the picture a little, it can't cut a square out of it.
IC_HD void ic_box_smooth_block(const short* in, short* out, int bw, int bh, int bx, int by, float k) {
    const int i = by * bw + bx; float sx = 0.f, sy = 0.f; int n = 0;
    for (int dy = -2; dy <= 2; dy++) for (int dx = -2; dx <= 2; dx++) {
        const int x = ic_clampi(bx + dx, 0, bw - 1), y = ic_clampi(by + dy, 0, bh - 1);
        sx += (float)in[2 * (y * bw + x)]; sy += (float)in[2 * (y * bw + x) + 1]; n++;
    }
    const float vx = (float)in[2 * i], vy = (float)in[2 * i + 1];
    const float ox = vx + k * (sx / (float)n - vx), oy = vy + k * (sy / (float)n - vy);
    out[2 * i] = (short)(ox < 0.f ? ox - 0.5f : ox + 0.5f); out[2 * i + 1] = (short)(oy < 0.f ? oy - 0.5f : oy + 0.5f);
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
IC_HD float ic_dev_bil(const short* f, int bw, int bh, float x, float y, float vx, float vy, float sg, bool linf) {
    float fx = ic_clampf((x - 3.5f) * 0.125f, 0.f, (float)(bw - 1)), fy = ic_clampf((y - 3.5f) * 0.125f, 0.f, (float)(bh - 1));
    const int x0 = (int)fx, y0 = (int)fy, x1 = x0 + 1 < bw ? x0 + 1 : x0, y1 = y0 + 1 < bh ? y0 + 1 : y0;
    const float ax = fx - (float)x0, ay = fy - (float)y0;
    const int bxs[4] = {x0, x1, x0, x1}, bys[4] = {y0, y0, y1, y1}; const float ws[4] = {(1.f - ax) * (1.f - ay), ax * (1.f - ay), (1.f - ax) * ay, ax * ay};
    float d = 0.f;
    for (int k = 0; k < 4; k++) {
        const short* q = f + 2 * (bys[k] * bw + bxs[k]); const float ex = ic_absf(sg * (float)q[0] - vx), ey = ic_absf(sg * (float)q[1] - vy);
        d += ws[k] * (linf ? (ex > ey ? ex : ey) : ex + ey);
    }
    return d;
}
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
    short* o = tiles + (ty * ic_tiles_w(bw) + tx) * (2 + 2 * IC_TCAND);
    o[0] = (short)n; o[1] = 0;
    for (int k = 0; k < IC_TCAND; k++) { o[2 + 2 * k] = (short)(k < n ? vx[k] : 0); o[3 + 2 * k] = (short)(k < n ? vy[k] : 0); }
}
// the speed of the neighbourhood: the most common motion of this quad's tile (its candidate list, ic_tiles_block), as the larger
// of |x| and |y|. Robust where the motion right here is garbage (leaves against the sky, repeating texture).
IC_HD float ic_tile_speed(const short* fab, int bw, int bh, float cx, float cy) {
    if (!fab) return 0.f;
    int tx = ic_clampi((int)(cx * 0.125f) / IC_TILE, 0, ic_tiles_w(bw) - 1), ty = ic_clampi((int)(cy * 0.125f) / IC_TILE, 0, (bh + IC_TILE - 1) / IC_TILE - 1);
    const short* T = ic_tiles_of(fab, bw, bh) + (ty * ic_tiles_w(bw) + tx) * (2 + 2 * IC_TCAND);
    if (T[0] <= 0) return 0.f;
    float a = ic_absf((float)T[2]), b = ic_absf((float)T[3]); return a > b ? a : b;
}
// Cleanup after the motion search: each block also tries the dominant motions of its neighbourhood (the per-tile candidate
// list) and takes one that matches clearly better. Repeating content - text rows, characters, list items, tiles - lets a block
// lock onto the same-looking row next door; rigid things (a dragged window, a scrolling page, a camera pan) move as one, so
// the neighbourhood's real motion is in the list and lines up the actual content.
IC_HD int ic_msad(const ic_u8* A, const ic_u8* B, int p, int w, int h, const int* sx, const int* sy, int ns, int ux, int uy, int lim) {
    int c = 0;
    // truncated: the changed pixels are the thing as it is in A (they match under its motion) and the background where the thing
    // sits in B (they match nothing) - the latter mustn't drown the former
    for (int k = 0; k < ns && c < lim; k++) { int X = ic_clampi(sx[k] + ux, 0, w - 1), Y = ic_clampi(sy[k] + uy, 0, h - 1);
        int d = ic_absi((int)A[(long long)sy[k] * p + sx[k]] - (int)B[(long long)Y * p + X]); c += d < 30 ? d : 30; }
    return c;
}
IC_HD void ic_small_fix(const ic_u8* A, const ic_u8* B, int p, int w, int h, int x0, int y0, const ic_u8* M, int* pvx, int* pvy,
                         const short* nf = 0, int bw = 0, int bh = 0) {
    // Small fast things (an ejected casing, a particle, a far-away player): a few pixels of the block move, the rest is still
    // background, so the block's match follows the background and the thing gets no motion at all - it then just fades between
    // its two places in 8x8 steps. If only a minority of the block disagrees under the chosen motion, search again matching only
    // those pixels: they're the moving thing. (The quads then pick between this and the neighbours' motion: ic_vec_pick.)
#ifdef IC_NO_SMALL
    return;
#endif
    if (M && ic_masked_frac(M, w, h, x0, y0) > 0) return;
    int bvx = *pvx, bvy = *pvy;
    {
        int sx[64], sy[64], ns = 0;
        for (int yy = 0; yy < 8; yy++) for (int xx = 0; xx < 8; xx++) {
            int x = x0 + xx, y = y0 + yy; if (x >= w || y >= h) continue;
            int X = ic_clampi(x + bvx, 0, w - 1), Y = ic_clampi(y + bvy, 0, h - 1);
            if (ic_absi((int)A[(long long)y * p + x] - (int)B[(long long)Y * p + X]) > IC_SMALL_T) { sx[ns] = x; sy[ns] = y; ns++; }
        }
        int lo = 255, hi = 0; for (int k = 0; k < ns; k++) { int a = A[(long long)sy[k] * p + sx[k]]; lo = a < lo ? a : lo; hi = a > hi ? a : hi; }
        if (ns >= 6 && ns <= 40 && hi - lo >= 24) {               // flat changed pixels (background a thing left) match any shift: no evidence
            int c0 = ic_msad(A, B, p, w, h, sx, sy, ns, bvx, bvy, 0x7fffffff), cb = c0, ux0 = bvx, uy0 = bvy;
            for (int dy = -IC_SMALL_R; dy <= IC_SMALL_R; dy++) for (int dx = -IC_SMALL_R; dx <= IC_SMALL_R; dx++) {
                if (!dx && !dy) continue;
                int c = ic_msad(A, B, p, w, h, sx, sy, ns, bvx + dx, bvy + dy, cb); if (c < cb) { cb = c; ux0 = bvx + dx; uy0 = bvy + dy; }
            }
            bool ok = cb * 3 <= c0 * 2 && cb <= 20 * ns;
            if (ok) { *pvx = ux0; *pvy = uy0; return; }
        }
    }
    if (IC_SMALL_W > 0 && ic_absi(bvx) <= IC_OBJ_BGMAX && ic_absi(bvy) <= IC_OBJ_BGMAX) {   // (not in a fast turn: there it found look-alikes)
        // Not found near the background's motion: something much faster than what's behind it (a casing flying out, a marker over
        // a running player, a flat-coloured object that fills the block so its own pixels can't say where they went). Its pixels
        // that disagree are gathered over the block and 4 px around (every 2nd pixel: its edges, which carry the shape), then a
        // coarse search +-IC_SMALL_W every 3 px and +-2 around the best. Stricter than the near search: a few pixels matched over a
        // wide area can land on look-alike texture by chance.
        int sx[64], sy[64], ns = 0, lo = 255, hi = 0;
        for (int yy = -4; yy < 12; yy += 2) for (int xx = -4; xx < 12; xx += 2) {
            int x = x0 + xx, y = y0 + yy; if (x < 0 || y < 0 || x >= w || y >= h) continue;
            int X = ic_clampi(x + bvx, 0, w - 1), Y = ic_clampi(y + bvy, 0, h - 1), a = A[(long long)y * p + x];
            if (ic_absi(a - (int)B[(long long)Y * p + X]) > IC_SMALL_T) { sx[ns] = x; sy[ns] = y; ns++; lo = a < lo ? a : lo; hi = a > hi ? a : hi; }
        }
        if (ns < 4) return;
        int c0 = ic_msad(A, B, p, w, h, sx, sy, ns, bvx, bvy, 0x7fffffff), wb = c0, wx = bvx, wy = bvy;
        if (nf) {
            // the neighbours' motions first: the inside of a flat-coloured thing matches any shift within itself, but a neighbour on
            // its edge (where the shape is) found its real motion - it spreads over the whole thing, block by block
            const int bx = x0 >> 3, by = y0 >> 3;
            for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
                if (!dx && !dy) continue;
                const int qx = bx + dx, qy = by + dy; if (qx < 0 || qy < 0 || qx >= bw || qy >= bh) continue;
                const int ux = nf[2 * (qy * bw + qx)], uy = nf[2 * (qy * bw + qx) + 1];
                if (ic_absi(ux - bvx) <= 2 && ic_absi(uy - bvy) <= 2) continue;
                const int c = ic_msad(A, B, p, w, h, sx, sy, ns, ux, uy, wb); if (c < wb) { wb = c; wx = ux; wy = uy; }
            }
            if (wb * 3 <= c0 && wb <= 6 * ns) { *pvx = wx; *pvy = wy; return; }
            wb = c0; wx = bvx; wy = bvy;
        }
        if (hi - lo < 24) return;
        for (int dy = -IC_SMALL_W; dy <= IC_SMALL_W; dy += 3) for (int dx = -IC_SMALL_W; dx <= IC_SMALL_W; dx += 3) {
            if (!dx && !dy) continue;
            int c = ic_msad(A, B, p, w, h, sx, sy, ns, bvx + dx, bvy + dy, wb); if (c < wb) { wb = c; wx = bvx + dx; wy = bvy + dy; }
        }
        const int cx0 = wx, cy0 = wy;
        for (int dy = -2; dy <= 2; dy++) for (int dx = -2; dx <= 2; dx++) {
            if (!dx && !dy) continue;
            int c = ic_msad(A, B, p, w, h, sx, sy, ns, cx0 + dx, cy0 + dy, wb); if (c < wb) { wb = c; wx = cx0 + dx; wy = cy0 + dy; }
        }
        if (wb * 3 <= c0 && wb <= 8 * ns) { *pvx = wx; *pvy = wy; }
    }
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
IC_HD void ic_flat_fill_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, short* out, int bw, int bh, int bx, int by) {
    const int i = by * bw + bx; out[2 * i] = in[2 * i]; out[2 * i + 1] = in[2 * i + 1];
    if (ic_blk_grad(A, p, w, h, bx, by) >= IC_FLAT_G) return;
    if (!B) return;
    short xs[49], ys[49]; int n = 0;
    for (int dy = -3; dy <= 3; dy++) for (int dx = -3; dx <= 3; dx++) {
        const int qx = bx + dx, qy = by + dy; if ((!dx && !dy) || qx < 0 || qy < 0 || qx >= bw || qy >= bh) continue;
        if (ic_blk_grad(A, p, w, h, qx, qy) < 4 * IC_FLAT_G) continue;   // (clearly textured ones only)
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
        n += ic_absi((int)A[(long long)y * p + x] - (int)B[(long long)ic_clampi(y + vy, 0, h - 1) * p + ic_clampi(x + vx, 0, w - 1)]) > IC_SMALL_T;
    }
    out[2 * i] = (short)n; out[2 * i + 1] = 0;
}
IC_HD void ic_obj_search_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, const short* resB, short* out, int bw, int bh, int bx, int by) {
    const int i = by * bw + bx, vx = in[2 * i], vy = in[2 * i + 1];
    out[2 * i] = (short)vx; out[2 * i + 1] = (short)vy;
    if (!resB || ic_absi(vx) > IC_OBJ_BGMAX || ic_absi(vy) > IC_OBJ_BGMAX) return;
    const int x0 = bx * 8, y0 = by * 8;
    int sx[64], sy[64], ns = 0;
    for (int yy = -4; yy < 12; yy += 2) for (int xx = -4; xx < 12; xx += 2) {
        int x = x0 + xx, y = y0 + yy; if (x < 0 || y < 0 || x >= w || y >= h) continue;
        int X = ic_clampi(x + vx, 0, w - 1), Y = ic_clampi(y + vy, 0, h - 1);
        if (ic_absi((int)A[(long long)y * p + x] - (int)B[(long long)Y * p + X]) > IC_SMALL_T) { sx[ns] = x; sy[ns] = y; ns++; }
    }
    if (ns < 6) return;
    const int c0 = ic_msad(A, B, p, w, h, sx, sy, ns, vx, vy, 0x7fffffff);
    int top[3] = {0x7fffffff, 0x7fffffff, 0x7fffffff}, tx[3] = {0, 0, 0}, ty[3] = {0, 0, 0};
    for (int qy = by - IC_OBJ_R; qy <= by + IC_OBJ_R; qy++) {
        if (qy < 0 || qy >= bh) continue;
        for (int qx = bx - IC_OBJ_R; qx <= bx + IC_OBJ_R; qx++) {
            if (qx < 0 || qx >= bw || resB[2 * (qy * bw + qx)] < 8) continue;
            const int ux = (qx - bx) * 8, uy = (qy - by) * 8;
            if (ic_absi(ux - vx) <= 12 && ic_absi(uy - vy) <= 12) continue;   // (near the motion here: the near searches' job)
            const int c = ic_msad(A, B, p, w, h, sx, sy, ns, ux, uy, top[2]);
            if (c < top[2]) {
                int k = 2; while (k > 0 && c < top[k - 1]) { top[k] = top[k - 1]; tx[k] = tx[k - 1]; ty[k] = ty[k - 1]; k--; }
                top[k] = c; tx[k] = ux; ty[k] = uy;
            }
        }
    }
    // and the neighbours' motions (a second pass spreads a thing's motion over all of it: inside, where it turns, its own jump
    // search can lose against look-alikes; next to a block that found it, the same motion is the natural guess)
    for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
        const int qx = bx + dx, qy = by + dy; if ((!dx && !dy) || qx < 0 || qy < 0 || qx >= bw || qy >= bh) continue;
        const int ux = in[2 * (qy * bw + qx)], uy = in[2 * (qy * bw + qx) + 1];
        if (ic_absi(ux - vx) <= 8 && ic_absi(uy - vy) <= 8) continue;
        const int c = ic_msad(A, B, p, w, h, sx, sy, ns, ux, uy, top[2]);
        if (c < top[2]) {
            int k = 2; while (k > 0 && c < top[k - 1]) { top[k] = top[k - 1]; tx[k] = tx[k - 1]; ty[k] = ty[k - 1]; k--; }
            top[k] = c; tx[k] = ux; ty[k] = uy;
        }
    }
    int wb = 0x7fffffff, wx = vx, wy = vy;
    for (int k = 0; k < 3; k++) {
        if (top[k] == 0x7fffffff) break;
        for (int dy = -4; dy <= 4; dy++) for (int dx = -4; dx <= 4; dx++) {
            const int c = ic_msad(A, B, p, w, h, sx, sy, ns, tx[k] + dx, ty[k] + dy, wb); if (c < wb) { wb = c; wx = tx[k] + dx; wy = ty[k] + dy; }
        }
    }
    // (a thing coming nearer grows on the way - a cone the view flies past: its pixels match only so-so at any single shift, so
    //  a looser bar, paid for with a clearly bigger improvement over the motion here)
    if ((wb * 2 <= c0 && wb <= 12 * ns) || (wb * 5 <= c0 * 2 && wb <= 17 * ns)) { out[2 * i] = (short)wx; out[2 * i + 1] = (short)wy; }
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
        int X = ic_clampi(x + vx, 0, w - 1), Y = ic_clampi(y + vy, 0, h - 1);
        if (ic_absi((int)A[(long long)y * p + x] - (int)B[(long long)Y * p + X]) > IC_SMALL_T) { sx[ns] = x; sy[ns] = y; ns++; }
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
IC_HD void ic_refine_block(const ic_u8* A, const ic_u8* B, int p, int w, int h, short* f, const short* tiles, int sg, int bw, int bh, int bx, int by, const ic_u8* ovl) {
    int i = 2 * (by * bw + bx), vx = f[i], vy = f[i + 1];
    int x0 = bx * 8, y0 = by * 8; const ic_u8* M = ic_ovl_prior(ovl, w, h, bx, by);
    if (M && ic_masked_frac(M, w, h, x0, y0) >= 38 && (!IC_OVL_STILLCHK || ic_sad8(A, B, p, w, h, x0, y0, 0, 0, 1 << 30) <= 64 * 6)) { f[i] = 0; f[i + 1] = 0; return; }   // (as in ic_me_block)
    const short* T = tiles + ((by / IC_TILE) * ic_tiles_w(bw) + (bx / IC_TILE)) * (2 + 2 * IC_TCAND);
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
        ic_small_fix(A, B, p, w, h, x0, y0, M, &bvx, &bvy, f, bw, bh);
        f[i] = (short)bvx; f[i + 1] = (short)bvy; return;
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
    ic_small_fix(A, B, p, w, h, x0, y0, M, &bvx, &bvy, f, bw, bh);
    f[i] = (short)bvx; f[i + 1] = (short)bvy;
}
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
// Layout after the field: [field][tiles][mask, alpha, beta planes][flags per 32x32 tile: any mask within 16 px]
IC_HD ic_u8* ic_ovl_mask(const short* fab, int bw, int bh) {
    return (ic_u8*)(ic_tiles_of(fab, bw, bh) + ic_tiles_w(bw) * ((bh + IC_TILE - 1) / IC_TILE) * (2 + 2 * IC_TCAND));
}
// [mask w*h][alpha w*h: s8, x/100][beta w*h shorts, x/8][flags]: an overlay pixel = alpha * background + beta (gamma values)
IC_HD ic_u8* ic_ovl_flags(const short* fab, int bw, int bh, int w, int h) { return ic_ovl_mask(fab, bw, bh) + (long long)w * h * 6; }
// plane 4: this pair's own detection (before merging with the neighbouring pairs); plane 5: "an overlay pixel is within reach"
// (any render-mask pixel in the 5x5 window from x-1 to x+3) - one read tells a whole quad's sample it can skip the mask logic
// after the tile flags: per 4x4 block "an overlay pixel is in this block" (BA) and "within 3 blocks (12-15 px)" (BD): where the
// streak copies (box up to 32 px: 16 px each side) can't reach any overlay (5 blocks: 20-23 px)
IC_HD int ic_ovl_b4w(int w) { return (w + 3) >> 2; }
IC_HD int ic_ovl_b4h(int h) { return (h + 3) >> 2; }
IC_HD ic_u8* ic_ovl_blkA(const short* fab, int bw, int bh, int w, int h) { return ic_ovl_flags(fab, bw, bh, w, h) + ic_ovl_tw(w) * ic_ovl_th(h); }
IC_HD ic_u8* ic_ovl_blkD(const short* fab, int bw, int bh, int w, int h) { return ic_ovl_blkA(fab, bw, bh, w, h) + ic_ovl_b4w(w) * ic_ovl_b4h(h); }
IC_HD void ic_ovl_blkdil(const ic_u8* BA, ic_u8* BD, int w, int h, int bx, int by) {
    int bw4 = ic_ovl_b4w(w), bh4 = ic_ovl_b4h(h), any = 0;
    for (int dy = -5; dy <= 5 && !any; dy++) { int Y = by + dy; if (Y < 0 || Y >= bh4) continue;
        for (int dx = -5; dx <= 5; dx++) { int X = bx + dx; if (X >= 0 && X < bw4 && BA[Y * bw4 + X]) { any = 1; break; } } }
    BD[by * bw4 + bx] = (ic_u8)any;
}
IC_HD ic_u8* ic_ovl_orig(ic_u8* M, int w, int h) { return M + (long long)w * h * 4; }
IC_HD ic_u8* ic_ovl_dil(ic_u8* M, int w, int h) { return M + (long long)w * h * 5; }
#ifndef IC_OVL_UNEXPL
#define IC_OVL_UNEXPL 254                                  // mask value for changed pixels inside / next to an overlay (255: drawn sharp)
#endif
#define IC_OVL_SAME 8                                      // unchanged: within this (compression noise on a still overlay)
#define IC_OVL_RESET 14                                    // changed: more than this resets the constant evidence
#define IC_OVL_EXPL 14                                     // a motion "explains" the pixel when it predicts it within this
#define IC_OVL_G 0.85f                                     // per pair: older least-squares evidence fades (about 7 pairs)
// background-following overlays (inverted / see-through crosshairs) only near the screen centre, where crosshairs are: elsewhere
// the per-pixel function fit can only find false hits in busy scenery (drawn with a wrong function they show as dark / bright specks)
IC_HD int ic_ovl_centre(int w, int h, int x, int y) {
    int rx = w / 12 > 64 ? w / 12 : 64, ry = h / 8 > 64 ? h / 8 : 64;
    return ic_absi(x - w / 2) <= rx && ic_absi(y - h / 2) <= ry;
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
IC_HD void ic_ovl_ctx_block(const short* fab, int bw, int bh, ic_u8* C, int w, int h, int bx, int by) {
    const signed char ox[33] = {0,-1,1,0,0,-1,1,-1,1, -2,2,0,0,-2,2,-2,2, -4,4,0,0,-4,4,-4,4, -6,6,0,0,-6,6,-6,6};
    const signed char oy[33] = {0,0,0,-1,1,-1,-1,1,1, 0,0,-2,2,-2,-2,2,2, 0,0,-4,4,-4,-4,4,4, 0,0,-6,6,-6,-6,6,6};
    int vx[33], vy[33], n = 0;
    for (int k = 0; k < 33; k++) {
        int X = ic_clampi(bx + ox[k], 0, bw - 1), Y = ic_clampi(by + oy[k], 0, bh - 1);
        int u = fab[2 * (Y * bw + X)], v = fab[2 * (Y * bw + X) + 1];
        if (ic_absi(u) + ic_absi(v) >= 1) { vx[n] = u; vy[n] = v; n++; }   // even slow motion (a 1 px shift of a bright marker shows)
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
IC_HD void ic_ovl_count(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, int bw, int bh, ic_u8* C, int x, int y) {
    ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + x;
    int a = A[y * p + x], b = B[y * p + x], d = ic_absi(a - b), c = C[o];
    ic_u8* Q = C + 2 * N; Q[o] = 0;
    const short* ctx = ic_ovl_ctx(C, w, h) + 3 * ((y >> 3) * bw + (x >> 3));
    int cvx = ctx[0], cvy = ctx[1];
    if (!ctx[2]) {
        // the picture around isn't clearly moving: nothing new is learned, but known overlays are kept - unchanged, or changing in
        // place (a pulsing / glowing number, a ticking counter) better than the small local motion explains. Without this, a
        // slow drift drags a pulsing HUD number by a pixel or two (doubled edges, specks). Changed pixels next to a known overlay
        // that the local motion doesn't explain are marked for the fill pass (new / vanished digit strokes).
        int bi = 2 * (ic_clampi(y >> 3, 0, bh - 1) * bw + ic_clampi(x >> 3, 0, bw - 1)), lvx = fab[bi], lvy = fab[bi + 1];
        int moving = ic_absi(lvx) + ic_absi(lvy) >= 1, same = d <= IC_OVL_SAME, inPlace = 0;
        if (!same && moving && d <= 80) {
            int ip = ic_ovl_pred9(A, B, p, w, h, x, y, 0, 0), mp = ic_ovl_pred9(A, B, p, w, h, x, y, lvx, lvy);
            inPlace = ip + 6 < mp && 2 * ip < mp;
            int ea = ic_absi(b - ic_px(A, p, w, h, x - lvx, y - lvy)), eb = ic_absi(a - ic_px(B, p, w, h, x + lvx, y + lvy));
            if ((ea > eb ? ea : eb) >= 40) Q[o] |= 64;
        } else if (!moving && d >= 40) Q[o] |= 64;                    // no motion at all: a big change in place (a digit stroke)
        int held = C[N + o] > 100;
        if (d > IC_OVL_RESET && !(inPlace && held)) c = 0;
        if (same) Q[o] |= 1;
        if (held && (same || inPlace)) Q[o] |= 4;
        if (inPlace && held) Q[o] |= 16 | 32;
        C[o] = (ic_u8)c; return;
    }   // still: hold what was learned (nothing to check it against)                      // the picture around isn't moving: keep what we know
    int lo = 255, hi = 0;                                          // detail around the pixel (5x5 window, 9 samples)
    for (int k = 0; k < 9; k++) { int v = ic_px(A, p, w, h, x + (k % 3 - 1) * 2, y + (k / 3 - 1) * 2); lo = v < lo ? v : lo; hi = v > hi ? v : hi; }
    int T = hi - lo >= 20, U = d <= IC_OVL_SAME;
    int pe = ic_ovl_pred(A, B, p, w, h, x, y, a, b, cvx, cvy);     // how the context's motion predicts this pixel
    // changed, but in place: the 3x3 patch is predicted clearly better by "it stayed here" than by the motion around it - an
    // overlay fading in or out, pulsing, or a HUD number ticking. Still an overlay; it's gone once the motion explains it better
    int ipb = 0;
    if (!U && T && d <= 80) { int ip = ic_ovl_pred9(A, B, p, w, h, x, y, 0, 0), mp = ic_ovl_pred9(A, B, p, w, h, x, y, cvx, cvy); ipb = ip + 6 < mp && 2 * ip < mp; }
    // Preserve a confirmed centre contour through a colour switch for
    // one pair. No unbounded hold if it vanishes or the scene changes.
    if(d>IC_OVL_RESET && c>=2 && C[N+o]>=254 && ic_ovl_xhair(w,h,x,y) && T) Q[o]|=32;
    if (d > IC_OVL_RESET && !(ipb && C[N + o] > 100)) c = 0;          // in place keeps confidence only for an overlay already protected
    if (ipb) Q[o] |= 16;
    {   // changed, and the motion around doesn't explain it in one of the two directions (a digit ticking: new strokes aren't predicted
        // forwards, vanished ones aren't predicted backwards)
        int ea = ic_absi(b - ic_px(A, p, w, h, x - cvx, y - cvy)), eb = ic_absi(a - ic_px(B, p, w, h, x + cvx, y + cvy));
        if (!U && (ea > eb ? ea : eb) >= 40) Q[o] |= 64;
    }
    // 1. constant overlay: only for an unchanged pixel with detail around it, judged on the 3x3 patch against the context's
    // motion and the blocks next to it (the best of them)
    if (U && T) {
        int pp = ic_ovl_pred9(A, B, p, w, h, x, y, cvx, cvy);
        for (int k = 0; k < 9 && pp > 3; k++) {
            int X = ic_clampi((x >> 3) + k % 3 - 1, 0, bw - 1), Y = ic_clampi((y >> 3) + k / 3 - 1, 0, bh - 1);
            int u = fab[2 * (Y * bw + X)], v = fab[2 * (Y * bw + X) + 1];
            if (ic_absi(u) + ic_absi(v) >= 1) { int e = ic_ovl_pred9(A, B, p, w, h, x, y, u, v); pp = e < pp ? e : pp; }
        }
        if (c==0 && d<=3 && pp>=36 && hi-lo>=55 && ic_ovl_xhair(w,h,x,y)
            && ic_ovl_pred9(A,B,p,w,h,x,y,0,0)*3 < pp) c=1;
        if (pp >= 10) { c = c < 64 ? c + 1 : 64; Q[o] |= 8; } else if (pp <= 3 && c > 0) c--;   // 8: overlay evidence in THIS pair   // capped: a long-still thing (3rd-person body) is forgotten in ~64 pairs, not 255
    }
    C[o] = (ic_u8)c;
    if (U) Q[o] |= 1;
    // candidate solid overlay pixel this pair: fresh evidence twice in a row, or confirmed and unchanged, or confirmed, already
    // protected and changing in place (fading). The mask pass keeps only candidates with >= 2 candidate neighbours.
    if (((Q[o] & 8) && c >= 2) || (c >= 4 && U) || (c >= 2 && ipb && C[N + o] > 100)) Q[o] |= 32;                                               // unchanged while the picture moves: part of an overlay if enclosed by one
    // 2. fixed function of the background
    int vx = cvx, vy = cvy;
    const ic_u8* P = C + N; float* S = ic_ovl_S(C, w, h);
    int px = x - vx, py = y - vy, qx = x + vx, qy = y + vy;
    // a prediction is only usable if it comes from background (not from the overlay itself, e.g. along a crosshair arm)
    int okP = px >= 0 && py >= 0 && px < w && py < h && !ic_mnear(P, w, h, px, py);
    int okQ = qx >= 0 && qy >= 0 && qx < w && qy < h && !ic_mnear(P, w, h, qx, qy);
    // check what was learned against this pair, texture or not: a constant overlay that changed, or a background-following one
    // that no longer matches its function (crosshair gone: 3rd person, menu, death screen, scene cut), is dropped at once
    // instead of fading out over several pairs (flag bit 2, applied in the mask pass: no race with neighbours reading P)
    if (P[o] > 100) {
        int ai = ((const signed char*)(C + 3 * N))[o], bi = ((const short*)(C + 4 * N))[o];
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
            bad = nb && nbad == nb;
            hold = !bad && nbg == 0;                                   // held only on positive evidence (or nothing to check against)
        }
        if (bad) { Q[o] |= 2; for (int k = 0; k < 6; k++) S[k * N + o] = 0.f; C[o] = 0; return; }
        if (hold) Q[o] |= 4;                                       // a learned function not contradicted: hold it (no fade while turns slow down)
    }
    if (!ic_ovl_centre(w, h, x, y)) return;                         // function fit only around the crosshair (see ic_ovl_centre)
    if (!T || (!okP && !okQ)) {                                    // no detail: nothing to learn; clearly background: forget
        if (pe <= 5 && ic_absi(vx) + ic_absi(vy) >= 4) for (int k = 0; k < 6; k++) S[k * N + o] *= 0.5f;
        return;
    }
    float g = IC_OVL_G, ep = 0, eq = 0;
    float sn = S[o] * g, sp = S[N + o] * g, so = S[2 * N + o] * g, spp = S[3 * N + o] * g, soo = S[4 * N + o] * g, spo = S[5 * N + o] * g;
    if (okP && (A[py * p + px] < 6 || A[py * p + px] > 249 || b < 6 || b > 249)) okP = 0;   // clipped: the linear model doesn't hold
    if (okQ && (B[qy * p + qx] < 6 || B[qy * p + qx] > 249 || a < 6 || a > 249)) okQ = 0;
    if (okP) { float u = (float)A[py * p + px], v = (float)b; sn += 1; sp += u; so += v; spp += u * u; soo += v * v; spo += u * v; ep = ic_absf(u - v); }
    if (okQ) { float u = (float)B[qy * p + qx], v = (float)a; sn += 1; sp += u; so += v; spp += u * u; soo += v * v; spo += u * v; eq = ic_absf(u - v); }
    // a clear motion that explains the pixel: it's background (now) -> forget faster
    if (ic_absi(vx) + ic_absi(vy) >= 4 && ep <= 10.f && eq <= 10.f) { sn *= 0.5f; sp *= 0.5f; so *= 0.5f; spp *= 0.5f; soo *= 0.5f; spo *= 0.5f; }
    S[o] = sn; S[N + o] = sp; S[2 * N + o] = so; S[3 * N + o] = spp; S[4 * N + o] = soo; S[5 * N + o] = spo;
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
IC_HD void ic_ovl_mask_px(ic_u8* C, ic_u8* M, int w, int h, int x, int y) {
    ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + x;
    ic_u8* P = C + N; signed char* AI = (signed char*)(C + 3 * N); short* BI = (short*)(C + 4 * N);
    const ic_u8* Q = C + 2 * N; float m1 = 0.f;
    if (Q[o] & 32) {                                               // solid overlay: a candidate with >= 2 candidate neighbours - lone specks and
        int nb = 0;                                                // pairs (a world pixel that happened to fit) are dropped, lines and shapes stay
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++)
            if ((dx | dy) && (Q[(ic_sz)ic_clampi(y + dy, 0, h - 1) * w + ic_clampi(x + dx, 0, w - 1)] & 32)) nb++;
        if (nb >= 1) m1 = 1.f;                                     // (lone specks and pairs are removed by the support rule in the commit pass)
    }
    float al = 0, be = 0, f = ic_ovl_centre(w, h, x, y) ? ic_ovl_fit(ic_ovl_S(C, w, h), N, o, &al, &be) : 0.f;
    if (f > 0.f) {                                                 // a real crosshair is a connected shape with one function: >= 3 of the 8
        int agree = 0;                                             // neighbours must fit too, with about the same alpha (no lone pixels that
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {   // fit by chance in busy or blown-out scenery)
            if (!(dx | dy)) continue; int X = x + dx, Y = y + dy; if (X < 0 || Y < 0 || X >= w || Y >= h) continue;
            float a2 = 0, b2 = 0; if (ic_ovl_fit(ic_ovl_S(C, w, h), N, (ic_sz)Y * w + X, &a2, &b2) > 0.f && ic_absf(a2 - al) <= 0.25f) agree++;
        }
        if (agree < 3) f = 0.f;
    }
    if (C[2 * N + o] & 2) { AI[o] = 0; BI[o] = 0; m1 = 0.f; P[o] = 0; }   // dropped this pair (see ic_ovl_count)
    float prev = (float)P[o] * ((C[2 * N + o] & 4 ? 1.f : (AI[o] ? 0.7f : 0.f)) / 255.f), m = m1; int src = 0;   // solid: no carry-over
    // the crosshair's spot: a game draws its crosshair on top of everything, every frame - once found it is held (fading slowly),
    // through a colour change on a target or a player running behind it, and pasted from the nearest real frame
    // (off: a held mask at the centre kept stale copies of a desktop pointer)
    if (0 && ic_ovl_xhair(w, h, x, y) && !AI[o] && P[o] >= 128) { const float hp = (float)P[o] * (0.97f / 255.f); prev = prev > hp ? prev : hp; }
    // a solid overlay pixel that changed this pair: something passed through it (a cone coming into a patch of flat sky the
    // detection had taken for HUD) - not carried over, else that thing was drawn as cut-out sharp pieces
    //  (except right at the screen centre: the crosshair lives there, and it changes colour on a hit or has noisy edges over busy
    //   scenery - dropping it there smeared the crosshair; a thing passing through it is gone again in a pair or two)
    if (!(Q[o] & 1) && !AI[o] && m1 <= 0.f && !ic_ovl_xhair(w, h, x, y)) prev = 0.f;
    if (f > m) { m = f; src = 1; }
    if (prev > m) { m = prev; src = 2; }
    if (src == 1) {                                                // a pixel that follows the background (inverted, see-through) is drawn as
        int ai = (int)(al * 100.f + (al < 0 ? -0.5f : 0.5f)); if (ai > -10 && ai < 10) ai = 0;   // its function of the blurred background; a solid one
        int bi = (int)(be * 8.f + (be < 0 ? -0.5f : 0.5f));        // (alpha ~ 0) straight from the real frames (exact)
        AI[o] = (signed char)ic_clampi(ai, -127, 127); BI[o] = (short)ic_clampi(bi, -32000, 32000);
    } else if (src == 0 && m1 > 0.f) { AI[o] = 0; BI[o] = 0; }
    ic_u8 v = (ic_u8)(m * 255.f + 0.5f);
    P[o] = v; M[o] = v; M[N + o] = (ic_u8)AI[o]; ((short*)(M + 2 * N))[o] = BI[o];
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
        found[d4] = f;
    }
    int hh = found[0] < found[1] ? found[0] : found[1], vv = found[2] < found[3] ? found[2] : found[3], m = hh > vv ? hh : vv;
    // a changed pixel within 8 px of a confirmed overlay that, in one of the two frames, has that overlay's colour (a counter's new or
    // vanished digit stroke, an icon swapping): part of that element. Scenery appearing from behind a HUD edge rarely matches it.
    if (m) { M[o] = (ic_u8)m; M[N + o] = 0; ((short*)(M + 2 * N))[o] = 0; }
}
// final mask -> next pair's prior, and this pair's own copy, grown by 1 px around solid overlays: the soft (anti-aliased, semi-
// transparent) fringe of a hit marker or HUD icon is too faint to detect, and if it isn't protected the warps pull it off as
// floating pixels. Not around background-following overlays (an inverted crosshair would get a sharp ring).
IC_HD void ic_ovl_commit_px(ic_u8* C, ic_u8* M, int w, int h, int x, int y) {
    ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + x;
    // supported = >= 2 of the 8 neighbours are overlay too. Lone specks and pairs (from either detector: a world pixel that fit by
    // chance) are dropped here, once, for both the render mask and next pair's prior; lines, text, icons and crosshairs stay.
    #define IC_SUP(X, Y) ([&]() { int n_ = 0, x0_ = (X), y0_ = (Y); for (int b2_ = -1; b2_ <= 1; b2_++) for (int a2_ = -1; a2_ <= 1; a2_++) { int X2_ = x0_ + a2_, Y2_ = y0_ + b2_; \
        if ((a2_ | b2_) && X2_ >= 0 && Y2_ >= 0 && X2_ < w && Y2_ < h && M[(ic_sz)Y2_ * w + X2_] >= 128) n_++; } return n_ >= 2; }())
    // a line's end pixel has one neighbour: kept when that neighbour is itself well supported (part of a line / shape), so thin
    // crosshair lines don't erode from their ends pair by pair; an isolated pair still goes
    int sup = M[o] && IC_SUP(x, y);
    if (M[o] >= 128 && !sup) for (int b_ = -1; b_ <= 1 && !sup; b_++) for (int a_ = -1; a_ <= 1; a_++) {
        int X_ = x + a_, Y_ = y + b_; if (!(a_ | b_) || X_ < 0 || Y_ < 0 || X_ >= w || Y_ >= h) continue;
        if (M[(ic_sz)Y_ * w + X_] >= 128 && IC_SUP(X_, Y_)) { sup = 1; break; } }
    int v = sup ? M[o] : 0;
    C[N + o] = (ic_u8)v;
    // 1 px ring around solid overlays, only on pixels that didn't change in this pair: fills detection holes in thin static lines
    // and a soft static fringe; scenery moving past the HUD always changes, so it never gets the ring (mixed ring pixels on moving
    // scenery showed as outlines around the HUD in turns)
    if (v < 200 && (C[2 * N + o] & 1)) for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
        int X = x + dx, Y = y + dy; if (X < 0 || Y < 0 || X >= w || Y >= h) continue;
        ic_sz q = (ic_sz)Y * w + X; if (M[q] >= 200 && ((const signed char*)(M + N))[q] == 0 && v < 253 && IC_SUP(X, Y)) v = 253;   // 253: ring (mixed, never taken sharp)
    }
    #undef IC_SUP
    ic_ovl_orig(M, w, h)[o] = (ic_u8)v;
}
// the pair's render mask starts as its own (grown) detection; the fringe is drawn as a plain mix of the two frames
IC_HD void ic_ovl_self_px(ic_u8* M, int w, int h, int x, int y) {
    ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + x; int v = ic_ovl_orig(M, w, h)[o];
    if (v != M[o]) { if (v == 0 || M[o] == 0) { ((signed char*)(M + N))[o] = 0; ((short*)(M + 2 * N))[o] = 0; } M[o] = (ic_u8)v; }
}
// overlays that pop in or out (hit markers, kill icons, damage numbers): a pair where the overlay is in only one of the two frames
// can't see it as unchanged. The pair before an overlay's first full pair gets its mask (it's in that pair's second frame), and
// the pair after its last one gets that pair's mask (in its first frame): those pixels are then a plain mix of the two real
// frames instead of being dragged along the motion, so nothing smears in and no pixel is left behind after it goes.
// Only where the receiving pair's own motion really moves at that pixel: static background next to a moving object, unchanged in
// one pair, must not become "overlay" in the pair the object passes through it.
IC_HD void ic_ovl_merge_px(ic_u8* Mp, ic_u8* Mc, const short* fp, const short* fc, int bw, int bh, int w, int h, int x, int y) {
    ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + x;
    int op = ic_ovl_orig(Mp, w, h)[o], oc = ic_ovl_orig(Mc, w, h)[o];
    int bi = 2 * (ic_clampi(y >> 3, 0, bh - 1) * bw + ic_clampi(x >> 3, 0, bw - 1));
    int movP = ic_absi(fp[bi]) + ic_absi(fp[bi + 1]) >= 2, movC = ic_absi(fc[bi]) + ic_absi(fc[bi + 1]) >= 2;
    (void)movP; (void)movC;   // (no motion gate: two-pair confirmation already keeps moving objects out, and an overlay's own block often reads as still)
    signed char* Ap = (signed char*)(Mp + N); signed char* Ac = (signed char*)(Mc + N); short* Bp = (short*)(Mp + 2 * N); short* Bc = (short*)(Mc + 2 * N);
    if (oc > Mp[o]) { if (op == 0) { Ap[o] = Ac[o]; Bp[o] = Bc[o]; } Mp[o] = (ic_u8)oc; }
    if (op > Mc[o]) { if (oc == 0) { Ac[o] = Ap[o]; Bc[o] = Bp[o]; } Mc[o] = (ic_u8)op; }
}
// the pair two back (an overlay is confirmed only in its second unchanged pair, so the pop-in pair is two back): pop-in only
IC_HD void ic_ovl_merge2_px(ic_u8* M2, const ic_u8* Mc, const short* f2, int bw, int bh, int w, int h, int x, int y) {
    ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + x;
    int oc = ic_ovl_orig((ic_u8*)Mc, w, h)[o]; if (oc <= M2[o]) return;
    int bi = 2 * (ic_clampi(y >> 3, 0, bh - 1) * bw + ic_clampi(x >> 3, 0, bw - 1));
    if (ic_ovl_orig(M2, w, h)[o] == 0) { ((signed char*)(M2 + N))[o] = ((const signed char*)(Mc + N))[o]; ((short*)(M2 + 2 * N))[o] = ((const short*)(Mc + 2 * N))[o]; }
    M2[o] = (ic_u8)oc;
}
IC_HD void ic_ovl_dil_px(ic_u8* M, int w, int h, int x, int y) {
    int any = 0;
    for (int dy = -1; dy <= 3 && !any; dy++) { int Y = y + dy; if (Y < 0 || Y >= h) continue;
        for (int dx = -1; dx <= 3; dx++) { int X = x + dx; if (X >= 0 && X < w && M[(ic_sz)Y * w + X]) { any = 1; break; } } }
    ic_ovl_dil(M, w, h)[(ic_sz)y * w + x] = (ic_u8)any;
}
// after clearing D and the tile flags: every overlay pixel marks the D pixels whose window (x-1..x+3) holds it, and the tiles
// whose reach (tile +-16 px) holds it. Only overlay pixels do work (writes of 1 only: no conflicts).
IC_HD void ic_ovl_scatter_px(ic_u8* M, ic_u8* F, ic_u8* PF, ic_u8* BA, int w, int h, int x, int y) {
    if (!M[(ic_sz)y * w + x]) return;
    BA[(y >> 2) * ic_ovl_b4w(w) + (x >> 2)] = 1;
    ic_u8* D = ic_ovl_dil(M, w, h);
    for (int dy = -3; dy <= 1; dy++) { int Y = y + dy; if (Y < 0 || Y >= h) continue;
        for (int dx = -3; dx <= 1; dx++) { int X = x + dx; if (X >= 0 && X < w) D[(ic_sz)Y * w + X] = 1; } }
    int tw = ic_ovl_tw(w), th = ic_ovl_th(h);
    int tx0 = (x - 47 + 31 + 64) / 32 - 2, tx1 = (x + 16) / 32, ty0 = (y - 47 + 31 + 64) / 32 - 2, ty1 = (y + 16) / 32;   // ceil((x-47)/32) .. floor((x+16)/32)
    for (int ty = ty0 < 0 ? 0 : ty0; ty <= ty1 && ty < th; ty++) for (int tx = tx0 < 0 ? 0 : tx0; tx <= tx1 && tx < tw; tx++) {
        F[ty * tw + tx] = 1; if (PF) PF[ty * tw + tx] = 1; }
}
// one pass for the merges of a new pair: its render mask = its own detection, then pop-in into the pair two back, then pop-in /
// pop-out with the previous pair (all per pixel, same order as separately)
IC_HD void ic_ovl_link_px(ic_u8* M2, ic_u8* Mp, ic_u8* Mc, const short* f2, const short* fp, const short* fc, int bw, int bh, int w, int h, int x, int y) {
    ic_ovl_self_px(Mc, w, h, x, y);
    if (M2) ic_ovl_merge2_px(M2, Mc, f2, bw, bh, w, h, x, y);
    if (Mp) ic_ovl_merge_px(Mp, Mc, fp, fc, bw, bh, w, h, x, y);
}
IC_HD int ic_ovl_near(const ic_u8* D, int w, int h, float x, float y) {   // the bilinear footprint of a quad based at (x, y) touches an overlay
    int X = ic_clampi((int)ic_floorf(x), 0, w - 1), Y = ic_clampi((int)ic_floorf(y), 0, h - 1); return D[Y * w + X];
}
IC_HD void ic_ovl_flag_tile(const ic_u8* M, ic_u8* F, ic_u8* PF, int w, int h, int tx, int ty) {
    int x0 = tx * 32 - 16, y0 = ty * 32 - 16, x1 = tx * 32 + 48, y1 = ty * 32 + 48, any = 0;
    x0 = x0 < 0 ? 0 : x0; y0 = y0 < 0 ? 0 : y0; x1 = x1 > w ? w : x1; y1 = y1 > h ? h : y1;
    for (int y = y0; y < y1 && !any; y++) for (int x = x0; x < x1; x++) if (M[y * w + x]) { any = 1; break; }
    F[ty * ic_ovl_tw(w) + tx] = (ic_u8)any; PF[ty * ic_ovl_tw(w) + tx] = (ic_u8)any;
}
IC_HD float ic_mskv(const ic_u8* M, int w, int h, float x, float y) {   // mask (0..1) at the nearest pixel
    int X = (int)(x + 0.5f), Y = (int)(y + 0.5f); if (X < 0 || Y < 0 || X >= w || Y >= h) return 0.f;
    return (float)M[Y * w + X] * (1.f / 255.f);
}
// an overlay that follows the background reversibly (inverted, see-through): the background it hides = (value - beta) / alpha
IC_HD int ic_ovl_unapply(const ic_u8* M, int w, int h, float x, float y, float* v) {
    int X = (int)(x + 0.5f), Y = (int)(y + 0.5f); if (X < 0 || Y < 0 || X >= w || Y >= h) return 0;
    long long N = (long long)w * h, o = (long long)Y * w + X;
    int ai = ((const signed char*)M)[N + o]; if (ai > -30 && ai < 30) return 0;
    float r = ((*v) - (float)((const short*)(M + 2 * N))[o] * 0.125f) * (100.f / (float)ai);
    *v = r < 0.f ? 0.f : (r > 255.f ? 255.f : r); return ai < 0 ? -1 : 1;
}
// bilinear fetch of the background only: each of the 4 source pixels that is overlay is either seen through (reversible
// overlay: the hidden background recovered) or left out; *q = how much of the fetch is background (0..1)
// ic_bg_along: the picture where the motion leaves the moving part of the frame. A sample that lands inside a static
// overlay (a taskbar, a title bar, a bar round a windowed game) has no background there in that frame - it went under the
// overlay, exactly like content leaving past the frame's own edge. The nearest point back along the motion (from (x0, y0),
// the pixel drawn, towards (x, y)) that isn't overlay is what continues the content to the edge - the same as at the
// frame's border - instead of the overlay's colour pulled into the picture (dark bubbles along a taskbar). *q: 1 found.
IC_HD float ic_bg_along(const ic_u8* F, int pitch, const ic_u8* M, int w, int h, float x0, float y0, float x, float y, float* q) {
    for (int k = 7; k >= 0; k--) {
        const float u = (float)k * (1.f / 8.f), px = x0 + (x - x0) * u, py = y0 + (y - y0) * u;
        if (ic_mskv(M, w, h, px, py) <= 0.f && ic_mskv(M, w, h, px + 1.f, py + 1.f) <= 0.f) { *q = 1.f; return ic_bilin(F, pitch, w, h, px, py); }
    }
    *q = 0.f; return ic_bilin(F, pitch, w, h, x, y);
}
IC_HD float ic_bilin_bg(const ic_u8* F, int pitch, const ic_u8* M, int w, int h, float x, float y, float* q) {
    x = x < 0.f ? 0.f : (x > (float)(w - 1) ? (float)(w - 1) : x); y = y < 0.f ? 0.f : (y > (float)(h - 1) ? (float)(h - 1) : y);
    int x0 = (int)x, y0 = (int)y, x1 = x0 + 1 < w ? x0 + 1 : x0, y1 = y0 + 1 < h ? y0 + 1 : y0; float fx = x - x0, fy = y - y0;
    int X[4] = {x0, x1, x0, x1}, Y[4] = {y0, y0, y1, y1}; float wt[4] = {(1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy};
    float sum = 0, ws = 0, raw = 0;
    for (int k = 0; k < 4; k++) {
        float v = (float)F[Y[k] * pitch + X[k]]; raw += wt[k] * v;
        float m = (float)M[Y[k] * w + X[k]] * (1.f / 255.f);
        if (m > 0.f) { float r = v; if (ic_ovl_unapply(M, w, h, (float)X[k], (float)Y[k], &r)) { v += m * (r - v); m = 0.f; } }
        sum += wt[k] * (1.f - m) * v; ws += wt[k] * (1.f - m);
    }
    *q = ws; return ws > 1e-3f ? sum / ws : raw;
}

#if defined(__CUDA__) || defined(__CUDACC__) || defined(__HIP__)
#define IC_NOINL __device__ __attribute__((noinline))
#else
#define IC_NOINL static __attribute__((noinline))
#endif
#define IC_MAXSUB 64
// Entries of one A->B pair: a slice of time [t0, t1] between A (0) and B (1) - or an instant when t0 == t1 - with its Blur
// weight, and the cursor at both ends of the slice (from the full-rate track; spr 0 = don't draw).
struct ic_sublist {
    int n; float step;                                   // step: max on-screen distance between samples (px), 0 = one sample per entry
    int hq;                                              // high quality: test several candidate motions near moving objects
    int lin;                                             // blend luma as light: 0 stored values (Blur), 1 balanced, 2 full (see ic_lin)
    int ovl;                                             // static overlay mask present in the pair's field (crosshair / HUD kept sharp)
    float t0[IC_MAXSUB], t1[IC_MAXSUB], w[IC_MAXSUB];
    ic_cursor c0[IC_MAXSUB], c1[IC_MAXSUB]; unsigned long long s0[IC_MAXSUB], s1[IC_MAXSUB];
    // streak copies of A and B (see ic_box_px): [0..4] along x, box 2/4/8/16/32 px; [5..9] along y. sbOk = present
    unsigned long long sA[10], sB[10]; int sbOk;
    // dragged object (moves exactly with the mouse, see ic_warp_drag): shift A -> B (whole px), the area it sweeps (luma px,
    // inclusive-exclusive) and its pixel mask on A's grid (W x H, 255 = object)
    int drag; float dgx, dgy; int dbx0, dby0, dbx1, dby1; unsigned long long dmask;
    unsigned long long confA, confB;                         // per-block motion confidence (forward / backward field, 0..255), 0: none
    unsigned long long smA, smB;                             // the smoothed fields (the fallback motion where confidence is low)
    // camera turn of this pair (the camera model, see camFinish): B = K R K^-1 A with R = exp([cw]x), focal cf, centre (ccx, ccy).
    // cam = 0: none. Where the picture follows it, every in-between moment is drawn from the turn itself (ic_warp_cam)
    int cam; float cw[3], cf, ccx, ccy;
    int dbg;                                             // debug: paint pixels treated as overlay magenta
    int sharp;                                           // sharp detail: bicubic luma in the warps (ic_g_sharp)
    int pathDbg;                                         // debug: tint each pixel by how it was drawn (ic_path_tint)
    int liftO;                                           // the other frame of the entry is a neighbour of the same scene: real frames can take
                                                         // the background under their painted cursor from it
    float gvx, gvy;                                          // the picture's overall motion (median of the field): where nothing matches, the streak's direction
    unsigned long long fP, fN;                               // the neighbouring pairs' fields (0: none): the previous pair's backward field (on A's
                                                             // grid: where things in A came from) and the next pair's forward one (on B's grid: where
                                                             // things in B go) - a thing's path is a curve through all three (ic_objl)
    float smk;                                               // "Never show blocks": how far the motion is smoothed for this pair (0..1, ic_box_smooth_block)
    int rgbGamma; // manual mode only
};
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
    float hr[5][2];                                                   // each of the 5 rows interpolated at x and x+1
    for (int r = 0; r < 5; r++) {
        const ic_u8* q = p + (y0 - 1 + r) * pitch + x0 - 1;
        float a = q[0], b = q[1], c = q[2], d = q[3], e = q[4];
        hr[r][0] = kx[0] * a + kx[1] * b + kx[2] * c + kx[3] * d; hr[r][1] = kx[0] * b + kx[1] * c + kx[2] * d + kx[3] * e;
    }
    for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) {
        float v = ky[0] * hr[j][i] + ky[1] * hr[j + 1][i] + ky[2] * hr[j + 2][i] + ky[3] * hr[j + 3][i];
        o[j * 2 + i] = ic_clampf(v, 0.f, 255.f);                      // the curve overshoots a little at hard edges
    }
    return true;
}
IC_HD void ic_bilin4(const ic_u8* p, int pitch, int w, int h, float x, float y, float* o) {
    if (ic_g_sharp && ic_bicub4(p, pitch, w, h, x, y, o)) return;
    if (x >= 0.f && y >= 0.f && x < (float)(w - 2) && y < (float)(h - 2)) {
        int x0 = (int)x, y0 = (int)y; float fx = x - x0, fy = y - y0;
        const ic_u8* r0 = p + y0 * pitch + x0; const ic_u8* r1 = r0 + pitch; const ic_u8* r2 = r1 + pitch;
        float a0 = r0[0], a1 = r0[1], a2 = r0[2], b0 = r1[0], b1 = r1[1], b2 = r1[2], c0 = r2[0], c1 = r2[1], c2 = r2[2];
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
IC_HD float ic_warp_dir(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, const ic_u8* bg, const ic_u8* BGuv,
                        int p, int w, int h, int qx, int qy, float t, float vx, float vy,
                        const ic_curpair* cp, const ic_u8* spA, const ic_u8* spB, const ic_u8* msk, float* yv, float* cv,
                        float kA = 1.f, float kB = 1.f) {
    int cw = w / 2, ch = h / 2; float s = 1.f - t, e = 0;
    ic_edge_k(w, h, qx, qy, t, vx, vy, &kA, &kB);
    float bs = s * kA, bt = t * kB, bn = bs + bt; bs /= bn; bt /= bn;   // mix weights: s/t, or one side only where the other is occluded
    float lx = 2.f * qx + 0.5f, ly = 2.f * qy + 0.5f;
    float A4[4], B4[4];
    ic_bilin4(A, p, w, h, 2.f * qx - t * vx, 2.f * qy - t * vy, A4); ic_bilin4(B, p, w, h, 2.f * qx + s * vx, 2.f * qy + s * vy, B4);
    if (msk) { const ic_u8* D = msk + (long long)w * h * 5;          // no overlay pixel within reach of this sample: skip all mask work
        if (!ic_ovl_near(D, w, h, 2.f * qx - t * vx, 2.f * qy - t * vy) && !ic_ovl_near(D, w, h, 2.f * qx + s * vx, 2.f * qy + s * vy)) msk = 0; }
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
        if (msk && (ic_mskv(msk, w, h, x - t * vx, y - t * vy) > 0.f || ic_mskv(msk, w, h, x - t * vx + 1.f, y - t * vy + 1.f) > 0.f ||
                    ic_mskv(msk, w, h, x + s * vx, y + s * vy) > 0.f || ic_mskv(msk, w, h, x + s * vx + 1.f, y + s * vy + 1.f) > 0.f)) {
            // never drag a static overlay along: background only, from whichever frame has it
            float qa, qb, a2 = ic_bilin_bg(A, p, msk, w, h, x - t * vx, y - t * vy, &qa), b2 = ic_bilin_bg(B, p, msk, w, h, x + s * vx, y + s * vy, &qb);
            if (!curRep) { a = a2; b = b2; }
            float wa = bs * qa, wb = bt * qb, ws = wa + wb;
            if (ws > 1e-3f) { e += (qa < qb ? qa : qb) * ic_absf(a - b); yv[i] = (wa * a + wb * b) / ws; continue; }
            if (ic_mskv(msk, w, h, x, y) <= 0.f) {                 // both went under the overlay: carried on to its edge, as at the frame's border
                float ra, rb, a3 = ic_bg_along(A, p, msk, w, h, x, y, x - t * vx, y - t * vy, &ra), b3 = ic_bg_along(B, p, msk, w, h, x, y, x + s * vx, y + s * vy, &rb);
                float wa3 = bs * ra, wb3 = bt * rb, ws3 = wa3 + wb3;
                if (ws3 > 1e-3f) { yv[i] = (wa3 * a3 + wb3 * b3) / ws3; e += ic_absf(a3 - b3); continue; }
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
        if (msk) {
            float ma = ic_mskv(msk, w, h, lx - t * vx, ly - t * vy), mb = ic_mskv(msk, w, h, lx + s * vx, ly + s * vy);
            float r = 128.f;                                       // an inverting overlay inverts colour too: undo it
            if (ma > 0.f && ic_ovl_unapply(msk, w, h, lx - t * vx, ly - t * vy, &r) < 0) { a += ma * (256.f - 2.f * a); ma = 0.f; }
            if (mb > 0.f && ic_ovl_unapply(msk, w, h, lx + s * vx, ly + s * vy, &r) < 0) { b += mb * (256.f - 2.f * b); mb = 0.f; }
            float wa = bs * (1.f - ma), wb = bt * (1.f - mb), ws = wa + wb;
            if ((ma > 0.f || mb > 0.f) && ws > 1e-3f) { cv[c] = (wa * a + wb * b) / ws; continue; }
            if (ma > 0.f && mb > 0.f && ic_mskv(msk, w, h, lx, ly) <= 0.f) {   // both under the overlay: carried on to its edge (ic_bg_along)
                float sa = 0.f, sb = 0.f, a3 = a, b3 = b;
                for (int k = 7; k >= 0 && sa == 0.f; k--) { const float u = k * (1.f / 8.f), px = lx - t * vx * u, py = ly - t * vy * u;
                    if (ic_mskv(msk, w, h, px, py) <= 0.f) { a3 = ic_bilinUV(Auv, p, cw, ch, px * 0.5f - 0.25f, py * 0.5f - 0.25f, c); sa = 1.f; } }
                for (int k = 7; k >= 0 && sb == 0.f; k--) { const float u = k * (1.f / 8.f), px = lx + s * vx * u, py = ly + s * vy * u;
                    if (ic_mskv(msk, w, h, px, py) <= 0.f) { b3 = ic_bilinUV(Buv, p, cw, ch, px * 0.5f - 0.25f, py * 0.5f - 0.25f, c); sb = 1.f; } }
                const float w3a = bs * sa, w3b = bt * sb;
                if (w3a + w3b > 1e-3f) { cv[c] = (w3a * a3 + w3b * b3) / (w3a + w3b); continue; }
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
    const short* T = ic_tiles_of(o->fab, o->bw, o->bh) + ((qy / (4 * IC_TILE)) * ic_tiles_w(o->bw) + (qx / (4 * IC_TILE))) * (2 + 2 * IC_TCAND);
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
IC_HD void ic_side_k(const short* fab, const short* fba, int bw, int bh, int qx, int qy, float t, float vx, float vy, float* kA, float* kB) {
    float cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f, s = 1.f - t, ax, ay, bx, by;
    (void)ax; (void)ay; (void)bx; (void)by;
    float m = ic_absf(vx) > ic_absf(vy) ? ic_absf(vx) : ic_absf(vy);
    if (m < 4.f) { *kA = *kB = 1.f; return; }                      // slow: nothing goes far under anything
    float tol = 3.f + 0.3f * m;
    float da = ic_dev_bil(fab, bw, bh, cx - t * vx, cy - t * vy, vx, vy, 1.f, true);
    float db = ic_dev_bil(fba, bw, bh, cx + s * vx, cy + s * vy, vx, vy, -1.f, true);
    float a = 2.f - da / tol, b = 2.f - db / tol;                  // 1 up to tol, 0 from 2 tol
    a = a < 0.f ? 0.f : (a > 1.f ? 1.f : a); b = b < 0.f ? 0.f : (b > 1.f ? 1.f : b);
    if (a + b < 0.05f) { *kA = *kB = 1.f; return; }
    *kA = 0.02f + a; *kB = 0.02f + b;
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
IC_HD void ic_warp_sel(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, const ic_u8* bg, const ic_u8* BGuv,
                       int p, int w, int h, int qx, int qy, float t, const float* cvx, const float* cvy, int nc,
                       const short* fab, const short* fba, int bw, int bh,
                       const ic_curpair* cp, const ic_u8* spA, const ic_u8* spB, const ic_u8* msk, float* yv, float* cv) {
    float s = 1.f - t, cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f, W = 0, ty[4], tc[2];
    float b1w = 0.f, b1x = 0.f, b1y = 0.f, b2w = 0.f, b2x = 0.f, b2y = 0.f;   // the two likeliest candidates (for the smear below)
    for (int i = 0; i < 4; i++) yv[i] = 0; cv[0] = cv[1] = 0;
    const short* T0 = ic_tiles_of(fab, bw, bh) + ((qy / (4 * IC_TILE)) * ic_tiles_w(bw) + (qx / (4 * IC_TILE))) * (2 + 2 * IC_TCAND);
    for (int k = 0; k < nc; k++) {
        float vx = cvx[k], vy = cvy[k];
        float ca = ic_dev_bil(fab, bw, bh, cx - t * vx, cy - t * vy, vx, vy, 1.f, false), cb = ic_dev_bil(fba, bw, bh, cx + s * vx, cy + s * vy, vx, vy, -1.f, false), cons = ca < cb ? ca : cb;
        float kA, kB; ic_side_k(fab, fba, bw, bh, qx, qy, t, vx, vy, &kA, &kB);   // a side under a still layer is left out
        float e = ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, vx, vy, cp, spA, spB, msk, ty, tc, kA, kB);
        float sc = e + 16.f * cons, wk = 1.f / (1.f + sc * sc * (1.f / 576.f));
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
                ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, vx, vy, cp, spA, spB, msk, ty, tc, 1.f, 1.f);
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
                      const ic_curpair* cp, const ic_u8* spA, const ic_u8* spB, const ic_u8* msk, float* yv, float* cv, const ic_occ* oc = 0) {
    float dx = ic_absf(v1x - v2x), dy = ic_absf(v1y - v2y), dv = dx > dy ? dx : dy;
    // 0: one warp, 1: two warps (real motion boundaries), linear in between. "Different" is relative to the speed (ic_two_mv): fast
    // motion always has its two estimates a few px apart, and weighting two warps per quad by their own match broke it into squares
    float f = ic_two_mv(v1x, v1y, v2x, v2y, dv);
    float e = 0, ya[4], ca[2]; bool haveA = false;                  // ya/ca: the one warp along the mean motion (also the fallback below)
    if (f < 1.f) {
        float kA = 1.f, kB = 1.f; if (oc) ic_side_k(oc->fab, oc->fba, oc->bw, oc->bh, qx, qy, t, 0.5f * (v1x + v2x), 0.5f * (v1y + v2y), &kA, &kB);
        e = ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, 0.5f * (v1x + v2x), 0.5f * (v1y + v2y), cp, spA, spB, msk, yv, cv, kA, kB);
        for (int i = 0; i < 4; i++) ya[i] = yv[i]; ca[0] = cv[0]; ca[1] = cv[1]; haveA = true;
    }
    if (f > 0.f) {
        float y1[4], c1[2], y2[4], c2[2], w1, w2, e1, e2;
        if (oc) {
            float a1, b1, a2, b2, k1a, k1b, k2a, k2b;
            ic_occ_valid(oc, qx, qy, t, v1x, v1y, &a1, &b1); ic_occ_valid(oc, qx, qy, t, v2x, v2y, &a2, &b2);
            float n1a = 0.02f + a1, n1b = 0.02f + b1, n2a = 0.02f + a2, n2b = 0.02f + b2;
            e1 = ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, v1x, v1y, cp, spA, spB, msk, y1, c1, n1a, n1b);
            e2 = ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, v2x, v2y, cp, spA, spB, msk, y2, c2, n2a, n2b);
            float ref = ic_occ_wE(e1 < e2 ? e1 : e2);
            w1 = ic_occ_score(a1, b1, e1, ref, &k1a, &k1b); w2 = ic_occ_score(a2, b2, e2, ref, &k2a, &k2b);
            if (a1 * b1 < IC_OCC_EXT && a2 * b2 < IC_OCC_EXT) {
                float ex[1 + IC_TCAND], ey[1 + IC_TCAND]; int ne = ic_occ_cands(oc, qx, qy, v1x, v1y, v2x, v2y, ex, ey);
                if (ne) {
                    float ty[4], tc[2], ws0 = w1 + w2;
                    for (int i = 0; i < 4; i++) y1[i] = w1 * y1[i] + w2 * y2[i]; for (int c = 0; c < 2; c++) c1[c] = w1 * c1[c] + w2 * c2[c];
                    for (int k = 0; k < ne; k++) {
                        float a, b, ka, kb; ic_occ_valid(oc, qx, qy, t, ex[k], ey[k], &a, &b);
                        float ek = ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, ex[k], ey[k], cp, spA, spB, msk, ty, tc, 0.02f + a, 0.02f + b);
                        float wk = ic_occ_score(a, b, ek, ref, &ka, &kb);
                        for (int i = 0; i < 4; i++) y1[i] += wk * ty[i]; for (int c = 0; c < 2; c++) c1[c] += wk * tc[c]; ws0 += wk;
                    }
                    for (int i = 0; i < 4; i++) y1[i] /= ws0; for (int c = 0; c < 2; c++) c1[c] /= ws0;
                    w1 = 1.f; w2 = 0.f;                            // y1/c1 now hold the whole mix
                }
            }
        } else {
            e1 = ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, v1x, v1y, cp, spA, spB, msk, y1, c1);
            e2 = ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, v2x, v2y, cp, spA, spB, msk, y2, c2);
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
                    else ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, vx, vy, cp, spA, spB, msk, ty, tc);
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
                ic_warp_dir(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, t, 0.5f * (v1x + v2x), 0.5f * (v1y + v2y), cp, spA, spB, msk, ya, ca); haveA = true; f = 0.f;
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

// overlay pixels of this quad (render mask > 0): the real frames' mix at the pixel (solid), or the learned function of the blurred
// background (background-following); mixed with the motion part by the mask value. ay0/ac0: accumulators before the motion part.
IC_NOINL void ic_ovl_own(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, int p, int w, int h, int qx, int qy,
                         const ic_sublist* sl, const ic_u8* ownM, float* ay, const float* ay0, float* ac, const float* ac0) {
    const int lin = sl->lin;
    #define IC_L(v) (lin ? ic_lin((v), lin) : (v))
        float m[4], mq = 0;
        for (int i = 0; i < 4; i++) { int x = ic_clampi(2 * qx + (i & 1), 0, w - 1), y = ic_clampi(2 * qy + (i >> 1), 0, h - 1); m[i] = (float)ownM[y * w + x] * (1.f / 255.f); mq += 0.25f * m[i]; }
        if (mq > 0.f) {
            float WA = 0, WB = 0;
            for (int j = 0; j < sl->n; j++) { if (sl->t1[j] <= 0.f) continue; float tm = 0.5f * (sl->t0[j] + sl->t1[j]); WA += sl->w[j] * (1.f - tm); WB += sl->w[j] * tm; }
            for (int i = 0; i < 4; i++) {
                if (m[i] <= 0.f) continue;
                int x = ic_clampi(2 * qx + (i & 1), 0, w - 1), y = ic_clampi(2 * qy + (i >> 1), 0, h - 1);
                float sv, mot = ay[i] - ay0[i]; int ai = ((const signed char*)ownM)[(long long)w * h + y * w + x];
                if (ai == 0 || WA + WB <= 0.f) sv = WA * IC_L((float)A[y * p + x]) + WB * IC_L((float)B[y * p + x]);
                else {                                             // follows the background: its function of the blurred background
                    float bgv = mot / (WA + WB); if (sl->lin) bgv = ic_unlin(bgv, sl->lin);
                    float ov = (float)ai * 0.01f * bgv + (float)((const short*)(ownM + 2LL * w * h))[y * w + x] * 0.125f;
                    ov = ov < 0.f ? 0.f : (ov > 255.f ? 255.f : ov);
                    sv = (WA + WB) * IC_L(ov);
                }
                if (sl->dbg) sv = (WA + WB) * IC_L(200.f);
                ay[i] = ay0[i] + (1.f - m[i]) * mot + m[i] * sv;
            }
            for (int c = 0; c < 2; c++) {
                float sv = sl->dbg ? (WA + WB) * 230.f : WA * Auv[qy * p + 2 * qx + c] + WB * Buv[qy * p + 2 * qx + c];
                ac[c] = ac0[c] + (1.f - mq) * (ac[c] - ac0[c]) + mq * sv;
            }
        }
        #undef IC_L
}
// a whole warp with overlay handling (the rare samples of a lean quad that touch an overlay): ic_warp_at, no cursor
IC_NOINL void ic_warp_at_ovl(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, int p, int w, int h, int qx, int qy,
                             float t, float v1x, float v1y, float v2x, float v2y, const ic_u8* msk, float* yv, float* cv, const ic_occ* oc);
IC_NOINL void ic_warp_at_ovl(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, int p, int w, int h, int qx, int qy,
                             float t, float v1x, float v1y, float v2x, float v2y, const ic_u8* msk, float* yv, float* cv, const ic_occ* oc) {
    ic_warp_at(A, B, Auv, Buv, 0, 0, p, w, h, qx, qy, t, v1x, v1y, v2x, v2y, 0, 0, 0, msk, yv, cv, oc);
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
                           float t, float vx, float vy, float* yv, float* cv, float kA = 1.f, float kB = 1.f, bool doC = true) {
    float s = 1.f - t, A4[4], B4[4], e = 0; int cw = w / 2, ch = h / 2;
    ic_edge_k(w, h, qx, qy, t, vx, vy, &kA, &kB);
    float bs = s * kA, bt = t * kB, bn = bs + bt; bs /= bn; bt /= bn;
    ic_bilin4(A, p, w, h, 2.f * qx - t * vx, 2.f * qy - t * vy, A4); ic_bilin4(B, p, w, h, 2.f * qx + s * vx, 2.f * qy + s * vy, B4);
    for (int i = 0; i < 4; i++) { yv[i] = bs * A4[i] + bt * B4[i]; e += ic_absf(A4[i] - B4[i]); }
    if (doC) for (int c = 0; c < 2; c++) cv[c] = bs * ic_bilinUV(Auv, p, cw, ch, (float)qx - t * vx * 0.5f, (float)qy - t * vy * 0.5f, c) + bt * ic_bilinUV(Buv, p, cw, ch, (float)qx + s * vx * 0.5f, (float)qy + s * vy * 0.5f, c);
    return e;
}
// how well a motion matches around a quad: the 4-px miss (ic_warp_lean_e, middle of the pair) of it and its 8 neighbour quads,
// averaged (6x6 px). The 4-px miss alone is noisy: decisions on it made neighbouring quads disagree - in squares along the
// 8x8 block grid of the fields
IC_HD float ic_area_err(const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, int p, int w, int h, int qx, int qy, float vx, float vy) {
    float yv[4], cv[2], e = 0.f;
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
IC_HD float ic_cam_err(const ic_u8* X, const ic_u8* Y, int p, int w, int h, float xx, float xy, float yx, float yy, float* rng) {   // 4x4 mean abs difference
    float a4[4], b4[4], e = 0.f, lo = 255.f, hi = 0.f;
    for (int k = 0; k < 4; k++) {
        float ox = (float)((k & 1) * 2 - 1), oy = (float)((k >> 1) * 2 - 1);
        ic_bilin4(X, p, w, h, xx - 0.5f + ox, xy - 0.5f + oy, a4); ic_bilin4(Y, p, w, h, yx - 0.5f + ox, yy - 0.5f + oy, b4);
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
IC_HD bool ic_cam_quad(const ic_sublist* sl, const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, float cx, float cy,
                       float* v1x, float* v1y, float* v2x, float* v2y) {
    if (!sl->cam) return false;
    float bx, by, ax, ay, fx, fy;
    if (!ic_cam_pt(sl, cx, cy, 1.f, &bx, &by) || !ic_cam_pt(sl, cx, cy, -1.f, &ax, &ay)) return false;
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
        float b2x, b2y, a2x, a2y; bool ok = true;
        if (!ic_cam_pt(sl, px, py, 1.f, &b2x, &b2y) || !ic_cam_pt(sl, px, py, -1.f, &a2x, &a2y)) continue;
        if (inB) { ic_vec(fab, bw, bh, px, py, &fx, &fy); ok = ok && ic_cam_side(A, B, p, w, h, px, py, fx, fy, b2x - px, b2y - py); }
        if (inA && ok) { ic_vec(fba, bw, bh, px, py, &fx, &fy); ok = ok && ic_cam_side(B, A, p, w, h, px, py, fx, fy, a2x - px, a2y - py); }
        votes += ok ? (k == 0 ? 2 : 1) : 0;                          // own check counts double
    }
    // graded, not on / off: every spot round agreeing (6 votes) draws the turn exactly (ic_warp_cam); fewer pull the spot's
    // motion part of the way onto the turn (3 votes a third ... 5 all of it) and the normal warps draw it. Switching the
    // turn on and off quad by quad left seams round each patch that followed it; now it fades in and out.
    // (a fast moment - "Never show blocks" smoothing: no exact-turn quads either. Drawn by a different warp than the quads beside
    //  them - the spikes of an effect, a glow - they stood out as blocks in a flick; pulled fully onto the turn instead, every quad
    //  is drawn the same way and the turn still sets the motion)
    if (votes >= 6 && sl->smk < 0.5f) { *v1x = bx - cx; *v1y = by - cy; *v2x = cx - ax; *v2y = cy - ay; return true; }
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
IC_HD bool ic_warp_cam(const ic_sublist* sl, const ic_u8* A, const ic_u8* B, const ic_u8* Auv, const ic_u8* Buv, const short* fab, const short* fba,
                       int bw, int bh, int p, int w, int h, int qx, int qy, float t, const ic_u8* Dn, float* yv, float* cv, bool doC) {
    if (Dn && ic_ovl_near(Dn, w, h, 2.f * qx, 2.f * qy)) return false;   // an overlay here or right next to it: the overlay-aware warps
    float cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f, pax, pay, pbx, pby, fx, fy;
    if (!ic_cam_pt(sl, cx, cy, -t, &pax, &pay) || !ic_cam_pt(sl, cx, cy, 1.f - t, &pbx, &pby)) return false;
    float ex = pbx - pax, ey = pby - pay, dax = pax - cx, day = pay - cy, dbx = pbx - cx, dby = pby - cy;
    bool okA = pax >= -0.5f && pay >= -0.5f && pax <= w - 0.5f && pay <= h - 0.5f, okB = pbx >= -0.5f && pby >= -0.5f && pbx <= w - 0.5f && pby <= h - 0.5f;
    if (okA && Dn && ic_ovl_near(Dn, w, h, pax - 0.5f, pay - 0.5f)) okA = false;
    if (okB && Dn && ic_ovl_near(Dn, w, h, pbx - 0.5f, pby - 0.5f)) okB = false;
    float A4[4] = {0, 0, 0, 0}, B4[4] = {0, 0, 0, 0}, kA = 1.f, kB = 1.f;
    if (okA) ic_bilin4(A, p, w, h, 2.f * qx + dax, 2.f * qy + day, A4);
    if (okB) ic_bilin4(B, p, w, h, 2.f * qx + dbx, 2.f * qy + dby, B4);
    if (okA && okB) {
        float e = 0.f, lo = 255.f, hi = 0.f;
        for (int i = 0; i < 4; i++) { e += ic_absf(A4[i] - B4[i]); lo = A4[i] < lo ? A4[i] : lo; hi = A4[i] > hi ? A4[i] : hi; }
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
                if (stillA || stillB || reciprocal || !IC_X_LOST) return false;
                fa = fb = true;
            }
            okA = fa; okB = fb;
        }
    }
    else if (okA != okB) {                                            // one side only (the other off the picture or by an overlay):
        if (okA) ic_vec(fab, bw, bh, pax, pay, &fx, &fy); else ic_vec(fba, bw, bh, pbx, pby, &fx, &fy);   // not if its spot holds
        float hx = okA ? ex : -ex, hy = okA ? ey : -ey;                // still (the gun, a HUD panel: it covers the background there)
        if (!ic_cam_agree(fx, fy, hx, hy)) {
            if (ic_absf(fx) <= 2.f && ic_absf(fy) <= 2.f) return false;
            // A one-sided edge vector with a real, matching endpoint inside
            // the other image is evidence for a foreground occluder.
            float tx=(okA?pax:pbx)+fx, ty=(okA?pay:pby)+fy;
            if (tx>=1.f && ty>=1.f && tx<w-2 && ty<h-2) {
                float rx,ry;
                ic_vec(okA?fba:fab,bw,bh,tx,ty,&rx,&ry);
                if (ic_cam_agree(rx,ry,-fx,-fy)) return false;
            }
        }
    }
    if (!okA && !okB) return false;
    float wa = okA ? (1.f - t) * kA : 0.f, wb = okB ? t * kB : 0.f, wn = wa + wb; if (wn <= 1e-6f) { wa = okA ? 1.f : 0.f; wb = okB ? 1.f : 0.f; wn = 1.f; }
    wa /= wn; wb /= wn;
    for (int i = 0; i < 4; i++) yv[i] = wa * A4[i] + wb * B4[i];
    if (doC) { int cw2 = w / 2, ch2 = h / 2;
        for (int c = 0; c < 2; c++) cv[c] = (wa > 0.f ? wa * ic_bilinUV(Auv, p, cw2, ch2, (float)qx + dax * 0.5f, (float)qy + day * 0.5f, c) : 0.f)
                                          + (wb > 0.f ? wb * ic_bilinUV(Buv, p, cw2, ch2, (float)qx + dbx * 0.5f, (float)qy + dby * 0.5f, c) : 0.f); }
    return true;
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
    float es = IC_X_KSAREA ? ic_area_err(A, B, Auv, Buv, p, w, h, qx, qy, q->vx, q->vy) : ic_warp_lean_e(A, B, Auv, Buv, p, w, h, qx, qy, 0.5f, q->vx, q->vy, yv, cv, 1.f, 1.f, false);
    float e0 = IC_X_KSAREA ? ic_area_err(A, B, Auv, Buv, p, w, h, qx, qy, 0.f, 0.f) : ic_warp_lean_e(A, B, Auv, Buv, p, w, h, qx, qy, 0.5f, 0.f, 0.f, yv, cv, 1.f, 1.f, false);   // (4 px sums, averaged over 3x3 quads)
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
    if (IC_X_KSSMK && sl->smk > q->ks) q->ks = sl->smk;            // "Never show blocks" smoothing (a fast moment): streak, not the unmoved mix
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
    auto perr = [&](float ux, float uy) { return IC_X_PICKAREA ? ic_area_err(A, B, Auv, Buv, p, w, h, qx, qy, ux, uy) : ic_warp_lean_e(A, B, Auv, Buv, p, w, h, qx, qy, 0.5f, ux, uy, yv, cv, 1.f, 1.f, false); };
    // Soft pick: every candidate (the blend and the 4 block motions) is weighted by how well it explains this spot, falling off
    // smoothly with its extra error. A hard pick flips whole patches between neighbouring blocks' motions wherever their errors are
    // close (look-alike texture, blur, fast swings) - that flipping is what draws squares. With weights, close calls give an
    // in-between motion that changes gradually from pixel to pixel; a clearly better motion still wins outright.
    float ex[5], ey[5], ee[5]; int n = 0; ex[0] = *vx; ey[0] = *vy; ee[0] = perr(*vx, *vy); n = 1; float emin = ee[0];
    for (int k = 0; k < 4; k++) {
        bool dup = false; for (int j = 0; j < k; j++) if (cvx[j] == cvx[k] && cvy[j] == cvy[k]) dup = true; if (dup) continue;
        ex[n] = cvx[k]; ey[n] = cvy[k]; ee[n] = perr(cvx[k], cvy[k]); emin = ee[n] < emin ? ee[n] : emin; n++;
    }
    const float sc = 1.f / (0.12f * emin + 3.f);
    float sw = 0.f, ax = 0.f, ay = 0.f;
    for (int k = 0; k < n; k++) { float d = (ee[k] - emin) * sc; if (d > 6.f) continue; float wk = 1.f / (1.f + d * d * d); sw += wk; ax += wk * ex[k]; ay += wk * ey[k]; }
    *vx = ax / sw; *vy = ay / sw;
}
// ---- debug view: how each pixel was drawn. The quad's colour is replaced (its brightness kept, so the picture stays readable):
// grey = normal motion, green = the camera turn drawn exactly, yellow = low-confidence fallback along the smoothed motion,
// orange = still mix (nothing matched: a sudden change), red = two motions (occlusion edge, motion boundary), blue = dragged
// object locked to the mouse, magenta = HUD/overlay kept from the real frames. ac holds this pass's chroma sum, whose weight is
// the pass's total weight.
IC_HD bool ic_quad_ovl(const ic_u8* M, int w, int h, int qx, int qy) {   // an overlay pixel in the quad itself
    if (!M) return false;
    for (int i = 0; i < 4; i++) { int x = 2 * qx + (i & 1), y = 2 * qy + (i >> 1); if (x < w && y < h && M[y * w + x] >= 128) return true; }
    return false;
}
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
IC_HD bool ic_obj_probe(const short* fab, const short* fba, int bw, int bh, int qx, int qy, float cx, float cy, float v1x, float v1y, float v2x, float v2y) {
    const short* T = ic_tiles_of(fab, bw, bh) + ((qy / (4 * IC_TILE)) * ic_tiles_w(bw) + (qx / (4 * IC_TILE))) * (2 + 2 * IC_TCAND);
    if (T[0] <= 0) return false;
    const float dx0 = (float)T[2], dy0 = (float)T[3];
    if (ic_absf(dx0) > (float)IC_OBJ_LBGMAX || ic_absf(dy0) > (float)IC_OBJ_LBGMAX) return false;   // past even a fast turn's things: the turn's own logic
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
            if (ic_vec_near(fab, bw, bh, cx - t * vx, cy - t * vy, vx, vy) && ic_vec_near(fba, bw, bh, cx + s * vx, cy + s * vy, -vx, -vy)) return true;
        }
    }
    return false;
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
#define IC_OBJ_T 18.f
#ifndef IC_OBJ_MINREL
#define IC_OBJ_MINREL 40.f
#endif
struct ic_objl { const ic_u8* msk; int n; float gx, gy, vx[6], vy[6], m0x[6], m0y[6], m1x[6], m1y[6]; const short* fab; const short* fba; int bw, bh; };
IC_HD void ic_objl_init(ic_objl* o, const short* fab, const short* fba, int bw, int bh, int qx, int qy, bool quiet=false) {
    o->n = -1; o->fab = fab; o->fba = fba; o->bw = bw; o->bh = bh; o->msk = 0;
    const int TQ = 4 * IC_TILE, ntw = ic_tiles_w(bw), nth = (bh + IC_TILE - 1) / IC_TILE, tx = qx / TQ, ty = qy / TQ;
    const short* T = ic_tiles_of(fab, bw, bh) + (ty * ntw + tx) * (2 + 2 * IC_TCAND);
    if (T[0] <= 0) return;
    o->gx = (float)T[2]; o->gy = (float)T[3];
    // (in a fast turn too - a cone the view flies past, a casing during a flick - up to IC_OBJ_LBGMAX; there, though, a thing
    //  standing still on screen is the HUD's job, not a thing of its own, so candidates that hardly move are left out)
    if (ic_absf(o->gx) > (float)IC_OBJ_LBGMAX || ic_absf(o->gy) > (float)IC_OBJ_LBGMAX) return;
    const bool fastT = ic_absf(o->gx) > (float)IC_OBJ_BGMAX || ic_absf(o->gy) > (float)IC_OBJ_BGMAX;
    o->n = 0;
    for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) {   // this tile and the 8 around (a fast thing crosses tiles)
        const int x = tx + i, y = ty + j; if (x < 0 || y < 0 || x >= ntw || y >= nth) continue;
        const short* U = ic_tiles_of(fab, bw, bh) + (y * ntw + x) * (2 + 2 * IC_TCAND);
        for (int k = 0; k < U[0] && k < IC_TCAND && o->n < 6; k++) {
            const float vx = (float)U[2 + 2 * k], vy = (float)U[3 + 2 * k], tl = ic_obj_tol(vx, vy, o->gx, o->gy);
            if (ic_absf(vx - o->gx) <= tl && ic_absf(vy - o->gy) <= tl) continue;
            // only things flying fast past what's behind them (a casing, a marker over a running player): a hand or a weapon swinging
            // moves less against its surroundings and the normal warps draw it well - the layer's block-wise masks drew squares on it
            if (ic_maxf(ic_absf(vx - o->gx), ic_absf(vy - o->gy)) < (quiet && ic_maxf(ic_absf(o->gx),ic_absf(o->gy))<4.f ? 16.f : IC_OBJ_MINREL)) continue;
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
IC_HD void ic_objl_curve(ic_objl* o, const short* fP, const short* fN, int qx, int qy) {
    const float cx = 2.f * qx + 0.5f, cy = 2.f * qy + 0.5f;
    for (int k = 0; k < o->n; k++) {
        const float vx = o->vx[k], vy = o->vy[k]; float px = vx, py = vy, nx = vx, ny = vy, ux, uy;
        if (fP && ic_objl_nb(fP, o->bw, o->bh, cx - 0.5f * vx, cy - 0.5f * vy, -vx, -vy, &ux, &uy)) { px = -ux; py = -uy; }   // (backward: negated)
        if (fN && ic_objl_nb(fN, o->bw, o->bh, cx + 0.5f * vx, cy + 0.5f * vy, vx, vy, &ux, &uy)) { nx = ux; ny = uy; }
        o->m0x[k] = 0.5f * (px + vx); o->m0y[k] = 0.5f * (py + vy); o->m1x[k] = 0.5f * (vx + nx); o->m1y[k] = 0.5f * (vy + ny);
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
    o->n=keep;
}
// how much a pixel of A (sg = 1) / B (sg = -1) is the thing moving by v: the area's motion g doesn't explain it, and the field found v
// round it (the pixels alone can't tell on a flat wall: wall matches wall everywhere)
IC_HD float ic_objl_m(const ic_objl* o, const ic_u8* S, const ic_u8* O, int p, int w, int h, float x, float y, float vx, float vy, int sg) {
    if (x < 0.f || y < 0.f || x > (float)(w - 1) || y > (float)(h - 1)) return 0.f;
    const float ox = x + (float)sg * o->gx, oy = y + (float)sg * o->gy;
    if(ox<0.f || oy<0.f || ox>w-1 || oy>h-1) return 0.f;
    float e = ic_absf(ic_bilin(S, p, w, h, x, y) - ic_bilin(O, p, w, h, ox, oy));
    if (e <= IC_OBJ_T * 2.f) {                                        // colour too: a grey casing on a brown wall of the same brightness
        const int cw = w / 2, ch = h / 2; const ic_u8* Su = S + (long long)p * h; const ic_u8* Ou = O + (long long)p * h;
        for (int c = 0; c < 2; c++) e = ic_maxf(e, 2.5f * ic_absf(ic_bilinUV(Su, p, cw, ch, 0.5f * x, 0.5f * y, c) - ic_bilinUV(Ou, p, cw, ch, 0.5f * ox, 0.5f * oy, c)));
    }
    const float k = ic_clampf((e - IC_OBJ_T) / IC_OBJ_T, 0.f, 1.f);
    if (k <= 0.f) return 0.f;
    float tx=x+sg*vx,ty=y+sg*vy;
    if(tx<0.f || ty<0.f || tx>w-1 || ty>h-1) return 0.f;
    float residual=ic_absf(ic_bilin(S,p,w,h,x,y)-ic_bilin(O,p,w,h,tx,ty));
    float fit=ic_clampf((e-residual-4.f)/14.f,0.f,1.f);
    if(fit<=0.f) return 0.f;
    return fit*k*ic_obj_support(sg>0 ? o->fab : o->fba,o->bw,o->bh,x,y,sg*vx,sg*vy);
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
    for (int i = 0; i < 4; i++) {
        const float x = (float)(2 * qx + (i & 1)), y = (float)(2 * qy + (i >> 1));
        // the HUD and the crosshair are never touched: a pixel the overlay detection marked, or one that stays the same in both
        // frames while the area behind moves (a still thing in front of the turn)
        if (o->msk && ic_mskv(o->msk, w, h, x, y) > 0.f) continue;
        { const long long pi = (long long)(2 * qy + (i >> 1)) * p + 2 * qx + (i & 1); if (gm && ic_absf((float)A[pi] - (float)B[pi]) <= 6.f) continue; }
        // what's behind: the sample of a frame that shows a thing here is left out
        float oa = 0.f, ob = 0.f;
        for (int k = 0; k < o->n; k++) {
            oa = ic_maxf(oa, ic_objl_m(o, A, B, p, w, h, x - t * gx, y - t * gy, o->vx[k], o->vy[k], 1));
            ob = ic_maxf(ob, ic_objl_m(o, B, A, p, w, h, x + s * gx, y + s * gy, o->vx[k], o->vy[k], -1));
        }
        if (oa != ob) {
            const float a0 = ic_bilin(A, p, w, h, x - t * gx, y - t * gy), b0 = ic_bilin(B, p, w, h, x + s * gx, y + s * gy);
            const float k = ic_absf(oa - ob); yv[i] += k * ((oa > ob ? b0 : a0) - yv[i]); sumBg += k; sideBg += oa > ob ? k : -k;
        }
        // the thing, on top
        float cov = 0.f, col = 0.f, wv = 0.f, cvx = 0.f, cvy = 0.f, cdx = 0.f, cdy = 0.f;
        for (int k = 0; k < o->n; k++) {
            const float vx = o->vx[k], vy = o->vy[k]; float dx, dy; ic_objl_d(o, k, t, &dx, &dy);   // along its curve
            const float ax = x - dx, ay = y - dy, bx = x + vx - dx, by = y + vy - dy;
            const float mA = ic_objl_m(o, A, B, p, w, h, ax, ay, vx, vy, 1), mB = ic_objl_m(o, B, A, p, w, h, bx, by, vx, vy, -1);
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
IC_HD void ic_synth_quad(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh,
                         int cut, const ic_sublist* sl, float* accY, float* accUV, int qx, int qy,
                         const ic_curpair* cp, const ic_u8* spA, const ic_u8* spB, const ic_u8* bg) {
    const ic_u8* Auv = A + p * h; const ic_u8* Buv = B + p * h; const ic_u8* BGuv = bg ? bg + p * h : 0;
    float cxp = 2.f * qx + 0.5f, cyp = 2.f * qy + 0.5f;            // quad centre in luma pixels
    float lx = 2.f * qx + 0.5f, ly = 2.f * qy + 0.5f;              // chroma sample position in luma pixels
    float v1x = 0, v1y = 0, v2x = 0, v2y = 0;
    bool camQ = false;                                                // follows the camera turn: drawn from the turn (ic_warp_cam)
    if (!cut) { ic_vec(fab, bw, bh, cxp, cyp, &v1x, &v1y); ic_vec(fba, bw, bh, cxp, cyp, &v2x, &v2y); v2x = -v2x; v2y = -v2y;
                if (sl->hq && IC_PERPX && sl->smk < 1.f) {     // per-pixel motion (auto blur): edge-aware, see ic_vec_jb
                    // per moment: full where the motion is calm enough for edges to matter, fading out as a fast turn takes over
                    // (there the smooth turn matters more than keeping each edge's own motion - kept, it fought the streak)
                    float jx1, jy1, jx2, jy2; const float kj = 1.f - sl->smk;
                    ic_vec_jb(A, p, w, h, fab, bw, bh, cxp, cyp, &jx1, &jy1);
                    ic_vec_jb(B, p, w, h, fba, bw, bh, cxp, cyp, &jx2, &jy2); jx2 = -jx2; jy2 = -jy2;
                    v1x += kj * (jx1 - v1x); v1y += kj * (jy1 - v1y); v2x += kj * (jx2 - v2x); v2y += kj * (jy2 - v2y);
                }
                {   // ("Never show blocks": the per-quad pick fades out with the smoothing - a hard pick per 2x2 quad, jumping between
                    // candidates inside a fast streak, drew dark specks with jagged edges along it)
                    const float p1x = v1x, p1y = v1y, p2x = v2x, p2y = v2y, ks = sl->smk;
                    if (ks < 1.f) { ic_vec_pick(A, B, Auv, Buv, p, w, h, fab, bw, bh, qx, qy, 1.f, &v1x, &v1y); ic_vec_pick(A, B, Auv, Buv, p, w, h, fba, bw, bh, qx, qy, -1.f, &v2x, &v2y); }
                    if (ks > 0.f) { v1x += ks * (p1x - v1x); v1y += ks * (p1y - v1y); v2x += ks * (p2x - v2x); v2y += ks * (p2y - v2y); }
                }
                camQ = ic_cam_quad(sl, A, B, p, w, h, fab, fba, bw, bh, cxp, cyp, &v1x, &v1y, &v2x, &v2y);   // (last: the turn, where it holds, over the picks)
            }
    const bool drg = !cut && ic_in_drag(sl, qx, qy);                  // dragged object in reach: its exact shift (ic_warp_drag)
    const ic_u8* dM = drg ? (const ic_u8*)(unsigned long long)sl->dmask : 0;
    if (sl->smk > 0.f && !cut && !camQ) {                           // "Never show blocks": one motion here, not two to choose between
        const float mx_ = 0.5f * (v1x + v2x), my_ = 0.5f * (v1y + v2y), k_ = sl->smk;
        v1x += k_ * (mx_ - v1x); v1y += k_ * (my_ - v1y); v2x += k_ * (mx_ - v2x); v2y += k_ * (my_ - v2y);
    }
    if (drg) { v1x = v2x = sl->dgx; v1y = v2y = sl->dgy; }
    // (in a fast moment only where the HUD detection marked this 32 px tile: there a still spot is the crosshair or a HUD piece;
    //  elsewhere it was the dark gaps of a changing effect standing still as specks)
    const bool ovlTile = !cut && sl->ovl && ic_ovl_flags(fab, bw, bh, w, h)[ic_clampi((int)cyp >> 5, 0, ic_ovl_th(h) - 1) * ic_ovl_tw(w) + ic_clampi((int)cxp >> 5, 0, ic_ovl_tw(w) - 1)];
    const bool stq = !cut && !drg && !(IC_X_STQSMK && sl->smk >= 0.25f && !ovlTile) && ic_static_quad(A, B, p, w, h, qx, qy, v1x, v1y, v2x, v2y, fab, bw, bh);   // unchanged in both frames: still, taken as it is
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
    const bool objQ = IC_OBJ_PROBE && !cut && sl->hq && sl->smk <= 0.f && !drg && ic_obj_probe(fab, fba, bw, bh, qx, qy, cxp, cyp, v1x, v1y, v2x, v2y);
    const bool obm = !cut && !drg && !stq && !camQ && !objQ && ic_local_kinds(fab, fba, bw, bh, cxp, cyp) >= 3 &&
                     (!sl->confA || !sl->confB || ic_conf_at((const ic_u8*)sl->confA, bw, bh, cxp, cyp) < IC_OBMC_CONF || ic_conf_at((const ic_u8*)sl->confB, bw, bh, cxp, cyp) < IC_OBMC_CONF);
#else
    const bool obm = false;
#endif
    ic_obmc obq; obq.n = 0; if (obm) ic_obmc_init(&obq, sl, A, B, Auv, Buv, p, w, h, fab, fba, bw, bh, qx, qy);
    // high quality: this pixel's two estimates + the distinct motions of its tile neighbourhood (>= 2 px apart)
    float kvx[IC_TCAND + 8], kvy[IC_TCAND + 8]; int nk = 0; float mvMax = 0;
#ifndef IC_X_LOCAL
#define IC_X_LOCAL 1
#endif
    if (!cut && sl->hq && !drg && (!stq || objQ) && (objQ || !(IC_X_LOCAL && ic_local_smooth(fab, fba, bw, bh, cxp, cyp)))) {
        const short* T = ic_tiles_of(fab, bw, bh) + ((qy / (4 * IC_TILE)) * ic_tiles_w(bw) + (qx / (4 * IC_TILE))) * (2 + 2 * IC_TCAND);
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
                const short* U = ic_tiles_of(fab, bw, bh) + (ny * ntw + nx) * (2 + 2 * IC_TCAND);
                for (int k = 0; k < U[0] && k < 2; k++) { all[na++] = (float)U[2 + 2 * k]; all[na++] = (float)U[3 + 2 * k]; }
            }
        }
        for (int a = 0; a < na; a += 2) {
            int d = 0; for (; d < nk; d++) { const float tol = ic_mv_tol(kvx[d], kvy[d], all[a], all[a + 1]); if (ic_absf(kvx[d] - all[a]) <= tol && ic_absf(kvy[d] - all[a + 1]) <= tol) break; }
            if (d == nk) { kvx[nk] = all[a]; kvy[nk] = all[a + 1]; nk++; }
            float m = all[a] * all[a] + all[a + 1] * all[a + 1]; mvMax = m > mvMax ? m : mvMax;
        }
    }
    bool boundary = nk >= 2 && (sl->smk <= IC_BND_SMK || objQ);         // (any smoothing - a fast moment or its ease-out: no per-quad picking, it drew blocks)                      // ("Never show blocks": no per-quad picking between motions)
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
    // static overlay mask: only looked at where some overlay is within reach of this quad's samples (x + u v, |u| <= 1)
    const ic_u8* msk = 0; const ic_u8* ownM = 0;
    if (!cut && sl->ovl && !drg) {
        const ic_u8* M = ic_ovl_mask(fab, bw, bh); const ic_u8* F = ic_ovl_flags(fab, bw, bh, w, h); int tw = ic_ovl_tw(w), th = ic_ovl_th(h);
        float cvs[2 * (IC_TCAND + 4)]; int nv = 0;
        cvs[nv++] = v1x; cvs[nv++] = v1y; cvs[nv++] = v2x; cvs[nv++] = v2y;
        for (int k = 0; k < nk; k++) { cvs[nv++] = kvx[k]; cvs[nv++] = kvy[k]; }
        if (F[ic_clampi((int)cyp >> 5, 0, th - 1) * tw + ic_clampi((int)cxp >> 5, 0, tw - 1)]) { msk = M; ownM = M; }
        for (int k = 0; k < nv && !msk; k += 2) {
            float vx = cvs[k], vy = cvs[k + 1], len = ic_absf(vx) > ic_absf(vy) ? ic_absf(vx) : ic_absf(vy);
            int n = (int)(len * (2.f / 16.f)) + 1;
            for (int i = 0; i <= n && !msk; i++) {
                float u = -1.f + 2.f * (float)i / (float)n;
                int X = (int)(cxp + u * vx) >> 5, Y = (int)(cyp + u * vy) >> 5;
                if (X >= 0 && Y >= 0 && X < tw && Y < th && F[Y * tw + X]) msk = M;
            }
        }
    }
    ic_occ occ; occ.fab = fab; occ.fba = fba; occ.bw = bw; occ.bh = bh; occ.w = w; occ.h = h;
    const ic_u8 *wA = A, *wB = B, *wAuv = Auv, *wBuv = Buv;         // what the warps read: the frames, or their streak copies
    // motion confidence fallback (ic_conf_block): not with the pointer around (the plain mix would show its painted copies), not
    // at occlusion boundaries (two motions, one side legitimately unmatched - handled by the occlusion-aware warps)
    ic_cf cfq; ic_cf_init(&cfq, sl, A, B, Auv, Buv, p, w, h, bw, bh, qx, qy, fab);
    bool cfOn = false;                                              // set below, once the pointer's reach is known
    #define IC_WARP0(tt, yv, cv) do { if (camF && ic_warp_cam(sl, wA, wB, wAuv, wBuv, fab, fba, bw, bh, p, w, h, qx, qy, (tt), camDn, (yv), (cv), true)) {} else if (drg) ic_warp_drag(A, B, Auv, Buv, bg, BGuv, p, w, h, qx, qy, (tt), sl->dgx, sl->dgy, dM, cp, spA, spB, (yv), (cv)); else if (obm && !cpw && !msk && obq.n) { ic_warp_obmc(&obq, wA, wB, wAuv, wBuv, p, w, h, qx, qy, (tt), (yv), (cv), true); if (cfOn) ic_cf_mix(&cfq, (tt), (yv), (cv), true); if (coK > 0.f) ic_cf_mix(&coq, (tt), (yv), (cv), true); } else if (boundary) { ic_warp_sel(wA, wB, wAuv, wBuv, bg, BGuv, p, w, h, qx, qy, (tt), kvx, kvy, nk, fab, fba, bw, bh, cpw, spA, spB, msk, (yv), (cv)); if (coK > 0.f) ic_cf_mix(&coq, (tt), (yv), (cv), true); } \
                                     else { ic_warp_at(wA, wB, wAuv, wBuv, bg, BGuv, p, w, h, qx, qy, (tt), v1x, v1y, v2x, v2y, cpw, spA, spB, msk, (yv), (cv), &occ); IC_CAMDBG_PAINT(yv); if (cfOn) ic_cf_mix(&cfq, (tt), (yv), (cv), true); if (coK > 0.f) ic_cf_mix(&coq, (tt), (yv), (cv), true); } } while (0)
    #define IC_WARP(tt, yv, cv) do { IC_WARP0((tt), (yv), (cv)); if (jrK > 0.f) { float sy_[4], sc_[2]; \
        ic_warp_lean_e(A, B, Auv, Buv, p, w, h, qx, qy, (tt), jvx, jvy, sy_, sc_, 1.f, 1.f, true); \
        for (int i_ = 0; i_ < 4; i_++) (yv)[i_] += jrK * (sy_[i_] - (yv)[i_]); (cv)[0] += jrK * (sc_[0] - (cv)[0]); (cv)[1] += jrK * (sc_[1] - (cv)[1]); } \
        if (objL.n > 0) ic_objl_apply(&objL, A, B, Auv, Buv, p, w, h, qx, qy, (tt), (yv), (cv)); } while (0)
    ic_objl objL; objL.n = 0;
    if (IC_OBJ_LAYER && !cut && !drg && !cpw && sl->smk <= 0.f) {   // (also over the turn and near the HUD: recorded mouse moves turn the
                                                                         //  camera model on almost everywhere; the HUD is put back sharp afterwards)
        // Never reintroduce an unsmoothed field during a camera turn.
        bool quiet=sl->hq && ic_maxf(ic_absf(sl->gvx),ic_absf(sl->gvy))<4.f;
        ic_objl_init(&objL, fab, fba, bw, bh, qx, qy, quiet);
        objL.msk=msk;
        if(objL.n>0) ic_obj_paths(&objL,qx,qy,sl,w,h);
        if (objL.n > 0) ic_objl_curve(&objL, (const short*)sl->fP, (const short*)sl->fN, qx, qy); }
    float ay[4], ac[2];
    for (int i = 0; i < 4; i++) ay[i] = 0; ac[0] = ac[1] = 0;
    const int lin = sl->lin;
    #define IC_L(v) (lin ? ic_lin((v), lin) : (v))
    // which entries' cursor paths come near this quad (checked once, not per sample and value)
    unsigned long long curNear = 0;
    for (int j = 0; j < sl->n; j++) {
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
    const bool camF = camQ && !drg && !curNear && !cpw; const ic_u8* camDn = msk ? msk + (long long)w * h * 5 : 0;   // the turn, exactly (ic_warp_cam)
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
    if (!cut && !drg && !stq && !objQ && !camQ && !curNear && !cpw && !ownM && sl->smA && sl->smB) {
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
            coK = inc * still;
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
    if (!cut && !drg && !camF && !objQ && !msk && !cpw && IC_JUMP_K > 0.f) {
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
            jrK = IC_JUMP_K * ((rk[0] * (1.f - ax) + rk[1] * ax) * (1.f - ay2) + (rk[2] * (1.f - ax) + rk[3] * ax) * ay2);
        }
    }
    // add value set (yv, cv) with weight wt, the cursor composited over it for the part [f0, f1] of entry k
    #define IC_ADD(yv, cv, wt, k, f0, f1) do { \
        if(sl->rgbGamma){ic_gamma_add(accY,accUV,w,h,qx,qy,(yv),(cv),(wt));break;} \
        if (!((curNear >> (k)) & 1ull)) { for (int i_ = 0; i_ < 4; i_++) ay[i_] += (wt) * IC_L((yv)[i_]); ac[0] += (wt) * (cv)[0]; ac[1] += (wt) * (cv)[1]; break; } \
        for (int i_ = 0; i_ < 4; i_++) ay[i_] += (wt) * IC_L(ic_cur_seg((yv)[i_], sl, (k), (f0), (f1), (float)(2 * qx + (i_ & 1)), (float)(2 * qy + (i_ >> 1)), 0)); \
        for (int c_ = 0; c_ < 2; c_++) ac[c_] += (wt) * ic_cur_seg((cv)[c_], sl, (k), (f0), (f1), lx, ly, 1 + c_); } while (0)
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
    float ay0[4], ac0[2];                                          // accumulators before the motion-compensated part
    for (int i = 0; i < 4; i++) ay0[i] = ay[i]; ac0[0] = ac[0]; ac0[1] = ac[1];
    if (nm && objL.n<=0 && !sl->rgbGamma && !boundary && v1x == 0.f && v1y == 0.f && v2x == 0.f && v2y == 0.f && !(cp && (cp->a.vis || cp->b.vis) && curNearAB(cp, cxp, cyp))) {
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
        if (boundary) mv = ic_sqrtf(mvMax);                        // the fastest motion here sets the sample spacing
        for(int k=0;k<objL.n;k++) mv=ic_maxf(mv,ic_sqrtf(objL.vx[k]*objL.vx[k]+objL.vy[k]*objL.vy[k]));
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
            float L = (tmax - tmin) * mv / step; if (L > 24.f && !drg && objL.n<=0) L = 24.f + (L - 24.f) * 0.25f;   // dragged objects: full spacing (sharp, rigid: thin copies would show)
            // The old random offset was constant over a 2x2 quad. Use centred
            // samples with tighter spacing instead of a new block pattern every frame.
            if(sl->hq) L=ic_maxf(L,(tmax-tmin)*mv);
            int N=ic_clampi((int)ic_floorf(L+.999f),1,sl->hq ? 96 : (drg ? 64 : IC_NCAP));
            for (int k = 0; k < sl->n; k++)                        // instants (t0 == t1): each sampled once, at its own time
                if (sl->t1[k] > 0.f && sl->t1[k] == sl->t0[k]) { float iy[4], ic[2]; IC_WARP(sl->t0[k], iy, ic); IC_ADD(iy, ic, sl->w[k], k, 0.f, 1.f); }
            // Streak copies: one motion here (the two estimates within 1 px), no overlay / cursor / boundary in reach, stored-value
            // blending: sample a copy box-filtered b px along the motion's main axis, every b px. b <= a quarter of the travel (at
            // least 4 samples) and small enough that the step across the main axis stays <= 1 px (diagonal motion)
            if (objL.n<=0 && sl->sbOk && sl->smk <= 0.f && !msk && !cpw && !boundary && !lin && !curNear && !drg && step > 0.f) {   // (not while "Never show blocks" smooths: switching between copies and plain samples per quad drew seams)
                float dx = ic_absf(v1x - v2x), dy = ic_absf(v1y - v2y);
                if (dx <= 1.f && dy <= 1.f) {
                    float vx = ic_absf(0.5f * (v1x + v2x)), vy = ic_absf(0.5f * (v1y + v2y));
                    int vert = vy > vx; float maj = vert ? vy : vx, mnr = vert ? vx : vy;
                    float Lm = (tmax - tmin) * maj, r = mnr > 1e-3f ? maj / mnr : 1e9f;
                    int k = 0; for (int kk = 4; kk >= 1; kk--) { float b = (float)(1 << kk); if (b <= 0.25f * Lm && b <= r) { k = kk; break; } }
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
    // static overlay pixels: exactly the real frames' mix at this pixel, as if nothing moved (it didn't)
    if (nm && ownM && !curNear) ic_ovl_own(A, B, Auv, Buv, p, w, h, qx, qy, sl, ownM, ay, ay0, ac, ac0);
    if (sl->pathDbg) ic_path_tint(sl, (IC_PDBG_OBJ == 1 && objQ) || (IC_PDBG_OBJ == 2 && objL.n > 0) ? 5 : (nm && !curNear && ic_quad_ovl(ownM, w, h, qx, qy)) ? 6 : drg ? 5 : camF ? 1 : (cfOn && cfq.c < 0.6f) ? (cfq.ks < 0.5f ? 3 : 2)
                                       : (boundary || ic_two_mv(v1x, v1y, v2x, v2y, ic_absf(v1x - v2x) > ic_absf(v1y - v2y) ? ic_absf(v1x - v2x) : ic_absf(v1y - v2y)) > 0.f) ? 4 : 0, ac);
    #undef IC_ADD
    #undef IC_WARP
    #undef IC_WARP0
    #undef IC_L
    // gamma blending has added everything already, to full-size R, G, B planes: adding the (zero) sums here would write into other
    // quads' green while they add to it - lost additions, speckles
    if (sl->rgbGamma) return;
    for (int i = 0; i < 4; i++) { int x = 2 * qx + (i & 1), y = 2 * qy + (i >> 1); if (x < w && y < h) accY[y * w + x] += ay[i]; }
    accUV[qy * w + 2 * qx] += ac[0]; accUV[qy * w + 2 * qx + 1] += ac[1];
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
    if (cut || sl->rgbGamma || sl->hq || sl->lin || sl->dbg) return 2;
    if (ic_in_drag(sl, qx, qy)) return 4;
    if (IC_OBJ_LAYER && sl->smk <= 0.f) { ic_objl o; ic_objl_init(&o, fab, fba, bw, bh, qx, qy); if (o.n > 0) return 0; }   // a thing moving on its own near: the full path draws it (ic_objl)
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
    // overlays in reach (own tile, or tiles along the paths): the warps check each sample against the near-overlay map and only
    // the samples that touch an overlay take the overlay-aware warp (a rare call); overlay pixels of the quad itself are drawn as
    // overlays at the end. No streak copies then (their box reaches up to 8 px past a sample).
    const ic_u8* msk = 0; const ic_u8* ownM = 0;
    if (sl->ovl) {
        const ic_u8* M = ic_ovl_mask(fab, bw, bh); const ic_u8* F = ic_ovl_flags(fab, bw, bh, w, h); int tw = ic_ovl_tw(w), th = ic_ovl_th(h);
        if (F[ic_clampi((int)cyp >> 5, 0, th - 1) * tw + ic_clampi((int)cxp >> 5, 0, tw - 1)]) { msk = M; ownM = M; }
        for (int k = 0; k < 2 && !msk; k++) {
            float ux = k ? v2x : v1x, uy = k ? v2y : v1y, len = ic_absf(ux) > ic_absf(uy) ? ic_absf(ux) : ic_absf(uy);
            int n = (int)(len * (2.f / 16.f)) + 1;
            for (int i = 0; i <= n && !msk; i++) {
                float u = -1.f + 2.f * (float)i / (float)n;
                int X = (int)(cxp + u * ux) >> 5, Y = (int)(cyp + u * uy) >> 5;
                if (X >= 0 && Y >= 0 && X < tw && Y < th && F[Y * tw + X]) msk = M;
            }
        }
    }
    const ic_u8* Dn = msk ? msk + (long long)w * h * 5 : 0;
    ic_occ occ; occ.fab = fab; occ.fba = fba; occ.bw = bw; occ.bh = bh; occ.w = w; occ.h = h;   // (for the rare overlay-aware call)
    ic_cf cfq; ic_cf_init(&cfq, sl, A, B, Auv, Buv, p, w, h, bw, bh, qx, qy, fab);   // motion confidence (ic_conf_block)
    // one sample: the lean warp, or the overlay-aware one when this sample's footprint touches an overlay
    #define IC_LSAMP(SA, SB, SAuv, SBuv, tt, yv_, cv_) do { float t_ = (tt); \
        if (camQ && ic_warp_cam(sl, (SA), (SB), (SAuv), (SBuv), fab, fba, bw, bh, p, w, h, qx, qy, t_, Dn, (yv_), (cv_), true)) {} \
        else if (Dn && (ic_ovl_near(Dn, w, h, 2.f * qx - t_ * v1x, 2.f * qy - t_ * v1y) || ic_ovl_near(Dn, w, h, 2.f * qx + (1.f - t_) * v1x, 2.f * qy + (1.f - t_) * v1y) || \
                   ic_ovl_near(Dn, w, h, 2.f * qx - t_ * v2x, 2.f * qy - t_ * v2y) || ic_ovl_near(Dn, w, h, 2.f * qx + (1.f - t_) * v2x, 2.f * qy + (1.f - t_) * v2y) || \
                   ic_ovl_near(Dn, w, h, 2.f * qx - t_ * vx, 2.f * qy - t_ * vy) || ic_ovl_near(Dn, w, h, 2.f * qx + (1.f - t_) * vx, 2.f * qy + (1.f - t_) * vy))) \
            ic_warp_at_ovl(A, B, Auv, Buv, p, w, h, qx, qy, t_, v1x, v1y, v2x, v2y, msk, (yv_), (cv_), &occ); \
        else { ic_warp_lean_at((SA), (SB), (SAuv), (SBuv), p, w, h, qx, qy, t_, fw, v1x, v1y, v2x, v2y, (yv_), (cv_)); IC_CAMDBG_PAINT(yv_); \
        ic_cf_mix(&cfq, t_, (yv_), (cv_), true); } } while (0)
    #define IC_LSAMP2(SA, SB, SAuv, SBuv, tt, yv_, cv_, dc_) do { float t_ = (tt); \
        if (camQ && ic_warp_cam(sl, (SA), (SB), (SAuv), (SBuv), fab, fba, bw, bh, p, w, h, qx, qy, t_, Dn, (yv_), (cv_), (dc_))) {} \
        else if (Dn && (ic_ovl_near(Dn, w, h, 2.f * qx - t_ * v1x, 2.f * qy - t_ * v1y) || ic_ovl_near(Dn, w, h, 2.f * qx + (1.f - t_) * v1x, 2.f * qy + (1.f - t_) * v1y) || \
                   ic_ovl_near(Dn, w, h, 2.f * qx - t_ * v2x, 2.f * qy - t_ * v2y) || ic_ovl_near(Dn, w, h, 2.f * qx + (1.f - t_) * v2x, 2.f * qy + (1.f - t_) * v2y) || \
                   ic_ovl_near(Dn, w, h, 2.f * qx - t_ * vx, 2.f * qy - t_ * vy) || ic_ovl_near(Dn, w, h, 2.f * qx + (1.f - t_) * vx, 2.f * qy + (1.f - t_) * vy))) \
            ic_warp_at_ovl(A, B, Auv, Buv, p, w, h, qx, qy, t_, v1x, v1y, v2x, v2y, msk, (yv_), (cv_), &occ); \
        else { ic_warp_lean_at((SA), (SB), (SAuv), (SBuv), p, w, h, qx, qy, t_, fw, v1x, v1y, v2x, v2y, (yv_), (cv_), (dc_)); IC_CAMDBG_PAINT(yv_); \
        ic_cf_mix(&cfq, t_, (yv_), (cv_), (dc_)); } } while (0)
    float ay0[4] = {ay[0], ay[1], ay[2], ay[3]}, ac0[2] = {ac[0], ac[1]};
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
        int farOvl = 1;                                              // no overlay within the streak boxes' reach along both paths
        if (sl->ovl) {
            const ic_u8* BD = ic_ovl_blkD(fab, bw, bh, w, h); int bw4 = ic_ovl_b4w(w), bh4 = ic_ovl_b4h(h);
            float t0 = tmin < 0.f ? 0.f : tmin, t1 = tmax > 1.f ? 1.f : tmax;
            float len = (ic_absf(vx) > ic_absf(vy) ? ic_absf(vx) : ic_absf(vy)) * (t1 - t0); int n = (int)(len * 0.25f) + 1;
            for (int i = 0; i <= n && farOvl; i++) {
                float t = t0 + (t1 - t0) * (float)i / (float)n;
                int X = ic_clampi((int)(2.f * qx - t * vx) >> 2, 0, bw4 - 1), Y = ic_clampi((int)(2.f * qy - t * vy) >> 2, 0, bh4 - 1);
                int X2 = ic_clampi((int)(2.f * qx + (1.f - t) * vx) >> 2, 0, bw4 - 1), Y2 = ic_clampi((int)(2.f * qy + (1.f - t) * vy) >> 2, 0, bh4 - 1);
                if (BD[Y * bw4 + X] || BD[Y2 * bw4 + X2]) farOvl = 0;
            }
        }
        if (sl->sbOk && farOvl) {                                    // streak copies (see ic_synth_quad)
            float ax = ic_absf(vx), az = ic_absf(vy); int vert = az > ax; float maj = vert ? az : ax, mnr = vert ? ax : az;
            float Lm = (tmax - tmin) * maj, r = mnr > 1e-3f ? maj / mnr : 1e9f;
            if (fw > 0.f) for (int k2 = 0; k2 < 2; k2++) {           // two warps: each vector must suit the same box (same main axis, shallow)
                float ux = ic_absf(k2 ? v2x : v1x), uy = ic_absf(k2 ? v2y : v1y), mj = vert ? uy : ux, mn = vert ? ux : uy;
                if (mn > mj) r = 0.f; else if (mn > 1e-3f && mj / mn < r) r = mj / mn;
            }
            int k = 0; for (int kk = 5; kk >= 1; kk--) { float bb = (float)(1 << kk); if ((bb <= 0.25f * Lm || (kk == 1 && Lm >= IC_SB2_MIN)) && bb <= r) { k = kk; break; } }   // the 2 px copy from 4 px of travel (few samples, small box)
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
    if (nm && ownM) ic_ovl_own(A, B, Auv, Buv, p, w, h, qx, qy, sl, ownM, ay, ay0, ac, ac0);
    if (sl->pathDbg) ic_path_tint(sl, (nm && ic_quad_ovl(ownM, w, h, qx, qy)) ? 6 : camQ ? 1 : (cfq.c < 0.6f ? (cfq.ks < 0.5f ? 3 : 2) : (fw > 0.f ? 4 : 0)), ac);
    for (int i = 0; i < 4; i++) { int x = 2 * qx + (i & 1), y = 2 * qy + (i >> 1); if (x < w && y < h) accY[y * w + x] += ay[i]; }
    accUV[qy * w + 2 * qx] += ac[0]; accUV[qy * w + 2 * qx + 1] += ac[1];
    return 1;
}

// Sharp HUD: solid overlay pixels of the output take the real frame nearest the output's centre instead of a mix of every frame
// in the window: a ticking number shows one number, a fading marker its real fade, exactly like the recording. Background-
// following overlays (alpha != 0, e.g. an inverted crosshair) keep their blend (they depend on the blurred background).
IC_HD void ic_ovl_sharp_quad(float* accY, float* accUV, const ic_u8* F, const ic_u8* M, int p, int w, int h, int lin, int qx, int qy) {
    long long N = (long long)w * h; float mq = 0.f; const ic_u8* Fuv = F + p * h;
    auto solid = [&](int x, int y) { return x >= 0 && y >= 0 && x < w && y < h && M[y * w + x] >= 254 && ((const signed char*)M)[N + y * w + x] == 0; };
    for(int i=0;i<4;i++){
        int x=2*qx+(i&1), y=2*qy+i/2, at=y*w+x;
        if(!solid(x,y)) continue;
        float v=F[y*p+x];
        if(lin) v=ic_lin(v,lin);
        float m=1.f;
        bool centre=ic_ovl_xhair(w,h,x,y);
        // Require this pair's own evidence outside the centre. Borrowed
        // masks can overlap scenery just revealed at the edge of a pan.
        if(!centre && M[4*N+at]<254) {
            float a=lin?ic_unlin(v,lin):v;
            float b=lin?ic_unlin(accY[at],lin):accY[at];
            m=ic_clampf((40.f-ic_absf(a-b))*.05f,0.f,1.f);
        }
        accY[at]+=m*(v-accY[at]);
        mq+=centre ? 1.f : .25f*m;
    }
    mq=ic_minf(mq,1.f);
    if (mq > 0.f) for (int c = 0; c < 2; c++) accUV[qy * w + 2 * qx + c] += mq * ((float)Fuv[qy * p + 2 * qx + c] - accUV[qy * w + 2 * qx + c]);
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
        out[y * p + x] = ic_rnd8(v);
    }
    for (int c = 0; c < 2; c++) {
        float v = accUV[qy * w + 2 * qx + c];
        if (filt & 1) v = (v - 128.f) * sat + 128.f;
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
