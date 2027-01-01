#pragma once
// Work that only a few places of the picture need, done by threads that all have some. A graphics card runs its threads 32 or 64 at a time and
// all of them wait for the slowest: a kernel that looks at every pixel and has something to do at one in twenty costs nearly as much as if it
// had something to do everywhere. So these kernels run twice: ic_*_sift goes over all of it, settles what's settled at a glance and writes the
// rest on a list (L: how many, then which); ic_*_item then does one entry of it, the full way. What comes out is the same to the bit, in
// whichever order the list is: every entry writes only its own pixels.

#ifndef IC_ATOM_INC
#define IC_ATOM_INC(p) __sync_fetch_and_add((p), 1u)
#endif
#define IC_SIFT_T 65536                                      // threads over a list (256 x 256); each takes every 65536th entry
IC_HD void ic_put(unsigned* L, unsigned v) { L[1 + IC_ATOM_INC(L)] = v; }

IC_HD void ic_me_sift(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* par, int pbw, int pbh, short* out, int bw, int R, int lambda, const short* tf, int tbw, int tbh, int ls, float ts, int still, const ic_u8* ovl, const float* turn, int back, unsigned* L, int bx, int by) {
    if (!ic_me_block(A, B, p, w, h, par, pbw, pbh, out, bw, bx, by, R, lambda, tf, tbw, tbh, ls, ts, still, ovl, turn, back, 1)) ic_put(L, (unsigned)(by * bw + bx)); }
IC_HD void ic_me_item(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* par, int pbw, int pbh, short* out, int bw, int R, int lambda, const short* tf, int tbw, int tbh, int ls, float ts, int still, const ic_u8* ovl, const float* turn, int back, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + i]; ic_me_block(A, B, p, w, h, par, pbw, pbh, out, bw, o % bw, o / bw, R, lambda, tf, tbw, tbh, ls, ts, still, ovl, turn, back, 0); } }

IC_HD void ic_ovl_count_sift(const ic_u8* A, const ic_u8* B, int p, int w, int h, int bw, ic_u8* C, unsigned* L, int ox, int y) {
    const ic_sz N = (ic_sz)w * h;
    for (int x = 8 * ox; x < 8 * ox + 8 && x < w; x++) {
        const ic_sz o = (ic_sz)y * w + x; if (C[o] || C[N + o] > 100) { ic_put(L, (unsigned)o); continue; }   // (something's known of it)
        const int d = ic_absi((int)A[y * p + x] - (int)B[y * p + x]), moving = (ic_ovl_ctx(C, w, h) + 3 * ((y >> 3) * bw + (x >> 3)))[2];
        if (moving && (d <= IC_OVL_SAME || ic_ovl_centre(w, h, x, y))) { ic_put(L, (unsigned)o); continue; }
        C[ic_ovl_off_ref(w, h) + o] = B[y * p + x]; C[2 * N + o] = (ic_u8)(!moving && d <= IC_OVL_SAME ? 1 : 0);
    }
}
IC_HD void ic_ovl_count_item(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, int bw, int bh, ic_u8* C, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + i]; ic_ovl_count(A, B, p, w, h, fab, bw, bh, C, o % w, o / w); } }

IC_HD void ic_hud_edge_sift(const ic_u8* A, const ic_u8* B, int p, int w, int h, ic_u8* C, unsigned* L, int ox, int y) {
    const int x0 = 8 * ox; const ic_u8* T = (const ic_u8*)ic_hud_g(C, w, h) + 2 * (ic_sz)w * h + (ic_sz)y * w; const bool in = x0 >= 8 && x0 + 16 <= w && y > 0 && y + 1 < h; ic_win8 a, b; bool have = false; if (in) ic_win_at(&b, B, p, x0, y);
    for (int x = x0; x < x0 + 8 && x < w; x++) {
        if (T[x] != 0) { ic_put(L, (unsigned)((ic_sz)y * w + x)); continue; }
        int ax, ay, bx, by; if (in) ic_win_grad(&b, x - x0, &bx, &by); else ic_hud_grad(B, p, w, h, x, y, &bx, &by); if (bx * bx + by * by < IC_HUD_G * IC_HUD_G) continue;
        if (in) { if (!have) { ic_win_at(&a, A, p, x0, y); have = true; } ic_win_grad(&a, x - x0, &ax, &ay); } else ic_hud_grad(A, p, w, h, x, y, &ax, &ay);
        if (ic_hud_same(ax, ay, bx, by)) ic_put(L, (unsigned)((ic_sz)y * w + x));
    }
}
IC_HD void ic_hud_edge_item(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, int bw, int bh, ic_u8* C, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + i], x = o % w, y = o / w; int ax, ay, bx, by; ic_hud_grad(B, p, w, h, x, y, &bx, &by); ic_hud_grad(A, p, w, h, x, y, &ax, &ay); ic_hud_edge_px(A, B, p, w, h, fab, bw, bh, C, x, y, ax, ay, bx, by); } }

