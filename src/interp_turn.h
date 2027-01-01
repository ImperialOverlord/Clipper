// interp_turn.h - how the view as a whole went from one frame to the next, however far. The search by blocks (ic_me_block) looks near where things were before; a flick of the
// mouse moves the picture by a third of its width within one frame and bends it on the way, and no block finds that by itself - such frames came out sharp in the middle of a
// blurred turn. Here the two pictures, a few dozen pixels wide, are laid over each other at some thousands of turns and shifts, the best is settled in a few rounds, and
// every block gets it as one more place to look. A turn: (u, v) how far the middle goes (picture widths), k one over the focal length (widths; 0 nearly: a plain shift), r the roll.
#pragma once
#define IC_TURN_U 40                                       // places tried to either side, and up and down
#define IC_TURN_V 17
#define IC_TURN_K 2
#define IC_TURN_N ((2 * IC_TURN_U + 1) * (2 * IC_TURN_V + 1) * IC_TURN_K)
#define IC_TURN_SPAN .68f                                  // ... as far as this
#ifndef IC_TURN_GAIN
#define IC_TURN_GAIN .8f                                 // taken if it lays them over each other this much better than none does
#endif
#define IC_TURN_NR 81
#define IC_TURN_ROUNDS 5
#define IC_THING_OK 23.f
#define IC_THING_FINE 4
#define IC_WAYS 3                                          // the view's, and up to two things'
#define IC_TURN_FL 32                                      // the state, floats: u v k r | cost, cost standing still, found, - | A -> B (9), B -> A (9), in pixels of the full picture
#define IC_TURN_BYTES (4 * IC_TURN_FL + 16)                // ... and the best of the round so far (two whole numbers)
// the small picture: a pixel is the mean of 64 places spread over its share of the frame
#ifndef IC_PIC_W
#define IC_PIC_W 128
#endif
IC_HD int ic_small_h(int W, int H) { return ic_clampi((IC_PIC_W * H + W / 2) / W, 12, 128); }
IC_HD void ic_small_px(const ic_u8* S, int p, int W, int H, ic_u8* D, int w, int h, int x, int y) {
    int s = 0; for (int j = 0; j < 8; j++) for (int i = 0; i < 8; i++) s += S[(ic_sz)(((8 * y + j) * 2 + 1) * H / (16 * h)) * p + ((8 * x + i) * 2 + 1) * W / (16 * w)]; D[y * w + x] = (ic_u8)((s + 32) >> 6);
}
// the 3x3 that takes a place of one picture (from its middle, in widths) to the other
IC_HD void ic_turn_mat(const float* q, int back, float* m) {
    const float k = ic_maxf(q[2], .05f), f = 1.f / k, a = q[0] * k, b = q[1] * k, ca = 1.f / ic_sqrtf(1.f + a * a), sa = a * ca, cb = 1.f / ic_sqrtf(1.f + b * b), sb = b * cb, cr = 1.f / ic_sqrtf(1.f + q[3] * q[3]), sr = q[3] * cr;
    // roll, then up or down, then round
    const float r00 = ca * cr - sa * sb * sr, r01 = -ca * sr - sa * sb * cr, r02 = sa * cb, r10 = cb * sr, r11 = cb * cr, r12 = sb, r20 = -sa * cr - ca * sb * sr, r21 = sa * sr - ca * sb * cr, r22 = ca * cb;
    if (!back) { m[0] = r00; m[1] = r01; m[2] = f * r02; m[3] = r10; m[4] = r11; m[5] = f * r12; m[6] = k * r20; m[7] = k * r21; m[8] = r22; }
    else { m[0] = r00; m[1] = r10; m[2] = f * r20; m[3] = r01; m[4] = r11; m[5] = f * r21; m[6] = k * r02; m[7] = k * r12; m[8] = r22; }
}
// how different the two are laid over each other so (levels), and what of A is covered
IC_HD float ic_turn_cost(const ic_u8* A, const ic_u8* B, int w, int h, const float* q, int st, float* part) {
    float m[9]; ic_turn_mat(q, 0, m); const float in = 1.f / (float)w, cx = .5f * (float)(w - 1), cy = .5f * (float)(h - 1); float e = 0.f; int n = 0, all = 0;
    for (int y = st >> 1; y < h; y += st) for (int x = (st >> 1) + ((y / st) & 1) * (st >> 1); x < w; x += st) {
        all++; const float X = ((float)x - cx) * in, Y = ((float)y - cy) * in, z = m[6] * X + m[7] * Y + m[8]; if (z < .2f) continue;
        const float u = (m[0] * X + m[1] * Y + m[2]) / z * (float)w + cx, v = (m[3] * X + m[4] * Y + m[5]) / z * (float)w + cy; if (u < 0.f || v < 0.f || u > (float)(w - 1) || v > (float)(h - 1)) continue;
        const int i = ic_min2((int)u, w - 2), j = ic_min2((int)v, h - 2); const float fx = u - (float)i, fy = v - (float)j; const ic_u8* b = B + j * w + i;
        const float t = (float)b[0] + ((float)b[1] - (float)b[0]) * fx, s = (float)b[w] + ((float)b[w + 1] - (float)b[w]) * fx; e += ic_minf(ic_absf(t + (s - t) * fy - (float)A[y * w + x]), 48.f); n++; }
    *part = (float)n / (float)ic_max2(all, 1); return *part < .3f ? 250.f : e / (float)n;
}
// try number i of a round (0: everywhere; then round the best so far)
IC_HD void ic_turn_try(const float* S, int round, int i, float* q) {
    if (!round) { const int nu = 2 * IC_TURN_U + 1, nv = 2 * IC_TURN_V + 1; q[0] = (float)(i % nu - IC_TURN_U) * (IC_TURN_SPAN / IC_TURN_U); q[1] = (float)(i / nu % nv - IC_TURN_V) * (IC_TURN_SPAN / IC_TURN_U); q[2] = i / (nu * nv) ? 2.2f : .2f; q[3] = 0.f; return; }
    float d = IC_TURN_SPAN / IC_TURN_U; for (int k = 0; k < round; k++) d *= .55f;
    q[0] = S[0] + d * (float)(i % 3 - 1); q[1] = S[1] + d * (float)(i / 3 % 3 - 1); q[2] = ic_clampf(S[2] + (float)(i / 9 % 3 - 1) * (round < 3 ? .5f : .2f), .05f, 3.4f); q[3] = S[3] + (float)(i / 27 - 1) * 2.f * d;
}
// one try: the best of all of them ends up in key (the cheapest; of equals the first)
IC_HD void ic_turn_scan(const ic_u8* A, const ic_u8* B, int w, int h, float* S, int round, int i) {
    unsigned* key = (unsigned*)(S + IC_TURN_FL); float q[4], part; ic_turn_try(S, round, i, q); const bool zero = !round && q[0] == 0.f && q[1] == 0.f && q[2] < 1.f; if (round && !(S[6] > 0.f)) return;
    const float c = ic_turn_cost(A, B, w, h, q, round > 2 ? 2 : 4, &part), all = c + 6.f * (1.f - part); if (zero) S[5] = c;
    const int z = ic_clampi((int)(all * 1024.f), 0, 262143); IC_ATOM_MAX(key, (unsigned)(65535 - ic_min2(z >> 2, 65535)) << 16 | (unsigned)(65535 - i));
}
// ... taken, and at the end written down for the blocks
IC_HD void ic_thing_try(const float* S, int round, int i, float* q);
IC_HD void ic_turn_pick(float* S, int round, int W, int H, int thing) {
    unsigned* key = (unsigned*)(S + IC_TURN_FL); if (round && !(S[6] > 0.f)) { *key = 0; return; }
    if (*key) { float q[4]; const int i = 65535 - (int)(*key & 65535u); if (thing) ic_thing_try(S, round, i, q); else ic_turn_try(S, round, i, q); for (int k = 0; k < 4; k++) S[k] = q[k]; { const float c = (float)(65535u - (*key >> 16)) * (1.f / 256.f); if (round <= IC_TURN_ROUNDS) S[4] = c; else S[7] = c * (1.f / 9.f); } } *key = 0;
    if (!round) S[6] = thing ? (S[4] < 23.8f ? 1.f : 0.f) : S[4] < IC_TURN_GAIN * S[5] && (S[0] != 0.f || S[1] != 0.f) ? 1.f : 0.f;
    if (round < IC_TURN_ROUNDS) return; if (thing && S[4] >= IC_THING_OK) S[6] = 0.f; if (thing && round < IC_TURN_ROUNDS + IC_THING_FINE) return;
    for (int b = 0; b < 2; b++) { float m[9]; ic_turn_mat(S, b, m); float* o = S + 8 + 9 * b; const float s = (float)W, cx = .5f * (float)(W - 1), cy = .5f * (float)(H - 1);   // out of the middle and widths: T S m S^-1 T^-1
        const float a2 = m[2] * s - m[0] * cx - m[1] * cy, b2 = m[5] * s - m[3] * cx - m[4] * cy, g = m[6] / s, i = m[7] / s, c2 = m[8] - g * cx - i * cy;
        o[0] = m[0] + cx * g; o[1] = m[1] + cx * i; o[2] = a2 + cx * c2; o[3] = m[3] + cy * g; o[4] = m[4] + cy * i; o[5] = b2 + cy * c2; o[6] = g; o[7] = i; o[8] = c2; }
}
// where the turn takes the middle of a block of a picture 2^ls times smaller (back: from B to A), in its pixels. false: there is none
IC_HD bool ic_turn_at(const float* S, int back, int ls, int bx, int by, int* vx, int* vy) {
    if (!S || !(S[6] > 0.f)) return false; const float* m = S + (back ? 17 : 8); const float s = (float)(1 << ls), X = (8.f * bx + 4.f) * s - .5f, Y = (8.f * by + 4.f) * s - .5f, z = m[6] * X + m[7] * Y + m[8]; if (z < .1f) return false;
    *vx = (int)ic_floorf(((m[0] * X + m[1] * Y + m[2]) / z - X) / s + .5f); *vy = (int)ic_floorf(((m[3] * X + m[4] * Y + m[5]) / z - Y) / s + .5f); return true;
}
// ---- the thing in front. What the view's way leaves over is for the most part one thing: the weapon that is drawn or put away, a knife that spins past - turning by dozens of degrees
// and going a third of the picture within one frame, where no 8x8 block looks like itself any more. The places left over in A (L: x | y << 8 | level << 16 | weight << 24, of
// the small picture) are laid over B at some thousands of shifts and turns (round the picture's middle; k stays 0) and ought to come down where something is left over in B too (WB)
#define IC_THING_U 25
#define IC_THING_V 18
#define IC_THING_R 8
#define IC_THING_N ((2 * IC_THING_U + 1) * (2 * IC_THING_V + 1) * (2 * IC_THING_R + 1) + 1)   // (and the way it went last)
#define IC_THING_NR 27
#define IC_THING_FEW 160                                   // ... looked at in the first round
#define IC_THING_MAX 640                                   // places
#define IC_THING_STEP .024f
IC_HD float ic_thing_tan(int i) { const float a = (float)ic_absi(i), t = a * (.12f + a * a * (.00050f + a * a * .0000032f)); return i < 0 ? -t : t; }   // (tangents of steps of .12)
// (S[31]: how far apart the places are, 1 at 30 frames a second and less - nothing goes a third of the picture in a hundredth of a second)
IC_HD void ic_thing_try(const float* S, int round, int i, float* q) {
    q[2] = .05f; if (!round && i == IC_THING_N - 1) { q[0] = S[0]; q[1] = S[1]; q[3] = S[3]; return; } if (!round) { const int nu = 2 * IC_THING_U + 1, nv = 2 * IC_THING_V + 1; q[0] = (float)(i % nu - IC_THING_U) * IC_THING_STEP * S[31]; q[1] = (float)(i / nu % nv - IC_THING_V) * IC_THING_STEP * S[31]; q[3] = S[31] < 1.f ? S[31] * .12f * (float)(i / (nu * nv) - IC_THING_R) : ic_thing_tan(i / (nu * nv) - IC_THING_R); return; }
    float d = IC_THING_STEP * S[31]; for (int k = 0; k < round; k++) d *= .55f;
    q[0] = S[0] + d * (float)(i % 3 - 1); q[1] = S[1] + d * (float)(i / 3 % 3 - 1); q[3] = S[3] + (float)(i / 9 - 1) * 4.6f * d;
}
IC_HD float ic_thing_cost(const unsigned* L, int n, const ic_u8* B, const ic_u8* WB, int w, int h, const float* q, int st) {
    float m[9], e = 0.f, all = 0.f; ic_turn_mat(q, 0, m); const float in = 1.f / (float)w, cx = .5f * (float)(w - 1), cy = .5f * (float)(h - 1);
    for (int k = 0; k < n; k += st) { const unsigned l = L[k]; const float wt = (float)(l >> 24), X = ((float)(l & 255u) - cx) * in, Y = ((float)(l >> 8 & 255u) - cy) * in, z = m[6] * X + m[7] * Y + m[8]; all += wt; if (z < .2f) { e += wt * 30.f; continue; }
        const float u = (m[0] * X + m[1] * Y + m[2]) / z * (float)w + cx, v = (m[3] * X + m[4] * Y + m[5]) / z * (float)w + cy; if (u < 0.f || v < 0.f || u > (float)(w - 1) || v > (float)(h - 1)) { e += wt * 26.f; continue; }   // (gone from the picture: may be)
        const int i = ic_min2((int)u, w - 2), j = ic_min2((int)v, h - 2); const float fx = u - (float)i, fy = v - (float)j; const ic_u8* b = B + j * w + i;
        const float t = (float)b[0] + ((float)b[1] - (float)b[0]) * fx, s = (float)b[w] + ((float)b[w + 1] - (float)b[w]) * fx; e += wt * (WB[(int)(v + .5f) * w + (int)(u + .5f)] ? ic_minf(1.5f * ic_absf(t + (s - t) * fy - (float)(l >> 16 & 255u)), 26.f) : 26.f); }
    return e / ic_maxf(all, 1.f);
}
// ... and settled in the frames themselves (rounds after the small picture's), four places for each of its pixels
IC_HD void ic_thing_fine(const unsigned* L, int n, const ic_u8* A, const ic_u8* B, int p, int W, int H, int w, int h, float* S, int round, int i) {
    if (!(S[6] > 0.f)) return; unsigned* key = (unsigned*)(S + IC_TURN_FL); float q[4], m[9], e = 0.f, all = 0.f; ic_thing_try(S, round, i, q); ic_turn_mat(q, 0, m); const float in = 1.f / (float)W, cx = .5f * (float)(W - 1), cy = .5f * (float)(H - 1), cw = (float)W / (float)w, ch = (float)H / (float)h;
    for (int k = 0; k < n; k++) { const unsigned l = L[k]; const float wt = (float)(l >> 24); for (int j = 0; j < 4; j++) { const int x = (int)(((float)(l & 255u) + ((j & 1) ? .75f : .25f)) * cw), y = (int)(((float)(l >> 8 & 255u) + ((j >> 1) ? .75f : .25f)) * ch); if (x >= W || y >= H) continue; all += wt;
        const float X = ((float)x - cx) * in, Y = ((float)y - cy) * in, z = m[6] * X + m[7] * Y + m[8], u = (m[0] * X + m[1] * Y + m[2]) / z * (float)W + cx, v = (m[3] * X + m[4] * Y + m[5]) / z * (float)W + cy; if (!(z > .2f) || u < 0.f || v < 0.f || u > (float)(W - 1) || v > (float)(H - 1)) { e += wt * 9.f; continue; }
        e += wt * ic_minf(ic_absf(ic_bilin(B, p, W, H, u, v) - (float)A[(ic_sz)y * p + x]), 9.f); } }
    const int z = ic_clampi((int)(e / ic_maxf(all, 1.f) * 1024.f), 0, 262143); IC_ATOM_MAX(key, (unsigned)(65535 - ic_min2(z >> 2, 65535)) << 16 | (unsigned)(65535 - i));
}
IC_HD void ic_thing_scan(const unsigned* L, int n, const ic_u8* B, const ic_u8* WB, int w, int h, float* S, int round, int i) {
    unsigned* key = (unsigned*)(S + IC_TURN_FL); float q[4]; ic_thing_try(S, round, i, q); if (round && !(S[6] > 0.f)) return; const float c = ic_thing_cost(L, n, B, WB, w, h, q, round ? 1 : ic_max2(1, n / IC_THING_FEW)) + ic_absf(q[0]) + ic_absf(q[1]) + ic_absf(q[3]);
    const int z = ic_clampi((int)(c * 1024.f), 0, 262143); IC_ATOM_MAX(key, (unsigned)(65535 - ic_min2(z >> 2, 65535)) << 16 | (unsigned)(65535 - i));
}
