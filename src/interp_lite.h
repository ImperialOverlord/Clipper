// interp_lite.h - Smart Blur's Fast stop: a way of drawing of its own, made for speed. Perfect asks every pixel which of a dozen motions explains it
// best, at several moments; here the picture is two layers at most. The one behind goes with the view (the camera's turn, or what most of the picture
// does), the one in front is whatever goes otherwise near by - the weapon, somebody running, a bullet. Worked out once per 8x8 block and pair (ic_lite_*:
// a block's own motion, and the one that passes over it), then each pixel is the straight sum along those two ways, taken from the recorded frame
// nearer in time: never two frames laid over each other, never a warp to tear. What it can't tell it blurs a little too much.
#pragma once
// per block, 8 shorts: {v on A's grid, v on B's (both A -> B), the other layer's v, cover, flags} - motions in eighths of a pixel
#define IC_LT 16                                           // (12, 13: whose the block is by either look, see below; 14: settled; 15: goes with the view, by either look: bits 0-1 as found, 2-3 in the end)
#define IC_LT_S 8.f
#ifndef IC_LT_PASS
#define IC_LT_PASS 2                                       // looks at each block's motion (ic_lite_own)
#endif
#define IC_LT_F (IC_LT_PASS & 1 ? 4 : 0)                   // (where it stands in the end)
#ifndef IC_LT_STRIPPED
#define IC_LT_STRIPPED 4                                    // strips are made where at least one in so many blocks has a use for them
#endif
#ifndef IC_LT_PART
#define IC_LT_PART .30f                                    // a sample may stand for this much of a smear
#endif
#ifndef IC_LT_PLF
#define IC_LT_PLF 1
#endif
#ifndef IC_LT_EV0
#define IC_LT_EV0 10.f                                      // a block this different where it comes out (levels) isn't to be trusted, and
#define IC_LT_EV1 12.f                                      // this much more: not at all
#endif
#ifndef IC_LT_WHICH
#define IC_LT_WHICH(a, b) (.5f * ((a) + (b)))
#endif
#ifndef IC_LT_NEARBY
#define IC_LT_NEARBY 1.f                                   // blocks: a motion taken from about this far off (and more on a bigger picture) still holds
#endif
#ifndef IC_LT_JIT
#define IC_LT_JIT 0
#endif
#ifndef IC_LT_DOUBT
#define IC_LT_DOUBT 12.f
#endif
#define IC_LT_TOL .07f                                     // motions this much of their length apart are the same one
#ifndef IC_LT_AGREE
#define IC_LT_AGREE 8.f                                    // a block's motion nobody round it shares costs as much as this much more difference between the frames
#endif
#ifndef IC_LT_SURE
#define IC_LT_SURE 24.f                                    // up to this difference, and with
#endif
#ifndef IC_LT_SUREN
#define IC_LT_SUREN 3                                      // two blocks round it saying the same, it's taken as known
#endif
#define IC_LT_LOOK 24                                      // how far off the known ones are looked for (blocks)
#define IC_LT_CALM 3                                       // ... and this far round it is asked for the motion things go by on the whole
#ifndef IC_LT_ALONE
#define IC_LT_ALONE 8                                      // fewer than this many of the 25 blocks round it (itself one) going its way, and Fast doubts it
#endif
#define IC_LT_APART 1.5f
#ifndef IC_LT_MP
#define IC_LT_MP 1.f
#endif
#ifndef IC_LT_ME
#define IC_LT_ME 12.f
#endif
#ifndef IC_LT_MC
#define IC_LT_MC .9f
#endif
#ifndef IC_MID_STRIP
#define IC_MID_STRIP 12.f                                  // (with recorded frames between: along the view's way, long enough ones)
#endif
#ifndef IC_LT_EASY
#define IC_LT_EASY 8
#endif
#ifndef IC_TH_OWN
#define IC_TH_OWN .8f
#endif
#ifndef IC_TH_EV
#define IC_TH_EV 1.6f
#endif
#ifndef IC_TH_EF
#define IC_TH_EF 24.f
#endif
#ifndef IC_TH_NB
#define IC_TH_NB .5f
#endif
#ifndef IC_LT_NB
#define IC_LT_NB .5f
#endif
#ifndef IC_TH_SH
#define IC_TH_SH 6.f
#endif
#ifndef IC_TH_LEAD
#define IC_TH_LEAD 1.5f
#endif
#define IC_LT_BACK 1                                       // goes with the view
#define IC_LT_NEAR 2                                       // something that goes otherwise passes near
#define IC_LT_HIDES .99f                                    // in front so much: what's behind doesn't show
#ifndef IC_LT_RAGGED
#define IC_LT_RAGGED 3.f
#endif
#ifndef IC_LT_BEYOND
#define IC_LT_BEYOND 2.f
#endif
#ifndef IC_LT_N0
#define IC_LT_N0 .3f                                        // samples along a way where two layers meet: this many a pixel, for a long one fewer (N1 + N2 a pixel, at most N3)
#define IC_LT_N1 5.f
#define IC_LT_N2 .08f
#define IC_LT_N3 32
#endif
#ifndef IC_LT_SHORT
#define IC_LT_SHORT 6.f                                    // a way this short is straight
#endif
#ifndef IC_LT_N4
#define IC_LT_N4 6.f                                        // ... and where there's one
#define IC_LT_N5 .1f
#define IC_LT_N6 32
#endif
#ifndef IC_LT_MOST
#define IC_LT_MOST 6.f                                      // two motions less than this apart (pixels a pair, at 640 across) are drawn as one
#endif
IC_HD ic_sz ic_lite_bytes(int bw, int bh) { return (ic_sz)bw * bh * (IC_LT * 2 + 4 + 32 + 4 + 32 + 64); }                            // the blocks, a key each while they're spread, then the two frames' quads (16 a block): how much of each is in front; and those again, while they're cleaned
IC_HD ic_u8* ic_lite_mask(short* L, int bw, int bh, int s) { return (ic_u8*)(L + (ic_sz)bw * bh * (IC_LT + 2)) + (s ? (ic_sz)bw * bh * 16 : 0); }
// ---- the things in front that go as one stiff piece (sl->th): a third layer, over the other two. A block of A or of B that such a thing's way explains better than any motion
// of its own is the thing's (labels: 1, 2; A's in bits 0-1, B's in 2-3); the blocks it passes on its way know that too (4-5), and per quad there's how much of it is the thing
IC_HD ic_u8* ic_lite_tmask(short* L, int bw, int bh, int s) { return (ic_u8*)(L + (ic_sz)bw * bh * (IC_LT + 2)) + (ic_sz)bw * bh * (s ? 48 : 32); }
IC_HD unsigned* ic_lite_tkeys(short* L, int bw, int bh) { return (unsigned*)((ic_u8*)(L + (ic_sz)bw * bh * (IC_LT + 2)) + (ic_sz)bw * bh * 64); }
IC_HD ic_u8* ic_lite_raw(short* L, int bw, int bh, int k) { return (ic_u8*)(L + (ic_sz)bw * bh * (IC_LT + 2)) + (ic_sz)bw * bh * (68 + 16 * k); }   // (0, 1: ic_lite_mask's, 2, 3: ic_lite_tmask's)
IC_HD void ic_way_go(const float* t, float x, float y, float a, float* ox, float* oy) {
    if (t[2] == 0.f) { *ox = x + a * t[3]; *oy = y + a * t[4]; return; } float s, c; ic_sincos_small(t[2] * a, &s, &c); const float dx = x - t[0], dy = y - t[1]; *ox = t[0] + c * dx - s * dy; *oy = t[1] + s * dx + c * dy; }
IC_HD bool ic_way_near(const float* t, int s, float x, float y, float r) { const float* b = t + (s ? 9 : 5); return x > b[0] - r && y > b[1] - r && x < b[2] + r && y < b[3] + r; }
// how much of what's at (x, y) of frame s is thing id
IC_HD float ic_lite_is(const short* L, int bw, int bh, int s, int id, float x, float y) {
    const int X = ic_clampi((int)ic_floorf(x + 1.f) >> 1, 0, 4 * bw - 1), Y = ic_clampi((int)ic_floorf(y + 1.f) >> 1, 0, 4 * bh - 1); if ((L[((ic_sz)(Y >> 2) * bw + (X >> 2)) * IC_LT + 14] >> (2 * s) & 3) != id) return 0.f;
    return (float)ic_lite_tmask((short*)L, bw, bh, s)[(ic_sz)Y * (4 * bw) + X] * (1.f / 255.f); }
IC_HD float ic_lite_any(const short* L, int bw, int bh, int s, float x, float y) {   // (any of them)
    const int X = ic_clampi((int)ic_floorf(x + 1.f) >> 1, 0, 4 * bw - 1), Y = ic_clampi((int)ic_floorf(y + 1.f) >> 1, 0, 4 * bh - 1); if (!(L[((ic_sz)(Y >> 2) * bw + (X >> 2)) * IC_LT + 14] >> (2 * s) & 3)) return 0.f;
    return (float)ic_lite_tmask((short*)L, bw, bh, s)[(ic_sz)Y * (4 * bw) + X] * (1.f / 255.f); }