IC_HD void ic_hud_line_sift(int w, int h, const ic_u8* C, unsigned* L, int ox, int y) {
    const ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + 8 * ox; const ic_u8 *T = (const ic_u8*)ic_hud_g((ic_u8*)C, w, h) + 2 * N, *Q = C + 2 * N; if (!(w & 7) && !ic_ld8(T + o)) return;
    for (int i = 0; i < 8 && 8 * ox + i < w; i++) if (T[o + i] >= 1 && T[o + i] <= IC_HUD_T && !(Q[o + i] & 128)) ic_put(L, (unsigned)(o + i));
}
IC_HD void ic_hud_line_item(const ic_u8* B, int p, int w, int h, ic_u8* C, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + i]; ic_hud_line_px(B, p, w, h, C, o % w, o / w); } }

IC_HD void ic_ovl_mask_sift(ic_u8* C, const short* fab, int bw, int bh, int w, int h, unsigned* L, int ox, int y) {
    if (ic_ovl_mask_none(C, fab, bw, bh, w, h, ox, y)) return; for (int x = 8 * ox; x < 8 * ox + 8 && x < w; x++) ic_put(L, (unsigned)((ic_sz)y * w + x)); }
IC_HD void ic_ovl_mask_item(ic_u8* C, const short* fab, int bw, int bh, int w, int h, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + i]; ic_ovl_mask_px(C, fab, bw, bh, w, h, o % w, o / w); } }

IC_HD void ic_ovl_fill_sift(const ic_u8* C, int w, int h, unsigned* L, int ox, int y) {
    const int tw = ic_ovl_tw(w), th = ic_ovl_th(h); if (!ic_ovl_pflags((ic_u8*)C, w, h)[ic_clampi(y >> 5, 0, th - 1) * tw + ic_clampi(ox >> 2, 0, tw - 1)]) return;
    const ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + 8 * ox; for (int i = 0; i < 8 && 8 * ox + i < w; i++) if ((C[2 * N + o + i] & 1) && C[N + o + i] < 100) ic_put(L, (unsigned)(o + i));
}
IC_HD void ic_ovl_fill_item(const ic_u8* C, ic_u8* M, const ic_u8* A, const ic_u8* B, int p, int w, int h, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + i]; ic_ovl_fill_px(C, M, A, B, p, w, h, o % w, o / w); } }

IC_HD void ic_ovl_commit_sift(ic_u8* C, const short* fab, int bw, int bh, int w, int h, unsigned* L, int ox, int y) {
    if (ic_ovl_commit_none(C, fab, bw, bh, w, h, ox, y)) return; const ic_sz N = (ic_sz)w * h, o = (ic_sz)y * w + 8 * ox; const ic_u8* M = ic_ovl_mask(fab, bw, bh) + o;
    for (int i = 0; i < 8 && 8 * ox + i < w; i++) { if (M[i] || (C[2 * N + o + i] & 1)) ic_put(L, (unsigned)(o + i)); else C[N + o + i] = 0; }
}
IC_HD void ic_ovl_commit_item(ic_u8* C, const short* fab, int bw, int bh, int w, int h, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + i]; ic_ovl_commit_px(C, fab, bw, bh, w, h, o % w, o / w); } }

IC_HD void ic_hud_back_sift(short* fq, const short* fn, int w, int h, int bw, int bh, unsigned* L, int ox, int y) {
    const int x0 = 8 * ox; if (!ic_ovl_flags(fn, bw, bh, w, h)[(y >> 5) * ic_ovl_tw(w) + (x0 >> 5)]) return; const ic_sz o = (ic_sz)y * w + x0; const ic_u8 *n = ic_ovl_mask(fn, bw, bh) + o, *m = ic_ovl_mask(fq, bw, bh) + o;
    for (int i = 0; i < 8 && x0 + i < w; i++) if (n[i] >= 251 && m[i] < 251) ic_put(L, (unsigned)(o + i));
}
IC_HD void ic_hud_back_item(const ic_u8* A, const ic_u8* B, short* fq, const short* fn, int p, int w, int h, int bw, int bh, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + i]; ic_hud_back_px(A, B, fq, fn, p, w, h, bw, bh, o % w, o / w); } }

