// interp_lite.h - Smart Blur's Fast stop: a way of drawing of its own, made for speed. Perfect asks every pixel which of a dozen motions explains it
// best, at several moments; here the picture is two layers at most. The one behind goes with the view (the camera's turn, or what most of the picture
// does), the one in front is whatever goes otherwise near by - the weapon, somebody running, a bullet. Worked out once per 8x8 block and pair (ic_lite_*:
// a block's own motion, and the one that passes over it), then each pixel is the straight sum along those two ways, taken from the recorded frame
// nearer in time: never two frames laid over each other, never a warp to tear. What it can't tell it blurs a little too much.
#pragma once
// per block, 8 shorts: {v on A's grid, v on B's (both A -> B), the other layer's v, cover, flags} - motions in eighths of a pixel
#define IC_LT 12
#define IC_LT_S 8.f
#ifndef IC_LT_PASS
#define IC_LT_PASS 2                                       // looks at each block's motion (ic_lite_own)
#endif
#define IC_LT_F (IC_LT_PASS & 1 ? 4 : 0)                   // (where it stands in the end)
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
#define IC_LT_BACK 1                                       // goes with the view
#define IC_LT_NEAR 2                                       // something that goes otherwise passes near
IC_HD ic_sz ic_lite_bytes(int bw, int bh) { return (ic_sz)bw * bh * (IC_LT * 2 + 4 + 32); }                                 // the blocks, a key each while they're spread, then the two frames' quads (16 a block): how much of each is in front
IC_HD ic_u8* ic_lite_mask(short* L, int bw, int bh, int s) { return (ic_u8*)(L + (ic_sz)bw * bh * (IC_LT + 2)) + (s ? (ic_sz)bw * bh * 16 : 0); }
IC_HD unsigned* ic_lite_keys(short* L, int bw, int bh) { return (unsigned*)(L + (ic_sz)bw * bh * IC_LT); }
// a motion and how far off the view it is, in one number (more off wins)
IC_HD unsigned ic_lite_key(float vx, float vy, float dev) { const int d = ic_clampi((int)(dev * 0.25f), 1, 255), a = ic_clampi((int)ic_floorf(vx + .5f), -2047, 2047) + 2048, b = ic_clampi((int)ic_floorf(vy + .5f), -2047, 2047) + 2048; return (unsigned)d << 24 | (unsigned)a << 12 | (unsigned)b; }
IC_HD void ic_lite_unkey(unsigned k, float* vx, float* vy) { *vx = (float)((int)(k >> 12 & 4095u) - 2048); *vy = (float)((int)(k & 4095u) - 2048); }
// Strips of a frame, for long smears: level k has one pixel for every 2^k along x (or along y), each the mean of those. All of a frame's levels lie
// beside each other (under each other, along y) in one buffer the size of the frame, colour under its brightness as there.
#define IC_STRIPS 4
IC_HD int ic_strip_off(int n, int k) { int o = 0; for (int j = 1; j < k; j++) o += ((n >> j) + 3) & ~3; return o; }
IC_HD bool ic_strip_ok(int w, int h, int k) { return ic_strip_off(h, k) + (h >> k) <= h && ic_strip_off(w / 2, k) + (w / 2 >> k) + 4 <= w / 2 && ic_strip_off(h / 2, k) + (h / 2 >> k) <= h / 2; }
// four bytes of level k (from level k - 1 in D, or the frame itself S)
IC_HD void ic_strip_word(const ic_u8* S, ic_u8* D, int p, int w, int h, int vert, int k, int x4, int y) {
    const unsigned M = 0x00ff00ffu, r = k & 1 ? 0x00010001u : 0u; const ic_u8* I = k == 1 ? S : D; auto mean = [&](unsigned a, unsigned b) -> unsigned { return ((((a & M) + (b & M) + r) >> 1) & M) | ((((a >> 8 & M) + (b >> 8 & M) + r) >> 1) & M) << 8; };
    if (vert) { const int c = y >= (h >> k), ry = c ? y - (h >> k) : y, n = c ? h / 2 : h, x = 4 * x4; if (x >= w || ry >= (n >> k)) return; const int from = (c ? h : 0) + (k == 1 ? 0 : ic_strip_off(n, k - 1)) + 2 * ry, to = (c ? h : 0) + ic_strip_off(n, k) + ry;
        *(unsigned*)(D + (ic_sz)to * p + x) = mean(ic_word(I + (ic_sz)from * p + x), ic_word(I + (ic_sz)(from + 1) * p + x)); return; }
    const int c = y >= h, x = 4 * x4, n = c ? w / 2 : w, s = c ? 2 : 1; if (x >= s * (n >> k) || y >= h + h / 2) return; const ic_u8* q = I + (ic_sz)y * p + s * (k == 1 ? 0 : ic_strip_off(n, k - 1)) + 2 * x; const unsigned a = ic_word(q), b = ic_word(q + 4);
    const unsigned e = c ? (a & 0xffffu) | b << 16 : (a & M) | 0u, f = c ? a >> 16 | (b & 0xffff0000u) : a >> 8 & M; unsigned v;
    if (c) v = mean(e, f); else { const unsigned g = ((e + f + r) >> 1) & M, i = (((b & M) + (b >> 8 & M) + r) >> 1) & M; v = (g & 255u) | (g >> 8 & 0xff00u) | (i & 255u) << 16 | (i >> 16 & 255u) << 24; }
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
// how the view moves the spot (x, y), A -> B, as seen on A's grid (back 0) or on B's (1)
IC_HD void ic_lite_view(const ic_sublist* sl, float x, float y, int back, float* vx, float* vy) {
    *vx = sl->gvx; *vy = sl->gvy; float ox, oy; if (sl->cam && ic_cam_pt(sl, x, y, back ? -1.f : 1.f, &ox, &oy)) { *vx = back ? x - ox : ox - x; *vy = back ? y - oy : oy - y; }
}
// how much of what's at (x, y) of a frame the HUD hides (what stands there in its copy is made up: ic_hud_plate_quad), 0..64
IC_HD int ic_lite_hid(unsigned long long hid, int bw, int bh, float x, float y) { if (!hid) return 0; return ((const ic_u8*)hid)[4 * ((ic_sz)ic_clampi((int)y >> 3, 0, bh - 1) * bw + ic_clampi((int)x >> 3, 0, bw - 1))] & 127; }
// mean difference of a block (every 2nd pixel) between two frames, moved by (vx, vy)
IC_HD float ic_lite_sad(const ic_u8* A, const ic_u8* B, int p, int w, int h, int bx, int by, float vx, float vy) {
    int e = 0, n = 0; const int ux = (int)ic_floorf(vx + .5f), uy = (int)ic_floorf(vy + .5f);
    for (int k = 0; k < 16; k++) { const int x = 8 * bx + 2 * (k & 3) + (k >> 2 & 1), y = 8 * by + 2 * (k >> 2), X = x + ux, Y = y + uy; if (x >= w || y >= h || X < 0 || Y < 0 || X >= w || Y >= h) continue; e += ic_absi((int)A[y * p + x] - (int)B[Y * p + X]); n++; }
    return n >= 6 ? (float)e / (float)n : -1.f;
}
// 1. each block's own motion on both grids: what the search found there, what it found on the four sides or on the other grid, or the view's - whichever the
//    two frames bear out best, and the more blocks round it say the same the better (flat blocks go with those round them, a single odd one is a mistake)
IC_HD bool ic_lite_like(float ax, float ay, float bx, float by) { return ic_absf(ax - bx) + ic_absf(ay - by) <= 1.5f + IC_LT_TOL * (ic_absf(ax) + ic_absf(ay) + ic_absf(bx) + ic_absf(by)); }
IC_HD void ic_lite_own(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, const ic_sublist* sl, short* L, int pass, int bx, int by) {
    short* o = L + ((ic_sz)by * bw + bx) * IC_LT; const int from = pass & 1 ? 0 : 4, to = 4 - from, wide = pass + 1; int sure = 0; const float cx = 8.f * bx + 3.5f, cy = 8.f * by + 3.5f; int back = 1;
    for (int s = 0; s < 2; s++) {
        const float sg = s ? -1.f : 1.f; const ic_u8 *P = s ? B : A, *Q = s ? A : B; float gx, gy; ic_lite_view(sl, cx, cy, s, &gx, &gy);
        auto was = [&](int t, int X, int Y, float* ux, float* uy) { const ic_sz i = (ic_sz)Y * bw + X; if (pass) { const short* q = L + i * IC_LT + from + 2 * t; *ux = q[0] * (1.f / IC_LT_S); *uy = q[1] * (1.f / IC_LT_S); } else { const short* q = (t ? fba : fab) + 2 * i; *ux = t ? -(float)q[0] : (float)q[0]; *uy = t ? -(float)q[1] : (float)q[1]; } };
        float nx[9], ny[9]; int ok[9]; for (int k = 0; k < 9; k++) { const int X = bx + k % 3 - 1, Y = by + k / 3 - 1; ok[k] = X >= 0 && Y >= 0 && X < bw && Y < bh; if (ok[k]) was(s, X, Y, nx + k, ny + k); }
        const unsigned long long hP = s ? sl->hidB : sl->hidA, hQ = s ? sl->hidA : sl->hidB; const bool dark = ic_lite_hid(hP, bw, bh, cx, cy) > 24;   // (nothing of its own to go by)
        float ox, oy; was(!s, bx, by, &ox, &oy); float best = 1e9f, vx = gx, vy = gy, ev = 99.f; int in = 0;
        for (int c = 0; c < 7; c++) { float ux, uy; if (c < 5) { const int X = bx + wide * ((c == 1) - (c == 2)), Y = by + wide * ((c == 3) - (c == 4)); if (X < 0 || Y < 0 || X >= bw || Y >= bh) continue; was(s, X, Y, &ux, &uy); } else if (c == 5) { ux = ox; uy = oy; } else { ux = gx; uy = gy; }
            const float e = dark || ic_lite_hid(hQ, bw, bh, ic_maxf(cx + sg * ux, 0.f), ic_maxf(cy + sg * uy, 0.f)) > 24 ? -1.f : ic_lite_sad(P, Q, p, w, h, bx, by, sg * ux, sg * uy); int same = c == 6 ? 1 : 0, all = 1; for (int k = 0; k < 9; k++) if (ok[k] && k != 4) { all++; same += ic_lite_like(nx[k], ny[k], ux, uy); }
            float q = IC_LT_AGREE * (1.f - (float)same / (float)all); if (e >= 0.f) q += e; else q += c == 6 ? 2.f : c == 5 ? 3.f : 5.f;      // (leads out of the picture, or behind the HUD: can't be said)
            if (q < best) { best = q; vx = ux; vy = uy; in = same; ev = e < 0.f ? 99.f : e; } }
        if (ic_lite_like(vx, vy, gx, gy)) { if (sl->cam) { vx = gx; vy = gy; } } else back = 0; if (ev <= IC_LT_SURE && in >= IC_LT_SUREN) sure |= 1 << s; sure |= (int)(63.f * ic_clampf(((ev > 98.f ? IC_LT_EV0 + .5f * IC_LT_EV1 : ev) - IC_LT_EV0) * (1.f / IC_LT_EV1), 0.f, 1.f) + .5f) << (2 + 6 * s);   // (and how badly the frames bear it out)
        o[to + 2 * s] = (short)(vx * IC_LT_S + (vx < 0.f ? -.5f : .5f)); o[to + 2 * s + 1] = (short)(vy * IC_LT_S + (vy < 0.f ? -.5f : .5f));
    }
    o[8] = o[9] = 0; o[11] = (short)sure; o[10] = (short)back; ic_lite_keys(L, bw, bh)[by * bw + bx] = 0;
}
// ... and where that says nothing sure (covered, uncovered, out of the picture, hidden by the HUD): what's behind there, so the motion of the nearest sure blocks each
// way, that which goes with the view the most
IC_HD void ic_lite_vote(int bw, int bh, const ic_sublist* sl, short* L, int bx, int by) {
    short* o = L + ((ic_sz)by * bw + bx) * IC_LT; const int F = 4 - IC_LT_F;
    for (int s = 0; s < 2; s++) { short vx = o[F + 2 * s], vy = o[F + 2 * s + 1];
        if (!(o[11] >> s & 1)) { float cx[8], cy[8], away[8]; int n = 0;
            for (int d = 0; d < 8; d++) { const int dx = d == 0 || d == 4 || d == 7 ? 1 : d == 1 || d == 5 || d == 6 ? -1 : 0, dy = d == 2 || d == 4 || d == 5 ? 1 : d == 3 || d == 6 || d == 7 ? -1 : 0; 
                for (int k = 1; k <= IC_LT_LOOK; k++) { const int X = bx + k * dx, Y = by + k * dy; if (X < 0 || Y < 0 || X >= bw || Y >= bh) break; const short* q = L + ((ic_sz)Y * bw + X) * IC_LT; if (!(q[11] >> s & 1)) continue; cx[n] = q[F + 2 * s] * (1.f / IC_LT_S); cy[n] = q[F + 2 * s + 1] * (1.f / IC_LT_S); away[n++] = (float)k; break; } }
            float gx, gy, most = -1e9f; ic_lite_view(sl, 8.f * bx + 3.5f, 8.f * by + 3.5f, s, &gx, &gy); const float g = ic_absf(gx) + ic_absf(gy) + 4.f;
            float far_ = 1e9f; for (int c = 0; c < n; c++) { float e = -.1f * away[c] - ic_minf((ic_absf(cx[c] - gx) + ic_absf(cy[c] - gy)) / g, 1.f); for (int k = 0; k < n; k++) e += k != c && ic_lite_like(cx[c], cy[c], cx[k], cy[k]); if (e > most) { most = e; vx = (short)ic_floorf(cx[c] * IC_LT_S + .5f); vy = (short)ic_floorf(cy[c] * IC_LT_S + .5f); far_ = away[c]; } }
            if (!n) { vx = (short)ic_floorf(gx * IC_LT_S + .5f); vy = (short)ic_floorf(gy * IC_LT_S + .5f); }
            const float lo = IC_LT_NEARBY + (float)bw * (IC_LT_NEARBY / 180.f), z = ic_clampf(far_ / lo, 0.f, 1.f) * (float)(o[11] >> (2 + 6 * s) & 63); o[11] = (short)((o[11] & ~(63 << (2 + 6 * s))) | (int)(z + .5f) << (2 + 6 * s)); }   // (right beside what's known it's good enough)
        o[IC_LT_F + 2 * s] = vx; o[IC_LT_F + 2 * s + 1] = vy; }
}
IC_HD void ic_lite_of(const short* L, int bw, int bx, int by, float* vx, float* vy) { const short* o = L + ((ic_sz)by * bw + bx) * IC_LT; *vx = (o[IC_LT_F] + o[IC_LT_F + 2]) * (.5f / IC_LT_S); *vy = (o[IC_LT_F + 1] + o[IC_LT_F + 3]) * (.5f / IC_LT_S); }
// 2. where two motions meet, each block tells those its own way leads over what comes by there (what's in the middle of one motion has nobody to tell: its edges do)
IC_HD void ic_lite_spread(int w, int h, int bw, int bh, short* L, int bx, int by) {
    const short* o = L + ((ic_sz)by * bw + bx) * IC_LT; float mx, my; ic_lite_of(L, bw, bx, by, &mx, &my); bool edge = false;
    for (int k = 0; k < 9 && !edge; k++) { const int X = bx + k % 3 - 1, Y = by + k / 3 - 1; if (k == 4 || X < 0 || Y < 0 || X >= bw || Y >= bh) continue; float ux, uy; ic_lite_of(L, bw, X, Y, &ux, &uy); edge = !ic_lite_like(ux, uy, mx, my); }
    if (!edge) return; unsigned* K = ic_lite_keys(L, bw, bh); const float cx = 8.f * bx + 3.5f, cy = 8.f * by + 3.5f;
    for (int s = 0; s < 2; s++) { const float vx = o[IC_LT_F + 2 * s] * (1.f / IC_LT_S), vy = o[IC_LT_F + 2 * s + 1] * (1.f / IC_LT_S), dir = s ? -1.f : 1.f, len = ic_maxf(ic_absf(vx), ic_absf(vy)); const int n = ic_clampi((int)(len * .125f) + 1, 1, 64);
        for (int k = 0; k <= n; k++) { const float t = dir * (float)k / (float)n; const int X = (int)ic_floorf((cx + t * vx) * .125f), Y = (int)ic_floorf((cy + t * vy) * .125f); if (X < 0 || Y < 0 || X >= bw || Y >= bh) break;
            float ux, uy; ic_lite_of(L, bw, X, Y, &ux, &uy); if (!ic_lite_like(ux, uy, vx, vy)) IC_ATOM_MAX(K + Y * bw + X, ic_lite_key(vx, vy, ic_maxf(ic_absf(vx - ux), ic_absf(vy - uy)))); } }
}
// 3. ... to the blocks beside those too, and written down
IC_HD void ic_lite_done(int bw, int bh, short* L, int bx, int by) {
    const unsigned* K = ic_lite_keys(L, bw, bh); short* o = L + ((ic_sz)by * bw + bx) * IC_LT; float mx, my, bvx = 0.f, bvy = 0.f, most = 0.f; ic_lite_of(L, bw, bx, by, &mx, &my);
    for (int k = 0; k < 9; k++) { const int X = bx + k % 3 - 1, Y = by + k / 3 - 1; if (X < 0 || Y < 0 || X >= bw || Y >= bh) continue; float ux, uy;
        if (K[Y * bw + X]) { ic_lite_unkey(K[Y * bw + X], &ux, &uy); if (!ic_lite_like(ux, uy, mx, my)) { const float d = (k == 4 ? 2.f : 1.f) * (ic_absf(ux - mx) + ic_absf(uy - my)); if (d > most) { most = d; bvx = ux; bvy = uy; } } }
        if (k != 4) { ic_lite_of(L, bw, X, Y, &ux, &uy); if (!ic_lite_like(ux, uy, mx, my)) { const float d = ic_absf(ux - mx) + ic_absf(uy - my); if (d > most) { most = d; bvx = ux; bvy = uy; } } } }
    if ((o[11] & 3) != 3) o[10] &= ~IC_LT_BACK;                    // (made up, at least in part)
    float dz = 0.f, dn = 0.f; for (int k = 0; k < 9; k++) { const int X = bx + k % 3 - 1, Y = by + k / 3 - 1; if (X < 0 || Y < 0 || X >= bw || Y >= bh) continue; const int v = L[((ic_sz)Y * bw + X) * IC_LT + 11]; const float q = k == 4 ? 3.f : 1.f; dz += q * (float)IC_LT_WHICH(v >> 2 & 63, v >> 8 & 63); dn += q; }
    o[10] = (short)((o[10] & 3) | ic_clampi((int)(1.5f * dz / dn + .5f), 0, 63) << 2);   // (with the blocks round it: nothing that ends at a block's edge)
    if (most > 0.f) { o[8] = (short)(bvx * IC_LT_S); o[9] = (short)(bvy * IC_LT_S); o[10] |= IC_LT_NEAR; }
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
// 4. there, how much of each quad of both frames belongs to the one in front: from the blocks round it, and from which of the two motions the other frame bears out
//    (a little round the quad, so that it doesn't come apart into dots). What's in front can't be hidden by what's behind: where its motion leads to something else, it isn't
IC_HD void ic_lite_mask_quad(const ic_u8* A, const ic_u8* B, int p, int w, int h, short* L, int bw, int bh, const ic_sublist* sl, int qx, int qy) {
    const int kx = ic_clampi(qx >> 2, 0, bw - 1), ky = ic_clampi(qy >> 2, 0, bh - 1); const short* o = L + ((ic_sz)ky * bw + kx) * IC_LT; if (!(o[10] & IC_LT_NEAR)) return;
    const float cx = 2.f * qx + .5f, cy = 2.f * qy + .5f; float fx, fy, bx, by; ic_lite_layers(L, bw, bh, sl, cx, cy, o, kx, ky, &fx, &fy, &bx, &by);
    for (int s = 0; s < 2; s++) {
        const ic_u8 *P = s ? B : A, *Q = s ? A : B; const int sg = s ? -1 : 1, ux = sg * (int)ic_floorf(fx + .5f), uy = sg * (int)ic_floorf(fy + .5f), wx = sg * (int)ic_floorf(bx + .5f), wy = sg * (int)ic_floorf(by + .5f);
        float vx, vy; ic_lite_at(L, bw, bh, cx, cy, s, &vx, &vy); const float df = ic_absf(vx - fx) + ic_absf(vy - fy), db = ic_absf(vx - bx) + ic_absf(vy - by); float m = 2.f * db / (df + db + 1e-3f) - .5f;
        float ef = 0.f, eb = 0.f, nf = 0.f, nb = 0.f; for (int k = 0; k < 13; k++) { const int dx = k < 4 ? (k & 1) : k < 12 ? ((k - 4) % 4 == 0 ? -2 : (k - 4) % 4 == 1 ? 3 : (k - 4) % 4 == 2 ? 0 : 1) : 0, dy = k < 4 ? (k >> 1) : k < 12 ? ((k - 4) % 4 < 2 ? (k < 8 ? 0 : 1) : (k < 8 ? -2 : 3)) : 0; if (k == 12) break;
            const int x = 2 * qx + dx, y = 2 * qy + dy; if (x < 0 || y < 0 || x >= w || y >= h) continue; const float v = P[y * p + x], e = k < 4 ? 1.f : .5f; const int X = x + ux, Y = y + uy, U = x + wx, V = y + wy;
            if (X >= 0 && Y >= 0 && X < w && Y < h) { ef += e * ic_absf(v - (float)Q[Y * p + X]); nf += e; } if (U >= 0 && V >= 0 && U < w && V < h) { eb += e * ic_absf(v - (float)Q[V * p + U]); nb += e; } }
        if (nf > 1.f && nb > 1.f) { ef /= nf; eb /= nb; m += ic_clampf((eb - ef) / (12.f + .5f * ic_minf(ef, eb)), -.9f, .9f) * (IC_LT_DOUBT > 0.f ? ic_clampf(2.f - ic_minf(ef, eb) * (1.f / IC_LT_DOUBT), 0.f, 1.f) : 1.f); }
        ic_lite_mask(L, bw, bh, s)[(ic_sz)qy * (4 * bw) + qx] = (ic_u8)(255.f * ic_clampf(m, 0.f, 1.f) + .5f);
    }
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
// ... there both frames, smeared along the motion round it and fading from one into the other: soft, and nothing in it that stands out
IC_HD void ic_lite_plain(const ic_u8* A, const ic_u8* B, int p, int w, int h, const ic_sublist* sl, int x0, int y0, float vx, float vy, float* y4, float* c2) {
    const float ax = ic_absf(vx), az = ic_absf(vy), maj = ic_maxf(ax, az), mnr = ic_minf(ax, az), px = (sl->tmax - sl->tmin) * maj; const int vert = az > ax; int N = ic_clampi((int)(px * .3f) + 1, 1, 48), sk = 0; float cu = 0.f;
    // (nearly level or upright: the strips, as below. A smear right across the picture in two dozen samples was a comb)
    if (sl->strips && px >= 6.f) for (int k = IC_STRIPS; k >= 1; k--) { const float b = (float)(1 << k); if (b > .15f * px || b * mnr > 1.5f * maj || !(sl->strips >> (4 * vert + k - 1) & 1)) continue; sk = k; N = ic_clampi((int)(px / b + .999f), 1, 48); break; } for (int j = 0; j < 4; j++) y4[j] = 0.f; c2[0] = c2[1] = 0.f;
    for (int k = 0; k < N; k++) { const float u = 64.f * (float)(k + 1) / (float)N; const int i = ic_clampi((int)u, 0, 63); const float c1 = k == N - 1 ? sl->cum[64] : sl->cum[i] + (sl->cum[i + 1] - sl->cum[i]) * (u - (float)i), W = c1 - cu; cu = c1; if (W <= 0.f) continue;
        const float t = sl->tmin + (sl->tmax - sl->tmin) * ((float)k + .5f) / (float)N;
        for (int s = 0; s < 2; s++) { const float r = s ? 1.f - t : -t, q = W * (s ? t : 1.f - t), dx = r * vx, dy = r * vy; if (q <= 0.f) continue; const ic_u8 *S = s ? B : A, *Z = sk ? (const ic_u8*)(s ? sl->sB : sl->sA)[vert] : 0; float v[4]; if (sk) ic_strip4(Z, p, w, h, vert, sk, x0 + dx, y0 + dy, v); else ic_bilin4(S, p, w, h, x0 + dx, y0 + dy, v, 2); for (int j = 0; j < 4; j++) y4[j] += q * v[j];
            for (int c = 0; c < 2; c++) c2[c] += q * (sk ? ic_stripUV(Z, p, w, h, vert, sk, .5f * (x0 + dx), .5f * (y0 + dy), c) : ic_bilinUV(S + p * h, p, w / 2, h / 2, .5f * (x0 + dx), .5f * (y0 + dy), c)); } }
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
    if (cut || !sl->plan || !sl->lite || sl->lite == ~0ull || sl->sum < 2) return 0.f; const float d = ic_lite_doubt((const short*)sl->lite, bw, bh, 2.f * qx + .5f, 2.f * qy + .5f); if (d <= IC_SMEAR0) return 0.f;
    if (ic_covered(sl, w, qx, qy) || ic_lite_not(w, h, bw, bh, cut, sl, qx, qy, cp)) return 0.f; return ic_minf((d - IC_SMEAR0) * (1.f / (IC_SMEAR1 - IC_SMEAR0)), 1.f);
}
// a quad's place in the sum, and (k) how much of what was put there since stays
IC_HD void ic_quad_get(const float* accY, const float* accUV, int w, int qx, int qy, float* o) { const float *y = accY + (ic_sz)2 * qy * w + 2 * qx, *c = accUV + (ic_sz)qy * w + 2 * qx; o[0] = y[0]; o[1] = y[1]; o[2] = y[w]; o[3] = y[w + 1]; o[4] = c[0]; o[5] = c[1]; }
IC_HD void ic_quad_keep(float* accY, float* accUV, int w, int qx, int qy, const float* o, float k) { float *y = accY + (ic_sz)2 * qy * w + 2 * qx, *c = accUV + (ic_sz)qy * w + 2 * qx; y[0] = o[0] + k * (y[0] - o[0]); y[1] = o[1] + k * (y[1] - o[1]); y[w] = o[2] + k * (y[w] - o[2]); y[w + 1] = o[3] + k * (y[w + 1] - o[3]); c[0] = o[4] + k * (c[0] - o[4]); c[1] = o[5] + k * (c[1] - o[5]); }
// (smear: that share of it. 1, or why not)
IC_HD int ic_lite_quad(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* L, int bw, int bh, int cut, const ic_sublist* sl, float* accY, float* accUV, int qx, int qy, const ic_curpair* cp, bool smear = false) {
    if (ic_covered(sl, w, qx, qy)) return 1; const int no = ic_lite_not(w, h, bw, bh, cut, sl, qx, qy, cp); if (no) return no;
    float ay[4] = {0, 0, 0, 0}, ac[2] = {0, 0}; const int x0 = 2 * qx, y0 = 2 * qy; const ic_u8* Auv = A + p * h; const ic_u8* Buv = B + p * h;
    for (int f = 0; f < 2; f++) { const float wt = f ? sl->w1 : sl->w0; if (wt <= 0.f) continue; const ic_u8* S = f ? B : A; const ic_u8* Suv = f ? Buv : Auv;   // a frame as it is
        for (int i = 0; i < 4; i++) ay[i] += wt * (float)S[ic_clampi(y0 + (i >> 1), 0, h - 1) * p + ic_clampi(x0 + (i & 1), 0, w - 1)]; for (int c = 0; c < 2; c++) ac[c] += wt * (float)Suv[qy * p + x0 + c]; }
    if (sl->sum > 1 && L) {
        const float cx = x0 + .5f, cy = y0 + .5f, tmin = sl->tmin, tmax = sl->tmax; const int kx = ic_clampi(qx >> 2, 0, bw - 1), ky = ic_clampi(qy >> 2, 0, bh - 1); const short* o = L + ((ic_sz)ky * bw + kx) * IC_LT; const bool two = (o[10] & IC_LT_NEAR) != 0;
        float fx = 0.f, fy = 0.f, bx, by;                               // the layer in front, the one behind
        const ic_u8 *MA = ic_lite_mask((short*)L, bw, bh, 0), *MB = ic_lite_mask((short*)L, bw, bh, 1);
        if (two) ic_lite_layers(L, bw, bh, sl, cx, cy, o, kx, ky, &fx, &fy, &bx, &by);
        else { float ux, uy; ic_lite_at(L, bw, bh, cx, cy, 0, &ux, &uy); ic_lite_at(L, bw, bh, cx, cy, 1, &bx, &by); bx = .5f * (ux + bx); by = .5f * (uy + by); }
        const float mb = ic_sqrtf(bx * bx + by * by), mf = two ? ic_sqrtf(fx * fx + fy * fy) : 0.f, mv = ic_maxf(mb, mf), px = (tmax - tmin) * mv;
        if (mv < .25f) { for (int i = 0; i < 4; i++) { const int q = ic_clampi(y0 + (i >> 1), 0, h - 1) * p + ic_clampi(x0 + (i & 1), 0, w - 1); ay[i] += sl->wa * (float)A[q] + sl->wb * (float)B[q]; } for (int c = 0; c < 2; c++) ac[c] += sl->wa * Auv[qy * p + x0 + c] + sl->wb * Buv[qy * p + x0 + c]; }
        else {
            const int ax = sl->sharp > 1 ? ic_absf(by) > ic_absf(bx) : 2;
            int N = ic_clampi((int)(px * (two ? (sl->plan ? .6f : .3f) : .5f)) + 1, 1, sl->plan ? (two ? 48 : 96) : two ? 48 : 64); int sk = 0, sv = 0; ic_campath cq; cq.ok = 0; if (sl->cam && !two && (o[10] & IC_LT_BACK)) ic_cam_path(sl, cx, cy, &cq);
            // along nearly level or upright ways each sample can stand for a stretch (the strips)
            if (!two && sl->strips && px >= 6.f) { const float ax = ic_absf(bx), az = ic_absf(by); const int vert = az > ax; const float maj = vert ? az : ax, mnr = vert ? ax : az;
                for (int k = IC_STRIPS; k >= 1; k--) { const float b = (float)(1 << k); if (b > IC_LT_PART * px || b * mnr > 1.5f * maj || !(sl->strips >> (4 * vert + k - 1) & 1)) continue;
                    sk = k; sv = vert; N = ic_clampi((int)(px / b + .999f), 1, 40); break; } }
            const bool both = sl->plan && !two;
            const float jit = IC_LT_JIT && px > 1.6f * (float)N && !sk ? ic_jit(qx, qy, tmin + (float)sl->n) : .5f, in = 1.f / (float)N; float cu = 0.f, left = 0.f, ly[4] = {0, 0, 0, 0}, lc[2] = {0, 0};
            for (int k = 0; k < N; k++) {
                const float u = 64.f * (float)(k + 1) * in; const int i = ic_clampi((int)u, 0, 63); const float c1 = k == N - 1 ? sl->cum[64] : sl->cum[i] + (sl->cum[i + 1] - sl->cum[i]) * (u - (float)i), W = c1 - cu; cu = c1; if (W <= 0.f) continue;
                const float t = tmin + (tmax - tmin) * ((float)k + jit) * in; int s = t >= .5f; float y4[4], c2[2] = {0, 0}, got = 0.f;
                float yb[4], cb[2] = {0, 0}, kb = 0.f;                   // behind: from the nearer frame, unless what's in front covers it there or it lies outside the picture
                for (int tr = 0; tr < 2; tr++, s ^= 1) {
                    float dx, dy; if (cq.ok) { const float* q = s ? cq.b : cq.a; const float r = s ? 1.f - t : t; dx = r * (q[0] + r * (q[1] + r * q[2])); dy = r * (q[3] + r * (q[4] + r * q[5])); } else { const float r = s ? 1.f - t : -t; dx = r * bx; dy = r * by; }
                    const float X = x0 + dx, Y = y0 + dy; if (X < -.5f || Y < -.5f || X > w - 1.5f || Y > h - 1.5f) continue;
                    const float hh = (float)ic_lite_hid(s ? sl->hidB : sl->hidA, bw, bh, ic_maxf(X, 0.f), ic_maxf(Y, 0.f));   // (rather from where the HUD doesn't hide it)
                    float v4[4]; const ic_u8* Z = sk ? (const ic_u8*)(s ? sl->sB : sl->sA)[sv] : 0; if (sk) ic_strip4(Z, p, w, h, sv, sk, X, Y, v4); else ic_bilin4(s ? B : A, p, w, h, X, Y, v4, ax); float m = 0.f; if (two) m = ic_lite_front(L, s ? MB : MA, bw, bh, X, Y, fx, fy, bx, by);
                    const float e = (1.f - m) * (1.f - (float)hh * (.75f / 64.f));
                    if (both && tr && kb > 0.f) { float d = 0.f; for (int j = 0; j < 4; j++) d += ic_absf(v4[j] - yb[j]); const float k = (s ? t : 1.f - t) * e * ic_clampf(2.f - d * (1.f / 32.f), 0.f, 1.f); if (k > 0.f) { const float z = k / (k + (s ? 1.f - t : t) * kb); for (int j = 0; j < 4; j++) yb[j] += z * (v4[j] - yb[j]); for (int c = 0; c < 2; c++) cb[c] += z * (ic_bilinUV(s ? Buv : Auv, p, w / 2, h / 2, (float)qx + .5f * dx, (float)qy + .5f * dy, c) - cb[c]); } break; }   // (the same thing seen twice: less noise)
                    if (e <= kb) continue; for (int j = 0; j < 4; j++) yb[j] = v4[j]; for (int c = 0; c < 2; c++) cb[c] = sk > 1 ? ic_stripUV(Z, p, w, h, sv, sk - 1, (float)qx + .5f * dx, (float)qy + .5f * dy, c) : ic_bilinUV(s ? Buv : Auv, p, w / 2, h / 2, (float)qx + .5f * dx, (float)qy + .5f * dy, c); kb = e; if (kb >= .6f && !both) break;
                }
                if (two) {                                              // in front: where it is at this moment
                    s = t >= .5f; const float r = s ? 1.f - t : -t, X = x0 + r * fx, Y = y0 + r * fy;
                    if (X >= -.5f && Y >= -.5f && X <= w - 1.5f && Y <= h - 1.5f) { const float m = ic_lite_front(L, s ? MB : MA, bw, bh, X, Y, fx, fy, bx, by);
                        if (m > .02f) { float v4[4]; ic_bilin4(s ? B : A, p, w, h, X, Y, v4, ax); for (int j = 0; j < 4; j++) y4[j] = v4[j]; for (int c = 0; c < 2; c++) c2[c] = ic_bilinUV(s ? Buv : Auv, p, w / 2, h / 2, (float)qx + .5f * r * fx, (float)qy + .5f * r * fy, c); got = m; } }
                }
                if (kb <= 0.f && got <= 0.f) { left += W; continue; }     // (nothing to be had for this moment: the others stand for it)
                if (kb <= 0.f) got = 1.f; if (got <= 0.f) { for (int j = 0; j < 4; j++) ly[j] += W * yb[j]; for (int c = 0; c < 2; c++) lc[c] += W * cb[c]; continue; }
                for (int j = 0; j < 4; j++) ly[j] += W * (kb > 0.f ? yb[j] + got * (y4[j] - yb[j]) : y4[j]); for (int c = 0; c < 2; c++) lc[c] += W * (kb > 0.f ? cb[c] + got * (c2[c] - cb[c]) : c2[c]);
            }
            const float all = sl->cum[64], d0 = sl->plan && !smear ? 0.f : ic_lite_doubt(L, bw, bh, cx, cy, !sl->plan), miss = all > 0.f ? left / all : 0.f, d1 = d0 + (1.f - d0) * (sl->plan ? ic_clampf((d0 - .6f) * 7.f, 0.f, 1.f) : ic_clampf((d0 - .1f) * 2.f, 0.f, 1.f)), d = ic_maxf(d1, ic_clampf(3.f * miss - .5f, 0.f, 1.f));   // (Fast: sooner, rather soft than in pieces)
            if (miss > 0.f && miss < .999f) { const float k = 1.f / (1.f - miss); for (int j = 0; j < 4; j++) ly[j] *= k; lc[0] *= k; lc[1] *= k; }   // (moments that couldn't be had: the others stand for them ...)
            if (d > .02f) { float v4[4], c2[2]; const bool f = IC_LT_PLF && two && mf > mb; float ux = f ? fx : bx, uy = f ? fy : by; const float g = ic_minf(d0 * (1.f / .3f), 1.f); if (g > 0.f) { float rx, ry; ic_lite_calm(L, bw, bh, cx, cy, &rx, &ry); ux += g * (rx - ux); uy += g * (ry - uy); }
                ic_lite_plain(A, B, p, w, h, sl, x0, y0, ux, uy, v4, c2); for (int j = 0; j < 4; j++) ly[j] += d * (v4[j] - ly[j]); for (int c = 0; c < 2; c++) lc[c] += d * (c2[c] - lc[c]); }   // (... few of them, or nothing known here: plainly)
            for (int j = 0; j < 4; j++) ay[j] += ly[j]; ac[0] += lc[0]; ac[1] += lc[1];
        }
    }
#ifdef IC_LITE_DBG
    if (L && !(sl->w0 > 0.f || sl->w1 > 0.f)) { const short* o = L + ((ic_sz)ic_clampi(qy >> 2, 0, bh - 1) * bw + ic_clampi(qx >> 2, 0, bw - 1)) * IC_LT; if (!(o[10] & IC_LT_BACK)) ac[1] += 50.f * sl->cum[64]; if (o[10] & IC_LT_NEAR) ac[0] += 50.f * sl->cum[64]; }
#endif
    for (int i = 0; i < 4; i++) { const int x = x0 + (i & 1), y = y0 + (i >> 1); if (x < w && y < h) accY[y * w + x] += ay[i]; } accUV[qy * w + x0] += ac[0]; accUV[qy * w + x0 + 1] += ac[1]; return 1;
}