IC_HD unsigned* ic_lite_keys(short* L, int bw, int bh) { return (unsigned*)(L + (ic_sz)bw * bh * IC_LT); }
// a motion and how far off the view it is, in one number (more off wins)
IC_HD unsigned ic_lite_key(float vx, float vy, float dev) { const int d = ic_clampi((int)(dev * 0.25f), 1, 255), a = ic_clampi((int)ic_floorf(vx + .5f), -2047, 2047) + 2048, b = ic_clampi((int)ic_floorf(vy + .5f), -2047, 2047) + 2048; return (unsigned)d << 24 | (unsigned)a << 12 | (unsigned)b; }
IC_HD void ic_lite_unkey(unsigned k, float* vx, float* vy) { *vx = (float)((int)(k >> 12 & 4095u) - 2048); *vy = (float)((int)(k & 4095u) - 2048); }
// Strips of a frame, for long smears: level k has one pixel for every 2^k along x (or along y), each the mean of those. All of a frame's levels lie
// beside each other (under each other, along y) in one buffer the size of the frame, colour under its brightness as there.
#define IC_STRIPS 4
IC_HD int ic_strip_off(int n, int k) { int o = 0; for (int j = 1; j < k; j++) o += ((n >> j) + 3) & ~3; return o; }
IC_HD bool ic_strip_ok(int w, int h, int k) { return ic_strip_off(h, k) + (h >> k) <= h && ic_strip_off(w / 2, k) + (w / 2 >> k) + 4 <= w / 2 && ic_strip_off(h / 2, k) + (h / 2 >> k) <= h / 2; }
IC_HD unsigned ic_mean4b(unsigned r, unsigned a, unsigned b) { const unsigned M = 0x00ff00ffu; return ((((a & M) + (b & M) + r) >> 1) & M) | ((((a >> 8 & M) + (b >> 8 & M) + r) >> 1) & M) << 8; }
// four bytes of level k (from level k - 1 in D, or the frame itself S)
IC_HD void ic_strip_word(const ic_u8* S, ic_u8* D, int p, int w, int h, int vert, int k, int x4, int y) {
    const unsigned M = 0x00ff00ffu, r = k & 1 ? 0x00010001u : 0u; const ic_u8* I = k == 1 ? S : D;
    if (vert) { const int c = y >= (h >> k), ry = c ? y - (h >> k) : y, n = c ? h / 2 : h, x = 4 * x4; if (x >= w || ry >= (n >> k)) return; const int from = (c ? h : 0) + (k == 1 ? 0 : ic_strip_off(n, k - 1)) + 2 * ry, to = (c ? h : 0) + ic_strip_off(n, k) + ry;
        *(unsigned*)(D + (ic_sz)to * p + x) = ic_mean4b(r, ic_word(I + (ic_sz)from * p + x), ic_word(I + (ic_sz)(from + 1) * p + x)); return; }
    const int c = y >= h, x = 4 * x4, n = c ? w / 2 : w, s = c ? 2 : 1; if (x >= s * (n >> k) || y >= h + h / 2) return; const ic_u8* q = I + (ic_sz)y * p + s * (k == 1 ? 0 : ic_strip_off(n, k - 1)) + 2 * x; const unsigned a = ic_word(q), b = ic_word(q + 4);
    const unsigned e = c ? (a & 0xffffu) | b << 16 : (a & M) | 0u, f = c ? a >> 16 | (b & 0xffff0000u) : a >> 8 & M; unsigned v;
    if (c) v = ic_mean4b(r, e, f); else { const unsigned g = ((e + f + r) >> 1) & M, i = (((b & M) + (b >> 8 & M) + r) >> 1) & M; v = (g & 255u) | (g >> 8 & 0xff00u) | (i & 255u) << 16 | (i >> 16 & 255u) << 24; }
    *(unsigned*)(D + (ic_sz)y * p + s * ic_strip_off(n, k) + x) = v;
}
IC_HD float ic_strip_px(const ic_u8* q, ic_sz step, float u, int n) { u = ic_clampf(u, 0.f, (float)(n - 1)); const int i = (int)u, j = i + 1 < n ? i + 1 : i; const float a = (float)q[i * step], b = (float)q[j * step]; return a + (b - a) * (u - (float)i); }
// a 2x2 of level k at (X, Y) (brightness), and one of its two colours (X, Y in colour pixels)
IC_HD void ic_strip4(const ic_u8* D, int p, int w, int h, int vert, int k, float X, float Y, float* o) {
    const float in = 1.f / (float)(1 << k); X = ic_clampf(X, 0.f, (float)(w - 1)); Y = ic_clampf(Y, 0.f, (float)(h - 1));
    const float A = vert ? X : Y; const int a0 = (int)A, m = (vert ? w : h) - 1; const float fa = A - (float)a0; float r[3][2]; const int n = (vert ? h : w) >> k; const ic_sz st = vert ? p : 1, ac = vert ? 1 : p; const ic_u8* q = D + (ic_sz)ic_strip_off(vert ? h : w, k) * st;
    const float u0 = ((vert ? Y : X) + .5f) * in - .5f, u1 = u0 + in;
    for (int j = 0; j < 3; j++) { const ic_u8* z = q + (ic_sz)ic_min2(a0 + j, m) * ac; r[j][0] = ic_strip_px(z, st, u0, n); r[j][1] = ic_strip_px(z, st, u1, n); }
    for (int i = 0; i < 4; i++) { const int al = vert ? i >> 1 : i & 1, x = vert ? i & 1 : i >> 1; o[i] = r[x][al] + (r[x + 1][al] - r[x][al]) * fa; }
}
IC_HD float ic_stripUV(const ic_u8* D, int p, int w, int h, int vert, int k, float X, float Y, int c) {
    const int W = w / 2, H = h / 2; X = ic_clampf(X, 0.f, (float)(W - 1)); Y = ic_clampf(Y, 0.f, (float)(H - 1)); const ic_u8* base = D + (ic_sz)p * h + c; const float A = vert ? X : Y; const int a0 = (int)A, a1 = ic_min2(a0 + 1, (vert ? W : H) - 1), n = (vert ? H : W) >> k;
    const ic_sz st = vert ? p : 2, ac = vert ? 2 : p; const ic_u8* q = base + (ic_sz)ic_strip_off(vert ? H : W, k) * st; const float u = ((vert ? Y : X) + .5f) / (float)(1 << k) - .5f, a = ic_strip_px(q + (ic_sz)a0 * ac, st, u, n), b = ic_strip_px(q + (ic_sz)a1 * ac, st, u, n);
    return a + (b - a) * (A - (float)a0);
}
// both colours at once: a pair is one 16-bit read
IC_HD void ic_stripUV2(const ic_u8* D, int p, int w, int h, int vert, int k, float X, float Y, float* o) {
    const int W = w / 2, H = h / 2; X = ic_clampf(X, 0.f, (float)(W - 1)); Y = ic_clampf(Y, 0.f, (float)(H - 1)); const float A = vert ? X : Y; const int a0 = (int)A, a1 = ic_min2(a0 + 1, (vert ? W : H) - 1), n = (vert ? H : W) >> k;
    const ic_sz st = vert ? p : 2, ac = vert ? 2 : p; const ic_u8* q = D + (ic_sz)p * h + (ic_sz)ic_strip_off(vert ? H : W, k) * st; const float u = ic_clampf(((vert ? Y : X) + .5f) / (float)(1 << k) - .5f, 0.f, (float)(n - 1)); const int i = (int)u, j = i + 1 < n ? i + 1 : i; const float f = u - (float)i, g = A - (float)a0;
    const ic_u8 *l = q + (ic_sz)a0 * ac, *m = q + (ic_sz)a1 * ac; const unsigned a = *(const unsigned short*)(l + i * st), b = *(const unsigned short*)(l + j * st), c = *(const unsigned short*)(m + i * st), d = *(const unsigned short*)(m + j * st);
    for (int z = 0; z < 2; z++) { const float a1f = (float)(a >> (8 * z) & 255u), b1f = (float)(b >> (8 * z) & 255u), c1f = (float)(c >> (8 * z) & 255u), d1f = (float)(d >> (8 * z) & 255u), x = a1f + (b1f - a1f) * f, y = c1f + (d1f - c1f) * f; o[z] = x + (y - x) * g; }
}
// how the view moves the spot (x, y), A -> B, as seen on A's grid (back 0) or on B's (1)
IC_HD void ic_lite_view(const ic_sublist* sl, float x, float y, int back, float* vx, float* vy) {
    *vx = sl->gvx; *vy = sl->gvy; float ox, oy; if (sl->cam && ic_cam_at(sl, back ? 5 : 2, x, y, &ox, &oy)) { *vx = back ? x - ox : ox - x; *vy = back ? y - oy : oy - y; }
    else if (!sl->cam && sl->vk) { const float* m = sl->vh[back]; const float z = m[6] * x + m[7] * y + m[8]; if (z > .2f) { const float X = (m[0] * x + m[1] * y + m[2]) / z, Y = (m[3] * x + m[4] * y + m[5]) / z; *vx = back ? x - X : X - x; *vy = back ? y - Y : Y - y; } }
}
// how much of what's at (x, y) of a frame the HUD hides (what stands there in its copy is made up: ic_hud_plate_quad), 0..64
IC_HD int ic_lite_hid(unsigned long long hid, int bw, int bh, float x, float y) { if (!hid) return 0; return ((const ic_u8*)hid)[4 * ((ic_sz)ic_clampi((int)y >> 3, 0, bh - 1) * bw + ic_clampi((int)x >> 3, 0, bw - 1))] & 127; }
// mean difference of a block (every 2nd pixel) between two frames, moved by (vx, vy)
IC_HD float ic_lite_sad(const ic_u8* A, const ic_u8* B, int p, int w, int h, int bx, int by, float vx, float vy) {
    int e = 0, n = 0; const int ux = (int)ic_floorf(vx + .5f), uy = (int)ic_floorf(vy + .5f);
    for (int k = 0; k < 16; k++) { const int x = 8 * bx + 2 * (k & 3) + (k >> 2 & 1), y = 8 * by + 2 * (k >> 2), X = x + ux, Y = y + uy; if (x >= w || y >= h || X < 0 || Y < 0 || X >= w || Y >= h) continue; e += ic_absi((int)A[y * p + x] - (int)B[Y * p + X]); n++; }
    return n >= 6 ? (float)e / (float)n : -1.f;
}
// where the view had (x, y) of A in the frame before it, or takes that of B in the one after. false: there's none
IC_HD bool ic_lite_past(const ic_sublist* sl, int s, float x, float y, float* vx, float* vy) {
    if (!sl->nb[s]) return false; const float* m = sl->nbm[s]; const float z = m[6] * x + m[7] * y + m[8]; if (z < .2f) return false; *vx = ((m[0] * x + m[1] * y + m[2]) / z - x) * sl->nz[s]; *vy = ((m[3] * x + m[4] * y + m[5]) / z - y) * sl->nz[s]; return true; }
// 1. each block's own motion on both grids: what the search found there, what it found on the four sides or on the other grid, or the view's - whichever the
//    two frames bear out best, and the more blocks round it say the same the better (flat blocks go with those round them, a single odd one is a mistake)
IC_HD bool ic_lite_like(float ax, float ay, float bx, float by) { return ic_absf(ax - bx) + ic_absf(ay - by) <= 1.5f + IC_LT_TOL * (ic_absf(ax) + ic_absf(ay) + ic_absf(bx) + ic_absf(by)); }
IC_HD void ic_lite_was(int pass, const short* L, int bw, int from, const short* fab, const short* fba, int t, int X, int Y, float* ux, float* uy) {
    const ic_sz i = (ic_sz)Y * bw + X; if (pass) { const short* q = L + i * IC_LT + from + 2 * t; *ux = q[0] * (1.f / IC_LT_S); *uy = q[1] * (1.f / IC_LT_S); }
    else { const short* q = (t ? fba : fab) + 2 * i; *ux = t ? -(float)q[0] : (float)q[0]; *uy = t ? -(float)q[1] : (float)q[1]; } }