IC_HD void ic_ovl_hold_sift(const ic_u8* N, const ic_hold* q, int p, int w, int h, int bw, int bh, ic_u8* H, unsigned* L, int ox, int y) {
    const int x0 = 8 * ox, still = q->still && q->n >= 3, t = ic_clampi(y >> 5, 0, ic_ovl_th(h) - 1) * ic_ovl_tw(w) + (x0 >> 5); const ic_sz o = (ic_sz)y * w + x0; unsigned long long any = 0, k = 0x0101010101010101ull;
    for (int i = 0; i < q->n; i++) { const short* f = (const short*)q->f[i]; if (!f || !ic_ovl_flags(f, bw, bh, w, h)[t]) continue; const ic_u8* m = ic_ovl_mask(f, bw, bh) + o; if (!(w & 7)) any |= ic_over8(ic_ld8(m), 2); else for (int j = 0; j < 8 && x0 + j < w; j++) if (m[j] >= 3) any |= 0x80ull << 8 * j; }
    (void)k; for (int j = 0; j < 8 && x0 + j < w; j++) {
        if (!(any >> 8 * j & 0x80) && !(still && ic_hold_off(q, 0, q->n, y * p + x0 + j, (ic_sz)p * h + (ic_sz)(y >> 1) * p + ((x0 + j) & ~1)) >= 16)) H[o + j] = 0; else ic_put(L, (unsigned)(o + j)); }
}
IC_HD void ic_ovl_hold_item(const ic_u8* N, const ic_hold* q, int p, int w, int h, int bw, int bh, ic_u8* H, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + i]; ic_ovl_hold_px(N, q, p, w, h, bw, bh, H, o % w, o / w); } }

IC_HD void ic_ovl_sharp_sift(const ic_u8* H, const ic_u8* R, int w, int h, unsigned* L, int ox, int qy) {
    const int y0 = 2 * qy, W4 = ic_ovl_b4w(w); for (int qx = 4 * ox; qx < 4 * ox + 4 && qx < w / 2; qx++) { const ic_u8* a = H + (ic_sz)y0 * w + 2 * qx; if (a[0] | a[1] | a[w] | a[w + 1] | (R ? R[(ic_sz)(y0 >> 2) * W4 + (qx >> 1)] : 0)) ic_put(L, (unsigned)(qy * (w / 2) + qx)); } }
IC_HD void ic_ovl_sharp_item(float* accY, float* accUV, const ic_u8* F, const ic_u8* P, const ic_u8* H, const ic_u8* R, const short* f0, const short* f1, int p, int w, int h, int bw, int bh, int lin, int dbg, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + i]; ic_ovl_sharp_quad(accY, accUV, F, P, H, R, f0, f1, p, w, h, bw, bh, lin, dbg, o % (w / 2), o / (w / 2)); } }

IC_HD void ic_hud_vec_sift(const short* f, const ic_u8* V, int w, int h, int bw, int bh, short* out, unsigned* L, int bx, int by) {
    short* v = out + 2 * (by * bw + bx); v[0] = IC_HUD_NOVEC; v[1] = 0; bool any = false;
    if (V) { if (!(w & 7) && 8 * bx + 8 <= w && 8 * by + 8 <= h) { const unsigned long long k = 0x0101010101010101ull; for (int j = 0; j < 8; j++) { const unsigned long long m = ic_ld8(V + (ic_sz)(8 * by + j) * w + 8 * bx); any = any || ((m - k) & ~m & 0x80 * k); } }
        else for (int y = 8 * by; y < 8 * by + 8 && y < h && !any; y++) for (int x = 8 * bx; x < 8 * bx + 8 && x < w; x++) any = any || !V[(ic_sz)y * w + x]; }
    else any = ic_ovl_flags(f, bw, bh, w, h)[(by >> 2) * ic_ovl_tw(w) + (bx >> 2)] != 0;
    if (any) ic_put(L, (unsigned)(by * bw + bx));
}
IC_HD void ic_hud_vec_item(const ic_u8* S, const ic_u8* O, const short* f, const ic_u8* V, int sg, int p, int w, int h, int bw, int bh, short* out, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + i]; ic_hud_vec_block(S, O, f, V, sg, p, w, h, bw, bh, out, o % bw, o / bw); } }

IC_HD void ic_hud_see_sift(const short* f0, const short* f1, const ic_u8* R, int w, int h, int bw, int bh, ic_u8* V, unsigned* L, int x4, int y) {
    const int x0 = 4 * x4, tw = ic_ovl_tw(w), t = (y >> 5) * tw + (x0 >> 5), cell = R ? R[(y >> 2) * ic_ovl_b4w(w) + x4] : 0; ic_u8* o = V + (ic_sz)y * w + x0; bool need = cell != 0;
    if (!cell) for (int s = 0; s < 2 && !need; s++) { const short* f = s ? f1 : f0; if (!f || !ic_ovl_flags(f, bw, bh, w, h)[t]) continue; const ic_u8* m = ic_ovl_mask(f, bw, bh) + (ic_sz)y * w + x0; for (int i = 0; i < 4 && x0 + i < w; i++) need = need || m[i] >= 3; }
    if (need) ic_put(L, (unsigned)((ic_sz)y * w + x0)); else for (int i = 0; i < 4 && x0 + i < w; i++) o[i] = 1;   // (no panel here and no edge: picture)
}
IC_HD void ic_hud_see_item(const ic_u8* S, const short* f0, const short* f1, const ic_u8* R, int p, int w, int h, int bw, int bh, ic_u8* V, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + i]; ic_hud_see_word(S, f0, f1, R, p, w, h, bw, bh, V, (o % w) >> 2, o / w); } }