IC_HD bool ic_lite_own_easy(int bw, int bh, short* L, int pass, int bx, int by) {
    short* o = L + ((ic_sz)by * bw + bx) * IC_LT; const int from = pass & 1 ? 0 : 4, to = 4 - from; if (!pass || o[12] || (o[11] & 3) != 3) return false;
    for (int k = 0; k < 9; k++) { const int X = bx + k % 3 - 1, Y = by + k / 3 - 1; if (k == 4 || X < 0 || Y < 0 || X >= bw || Y >= bh) continue; const short* q = L + ((ic_sz)Y * bw + X) * IC_LT; for (int j = 0; j < 4; j++) if (ic_absi(q[from + j] - o[from + j]) > IC_LT_EASY) return false; }
    for (int j = 0; j < 4; j++) o[to + j] = o[from + j]; o[13] = 0; return true;
}
IC_HD void ic_lite_own(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, const ic_sublist* sl, short* L, int pass, int bx, int by) {
    short* o = L + ((ic_sz)by * bw + bx) * IC_LT; const int from = pass & 1 ? 0 : 4, to = 4 - from, wide = pass + 1; int sure = 0, who = 0;
    // (all round it going its way, and it matches: there's nothing to look for a second time - which is nearly all of a picture)
    if (ic_lite_own_easy(bw, bh, L, pass, bx, by)) return; const float cx = 8.f * bx + 3.5f, cy = 8.f * by + 3.5f; int back = 3;
    for (int s = 0; s < 2; s++) {
        const float sg = s ? -1.f : 1.f; const ic_u8 *P = s ? B : A, *Q = s ? A : B; float gx, gy; ic_lite_view(sl, cx, cy, s, &gx, &gy);
        float nx[9], ny[9]; int ok[9]; for (int k = 0; k < 9; k++) { const int X = bx + k % 3 - 1, Y = by + k / 3 - 1; ok[k] = X >= 0 && Y >= 0 && X < bw && Y < bh; if (ok[k]) ic_lite_was(pass, L, bw, from, fab, fba, s, X, Y, nx + k, ny + k); }
        const unsigned long long hP = s ? sl->hidB : sl->hidA, hQ = s ? sl->hidA : sl->hidB; const bool dark = ic_lite_hid(hP, bw, bh, cx, cy) > 24;   // (nothing of its own to go by)
        float ox, oy; ic_lite_was(pass, L, bw, from, fab, fba, !s, bx, by, &ox, &oy); float best = 1e9f, vx = gx, vy = gy, ev = 99.f, least = 99.f, hx[7], hy[7], he[7]; int in = 0, nh = 0; bool past = false;
        for (int c = 0; c < 7; c++) { float ux, uy; if (c < 5) { const int X = bx + wide * ((c == 1) - (c == 2)), Y = by + wide * ((c == 3) - (c == 4)); if (X < 0 || Y < 0 || X >= bw || Y >= bh) continue; ic_lite_was(pass, L, bw, from, fab, fba, s, X, Y, &ux, &uy); } else if (c == 5) { ux = ox; uy = oy; } else { ux = gx; uy = gy; }
            int was = -1; for (int j = 0; j < nh && was < 0; j++) if (hx[j] == ux && hy[j] == uy) was = j; if (was >= 0 && c < 6 && (c < 5 || he[was] >= 0.f)) continue;   // (looked at already: nearly everywhere the blocks round it go one way)
            float e = was >= 0 ? he[was] : dark || ic_lite_hid(hQ, bw, bh, ic_maxf(cx + sg * ux, 0.f), ic_maxf(cy + sg * uy, 0.f)) > 24 ? -1.f : ic_lite_sad(P, Q, p, w, h, bx, by, sg * ux, sg * uy);
            if (was < 0 && sl->nm && !dark) { const int m = s ? sl->nm - 1 : 0; const float z = s ? 1.f - sl->mt[m] : sl->mt[m], f = ic_lite_sad(P, (const ic_u8*)sl->mid[m], p, w, h, bx, by, sg * z * ux, sg * z * uy); if (f >= 0.f) e = f; } if (was < 0) { hx[nh] = ux; hy[nh] = uy; he[nh++] = e; }
            int same = c == 6 ? 1 : 0, all = 1; for (int k = 0; k < 9; k++) if (ok[k] && k != 4) { all++; same += ic_lite_like(nx[k], ny[k], ux, uy); }
            bool there = false; if (c == 6 && !dark) { float px, py; if (ic_lite_past(sl, s, cx, cy, &px, &py)) { const float f = ic_lite_sad(P, (const ic_u8*)sl->nb[s], p, w, h, bx, by, px, py); if (f >= 0.f && (e < 0.f || f + 2.f < e)) { e = f; there = true; } } }   // (covered up over there: it went with the view before)
            float q = IC_LT_AGREE * (1.f - (float)same / (float)all); if (e >= 0.f) q += e; else q += c == 6 ? 2.f : c == 5 ? 3.f : 5.f;      // (leads out of the picture, or behind the HUD: can't be said)
            if (q < best) { best = q; vx = ux; vy = uy; in = same; past = there; ev = e < 0.f ? 99.f : e; } if (e >= 0.f && e < least) least = e; }
        int mine = 0; for (int k = 0; k < sl->nth; k++) if (ic_way_near(sl->th[k], s, cx, cy, 12.f)) {
            int e = 0, n = 0; for (int j = 0; j < 16; j++) { const int x = 8 * bx + 2 * (j & 3) + (j >> 2 & 1), y = 8 * by + 2 * (j >> 2); float X, Y; ic_way_go(sl->th[k], (float)x, (float)y, sg, &X, &Y); if (x >= w || y >= h || X < 0.f || Y < 0.f || X > (float)(w - 1) || Y > (float)(h - 1)) continue; e += (int)(ic_absf((float)P[(ic_sz)y * p + x] - ic_bilin(Q, p, w, h, X, Y)) + .5f); n++; }
            int with = 0, all = 0; if (pass) for (int j = 0; j < 9; j++) if (ok[j] && j != 4) { all++; with += (L[((ic_sz)(by + j / 3 - 1) * bw + bx + j % 3 - 1) * IC_LT + 12] >> (2 * s) & 3) == k + 1; }
            // (the thing's if that explains it better than every motion of its own does, or as well and the same way; the blocks round it count, the second time)
            const float et = n >= 6 ? (float)e / (float)n : 9.f, sh = pass ? (float)with / (float)ic_max2(all, 1) : .5f; float X, Y; ic_way_go(sl->th[k], cx, cy, sg, &X, &Y); const bool same = ic_lite_like(sg * (X - cx), sg * (Y - cy), vx, vy);
            const float lead = least - et + IC_TH_SH * (sh - .5f) - (same ? -1.f : IC_TH_LEAD); if (et <= 14.f && lead > 0.f && (!mine || et < ev)) { mine = k + 1; ev = et; } }
        if (mine) { who |= mine << (2 * s); past = false; vx = gx; vy = gy; ev = 0.f; in = 9; }   // (what's behind it goes with the view)
        if (ic_lite_like(vx, vy, gx, gy)) { if (sl->cam) { vx = gx; vy = gy; } } else back &= ~(1 << s); if (ev <= IC_LT_SURE && in >= IC_LT_SUREN && !(past && !sl->cam)) sure |= 1 << s; sure |= (int)(63.f * ic_clampf(((ev > 98.f ? IC_LT_EV0 + .5f * IC_LT_EV1 : ev) - IC_LT_EV0) * (1.f / IC_LT_EV1), 0.f, 1.f) + .5f) << (2 + 6 * s);   // (and how badly the frames bear it out)
        o[to + 2 * s] = (short)(vx * IC_LT_S + (vx < 0.f ? -.5f : .5f)); o[to + 2 * s + 1] = (short)(vy * IC_LT_S + (vy < 0.f ? -.5f : .5f));
    }
    o[8] = o[9] = 0; o[11] = (short)(sure | (back == 3) << 14); o[10] = (short)(back == 3); o[15] = (short)(back | back << 2); o[12 + (pass & 1)] = (short)who; ic_lite_keys(L, bw, bh)[by * bw + bx] = 0; if (sl->nth) ic_lite_tkeys(L, bw, bh)[by * bw + bx] = 0;
}
// ... and where that says nothing sure (covered, uncovered, out of the picture, hidden by the HUD): what's behind there, so the motion of the nearest sure blocks each
// way, that which goes with the view the most
IC_HD void ic_lite_vote(int bw, int bh, const ic_sublist* sl, short* L, int bx, int by) {
    short* o = L + ((ic_sz)by * bw + bx) * IC_LT; const int F = 4 - IC_LT_F;
    for (int s = 0; s < 2; s++) { short vx = o[F + 2 * s], vy = o[F + 2 * s + 1];
        if (!(o[11] >> s & 1)) { float cx[8], cy[8], away[8]; int wv[8], n = 0, as = 1;
            for (int d = 0; d < 8; d++) { const int dx = d == 0 || d == 4 || d == 7 ? 1 : d == 1 || d == 5 || d == 6 ? -1 : 0, dy = d == 2 || d == 4 || d == 5 ? 1 : d == 3 || d == 6 || d == 7 ? -1 : 0; 
                for (int k = 1; k <= IC_LT_LOOK; k++) { const int X = bx + k * dx, Y = by + k * dy; if (X < 0 || Y < 0 || X >= bw || Y >= bh) break; const short* q = L + ((ic_sz)Y * bw + X) * IC_LT; if (!(q[11] >> s & 1)) continue; cx[n] = q[F + 2 * s] * (1.f / IC_LT_S); cy[n] = q[F + 2 * s + 1] * (1.f / IC_LT_S); wv[n] = q[15] >> s & 1; away[n++] = (float)k; break; } }
            float gx, gy, most = -1e9f; ic_lite_view(sl, 8.f * bx + 3.5f, 8.f * by + 3.5f, s, &gx, &gy); const float g = ic_absf(gx) + ic_absf(gy) + 4.f;
            float far_ = 1e9f; for (int c = 0; c < n; c++) { float e = -.1f * away[c] - ic_minf((ic_absf(cx[c] - gx) + ic_absf(cy[c] - gy)) / g, 1.f); for (int k = 0; k < n; k++) e += k != c && ic_lite_like(cx[c], cy[c], cx[k], cy[k]); if (e > most) { most = e; vx = (short)ic_floorf(cx[c] * IC_LT_S + .5f); vy = (short)ic_floorf(cy[c] * IC_LT_S + .5f); far_ = away[c]; as = wv[c]; } }
            if (as && sl->cam) { vx = (short)ic_floorf(gx * IC_LT_S + .5f); vy = (short)ic_floorf(gy * IC_LT_S + .5f); }   // (what goes with the view there does so here)
            if (!n) { vx = (short)ic_floorf(gx * IC_LT_S + .5f); vy = (short)ic_floorf(gy * IC_LT_S + .5f); }
            const float lo = IC_LT_NEARBY + (float)bw * (IC_LT_NEARBY / 180.f), z = ic_clampf(far_ / lo, 0.f, 1.f) * (float)(o[11] >> (2 + 6 * s) & 63); o[15] = (short)((o[15] & ~(4 << s)) | (as ? 4 << s : 0)); o[11] = (short)((o[11] & ~(63 << (2 + 6 * s))) | (int)(z + .5f) << (2 + 6 * s)); }   // (right beside what's known it's good enough)
        o[IC_LT_F + 2 * s] = vx; o[IC_LT_F + 2 * s + 1] = vy; }
}
// the block's way, by both looks; if they differ (a thing that is there in one frame and gone from there in the other), what doesn't go with the view
IC_HD void ic_lite_of(const short* L, int bw, int bx, int by, float* vx, float* vy) {
    const short* o = L + ((ic_sz)by * bw + bx) * IC_LT; const float k = 1.f / IC_LT_S, ax = o[IC_LT_F] * k, ay = o[IC_LT_F + 1] * k, cx = o[IC_LT_F + 2] * k, cy = o[IC_LT_F + 3] * k; const int v = o[15] >> 2 & 3;
    if (v == 1 && !ic_lite_like(ax, ay, cx, cy)) { *vx = cx; *vy = cy; } else if (v == 2 && !ic_lite_like(ax, ay, cx, cy)) { *vx = ax; *vy = ay; } else { *vx = .5f * (ax + cx); *vy = .5f * (ay + cy); } }
// 2. where two motions meet, each block tells those its own way leads over what comes by there (what's in the middle of one motion has nobody to tell: its edges do)
IC_HD void ic_lite_spread(int w, int h, int bw, int bh, const ic_sublist* sl, short* L, int bx, int by) {
    if (sl->nth) { const int who = L[((ic_sz)by * bw + bx) * IC_LT + 12 + (IC_LT_PASS - 1 & 1)]; for (int s = 0; s < 2; s++) { const int k = (who >> (2 * s) & 3) - 1; if (k < 0) continue; const float* t = sl->th[k]; const float x = 8.f * bx + 3.5f, y = 8.f * by + 3.5f, dir = s ? -1.f : 1.f; float X, Y; ic_way_go(t, x, y, dir, &X, &Y);
            const int n = ic_clampi((int)(1.2f * ic_maxf(ic_absf(X - x), ic_absf(Y - y)) * .125f) + 1, 1, 96); for (int i = 0; i <= n; i++) { ic_way_go(t, x, y, dir * (float)i / (float)n, &X, &Y); const int U = (int)ic_floorf(X * .125f), V = (int)ic_floorf(Y * .125f); if (U < 0 || V < 0 || U >= bw || V >= bh) continue; IC_ATOM_MAX(ic_lite_tkeys(L, bw, bh) + V * bw + U, (unsigned)(IC_WAYS - k)); } } }
    const short* o = L + ((ic_sz)by * bw + bx) * IC_LT; float mx, my; ic_lite_of(L, bw, bx, by, &mx, &my); bool edge = false;
    for (int k = 0; k < 9 && !edge; k++) { const int X = bx + k % 3 - 1, Y = by + k / 3 - 1; if (k == 4 || X < 0 || Y < 0 || X >= bw || Y >= bh) continue; float ux, uy; ic_lite_of(L, bw, X, Y, &ux, &uy); edge = !(o[11] & L[((ic_sz)Y * bw + X) * IC_LT + 11] & 1 << 14) && !ic_lite_like(ux, uy, mx, my); }   // (two that go with the view: nothing passes there, however much a turn bends it)
    if (!edge) return; unsigned* K = ic_lite_keys(L, bw, bh); const float cx = 8.f * bx + 3.5f, cy = 8.f * by + 3.5f;
    for (int s = 0; s < 2; s++) { const float vx = o[IC_LT_F + 2 * s] * (1.f / IC_LT_S), vy = o[IC_LT_F + 2 * s + 1] * (1.f / IC_LT_S), dir = s ? -1.f : 1.f, len = ic_maxf(ic_absf(vx), ic_absf(vy)); const int n = ic_clampi((int)(len * .125f) + 1, 1, 64);
        for (int k = 0; k <= n; k++) { const float t = dir * (float)k / (float)n; const int X = (int)ic_floorf((cx + t * vx) * .125f), Y = (int)ic_floorf((cy + t * vy) * .125f); if (X < 0 || Y < 0 || X >= bw || Y >= bh) break;
            float ux, uy; ic_lite_of(L, bw, X, Y, &ux, &uy); if (!(o[11] & L[((ic_sz)Y * bw + X) * IC_LT + 11] & 1 << 14) && !ic_lite_like(ux, uy, vx, vy)) IC_ATOM_MAX(K + Y * bw + X, ic_lite_key(vx, vy, ic_maxf(ic_absf(vx - ux), ic_absf(vy - uy)))); } }
}
// 3. ... to the blocks beside those too, and written down
IC_HD void ic_lite_done(int bw, int bh, const ic_sublist* sl, short* L, int bx, int by) {
    if (sl->nth) { const unsigned* T = ic_lite_tkeys(L, bw, bh); int a = 0, b = 0; unsigned g = 0; const int F = 12 + (IC_LT_PASS - 1 & 1); for (int k = 0; k < 9; k++) { const int X = bx + k % 3 - 1, Y = by + k / 3 - 1; if (X < 0 || Y < 0 || X >= bw || Y >= bh) continue; const int q = L[((ic_sz)Y * bw + X) * IC_LT + F];
            if ((q & 3) && (!a || (q & 3) < a)) a = q & 3; if ((q >> 2 & 3) && (!b || (q >> 2 & 3) < b)) b = q >> 2 & 3; g = T[Y * bw + X] > g ? T[Y * bw + X] : g; }
        L[((ic_sz)by * bw + bx) * IC_LT + 14] = (short)(a | b << 2 | (g ? (IC_WAYS + 1 - (int)g) << 4 : 0)); } else L[((ic_sz)by * bw + bx) * IC_LT + 14] = 0;
    const unsigned* K = ic_lite_keys(L, bw, bh); short* o = L + ((ic_sz)by * bw + bx) * IC_LT; float mx, my, bvx = 0.f, bvy = 0.f, most = 0.f; ic_lite_of(L, bw, bx, by, &mx, &my);
    for (int k = 0; k < 9; k++) { const int X = bx + k % 3 - 1, Y = by + k / 3 - 1; if (X < 0 || Y < 0 || X >= bw || Y >= bh) continue; float ux, uy;
        if (K[Y * bw + X]) { ic_lite_unkey(K[Y * bw + X], &ux, &uy); if (!ic_lite_like(ux, uy, mx, my)) { const float d = (k == 4 ? 2.f : 1.f) * (ic_absf(ux - mx) + ic_absf(uy - my)); if (d > most) { most = d; bvx = ux; bvy = uy; } } }
        if (k != 4 && !(o[11] & L[((ic_sz)Y * bw + X) * IC_LT + 11] & 1 << 14)) { ic_lite_of(L, bw, X, Y, &ux, &uy); if (!ic_lite_like(ux, uy, mx, my)) { const float d = ic_absf(ux - mx) + ic_absf(uy - my); if (d > most) { most = d; bvx = ux; bvy = uy; } } } }
    if ((o[11] & 3) != 3) o[10] &= ~IC_LT_BACK;                    // (made up, at least in part)
    float dz = 0.f, dn = 0.f; for (int k = 0; k < 9; k++) { const int X = bx + k % 3 - 1, Y = by + k / 3 - 1; if (X < 0 || Y < 0 || X >= bw || Y >= bh) continue; const int v = L[((ic_sz)Y * bw + X) * IC_LT + 11]; const float q = k == 4 ? 3.f : 1.f; dz += q * (float)IC_LT_WHICH(v >> 2 & 63, v >> 8 & 63); dn += q; }
    o[10] = (short)((o[10] & 3) | ic_clampi((int)(1.5f * dz / dn + .5f), 0, 63) << 2);   // (with the blocks round it: nothing that ends at a block's edge)
    if (most > IC_LT_MOST * (float)bw * (1.f / 80.f)) { o[8] = (short)(bvx * IC_LT_S); o[9] = (short)(bvy * IC_LT_S); o[10] |= IC_LT_NEAR; }
    // what the blocks round here do on the whole, the better known the more, in the place the search no longer needs: the way things are smeared where nothing is known. There a
    // block's own motion is any (an arm that lights up from one frame to the next: every block found a dark spot somewhere), and the smears made a patchwork
    float sx = 0.f, sy = 0.f, sw = 0.f; int same = 0; for (int j = -IC_LT_CALM; j <= IC_LT_CALM; j++) for (int i = -IC_LT_CALM; i <= IC_LT_CALM; i++) { const int X = bx + i, Y = by + j; if (X < 0 || Y < 0 || X >= bw || Y >= bh) continue; const int v = L[((ic_sz)Y * bw + X) * IC_LT + 11];
        const float q = 1.03f - IC_LT_WHICH(v >> 2 & 63, v >> 8 & 63) * (1.f / 63.f); float ux, uy; ic_lite_of(L, bw, X, Y, &ux, &uy); sx += q * ux; sy += q * uy; sw += q; if (ic_absi(i) < 3 && ic_absi(j) < 3) same += ic_lite_like(ux, uy, mx, my); }
    o[4 - IC_LT_F] = (short)(sx / sw * IC_LT_S); o[5 - IC_LT_F] = (short)(sy / sw * IC_LT_S);
    o[10] = (short)((o[10] & 255) | ic_clampi(63 * (IC_LT_ALONE - same) / 4, 0, 63) << 8);   // (Fast only: a motion hardly a block round there shares is as good as none, however well it matches)
}
// ... between the block centres
IC_HD void ic_lite_calm(const short* L, int bw, int bh, float x, float y, float* vx, float* vy) {
    const float fx = ic_clampf((x - 3.5f) * 0.125f, 0.f, (float)(bw - 1)), fy = ic_clampf((y - 3.5f) * 0.125f, 0.f, (float)(bh - 1)); const int X = (int)fx, Y = (int)fy; const float ax = fx - X, ay = fy - Y; *vx = *vy = 0.f;
    for (int k = 0; k < 4; k++) { const short* q = L + ((ic_sz)ic_min2(Y + (k >> 1), bh - 1) * bw + ic_min2(X + (k & 1), bw - 1)) * IC_LT + 4 - IC_LT_F; const float e = (k & 1 ? ax : 1.f - ax) * (k >> 1 ? ay : 1.f - ay) * (1.f / IC_LT_S); *vx += e * q[0]; *vy += e * q[1]; }
}
// a block value between the block centres
IC_HD void ic_lite_at(const short* L, int bw, int bh, float x, float y, int s, float* vx, float* vy) {
    float fx = (x - 3.5f) * 0.125f, fy = (y - 3.5f) * 0.125f; fx = ic_clampf(fx, 0.f, (float)(bw - 1)); fy = ic_clampf(fy, 0.f, (float)(bh - 1)); const int x0 = (int)fx, y0 = (int)fy, x1 = x0 + 1 < bw ? x0 + 1 : x0, y1 = y0 + 1 < bh ? y0 + 1 : y0; const float ax = fx - x0, ay = fy - y0;
    const short *a = L + ((ic_sz)y0 * bw + x0) * IC_LT + IC_LT_F + 2 * s, *b = L + ((ic_sz)y0 * bw + x1) * IC_LT + IC_LT_F + 2 * s, *c = L + ((ic_sz)y1 * bw + x0) * IC_LT + IC_LT_F + 2 * s, *d = L + ((ic_sz)y1 * bw + x1) * IC_LT + IC_LT_F + 2 * s;
    const float k0 = (1.f - ax) * (1.f - ay), k1 = ax * (1.f - ay), k2 = (1.f - ax) * ay, k3 = ax * ay; *vx = (k0 * a[0] + k1 * b[0] + k2 * c[0] + k3 * d[0]) * (1.f / IC_LT_S); *vy = (k0 * a[1] + k1 * b[1] + k2 * c[1] + k3 * d[1]) * (1.f / IC_LT_S);
}
// ... of the blocks round there that go with (fx, fy) rather than with (ox, oy)
IC_HD void ic_lite_with(const short* L, int bw, int bh, float x, float y, float ox, float oy, float* fx, float* fy) {
    float px = (x - 3.5f) * 0.125f, py = (y - 3.5f) * 0.125f; px = ic_clampf(px, 0.f, (float)(bw - 1)); py = ic_clampf(py, 0.f, (float)(bh - 1)); const int x0 = (int)px, y0 = (int)py; const float ax = px - x0, ay = py - y0; float W = .02f, sx = W * *fx, sy = W * *fy;
    for (int k = 0; k < 4; k++) { const int X = x0 + (k & 1), Y = y0 + (k >> 1); if (X >= bw || Y >= bh) continue; float ux, uy; ic_lite_of(L, bw, X, Y, &ux, &uy); if (ic_absf(ux - *fx) + ic_absf(uy - *fy) >= ic_absf(ux - ox) + ic_absf(uy - oy)) continue; const float k0 = (k & 1 ? ax : 1.f - ax) * (k & 2 ? ay : 1.f - ay); W += k0; sx += k0 * ux; sy += k0 * uy; }
    *fx = sx / W; *fy = sy / W;
}
// the two motions where two meet: in front (f) what goes otherwise than the view; where both go with it more or less, the nearer one is the faster
IC_HD void ic_lite_layers(const short* L, int bw, int bh, const ic_sublist* sl, float cx, float cy, const short* o, int kx, int ky, float* fx, float* fy, float* bx, float* by) {
    float mx, my, gx, gy; ic_lite_of(L, bw, kx, ky, &mx, &my); float nx = o[8] * (1.f / IC_LT_S), ny = o[9] * (1.f / IC_LT_S); const float mx0 = mx, my0 = my; ic_lite_with(L, bw, bh, cx, cy, nx, ny, &mx, &my); ic_lite_with(L, bw, bh, cx, cy, mx0, my0, &nx, &ny);
    ic_lite_view(sl, cx, cy, 0, &gx, &gy); const float dm = ic_absf(mx - gx) + ic_absf(my - gy), dn = ic_absf(nx - gx) + ic_absf(ny - gy), g = ic_absf(gx) + ic_absf(gy); const bool par = ic_maxf(dm, dn) < .5f * g; const float am = par ? ic_absf(mx) + ic_absf(my) : dm, an = par ? ic_absf(nx) + ic_absf(ny) : dn;
    if (am > an) { *fx = mx; *fy = my; *bx = nx; *by = ny; } else { *fx = nx; *fy = ny; *bx = mx; *by = my; }
}
// how different a quad of P (frame s, and a little round it) is from where (vx, vy) leads in the frame beyond: -1: it leads out of it
IC_HD float ic_lite_beyond(const ic_u8* P, const ic_u8* N, int p, int w, int h, int qx, int qy, float vx, float vy) {
    float e = 0.f, n = 0.f;
    for (int k = 0; k < 8; k++) { const int x = 2 * qx + (k < 4 ? (k & 1) : (k == 4 ? -2 : k == 5 ? 3 : k == 6 ? 0 : 1)), y = 2 * qy + (k < 4 ? (k >> 1) : (k == 6 ? -2 : k == 7 ? 3 : k == 4 ? 0 : 1)); const float X = (float)x + vx, Y = (float)y + vy; if (x < 0 || y < 0 || x >= w || y >= h || X < 0.f || Y < 0.f || X > (float)(w - 1) || Y > (float)(h - 1)) continue;
        const float z = k < 4 ? 1.f : .5f; e += z * ic_absf((float)P[(ic_sz)y * p + x] - ic_bilin(N, p, w, h, X, Y)); n += z; }
    return n > 1.f ? e / n : -1.f; }
// ... and so whether it's what's behind: less than eb if it's there where the view had it, and isn't as much there where (fx, fy), the way of what's in front, would have had it
// (a plain surface is alike a few pixels on: its rim was taken for what's behind it, and stayed there as a bright line)
IC_HD float ic_lite_seen(const ic_u8* P, int p, int w, int h, const ic_sublist* sl, int s, int qx, int qy, float eb, float fx, float fy) {
    float vx, vy; if (!ic_lite_past(sl, s, 2.f * qx + .5f, 2.f * qy + .5f, &vx, &vy)) return eb; const ic_u8* N = (const ic_u8*)sl->nb[s]; const float e = ic_lite_beyond(P, N, p, w, h, qx, qy, vx, vy); if (e < 0.f || e >= eb) return eb;
    const float f = ic_lite_beyond(P, N, p, w, h, qx, qy, fx * sl->nz[s], fy * sl->nz[s]); return f >= 0.f ? ic_maxf(e, eb - IC_LT_BEYOND * ic_maxf(f - e, 0.f)) : e; }
// how many of the blocks round (x, y) are thing id's, between the block centres
IC_HD float ic_lite_own_share(const short* L, int bw, int bh, int sh, int id, float x, float y) {
    const float px = ic_clampf((x - 3.5f) * 0.125f, 0.f, (float)(bw - 1)), py = ic_clampf((y - 3.5f) * 0.125f, 0.f, (float)(bh - 1)); const int x0 = (int)px, y0 = (int)py; const float ax = px - x0, ay = py - y0; float d = 0.f;
    for (int k = 0; k < 4; k++) d += (k & 1 ? ax : 1.f - ax) * (k >> 1 ? ay : 1.f - ay) * ((L[((ic_sz)ic_min2(y0 + (k >> 1), bh - 1) * bw + ic_min2(x0 + (k & 1), bw - 1)) * IC_LT + 12 + (IC_LT_PASS - 1 & 1)] >> sh & 3) == id ? 1.f : 0.f); return d; }