IC_HD void ic_hud_plate_sift(const ic_u8* S, ic_u8* D, const ic_u8* V, int p, int w, int h, unsigned* L, int ox, int qy) {
    if (ic_hud_plate_all(S, D, V, p, w, h, ox, qy)) return;
    for (int qx = 4 * ox; qx < 4 * ox + 4 && qx < w / 2; qx++) { const int x0 = 2 * qx, y0 = 2 * qy; int all = y0 + 1 < h; if (all) { const ic_u8* z = V + (ic_sz)y0 * w + x0; all = z[0] == 1 && z[1] == 1 && z[w] == 1 && z[w + 1] == 1; }
        if (!all) { ic_put(L, (unsigned)(qy * (w / 2) + qx)); continue; }
        for (int i = 0; i < 4; i++) { const ic_sz a = (ic_sz)(y0 + (i >> 1)) * p + x0 + (i & 1); D[a] = S[a]; } const ic_sz c = (ic_sz)(h + qy) * p + x0; D[c] = S[c]; D[c + 1] = S[c + 1]; }
}
IC_HD void ic_hud_plate_item(const ic_u8* S, ic_u8* D, const ic_u8* V, const ic_u8* O0, const ic_u8* O1, const short* V0, const short* V1, const ic_u8* R, int how, int p, int w, int h, int bw, int bh, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + i]; ic_hud_plate_quad(S, D, V, O0, O1, V0, V1, R, how, p, w, h, bw, bh, o % (w / 2), o / (w / 2)); } }

IC_HD void ic_lite_own_sift(int bw, int bh, short* W, int pass, unsigned* L, int bx, int by) { if (!ic_lite_own_easy(bw, bh, W, pass, bx, by)) ic_put(L, (unsigned)(by * bw + bx)); }
IC_HD void ic_lite_own_item(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, const ic_sublist* sl, short* W, int pass, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + i]; ic_lite_own(A, B, p, w, h, fab, fba, bw, bh, sl, W, pass, o % bw, o / bw); } }

IC_HD void ic_lite_mask_sift(int w, int h, const short* W, int bw, int bh, unsigned* L, int qx, int qy) {
    const short* o = W + ((ic_sz)ic_clampi(qy >> 2, 0, bh - 1) * bw + ic_clampi(qx >> 2, 0, bw - 1)) * IC_LT; if ((o[14] & 15) || (o[10] & IC_LT_NEAR)) ic_put(L, (unsigned)(qy * (w / 2) + qx)); }
IC_HD void ic_lite_mask_item(const ic_u8* A, const ic_u8* B, int p, int w, int h, short* W, int bw, int bh, const ic_sublist* sl, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + i]; ic_lite_mask_quad(A, B, p, w, h, W, bw, bh, sl, o % (w / 2), o / (w / 2)); } }

IC_HD void ic_lite_clean_item(const ic_u8* A, const ic_u8* B, int p, int w, int h, short* W, int bw, int bh, const ic_sublist* sl, int pass, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + i]; ic_lite_clean_quad(A, B, p, w, h, W, bw, bh, sl, pass, o % (w / 2), o / (w / 2)); } }

// (four words an entry: the quad, its share, its motion)
IC_HD void ic_put4(unsigned* L, unsigned q, const float* f) { const unsigned i = 1 + 4 * IC_ATOM_INC(L); L[i] = q; ((float*)L)[i + 1] = f[0]; ((float*)L)[i + 2] = f[1]; ((float*)L)[i + 3] = f[2]; }
IC_HD void ic_lite_soft_item(const ic_u8* A, const ic_u8* B, int p, int w, int h, int bw, int bh, const ic_sublist* sl, float* accY, float* accUV, const unsigned* L, int t) {
    for (unsigned i = (unsigned)t; i < L[0]; i += IC_SIFT_T) { const int o = (int)L[1 + 4 * i]; float f[3]; for (int k = 0; k < 3; k++) f[k] = ((const float*)L)[2 + 4 * i + k]; ic_lite_soft(A, B, p, w, h, bw, bh, sl, accY, accUV, o % (w / 2), o / (w / 2), f); } }