// 4. there, how much of each quad of both frames belongs to the one in front: from the blocks round it, and from which of the two motions the other frame bears out
//    (a little round the quad, so that it doesn't come apart into dots). What's in front can't be hidden by what's behind: where its motion leads to something else, it isn't
IC_HD void ic_lite_mask_quad(const ic_u8* A, const ic_u8* B, int p, int w, int h, short* L, int bw, int bh, const ic_sublist* sl, int qx, int qy) {
    const int kx = ic_clampi(qx >> 2, 0, bw - 1), ky = ic_clampi(qy >> 2, 0, bh - 1); const short* o = L + ((ic_sz)ky * bw + kx) * IC_LT;
    if (o[14] & 15) for (int s = 0; s < 2; s++) { const int id = o[14] >> (2 * s) & 3; if (!id) continue; const float* t = sl->th[id - 1]; const ic_u8 *P = s ? B : A, *Q = s ? A : B; const float dir = s ? -1.f : 1.f, c0 = 2.f * qx + .5f, c1 = 2.f * qy + .5f; float X, Y, ux, uy, gx, gy;
        ic_way_go(t, c0, c1, dir, &X, &Y); ic_way_go(t, c0 + 1.f, c1, dir, &ux, &uy); ux -= X; uy -= Y; ic_lite_view(sl, c0, c1, s, &gx, &gy); gx *= dir; gy *= dir;   // (a step right goes (ux, uy) there, a step down (-uy, ux))
        float ef = 0.f, eb = 0.f, nf = 0.f, nb = 0.f; for (int k = 0; k < 13; k++) { const int dx = k < 4 ? (k & 1) : k < 12 ? ((k - 4) % 4 == 0 ? -2 : (k - 4) % 4 == 1 ? 3 : (k - 4) % 4 == 2 ? 0 : 1) : 0, dy = k < 4 ? (k >> 1) : k < 12 ? ((k - 4) % 4 < 2 ? (k < 8 ? 0 : 1) : (k < 8 ? -2 : 3)) : 0;
            const int x = 2 * qx + dx, y = 2 * qy + dy; if (x < 0 || y < 0 || x >= w || y >= h) continue; const float v = P[(ic_sz)y * p + x], e = k < 4 ? 1.f : IC_TH_NB, a = (float)dx - .5f, b = (float)dy - .5f, U = X + a * ux - b * uy, V = Y + a * uy + b * ux, S = (float)x + gx, T = (float)y + gy;
            if (U >= 0.f && V >= 0.f && U <= (float)(w - 1) && V <= (float)(h - 1)) { ef += e * ic_absf(v - ic_bilin(Q, p, w, h, U, V)); nf += e; } if (S >= 0.f && T >= 0.f && S <= (float)(w - 1) && T <= (float)(h - 1)) { eb += e * ic_absf(v - ic_bilin(Q, p, w, h, S, T)); nb += e; } }
        ef = nf > 1.f ? ef / nf : 9.f; eb = nb > 1.f ? eb / nb : 9.f; ic_way_go(t, c0, c1, -dir, &X, &Y); eb = ic_lite_seen(P, p, w, h, sl, s, qx, qy, eb, X - c0, Y - c1); const float own = ic_lite_own_share(L, bw, bh, 2 * s, id, c0, c1);   // (the blocks round it say so, where the two say nothing)
        ic_lite_raw(L, bw, bh, 2 + s)[(ic_sz)qy * (4 * bw) + qx] = (ic_u8)(255.f * ic_clampf(.5f + IC_TH_OWN * (own - .5f) + IC_TH_EV * (eb - ef) / (6.f + eb + ef), 0.f, 1.f) * (nf > 1.f ? ic_clampf((IC_TH_EF - ef) * .125f, 0.f, 1.f) : 1.f) + .5f); }   // (what's the thing's looks the same in the other frame, whatever the rest does)
    if (!(o[10] & IC_LT_NEAR)) return;
    const float cx = 2.f * qx + .5f, cy = 2.f * qy + .5f; float fx, fy, bx, by; ic_lite_layers(L, bw, bh, sl, cx, cy, o, kx, ky, &fx, &fy, &bx, &by);
    for (int s = 0; s < 2; s++) {
        // (looked for in the recorded frame nearest to it: less is covered or gone there - if the two motions are far enough apart by then)
        const ic_u8 *P = s ? B : A, *Q = s ? A : B; float sg = s ? -1.f : 1.f; if (sl->nm) { const int m = s ? sl->nm - 1 : 0; const float z = s ? 1.f - sl->mt[m] : sl->mt[m]; if (z * ic_maxf(ic_absf(fx - bx), ic_absf(fy - by)) >= IC_LT_APART) { Q = (const ic_u8*)sl->mid[m]; sg *= z; } }
        const int ux = (int)ic_floorf(sg * fx + .5f), uy = (int)ic_floorf(sg * fy + .5f), wx = (int)ic_floorf(sg * bx + .5f), wy = (int)ic_floorf(sg * by + .5f);
        float vx, vy; ic_lite_at(L, bw, bh, cx, cy, s, &vx, &vy); const float df = ic_absf(vx - fx) + ic_absf(vy - fy), db = ic_absf(vx - bx) + ic_absf(vy - by); float m = .5f + IC_LT_MP * (2.f * db / (df + db + 1e-3f) - 1.f);
        float ef = 0.f, eb = 0.f, nf = 0.f, nb = 0.f; for (int k = 0; k < 13; k++) { const int dx = k < 4 ? (k & 1) : k < 12 ? ((k - 4) % 4 == 0 ? -2 : (k - 4) % 4 == 1 ? 3 : (k - 4) % 4 == 2 ? 0 : 1) : 0, dy = k < 4 ? (k >> 1) : k < 12 ? ((k - 4) % 4 < 2 ? (k < 8 ? 0 : 1) : (k < 8 ? -2 : 3)) : 0; if (k == 12) break;
            const int x = 2 * qx + dx, y = 2 * qy + dy; if (x < 0 || y < 0 || x >= w || y >= h) continue; const float v = P[y * p + x], e = k < 4 ? 1.f : IC_LT_NB; const int X = x + ux, Y = y + uy, U = x + wx, V = y + wy;
            if (X >= 0 && Y >= 0 && X < w && Y < h) { ef += e * ic_absf(v - (float)Q[Y * p + X]); nf += e; } if (U >= 0 && V >= 0 && U < w && V < h) { eb += e * ic_absf(v - (float)Q[V * p + U]); nb += e; } }
        if (nf > 1.f && nb > 1.f) { ef /= nf; eb /= nb; eb = ic_lite_seen(P, p, w, h, sl, s, qx, qy, eb, s ? fx : -fx, s ? fy : -fy); m += ic_clampf((eb - ef) / (IC_LT_ME + .5f * ic_minf(ef, eb)), -IC_LT_MC, IC_LT_MC) * (IC_LT_DOUBT > 0.f ? ic_clampf(2.f - ic_minf(ef, eb) * (1.f / IC_LT_DOUBT), 0.f, 1.f) : 1.f); }
        ic_lite_raw(L, bw, bh, s)[(ic_sz)qy * (4 * bw) + qx] = (ic_u8)(255.f * ic_clampf(m, 0.f, 1.f) + .5f);
    }
}
// ... and cleaned, in IC_LT_CLEAN passes (an odd number), the first the widest: a plain surface says little of whose it is, so each quad listens to those round it, the more the
// less sure it is itself, the surer they are and the more they look alike. That's what an outline follows then, and not where the looks happened to agree
#ifndef IC_LT_CLEAN
#define IC_LT_CLEAN 3
#define IC_LT_ALIKE (1.f / 40.f)
#define IC_LT_HEAR .9f
#endif
IC_HD void ic_lite_clean_quad(const ic_u8* A, const ic_u8* B, int p, int w, int h, short* L, int bw, int bh, const ic_sublist* sl, int pass, int qx, int qy) {
    const int kx = ic_clampi(qx >> 2, 0, bw - 1), ky = ic_clampi(qy >> 2, 0, bh - 1), st = 4 * bw, step = 1 << (IC_LT_CLEAN - 1 - pass); const short* o = L + ((ic_sz)ky * bw + kx) * IC_LT; const ic_sz at = (ic_sz)qy * st + qx; const bool near_ = (o[10] & IC_LT_NEAR) != 0; bool known = false; float fx = 0.f, fy = 0.f, bx = 0.f, by = 0.f;
    for (int t = 0; t < 4; t++) { const int s = t & 1, id = o[14] >> (2 * s) & 3; if (t < 2 ? !near_ : !id) continue; ic_u8 *R = ic_lite_raw(L, bw, bh, t), *M = t < 2 ? ic_lite_mask(L, bw, bh, s) : ic_lite_tmask(L, bw, bh, s); const ic_u8 *from = pass & 1 ? M : R, *P = s ? B : A; ic_u8* to = pass & 1 ? R : M; if (t > 1 && sl->plan) { if (!pass) M[at] = R[at]; continue; }   // (Middle and Perfect draw a thing better from what was seen of it)
        const float m0 = from[at] * (1.f / 255.f), v0 = P[(ic_sz)(2 * qy) * p + 2 * qx]; float sw = .05f + ic_absf(2.f * m0 - 1.f), sm = sw * m0; const float sure = sw - .05f;
        for (int k = 0; k < 9; k++) { const int X = qx + step * (k % 3 - 1), Y = qy + step * (k / 3 - 1); if (k == 4 || X < 0 || Y < 0 || X >= w / 2 || Y >= h / 2 || X >= st || Y >= 4 * bh) continue; const short* q = L + ((ic_sz)(Y >> 2) * bw + (X >> 2)) * IC_LT; float m;
            const float a = 1.f - ic_absf((float)P[(ic_sz)(2 * Y) * p + 2 * X] - v0) * IC_LT_ALIKE; if (a <= 0.f) continue;
            if (t > 1) m = (q[14] >> (2 * s) & 3) == id ? from[(ic_sz)Y * st + X] * (1.f / 255.f) : 0.f; else if (q[10] & IC_LT_NEAR) m = from[(ic_sz)Y * st + X] * (1.f / 255.f);
            else { if (!known) { ic_lite_layers(L, bw, bh, sl, 2.f * qx + .5f, 2.f * qy + .5f, o, kx, ky, &fx, &fy, &bx, &by); known = true; } float ux, uy; ic_lite_of(L, bw, X >> 2, Y >> 2, &ux, &uy); m = ic_absf(ux - fx) + ic_absf(uy - fy) < ic_absf(ux - bx) + ic_absf(uy - by) ? 1.f : 0.f; }
            const float g = (.05f + ic_absf(2.f * m - 1.f)) * a * a * (k & 1 ? .25f : .0625f); sw += g; sm += g * m; }
        to[at] = (ic_u8)(255.f * (m0 + (1.f - (1.f - IC_LT_HEAR) * sure) * (sm / sw - m0)) + .5f); }
}
// ... at (x, y) of frame s, for a quad whose two motions are f and b
IC_HD float ic_lite_front(const short* L, const ic_u8* M, int bw, int bh, float x, float y, float fx, float fy, float bx, float by) {
    const int X = ic_clampi((int)ic_floorf(x + 1.f) >> 1, 0, 4 * bw - 1), Y = ic_clampi((int)ic_floorf(y + 1.f) >> 1, 0, 4 * bh - 1); if (L[((ic_sz)(Y >> 2) * bw + (X >> 2)) * IC_LT + 10] & IC_LT_NEAR) return (float)M[(ic_sz)Y * (4 * bw) + X] * (1.f / 255.f);
    float ux, uy; ic_lite_of(L, bw, X >> 2, Y >> 2, &ux, &uy); return ic_absf(ux - fx) + ic_absf(uy - fy) < ic_absf(ux - bx) + ic_absf(uy - by) ? 1.f : 0.f;
}
// 5. the picture, a quad at a time
// how little is known of the motion at (x, y), 0..1: nothing there in one frame looks like anything in the other - covered by something big, lit up by a flash
IC_HD float ic_lite_doubt(const short* L, int bw, int bh, float x, float y, bool alone = false) {
    float px = (x - 3.5f) * 0.125f, py = (y - 3.5f) * 0.125f; px = ic_clampf(px, 0.f, (float)(bw - 1)); py = ic_clampf(py, 0.f, (float)(bh - 1)); const int x0 = (int)px, y0 = (int)py; const float ax = px - x0, ay = py - y0; float d = 0.f;
    for (int k = 0; k < 4; k++) { const int v = L[((ic_sz)ic_min2(y0 + (k >> 1), bh - 1) * bw + ic_min2(x0 + (k & 1), bw - 1)) * IC_LT + 10]; const int z = v >> 2 & 63, a = alone ? v >> 8 & 63 : 0; d += (k & 1 ? ax : 1.f - ax) * (k >> 1 ? ay : 1.f - ay) * (float)(a > z ? a : z); }
    return d * (1.f / 63.f);
}
// the recorded frame between A and B that is nearer to moment t than both (-1: none), and whether (X, Y) of it can be drawn from: inside the picture, no HUD and no painted pointer there
IC_HD int ic_lite_mid(const ic_sublist* sl, float t) { int m = -1; float d = ic_minf(t, 1.f - t); for (int j = 0; j < sl->nm; j++) { const float e = ic_absf(sl->mt[j] - t); if (e < d) { d = e; m = j; } } return m; }
IC_HD bool ic_lite_free(const ic_sublist* sl, int m, int w, int h, int bw, int bh, float X, float Y) {
    if (!(X >= -.5f && Y >= -.5f && X <= w - 1.5f && Y <= h - 1.5f)) return false; const float x = ic_maxf(X, 0.f), y = ic_maxf(Y, 0.f);
    if (X + 2.f > sl->mc[m][0] && X < sl->mc[m][2] && Y + 2.f > sl->mc[m][1] && Y < sl->mc[m][3]) return false;
    return !ic_lite_hid(sl->hidA, bw, bh, x, y) && !ic_lite_hid(sl->hidB, bw, bh, x, y) && !ic_lite_hid(sl->hidA, bw, bh, x + 2.f, y + 2.f) && !ic_lite_hid(sl->hidB, bw, bh, x + 2.f, y + 2.f);
}
// ... there both frames, smeared along the motion round it and fading from one into the other: soft, and nothing in it that stands out
IC_HD void ic_lite_plain(const ic_u8* A, const ic_u8* B, int p, int w, int h, const ic_sublist* sl, int bw, int bh, int x0, int y0, float vx, float vy, float* y4, float* c2) {
    const float ax = ic_absf(vx), az = ic_absf(vy), maj = ic_maxf(ax, az), mnr = ic_minf(ax, az), px = (sl->tmax - sl->tmin) * maj; const int vert = az > ax; int N = ic_clampi((int)(px * .3f) + 1, 1, 48), sk = 0; float cu = 0.f;
    // (nearly level or upright: the strips, as below. A smear right across the picture in two dozen samples was a comb)
    if (sl->strips && px >= 6.f) for (int k = IC_STRIPS; k >= 1; k--) { const float b = (float)(1 << k); if (b > .15f * px || b * mnr > 1.5f * maj || !(sl->strips >> (4 * vert + k - 1) & 1)) continue; sk = k; N = ic_clampi((int)(px / b + .999f), 1, 48); break; } for (int j = 0; j < 4; j++) y4[j] = 0.f; c2[0] = c2[1] = 0.f;
    for (int k = 0; k < N; k++) { const float u = 64.f * (float)(k + 1) / (float)N; const int i = ic_clampi((int)u, 0, 63); const float c1 = k == N - 1 ? sl->cum[64] : sl->cum[i] + (sl->cum[i + 1] - sl->cum[i]) * (u - (float)i), W = c1 - cu; cu = c1; if (W <= 0.f) continue;
        const float t = sl->tmin + (sl->tmax - sl->tmin) * ((float)k + .5f) / (float)N;
        const int m = ic_lite_mid(sl, t); if (m >= 0) { const float X = x0 + (sl->mt[m] - t) * vx, Y = y0 + (sl->mt[m] - t) * vy; if (ic_lite_free(sl, m, w, h, bw, bh, X, Y)) { const ic_u8* S = (const ic_u8*)sl->mid[m]; float v[4]; ic_bilin4(S, p, w, h, X, Y, v, 2);
                for (int j = 0; j < 4; j++) y4[j] += W * v[j]; { float e[2]; ic_bilinUV2(S + p * h, p, w / 2, h / 2, .5f * X, .5f * Y, e); c2[0] += W * e[0]; c2[1] += W * e[1]; } continue; } }
        for (int s = 0; s < 2; s++) { const float r = s ? 1.f - t : -t, q = W * (s ? t : 1.f - t), dx = r * vx, dy = r * vy; if (q <= 0.f) continue; const ic_u8 *S = s ? B : A, *Z = sk ? (const ic_u8*)(s ? sl->sB : sl->sA)[vert] : 0; float v[4]; if (sk) ic_strip4(Z, p, w, h, vert, sk, x0 + dx, y0 + dy, v); else ic_bilin4(S, p, w, h, x0 + dx, y0 + dy, v, 2); for (int j = 0; j < 4; j++) y4[j] += q * v[j];
            float e[2]; if (sk) ic_stripUV2(Z, p, w, h, vert, sk, .5f * (x0 + dx), .5f * (y0 + dy), e); else ic_bilinUV2(S + p * h, p, w / 2, h / 2, .5f * (x0 + dx), .5f * (y0 + dy), e); c2[0] += q * e[0]; c2[1] += q * e[1]; } }
}
// ... and its share of it, q[0], into the sum; the quad's motion is (q[1], q[2])
IC_HD void ic_lite_soft(const ic_u8* A, const ic_u8* B, int p, int w, int h, int bw, int bh, const ic_sublist* sl, float* accY, float* accUV, int qx, int qy, const float* q) {
    const int x0 = 2 * qx, y0 = 2 * qy; float v4[4], c2[2]; ic_lite_plain(A, B, p, w, h, sl, bw, bh, x0, y0, q[1], q[2], v4, c2);
    for (int i = 0; i < 4; i++) { const int x = x0 + (i & 1), y = y0 + (i >> 1); if (x < w && y < h) accY[y * w + x] += q[0] * v4[i]; } accUV[qy * w + x0] += q[0] * c2[0]; accUV[qy * w + x0 + 1] += q[0] * c2[1];
}
// what isn't this file's work: 3 the pointer is painted or drawn here, 4 something is dragged with it, 5 seen through a panel, which makes every little error bigger (the full kernel, where there is one)
IC_HD int ic_lite_not(int w, int h, int bw, int bh, int cut, const ic_sublist* sl, int qx, int qy, const ic_curpair* cp) {
    const float cxp = 2.f * qx + 0.5f, cyp = 2.f * qy + 0.5f; if (!cut && ic_in_drag(sl, qx, qy)) return 4;
      if (cp) for (int k = 0; k < 2; k++) { const ic_cursor& c = k ? cp->b : cp->a; if (!c.vis) continue; const float R = cut ? 3.f : ic_absf(sl->gvx) + ic_absf(sl->gvy) + 16.f; if (cxp + 1.5f + R >= c.x && cxp - 1.5f - R <= c.x + (float)c.sw && cyp + 1.5f + R >= c.y && cyp - 1.5f - R <= c.y + (float)c.sh) return 3; }
      if (!sl->sum || (cxp + 1.5f >= sl->cbox[0] && cxp - 1.5f <= sl->cbox[2] && cyp + 1.5f >= sl->cbox[1] && cyp - 1.5f <= sl->cbox[3])) for (int j = 0; j < sl->n; j++) {
        const ic_cursor& a = sl->c0[j]; const ic_cursor& b = sl->c1[j]; const bool va = a.vis && sl->s0[j], vb = b.vis && sl->s1[j]; if (!va && !vb) continue; const ic_cursor& p0 = va ? a : b; const ic_cursor& p1 = vb ? b : a;
        if (cxp + 1.5f >= ic_minf(p0.x, p1.x) - 2.f && cxp - 1.5f <= ic_maxf(p0.x, p1.x) + (float)(p0.sw > p1.sw ? p0.sw : p1.sw) + 2.f && cyp + 1.5f >= ic_minf(p0.y, p1.y) - 2.f && cyp - 1.5f <= ic_maxf(p0.y, p1.y) + (float)(p0.sh > p1.sh ? p0.sh : p1.sh) + 2.f) return 3; }
      if (!sl->sum) return 3; if (sl->plan && sl->hidA && ((const ic_u8*)sl->hidA)[4 * ((ic_sz)ic_clampi(qy >> 2, 0, bh - 1) * bw + ic_clampi(qx >> 2, 0, bw - 1))] >= 128) return 5;
    return 0;
}
// With a plan (Middle, Perfect): how much of a quad is drawn as Fast would, 0..1 - where nothing in one frame looks like anything in the other. Which of a dozen motions explains
// such a place best is chance, quad by quad: it fell to pieces, blocks of the wall that covers it and of what's behind
#define IC_SMEAR0 .3f
#define IC_SMEAR1 .7f
IC_HD float ic_smear_share(int w, int h, int bw, int bh, int cut, const ic_sublist* sl, int qx, int qy, const ic_curpair* cp) {
    if (cut || !sl->plan || !sl->lite || sl->lite == ~0ull || sl->sum < 2) return 0.f; const bool th = sl->nth && (((const short*)sl->lite)[((ic_sz)ic_clampi(qy >> 2, 0, bh - 1) * bw + ic_clampi(qx >> 2, 0, bw - 1)) * IC_LT + 14] >> 4 & 3); const float d = ic_lite_doubt((const short*)sl->lite, bw, bh, 2.f * qx + .5f, 2.f * qy + .5f); if (d <= IC_SMEAR0 && !th) return 0.f;
    if (ic_covered(sl, w, qx, qy) || ic_lite_not(w, h, bw, bh, cut, sl, qx, qy, cp)) return 0.f; return th ? 1.f : ic_minf((d - IC_SMEAR0) * (1.f / (IC_SMEAR1 - IC_SMEAR0)), 1.f);
}
// a quad's place in the sum, and (k) how much of what was put there since stays
IC_HD void ic_quad_get(const float* accY, const float* accUV, int w, int qx, int qy, float* o) { const float *y = accY + (ic_sz)2 * qy * w + 2 * qx, *c = accUV + (ic_sz)qy * w + 2 * qx; o[0] = y[0]; o[1] = y[1]; o[2] = y[w]; o[3] = y[w + 1]; o[4] = c[0]; o[5] = c[1]; }
IC_HD void ic_quad_keep(float* accY, float* accUV, int w, int qx, int qy, const float* o, float k) { float *y = accY + (ic_sz)2 * qy * w + 2 * qx, *c = accUV + (ic_sz)qy * w + 2 * qx; y[0] = o[0] + k * (y[0] - o[0]); y[1] = o[1] + k * (y[1] - o[1]); y[w] = o[2] + k * (y[w] - o[2]); y[w + 1] = o[3] + k * (y[w + 1] - o[3]); c[0] = o[4] + k * (c[0] - o[4]); c[1] = o[5] + k * (c[1] - o[5]); }
// (smear: that share of it. kind 1: only where one motion is all there is, which is most of a picture, 6 for the rest - the same threads doing the same. sf: ic_lite_soft is left to the caller, 7. 1, or why not)
IC_HD int ic_lite_quad(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* L, int bw, int bh, int cut, const ic_sublist* sl, float* accY, float* accUV, int qx, int qy, const ic_curpair* cp, bool smear = false, int kind = 0, float* sf = 0) {
    if (ic_covered(sl, w, qx, qy)) return 1; const int no = ic_lite_not(w, h, bw, bh, cut, sl, qx, qy, cp); if (no) return no;
    float ay[4] = {0, 0, 0, 0}, ac[2] = {0, 0}, here[3]; float* soft = sf ? sf : here; soft[0] = 0.f; const int x0 = 2 * qx, y0 = 2 * qy; const ic_u8* Auv = A + p * h; const ic_u8* Buv = B + p * h;
    for (int f = 0; f < 2; f++) { const float wt = f ? sl->w1 : sl->w0; if (wt <= 0.f) continue; const ic_u8* S = f ? B : A; const ic_u8* Suv = f ? Buv : Auv;   // a frame as it is
        for (int i = 0; i < 4; i++) ay[i] += wt * (float)S[ic_clampi(y0 + (i >> 1), 0, h - 1) * p + ic_clampi(x0 + (i & 1), 0, w - 1)]; for (int c = 0; c < 2; c++) ac[c] += wt * (float)Suv[qy * p + x0 + c]; }
    if (sl->sum > 1 && L) {
        const float cx = x0 + .5f, cy = y0 + .5f, tmin = sl->tmin, tmax = sl->tmax; // (whose block it is, now and then the one beside it: blocks that are drawn in different ways meet in a ragged line instead of a straight one, which was seen as a square)
        const int kx = ic_clampi((qx + (int)ic_floorf(IC_LT_RAGGED * (ic_jit(qx, qy, 3.f) - .5f) + .5f)) >> 2, 0, bw - 1), ky = ic_clampi((qy + (int)ic_floorf(IC_LT_RAGGED * (ic_jit(qy + 71, qx + 13, 7.f) - .5f) + .5f)) >> 2, 0, bh - 1); const short* o = L + ((ic_sz)ky * bw + kx) * IC_LT; const bool two = kind != 1 && (o[10] & IC_LT_NEAR) != 0;
        if (kind == 1 && ((o[10] & IC_LT_NEAR) || (o[14] >> 4 & 3))) return 6;
        float fx = 0.f, fy = 0.f, bx, by, b0x = 0.f, b0y = 0.f, b1x = 0.f, b1y = 0.f;                               // the layer in front, the one behind
        const ic_u8 *MA = ic_lite_mask((short*)L, bw, bh, 0), *MB = ic_lite_mask((short*)L, bw, bh, 1);
        if (two) ic_lite_layers(L, bw, bh, sl, cx, cy, o, kx, ky, &fx, &fy, &bx, &by);
        else { ic_lite_at(L, bw, bh, cx, cy, 0, &b0x, &b0y); ic_lite_at(L, bw, bh, cx, cy, 1, &b1x, &b1y); bx = .5f * (b0x + b1x); by = .5f * (b0y + b1y); b1x -= b0x; b1y -= b0y; }   // (what is here at first goes as A says, what's here in the end as B does)
        const float mb = ic_sqrtf(bx * bx + by * by), mf = two ? ic_sqrtf(fx * fx + fy * fy) : 0.f, mv = ic_maxf(mb, mf), px0 = (tmax - tmin) * mv;
        const int tid = kind == 1 ? 0 : o[14] >> 4 & 3; const float* tw = tid ? sl->th[tid - 1] : 0; float tl = 0.f, cov = 0.f; if (tid) { float ux, uy; ic_way_go(tw, cx, cy, 1.f, &ux, &uy); tl = (tmax - tmin) * ic_maxf(ic_absf(ux - cx), ic_absf(uy - cy)); } const float px = ic_maxf(px0, tl);
        if (mv < .25f && !tid) { for (int i = 0; i < 4; i++) { const int q = ic_clampi(y0 + (i >> 1), 0, h - 1) * p + ic_clampi(x0 + (i & 1), 0, w - 1); ay[i] += sl->wa * (float)A[q] + sl->wb * (float)B[q]; } for (int c = 0; c < 2; c++) ac[c] += sl->wa * Auv[qy * p + x0 + c] + sl->wb * Buv[qy * p + x0 + c]; }
        else {
            const int ax = sl->sharp > 1 ? ic_absf(by) > ic_absf(bx) : 2;
            int N = sl->plan ? ic_clampi((int)(px * (two ? .6f : .5f)) + 1, 1, two ? 48 : 96) : two || tid ? ic_clampi((int)ic_minf(px * IC_LT_N0, IC_LT_N1 + px * IC_LT_N2) + 1, 1, IC_LT_N3) : ic_clampi((int)ic_minf(px * .5f, IC_LT_N4 + px * IC_LT_N5) + 1, 1, IC_LT_N6); int sk = 0, sv = 0; ic_campath cq; cq.ok = 0; bool vw = !two && (o[15] >> 2 & 3) == 3; if (sl->cam && two) { float gx, gy, hx, hy; ic_lite_view(sl, cx, cy, 0, &gx, &gy); ic_lite_view(sl, cx, cy, 1, &hx, &hy); vw = ic_lite_like(bx, by, gx, gy) || ic_lite_like(bx, by, hx, hy) || ic_lite_like(bx, by, .5f * (gx + hx), .5f * (gy + hy)); } if (sl->cam && vw) ic_cam_path(sl, cx, cy, &cq, !sl->plan && px < IC_LT_SHORT);
            // along nearly level or upright ways each sample can stand for a stretch (the strips)
            if (!two && !tid && sl->strips && px >= (sl->nm ? IC_MID_STRIP : 6.f) && (!sl->nm || cq.ok)) { const float ax = ic_absf(bx), az = ic_absf(by); const int vert = az > ax; const float maj = vert ? az : ax, mnr = vert ? ax : az;
                for (int k = IC_STRIPS; k >= 1; k--) { const float b = (float)(1 << k); if (b > IC_LT_PART * px || b * mnr > 1.5f * maj || !(sl->strips >> (4 * vert + k - 1) & 1)) continue;
                    sk = k; sv = vert; N = ic_clampi((int)(px / b + .999f), 1, 40); break; } }
            const bool both = kind != 1 && sl->plan && !two;
#ifdef ST_ON
            if (kind == 1) { extern long long g_st[8][40]; g_st[sk][N < 39 ? N : 39]++; extern double g_stl[8]; g_stl[sk] += px; extern long long g_sta[2][4]; { const float a1 = ic_absf(bx), a2 = ic_absf(by); const float mj = ic_maxf(a1,a2), mn = ic_minf(a1,a2); g_sta[a2>a1][mn*8<=mj?0:mn*4<=mj?1:mn*2<=mj?2:3]++; } }
#endif
            const float jit = IC_LT_JIT && px > 1.6f * (float)N && !sk ? ic_jit(qx, qy, tmin + (float)sl->n) : .5f, in = 1.f / (float)N; float cu = 0.f, left = 0.f, ly[4] = {0, 0, 0, 0}, lc[2] = {0, 0};
            for (int k = 0; k < N; k++) {
                const float u = 64.f * (float)(k + 1) * in; const int i = ic_clampi((int)u, 0, 63); const float c1 = k == N - 1 ? sl->cum[64] : sl->cum[i] + (sl->cum[i + 1] - sl->cum[i]) * (u - (float)i), W = c1 - cu; cu = c1; if (W <= 0.f) continue;
                const float t = tmin + (tmax - tmin) * ((float)k + jit) * in; int s = t >= .5f; float y4[4], c2[2] = {0, 0}, got = 0.f;
                float ty[4], tc[2] = {0, 0}, tm = 0.f;                   // the thing: there as far as the two frames say so, the nearer one more
                if (tid) { float X[2], Y[2], m[2]; int in[2]; for (int f = 0; f < 2; f++) { ic_way_go(tw, cx, cy, f ? 1.f - t : -t, X + f, Y + f); in[f] = X[f] >= 0.f && Y[f] >= 0.f && X[f] <= (float)(w - 1) && Y[f] <= (float)(h - 1); m[f] = in[f] ? ic_lite_is(L, bw, bh, f, tid, X[f] - .5f, Y[f] - .5f) : 0.f; }
                    tm = in[0] && in[1] ? (1.f - t) * m[0] + t * m[1] : m[0] + m[1]; if (tm > .02f) { const int f = m[s] >= .5f * m[!s] ? s : !s; float ux, uy; ic_way_go(tw, cx + 1.f, cy, f ? 1.f - t : -t, &ux, &uy); ux -= X[f]; uy -= Y[f]; const ic_u8* S = f ? B : A;
                        for (int j = 0; j < 4; j++) { const float a = (float)(j & 1) - .5f, b = (float)(j >> 1) - .5f; ty[j] = ic_bilin(S, p, w, h, X[f] + a * ux - b * uy, Y[f] + a * uy + b * ux); } ic_bilinUV2(S + (ic_sz)p * h, p, w / 2, h / 2, .5f * (X[f] - .5f), .5f * (Y[f] - .5f), tc); } else tm = 0.f; cov += W * tm; }
                const int mj = sk ? -1 : ic_lite_mid(sl, t); const ic_u8* Mj = mj < 0 ? 0 : (const ic_u8*)sl->mid[mj]; const float mr = mj < 0 ? 0.f : sl->mt[mj] - t;   // (a recorded frame nearer than both)
                if (two) {                                              // in front: where it is at this moment (first: where it hides what's behind, that isn't looked for)
                    const float r = s ? 1.f - t : -t, X = x0 + r * fx, Y = y0 + r * fy;
                    if (X >= -.5f && Y >= -.5f && X <= w - 1.5f && Y <= h - 1.5f) { const float m = ic_lite_front(L, s ? MB : MA, bw, bh, X, Y, fx, fy, bx, by);
                        if (m > .02f) { const bool md = mj >= 0 && ic_lite_free(sl, mj, w, h, bw, bh, x0 + mr * fx, y0 + mr * fy); const float z = md ? mr : r; float v4[4]; ic_bilin4(md ? Mj : s ? B : A, p, w, h, x0 + z * fx, y0 + z * fy, v4, ax); for (int j = 0; j < 4; j++) y4[j] = v4[j]; ic_bilinUV2(md ? Mj + (ic_sz)p * h : s ? Buv : Auv, p, w / 2, h / 2, (float)qx + .5f * z * fx, (float)qy + .5f * z * fy, c2); got = m; } }
                }
                float yb[4], cb[2] = {0, 0}, kb = 0.f;                   // behind: from the nearer frame, unless what's in front covers it there or it lies outside the picture
                if (mj >= 0 && got < IC_LT_HIDES) { float dx = mr * (two ? bx : b0x + t * b1x), dy = mr * (two ? by : b0y + t * b1y); if (cq.ok) { const float *q = mr >= 0.f ? cq.b : cq.a, z = ic_absf(mr); dx = z * (q[0] + z * (q[1] + z * q[2])); dy = z * (q[3] + z * (q[4] + z * q[5])); }
                    const float X = x0 + dx, Y = y0 + dy; if (ic_lite_free(sl, mj, w, h, bw, bh, X, Y)) { const float to = (s ? 1.f : 0.f) - sl->mt[mj]; kb = two ? 1.f - ic_lite_front(L, s ? MB : MA, bw, bh, X + to * fx, Y + to * fy, fx, fy, bx, by) : 1.f;   // (what's in front is there where it is in the frame at that end, moved on)
                        if (kb >= .6f) { ic_bilin4(Mj, p, w, h, X, Y, yb, ax); ic_bilinUV2(Mj + (ic_sz)p * h, p, w / 2, h / 2, (float)qx + .5f * dx, (float)qy + .5f * dy, cb); } else kb = 0.f; } }
                for (int tr = 0; tr < 2 && kb < .6f && got < IC_LT_HIDES; tr++, s ^= 1) {
                    float dx, dy; if (cq.ok) { const float* q = s ? cq.b : cq.a; const float r = s ? 1.f - t : t; dx = r * (q[0] + r * (q[1] + r * q[2])); dy = r * (q[3] + r * (q[4] + r * q[5])); } else { const float r = s ? 1.f - t : -t; dx = r * (two ? bx : b0x + t * b1x); dy = r * (two ? by : b0y + t * b1y); }
                    const float X = x0 + dx, Y = y0 + dy; if (X < -.5f || Y < -.5f || X > w - 1.5f || Y > h - 1.5f) continue;
                    const float hh = (float)ic_lite_hid(s ? sl->hidB : sl->hidA, bw, bh, ic_maxf(X, 0.f), ic_maxf(Y, 0.f));   // (rather from where the HUD doesn't hide it)
                    float v4[4]; const ic_u8* Z = sk ? (const ic_u8*)(s ? sl->sB : sl->sA)[sv] : 0; if (sk) ic_strip4(Z, p, w, h, sv, sk, X, Y, v4); else ic_bilin4(s ? B : A, p, w, h, X, Y, v4, ax); float m = 0.f; if (two) m = ic_lite_front(L, s ? MB : MA, bw, bh, X, Y, fx, fy, bx, by);
                    const float e = (1.f - m) * (1.f - (float)hh * (.75f / 64.f)) * (sl->nth ? 1.f - ic_lite_any(L, bw, bh, s, X, Y) : 1.f);
                    if (both && tr && kb > 0.f) { float d = 0.f; for (int j = 0; j < 4; j++) d += ic_absf(v4[j] - yb[j]); const float k = (s ? t : 1.f - t) * e * ic_clampf(2.f - d * (1.f / 32.f), 0.f, 1.f); if (k > 0.f) { const float z = k / (k + (s ? 1.f - t : t) * kb); for (int j = 0; j < 4; j++) yb[j] += z * (v4[j] - yb[j]); for (int c = 0; c < 2; c++) cb[c] += z * (ic_bilinUV(s ? Buv : Auv, p, w / 2, h / 2, (float)qx + .5f * dx, (float)qy + .5f * dy, c) - cb[c]); } break; }   // (the same thing seen twice: less noise)
                    if (e <= kb) continue; for (int j = 0; j < 4; j++) yb[j] = v4[j]; if (sk > 1) ic_stripUV2(Z, p, w, h, sv, sk - 1, (float)qx + .5f * dx, (float)qy + .5f * dy, cb); else ic_bilinUV2(s ? Buv : Auv, p, w / 2, h / 2, (float)qx + .5f * dx, (float)qy + .5f * dy, cb); kb = e; if (kb >= .6f && !both) break;
                }
                if (kb <= .02f && got <= 0.f) { if (tm > 0.f) { for (int j = 0; j < 4; j++) ly[j] += W * tm * ty[j]; for (int c = 0; c < 2; c++) lc[c] += W * tm * tc[c]; } left += W * (1.f - tm); continue; }     // (nothing to be had for this moment: the others stand for it)
                if (kb <= 0.f) got = 1.f; for (int j = 0; j < 4; j++) { float v = got <= 0.f ? yb[j] : kb > 0.f ? yb[j] + got * (y4[j] - yb[j]) : y4[j]; if (tm > 0.f) v += tm * (ty[j] - v); ly[j] += W * v; } for (int c = 0; c < 2; c++) { float v = got <= 0.f ? cb[c] : kb > 0.f ? cb[c] + got * (c2[c] - cb[c]) : c2[c]; if (tm > 0.f) v += tm * (tc[c] - v); lc[c] += W * v; }
            }
            const float all = sl->cum[64], d0 = sl->plan && !smear ? 0.f : ic_lite_doubt(L, bw, bh, cx, cy, !sl->plan), miss = all > 0.f ? left / all : 0.f, d1 = d0 + (1.f - d0) * (sl->plan ? ic_clampf((d0 - .6f) * 7.f, 0.f, 1.f) : ic_clampf((d0 - .1f) * 2.f, 0.f, 1.f)), d = ic_maxf(d1, ic_clampf(3.f * miss - .5f, 0.f, 1.f)) * (all > 0.f ? 1.f - ic_minf(cov / all, 1.f) : 1.f);
            if (kind == 1 && miss > 0.f) return 6;
            if (miss > 0.f && miss < .999f) { const float k = 1.f / (1.f - miss); for (int j = 0; j < 4; j++) ly[j] *= k; lc[0] *= k; lc[1] *= k; }   // (moments that couldn't be had: the others stand for them ...)
            if (d > .02f) { for (int j = 0; j < 4; j++) ly[j] *= 1.f - d; lc[0] *= 1.f - d; lc[1] *= 1.f - d; soft[0] = d; const bool f = IC_LT_PLF && two && mf > mb; soft[1] = f ? fx : bx; soft[2] = f ? fy : by;
                const float g = ic_minf(d0 * (1.f / .3f), 1.f); if (g > 0.f) { float rx, ry; ic_lite_calm(L, bw, bh, cx, cy, &rx, &ry); soft[1] += g * (rx - soft[1]); soft[2] += g * (ry - soft[2]); } }   // (... few of them, or nothing known here: plainly, below)
            for (int j = 0; j < 4; j++) ay[j] += ly[j]; ac[0] += lc[0]; ac[1] += lc[1];
        }
    }
#ifdef IC_LITE_DBG
    if (L && !(sl->w0 > 0.f || sl->w1 > 0.f)) { const short* o = L + ((ic_sz)ic_clampi(qy >> 2, 0, bh - 1) * bw + ic_clampi(qx >> 2, 0, bw - 1)) * IC_LT; if (!(o[10] & IC_LT_BACK)) ac[1] += 50.f * sl->cum[64]; if (o[10] & IC_LT_NEAR) ac[0] += 50.f * sl->cum[64]; }
#endif
    for (int i = 0; i < 4; i++) { const int x = x0 + (i & 1), y = y0 + (i >> 1); if (x < w && y < h) accY[y * w + x] += ay[i]; } accUV[qy * w + x0] += ac[0]; accUV[qy * w + x0 + 1] += ac[1];
    if (soft[0] > 0.f) { if (sf) return 7; ic_lite_soft(A, B, p, w, h, bw, bh, sl, accY, accUV, qx, qy, soft); } return 1;
}
// ---- Four quads in a row at once (along x, or along y: dir 1), where one motion is all there is and every moment of it can be had: nearly all of a picture. They go the way
// their middle goes. A long smear changes slowly along its way: where that's nearly level or upright, one value for every two (S 2) or four pixels of it (S 4) says it all,
// and the pixels are read off the line through them
#ifndef IC_WIDE2
#define IC_WIDE2 6.f                                       // so many pixels of smear at least, for two
#endif
#ifndef IC_WIDE4
#define IC_WIDE4 14.f                                      // ... and for four
#endif
#ifndef IC_WIDEA
#define IC_WIDEA 2.5f                                      // so many times as long as it's across its way
#endif
#ifndef IC_WIDEB
#define IC_WIDEB 4.f
#endif
// the picture at 8 / S places S apart along the row, for its two lines: o[line * 8 + place]; from a frame, or (k) from its strips
IC_HD void ic_few_px(const ic_u8* P, int p, int w, int h, int dir, int k, float X, float Y, int S, float* o) {
    const int n = 8 / S;
    if (k) { const float in = 1.f / (float)(1 << k), A = dir ? X : Y; const int a0 = (int)A, m = (dir ? w : h) - 1, c = (dir ? h : w) >> k; const float fa = A - (float)a0; const ic_sz st = dir ? p : 1, ac = dir ? 1 : p; const ic_u8* q = P + (ic_sz)ic_strip_off(dir ? h : w, k) * st; const float u0 = ((dir ? Y : X) + .5f) * in - .5f;
        for (int i = 0; i < n; i++) { const float u = u0 + (float)(i * S) * in, r0 = ic_strip_px(q + (ic_sz)ic_min2(a0, m) * ac, st, u, c), r1 = ic_strip_px(q + (ic_sz)ic_min2(a0 + 1, m) * ac, st, u, c), r2 = ic_strip_px(q + (ic_sz)ic_min2(a0 + 2, m) * ac, st, u, c); o[i] = r0 + (r1 - r0) * fa; o[8 + i] = r1 + (r2 - r1) * fa; } return; }
    const int x0 = (int)X, y0 = (int)Y; const float fx = X - x0, fy = Y - y0; const ic_u8* q = P + (ic_sz)y0 * p + x0;
    if (!dir) { float r[8]; for (int j = 0; j < 3; j++) { const ic_u8* z = q + (ic_sz)j * p; const unsigned long long v = ic_px8(z); const float last = S == 1 ? (float)z[8] : 0.f;
            for (int i = 0; i < n; i++) { const float a = (float)(unsigned)(v >> (8 * i * S) & 255u), b = i * S == 7 ? last : (float)(unsigned)(v >> (8 * i * S + 8) & 255u), e = a + (b - a) * fx; if (j) { const float d = r[i] + (e - r[i]) * fy; o[8 * (j - 1) + i] = d; } r[i] = e; } } return; }
    float l0 = 0.f, l1 = 0.f; for (int i = 0; i < n; i++) for (int j = S == 1 && i ? 1 : 0; j < 2; j++) { const unsigned A = (unsigned)ic_px5(q + (ic_sz)(i * S + j) * p); const float a = (float)(A & 255u), b = (float)(A >> 8 & 255u), c = (float)(A >> 16 & 255u), e0 = a + (b - a) * fx, e1 = b + (c - b) * fx; if (j) { o[i] = l0 + (e0 - l0) * fy; o[8 + i] = l1 + (e1 - l1) * fy; } l0 = e0; l1 = e1; }
}
// true: drawn. false: each of them on its own, nothing has been written
IC_HD bool ic_lite_few(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* L, int bw, int bh, int cut, const ic_sublist* sl, float* accY, float* accUV, int qx, int qy, const ic_curpair* cp, int dir) {
    const int sx = dir ? 0 : 1, sy = dir ? 1 : 0, kx = qx >> 2, ky = qy >> 2; if (qx + 3 * sx >= w / 2 || qy + 3 * sy >= h / 2 || kx >= bw || ky >= bh || cut || sl->sum < 2 || sl->sharp > 1 || !L) return false;
    const short* o = L + ((ic_sz)ky * bw + kx) * IC_LT; if ((o[10] & IC_LT_NEAR) || (o[14] >> 4 & 3)) return false;
    for (int g = 0; g < 4; g++) if (ic_covered(sl, w, qx + sx * g, qy + sy * g) || ic_lite_not(w, h, bw, bh, cut, sl, qx + sx * g, qy + sy * g, cp)) return false;
    const int x0 = 2 * qx, y0 = 2 * qy; const float cx = x0 + .5f + 3.f * sx, cy = y0 + .5f + 3.f * sy, tmin = sl->tmin, tmax = sl->tmax; float b0x, b0y, b1x, b1y; if (ic_lite_doubt(L, bw, bh, cx, cy, true) > .01f) return false;
    ic_lite_at(L, bw, bh, cx, cy, 0, &b0x, &b0y); ic_lite_at(L, bw, bh, cx, cy, 1, &b1x, &b1y); const float bx = .5f * (b0x + b1x), by = .5f * (b0y + b1y), maj = ic_absf(dir ? by : bx), mnr = ic_absf(dir ? bx : by), mv = ic_sqrtf(bx * bx + by * by), px = (tmax - tmin) * mv; b1x -= b0x; b1y -= b0y;
    float ly[16], lc[8]; int S = 1; float of = 0.f;
    if (mv < .25f) { for (int i = 0; i < 16; i++) { const int a = i & 7, c = i >> 3; const ic_sz q = (ic_sz)(y0 + (dir ? a : c)) * p + x0 + (dir ? c : a); ly[i] = sl->wa * (float)A[q] + sl->wb * (float)B[q]; } for (int i = 0; i < 8; i++) { const int a = i >> 1; const ic_sz q = (ic_sz)(h + qy + sy * a) * p + x0 + 2 * sx * a + (i & 1); lc[i] = sl->wa * (float)A[q] + sl->wb * (float)B[q]; } }
    else {
        if (px >= IC_WIDE4 && mnr * IC_WIDEB <= maj) S = 4; else if (px >= IC_WIDE2 && mnr * IC_WIDEA <= maj) S = 2; of = .5f * (float)S - .5f; const int n = 8 / S, nc = S > 1 ? 2 : 4; for (int i = 0; i < 16; i++) ly[i] = 0.f; for (int i = 0; i < 8; i++) lc[i] = 0.f;
        int N = ic_clampi((int)ic_minf(px * .5f, IC_LT_N4 + px * IC_LT_N5) + 1, 1, IC_LT_N6), sk = 0; ic_campath cq; cq.ok = 0; if (sl->cam && (o[15] >> 2 & 3) == 3) ic_cam_path(sl, cx, cy, &cq, px < IC_LT_SHORT);
        if (sl->strips && px >= (sl->nm ? IC_MID_STRIP : 6.f) && (!sl->nm || cq.ok)) for (int k = IC_STRIPS; k >= 1; k--) { const float b = (float)(1 << k); if (b > IC_LT_PART * px || b * mnr > 1.5f * maj || !(sl->strips >> (4 * dir + k - 1) & 1)) continue; sk = k; N = ic_clampi((int)(px / b + .999f), 1, 40); break; }
        const float in = 1.f / (float)N, ex = 6.f * sx, ey = 6.f * sy; float cu = 0.f;
        for (int k = 0; k < N; k++) {
            const float u = 64.f * (float)(k + 1) * in; const int i = ic_clampi((int)u, 0, 63); const float c1 = k == N - 1 ? sl->cum[64] : sl->cum[i] + (sl->cum[i + 1] - sl->cum[i]) * (u - (float)i), W = c1 - cu; cu = c1; if (W <= 0.f) continue;
            const float t = tmin + (tmax - tmin) * ((float)k + .5f) * in; const int mj = sk ? -1 : ic_lite_mid(sl, t); const ic_u8 *P = 0, *F = 0; float dx = 0.f, dy = 0.f;
            if (mj >= 0) { const float r = sl->mt[mj] - t; dx = r * (b0x + t * b1x); dy = r * (b0y + t * b1y); if (cq.ok) { const float *q = r >= 0.f ? cq.b : cq.a, z = ic_absf(r); dx = z * (q[0] + z * (q[1] + z * q[2])); dy = z * (q[3] + z * (q[4] + z * q[5])); }
                if (ic_lite_free(sl, mj, w, h, bw, bh, x0 + dx, y0 + dy) && ic_lite_free(sl, mj, w, h, bw, bh, x0 + dx + ex, y0 + dy + ey)) P = F = (const ic_u8*)sl->mid[mj]; }
            for (int tr = 0, s = t >= .5f; tr < 2 && !P; tr++, s ^= 1) {
                if (cq.ok) { const float* q = s ? cq.b : cq.a; const float r = s ? 1.f - t : t; dx = r * (q[0] + r * (q[1] + r * q[2])); dy = r * (q[3] + r * (q[4] + r * q[5])); } else { const float r = s ? 1.f - t : -t; dx = r * (b0x + t * b1x); dy = r * (b0y + t * b1y); }
                const float X = x0 + dx, Y = y0 + dy; if (X < 0.f || Y < 0.f || X + ex > w - 2.f || Y + ey > h - 2.f) continue; const unsigned long long H = s ? sl->hidB : sl->hidA; if (ic_max2(ic_lite_hid(H, bw, bh, X, Y), ic_lite_hid(H, bw, bh, X + ex + 1.f, Y + ey + 1.f)) > 32) continue;
                if (sl->nth && (ic_lite_any(L, bw, bh, s, X, Y) > .3f || ic_lite_any(L, bw, bh, s, X + ex, Y + ey) > .3f)) continue; F = s ? B : A; P = sk ? (const ic_u8*)(s ? sl->sB : sl->sA)[dir] : F; }
            if (!P) return false; const float X = x0 + sx * of + dx, Y = y0 + sy * of + dy; if (X < 0.f || Y < 0.f || X + (dir ? 3.f : 12.f) > (float)w || Y + (dir ? 9.f : 3.f) > (float)h) return false;
            float v[16]; ic_few_px(P, p, w, h, dir, sk, X, Y, S, v); for (int j = 0; j < n; j++) { ly[j] += W * v[j]; ly[8 + j] += W * v[8 + j]; }
            for (int g = 0; g < nc; g++) { const float a = S > 1 ? .5f + 2.f * g : (float)g, U = (float)qx + sx * a + .5f * dx, V = (float)qy + sy * a + .5f * dy; float e[2]; if (sk > 1) ic_stripUV2(P, p, w, h, dir, sk - 1, U, V, e); else ic_bilinUV2(F + (ic_sz)p * h, p, w / 2, h / 2, U, V, e); lc[2 * g] += W * e[0]; lc[2 * g + 1] += W * e[1]; }
        }
        // (from the places to the pixels)
        if (S > 1) { float f[16]; for (int i = 0; i < 16; i++) { const int c = i & 8; const float z = ((float)(i & 7) - of) * (1.f / (float)S); const int a = ic_clampi((int)z, 0, n - 2); f[i] = ly[c + a] + (ly[c + a + 1] - ly[c + a]) * (z - (float)a); } for (int i = 0; i < 16; i++) ly[i] = f[i];
            const float u0 = lc[0], u1 = lc[2], v0 = lc[1], v1 = lc[3]; for (int g = 0; g < 4; g++) { const float z = ((float)g - .5f) * .5f; lc[2 * g] = u0 + (u1 - u0) * z; lc[2 * g + 1] = v0 + (v1 - v0) * z; } }
    }
    for (int i = 0; i < 16; i++) { const int a = i & 7, c = i >> 3, x = x0 + (dir ? c : a), y = y0 + (dir ? a : c); const ic_sz q = (ic_sz)y * p + x; accY[(ic_sz)y * w + x] += ly[i] + (sl->w0 > 0.f ? sl->w0 * (float)A[q] : 0.f) + (sl->w1 > 0.f ? sl->w1 * (float)B[q] : 0.f); }
    for (int i = 0; i < 8; i++) { const int a = i >> 1, x = x0 + 2 * sx * a + (i & 1), y = qy + sy * a; const ic_sz q = (ic_sz)(h + y) * p + x; accUV[(ic_sz)y * w + x] += lc[i] + (sl->w0 > 0.f ? sl->w0 * (float)A[q] : 0.f) + (sl->w1 > 0.f ? sl->w1 * (float)B[q] : 0.f); }
    return true;
}
