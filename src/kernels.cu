// kernels.cu - CUDA kernels for frame interpolation / Blur blending. Compiled to PTX at build time (clang, no CUDA toolkit),
// embedded in the exe, JIT-compiled by the NVIDIA driver at runtime.
#define __global__ __attribute__((global))
#define __device__ __attribute__((device))
#if defined(__AMDGCN__)
static __device__ __attribute__((always_inline)) void ic_atom_max(unsigned* p, unsigned v) { __atomic_fetch_max(p, v, __ATOMIC_RELAXED); }
#else
static __device__ __attribute__((always_inline)) void ic_atom_max(unsigned* p, unsigned v) { __nvvm_atom_max_gen_ui(p, v); }
#endif
#define IC_ATOM_MAX(p, v) ic_atom_max((p), (v))
#include "interp_core.h"
#if defined(__AMDGCN__)                                  // AMD: launched as 16x16 blocks - tell the compiler (more registers per thread than 1024 allows)
#define G extern "C" __global__ __attribute__((amdgpu_flat_work_group_size(1, 256))) void
#else
#define G extern "C" __global__ void
#endif
#if defined(__AMDGCN__)                                  // AMD (HIP): the same kernels, AMD's thread / block registers
static __device__ int gx() { return (int)(__builtin_amdgcn_workgroup_id_x() * __builtin_amdgcn_workgroup_size_x() + __builtin_amdgcn_workitem_id_x()); }
static __device__ int gy() { return (int)(__builtin_amdgcn_workgroup_id_y() * __builtin_amdgcn_workgroup_size_y() + __builtin_amdgcn_workitem_id_y()); }
#else
static __device__ int gx() { return __nvvm_read_ptx_sreg_ctaid_x() * __nvvm_read_ptx_sreg_ntid_x() + __nvvm_read_ptx_sreg_tid_x(); }
static __device__ int gy() { return __nvvm_read_ptx_sreg_ctaid_y() * __nvvm_read_ptx_sreg_ntid_y() + __nvvm_read_ptx_sreg_tid_y(); }
#endif

#if defined(__AMDGCN__)
static __device__ __attribute__((always_inline)) unsigned ic_atom_inc(unsigned* p) { return __atomic_fetch_add(p, 1u, __ATOMIC_RELAXED); }
#else
static __device__ __attribute__((always_inline)) unsigned ic_atom_inc(unsigned* p) { return (unsigned)__nvvm_atom_add_gen_i((int*)p, 1); }
static __device__ __attribute__((always_inline)) void ic_atom_min(unsigned* p, unsigned v) { __nvvm_atom_min_gen_ui(p, v); }
#endif
#if !defined(__AMDGCN__)
#include "interp_lite.h"
#endif
#define IC_ATOM_INC(p) ic_atom_inc(p)
#include "interp_sift.h"
// the kernels with a list (L; interp_sift.h): how 0 all at once, 1 what's to do goes on the list, 2 the list (512 x 128 threads)
#define ITEM (gy() * 512 + gx())
G k_down(const ic_u8* s, int sp, int sw, int sh, ic_u8* d, int dp, int dw, int dh) {
    int x = gx(), y = gy(); if (x < dw && y < dh) ic_down(s, sp, sw, sh, d, dp, x, y);
}
G k_box(const ic_u8* S, ic_u8* D, int p, int w, int h, int b, int vert) {
    int x = gx(), y = gy(); if (x < w && y < h + h / 2) ic_box_px(S, D, p, w, h, b, vert, x, y);
}
G k_box2(const ic_u8* F, const ic_u8* S, ic_u8* D, int p, int w, int h, int b, int vert) {
    int x = gx(), y = gy(); if (x < w && y < h + h / 2) ic_box2_px(F, S, D, p, w, h, b, vert, x, y);
}
// four bytes a thread (k_box where prev is 0, else k_box2)
G k_boxw(const ic_u8* S, const ic_u8* prev, ic_u8* D, int p, int w, int h, int b, int vert) {
    int x = gx(), y = gy(); if (4 * x < w && y < h + h / 2) ic_box_word(S, prev, D, p, w, h, b, vert, x, y);
}
G k_ovl_hold(const ic_u8* N, ic_hold q, int p, int w, int h, int bw, int bh, ic_u8* H, unsigned* L, int go) {
    int x = gx(), y = gy(); if (go == 2) { if (gx() < 512 && gy() < 128) ic_ovl_hold_item(N, &q, p, w, h, bw, bh, H, L, ITEM); } else if (8 * x < w && y < h) { if (go) ic_ovl_hold_sift(N, &q, p, w, h, bw, bh, H, L, x, y); else ic_ovl_hold_oct(N, &q, p, w, h, bw, bh, H, x, y); }
}
G k_ovl_sharp(float* accY, float* accUV, const ic_u8* F, const ic_u8* P, const ic_u8* H, const ic_u8* R, const short* f0, const short* f1, int p, int w, int h, int bw, int bh, int lin, int dbg, unsigned* L, int go) {
    int qx = gx(), qy = gy(); if (go == 2) { if (gx() < 512 && gy() < 128) ic_ovl_sharp_item(accY, accUV, F, P, H, R, f0, f1, p, w, h, bw, bh, lin, dbg, L, ITEM); } else if (8 * qx < w && qy < h / 2) { if (go) ic_ovl_sharp_sift(H, R, w, h, L, qx, qy); else ic_ovl_sharp_oct(accY, accUV, F, P, H, R, f0, f1, p, w, h, bw, bh, lin, dbg, qx, qy); }
}
G k_hud_vec(const ic_u8* S, const ic_u8* O, const short* f, const ic_u8* V, int sg, int p, int w, int h, int bw, int bh, short* out, unsigned* L, int go) {
    int bx = gx(), by = gy(); if (go == 2) { if (gx() < 512 && gy() < 128) ic_hud_vec_item(S, O, f, V, sg, p, w, h, bw, bh, out, L, ITEM); } else if (bx < bw && by < bh) { if (go) ic_hud_vec_sift(f, V, w, h, bw, bh, out, L, bx, by); else ic_hud_vec_block(S, O, f, V, sg, p, w, h, bw, bh, out, bx, by); }
}
G k_hud_see(const ic_u8* S, const short* f0, const short* f1, const ic_u8* R, int p, int w, int h, int bw, int bh, ic_u8* V, unsigned* L, int go) {
    int x = gx(), y = gy(); if (go == 2) { if (gx() < 512 && gy() < 128) ic_hud_see_item(S, f0, f1, R, p, w, h, bw, bh, V, L, ITEM); } else if (4 * x < w && y < h) { if (go) ic_hud_see_sift(f0, f1, R, w, h, bw, bh, V, L, x, y); else ic_hud_see_word(S, f0, f1, R, p, w, h, bw, bh, V, x, y); }
}
G k_hud_hid(const ic_u8* S, const ic_u8* V, ic_u8* D, const ic_u8* R, int p, int w, int h, int bw, int bh) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_hud_hid_block(S, V, D, R, p, w, h, bw, bh, bx, by);
}
G k_hud_fill(ic_u8* D, int p, int h, int bw, int bh) { int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_hud_fill_block(D, p, h, bw, bh, bx, by); }
G k_hud_plate(const ic_u8* S, ic_u8* D, const ic_u8* V, const ic_u8* O0, const ic_u8* O1, const short* V0, const short* V1, const ic_u8* R, int how, int p, int w, int h, int bw, int bh, unsigned* L, int go) {
    int qx = gx(), qy = gy(); if (go == 2) { if (gx() < 512 && gy() < 128) ic_hud_plate_item(S, D, V, O0, O1, V0, V1, R, how, p, w, h, bw, bh, L, ITEM); } else if (8 * qx < w && qy < h / 2) { if (go) ic_hud_plate_sift(S, D, V, p, w, h, L, qx, qy); else ic_hud_plate_oct(S, D, V, O0, O1, V0, V1, R, how, p, w, h, bw, bh, qx, qy); }
}
G k_hud_back(const ic_u8* A, const ic_u8* B, short* fq, const short* fn, int p, int w, int h, int bw, int bh, unsigned* L, int go) {
    int x = gx(), y = gy(); if (go == 2) { if (gx() < 512 && gy() < 128) ic_hud_back_item(A, B, fq, fn, p, w, h, bw, bh, L, ITEM); } else if (8 * x < w && y < h) { if (go) ic_hud_back_sift(fq, fn, w, h, bw, bh, L, x, y); else ic_hud_back_oct(A, B, fq, fn, p, w, h, bw, bh, x, y); }
}
G k_hud_cells(const ic_u8* F, const short* f, int p, int w, int h, int bw, int bh, ic_u8* out) {
    int x = gx(), y = gy(); if (x < ic_ovl_b4w(w) && y < ic_ovl_b4h(h)) ic_hud_cell4(F, f, p, w, h, bw, bh, out, x, y);
}
G k_me(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* par, int pbw, int pbh, short* out, int bw, int bh, int R, int lambda,
       const short* tf, int tbw, int tbh, int ls, float ts, int still, const ic_u8* ovl, const float* turn, int back, unsigned* L, int go) {
    int bx = gx(), by = gy(); if (go == 2) { if (gx() < 512 && gy() < 128) ic_me_item(A, B, p, w, h, par, pbw, pbh, out, bw, R, lambda, tf, tbw, tbh, ls, ts, still, ovl, turn, back, L, ITEM); }
    else if (bx < bw && by < bh) { if (go) ic_me_sift(A, B, p, w, h, par, pbw, pbh, out, bw, R, lambda, tf, tbw, tbh, ls, ts, still, ovl, turn, back, L, bx, by); else ic_me_block(A, B, p, w, h, par, pbw, pbh, out, bw, bx, by, R, lambda, tf, tbw, tbh, ls, ts, still, ovl, turn, back, 0); }
}
// the coarsest level's, shared out (ic_me_near and the ones after it: go 1 to 4): x a block, y a row of places
G k_me_c(const ic_u8* A, const ic_u8* B, int p, int w, int h, short* out, int bw, int bh, int R, int lambda, const short* tf, int tbw, int tbh, int ls, float ts, const float* turn, int back, unsigned* rows, int go) {
    const int i = gx(), y = gy(); if (i >= bw * bh || (y && !(go & 1))) return;
    if (go == 1) ic_me_near(A, B, p, w, h, out, bw, R, lambda, tf, tbw, tbh, ls, ts, turn, back, rows, i, y); else if (go == 2) ic_me_mid(A, B, p, w, h, out, bw, R, lambda, tf, tbw, tbh, ls, ts, turn, back, rows, i);
    else if (go == 3) ic_me_far(A, B, p, w, h, out, bw, R, lambda, tf, tbw, tbh, ls, ts, turn, back, rows, i, y); else ic_me_last(A, B, p, w, h, out, bw, R, lambda, tf, tbw, tbh, ls, ts, turn, back, rows, i);
}
G k_tiny(const ic_u8* S, int p, int W, int H, ic_u8* D, int w, int h) { const int x = gx(), y = gy(); if (x < w && y < h) ic_small_px(S, p, W, H, D, w, h, x, y); }
G k_turn_scan(const ic_u8* A, const ic_u8* B, int w, int h, float* S, int round, int n, int nw) { const int i = gy() * nw + gx(); if (gx() < nw && i < n) ic_turn_scan(A, B, w, h, S, round, i); }
G k_turn_pick(float* S, int round, int W, int H, int thing) { if (!gx() && !gy()) ic_turn_pick(S, round, W, H, thing); }
G k_thing_fine(const unsigned* L, int nl, const ic_u8* A, const ic_u8* B, int p, int W, int H, int w, int h, float* S, int round) { if (gx() < IC_THING_NR && !gy()) ic_thing_fine(L, nl, A, B, p, W, H, w, h, S, round, gx()); }
G k_thing_scan(const unsigned* L, int nl, const ic_u8* B, const ic_u8* WB, int w, int h, float* S, int round, int n, int nw) { const int i = gy() * nw + gx(); if (gx() < nw && i < n) ic_thing_scan(L, nl, B, WB, w, h, S, round, i); }
// the motion field's fixes, one kernel each: a kernel gets the registers and the stack of its hungriest part, so all of them in one
// ran the lightest (a median of neighbours) with the room of the heaviest
#define EF_ARGS const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, short* out, int bw, int bh, int mode, int vx0, int vy0, int vx1, int vy1, const short* other, int gvx, int gvy
#define EF(name, call) G k_ef_##name(EF_ARGS) { int bx = gx(), by = gy(); if (bx >= bw || by >= bh) return; call; }
EF(6, ic_temporal_block(in, other, out, bw, bh, bx, by, A, B, p, w, h))
EF(5, ic_box_smooth_block(in, out, bw, bh, bx, by, (float)vx0 * 0.001f, (const ic_u8*)other, vy0))
EF(4, ic_edge_cam_block(A, B, p, w, h, in, out, bw, bh, bx, by, vx0, vy0, vx1, vy1, other))
EF(3, ic_fb_fill_block(in, other, out, bw, bh, bx, by, gvx, gvy))
EF(8, ic_resid_block(A, B, p, w, h, in, out, bw, bx, by))
EF(9, ic_obj_search_block(A, B, p, w, h, in, other, out, bw, bh, bx, by, vx0))
EF(11, ic_flat_fill_block(A, B, p, w, h, in, other, out, bw, bh, bx, by))
EF(1, ic_search_keep_block(A, B, p, w, h, in, other, out, bw, bh, bx, by, vx0))
EF(10, ic_still_keep_block(A, B, p, w, h, in, other, out, bw, bx, by))
EF(7, ic_proj_fill_block(A, B, p, w, h, in, other, out, bw, bh, bx, by))
EF(2, ic_alias_fix_block(A, B, p, w, h, in, other, out, bw, bh, bx, by, gvx, gvy, vx0, vy0, vx1, vy1))
EF(0, ic_edge_fix_block(A, B, p, w, h, in, out, bw, bh, bx, by, mode, vx0, vy0, vx1, vy1))
G k_median(const short* in, short* out, int bw, int bh) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_median_block(in, out, bw, bh, bx, by);
}
// Smart Blur in two (see ic_synth_quad_t): what a pair of frames needs, once ...
// (list 0: every other quad each way; then those of the ones between that ic_plan_fill has put on the list)
G k_plan(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, const ic_sublist* sl, int hasCur, ic_curpair cp, float* plan, const unsigned* list) {
    int qx = 2 * gx(), qy = 2 * gy();
    if (list) { const unsigned i = (unsigned)(gy() * (w / 2) + gx()); if (gx() >= w / 2 || i >= list[0]) return; const int q = (int)list[1 + i]; qx = q % (w / 2); qy = q / (w / 2); }
    if (qx < w / 2 && qy < h / 2) ic_plan_quad(A, B, p, w, h, fab, fba, bw, bh, sl, qx, qy, hasCur ? &cp : 0, plan);
}
G k_plan_fill(int w, int h, float* plan, unsigned* list) {
    const int qx = gx(), qy = gy(); if (qx >= w / 2 || qy >= h / 2 || !((qx | qy) & 1)) return; if (!ic_plan_fill(w, h, qx, qy, plan)) list[1 + ic_atom_inc(list)] = (unsigned)(qy * (w / 2) + qx);
}
// ... and the samples, per output frame. The quads left over go on a list (list[0]: how many), packed: the full kernel, whose threads run
// in groups that finish together, then has groups full of work instead of one busy thread among thirty idle ones
static __device__ __attribute__((always_inline)) void left(ic_u8* done, unsigned* list, int q, int r) { done[q] = (ic_u8)r; if (r != 1) list[1 + ic_atom_inc(list)] = (unsigned)q; }
// (list2: those interp_lite.h draws, sl->liteFor, and + SMEAR those it draws a share of, ic_smear_share. A quad is on it once)
#define SMEAR 0x80000000u
#define ALONE 0x40000000u                                          // (that share is all it does)
static __device__ __attribute__((always_inline)) void left2(ic_u8* done, unsigned* list, unsigned* list2, const ic_sublist* sl, int q, int r, float s) {
    const bool lite = r != 1 && sl->lite && (sl->liteFor >> r & 1); if (!lite) left(done, list, q, r); else done[q] = (ic_u8)r;
    if (lite || s > 0.f) list2[1 + ic_atom_inc(list2)] = (unsigned)q | (s > 0.f ? lite ? SMEAR : SMEAR | ALONE : 0u);
}
#define DRAW_ARGS const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, int cut, const ic_sublist* sl, float* accY, float* accUV, \
                  int hasCur, ic_curpair cp, ic_u8* done, unsigned* list, const float* plan, unsigned* list2
// k_draw_cam goes first, over the quads that follow the turn only; k_draw does the plain ones and lists what neither can
G k_draw_cam(DRAW_ARGS) {
    int qx = gx(), qy = gy(); if (qx >= w / 2 || qy >= h / 2 || plan[((long long)qy * (w / 2) + qx) * IC_PLAN + 15] != 5.f) return;
    const float s = ic_smear_share(w, h, bw, bh, cut, sl, qx, qy, hasCur ? &cp : 0); float was[6]; int r = 1; if (s > 0.f) ic_quad_get(accY, accUV, w, qx, qy, was);
    if (s < 1.f) r = ic_draw_quad<true>(A, B, p, w, h, fab, fba, bw, bh, cut, sl, plan, accY, accUV, qx, qy, hasCur ? &cp : 0);
    if (s > 0.f) ic_quad_keep(accY, accUV, w, qx, qy, was, 1.f - s); left2(done, list, list2, sl, qy * (w / 2) + qx, r, s);
}
G k_draw(DRAW_ARGS) {
    int qx = gx(), qy = gy(); if (qx >= w / 2 || qy >= h / 2) return;
    if (sl->cam && !cut && plan[((long long)qy * (w / 2) + qx) * IC_PLAN + 15] == 5.f) return;   // (k_draw_cam's)
    const float s = ic_smear_share(w, h, bw, bh, cut, sl, qx, qy, hasCur ? &cp : 0); float was[6]; int r = 1; if (s > 0.f) ic_quad_get(accY, accUV, w, qx, qy, was);
    if (s < 1.f) r = ic_draw_quad<false>(A, B, p, w, h, fab, fba, bw, bh, cut, sl, plan, accY, accUV, qx, qy, hasCur ? &cp : 0);
    if (s > 0.f) ic_quad_keep(accY, accUV, w, qx, qy, was, 1.f - s); left2(done, list, list2, sl, qy * (w / 2) + qx, r, s);
}
G k_synth_fast(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, int cut, const ic_sublist* sl, float* accY, float* accUV,
               int hasCur, ic_curpair cp, ic_u8* done, unsigned* list) {
    int qx = gx(), qy = gy();
    if (qx < w / 2 && qy < h / 2) left(done, list, qy * (w / 2) + qx, ic_synth_fast(A, B, p, w, h, fab, fba, bw, bh, cut, sl, accY, accUV, qx, qy, hasCur ? &cp : 0));
}
#if !defined(__AMDGCN__)
// Fast (interp_lite.h): the pair's two layers, a block a thread, and the picture from them
G k_lite_own(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, const ic_sublist* sl, short* W, int pass, unsigned* L, int go) {
    int bx = gx(), by = gy(); if (go == 2) { if (gx() < 512 && gy() < 128) ic_lite_own_item(A, B, p, w, h, fab, fba, bw, bh, sl, W, pass, L, ITEM); } else if (bx < bw && by < bh) { if (go) ic_lite_own_sift(bw, bh, W, pass, L, bx, by); else ic_lite_own(A, B, p, w, h, fab, fba, bw, bh, sl, W, pass, bx, by); }
}
G k_lite_vote(int bw, int bh, const ic_sublist* sl, short* L) { int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_lite_vote(bw, bh, sl, L, bx, by); }
G k_strip(const ic_u8* S, ic_u8* D, int p, int w, int h, int vert, int k) { ic_strip_word(S, D, p, w, h, vert, k, gx(), gy()); }
G k_lite_spread(int w, int h, int bw, int bh, const ic_sublist* sl, short* L) { int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_lite_spread(w, h, bw, bh, sl, L, bx, by); }
G k_lite_done(int bw, int bh, const ic_sublist* sl, short* L) { int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_lite_done(bw, bh, sl, L, bx, by); }
G k_lite_mask(const ic_u8* A, const ic_u8* B, int p, int w, int h, short* W, int bw, int bh, const ic_sublist* sl, unsigned* L, int go) {
    int qx = gx(), qy = gy(); if (go > 2) { if (gx() < 512 && gy() < 128) ic_lite_clean_item(A, B, p, w, h, W, bw, bh, sl, go - 3, L, ITEM); } else if (go < 0) { if (qx < w / 2 && qy < h / 2) ic_lite_clean_quad(A, B, p, w, h, W, bw, bh, sl, -1 - go, qx, qy); } else if (go == 2) { if (gx() < 512 && gy() < 128) ic_lite_mask_item(A, B, p, w, h, W, bw, bh, sl, L, ITEM); } else if (qx < w / 2 && qy < h / 2) { if (go) ic_lite_mask_sift(w, h, W, bw, bh, L, qx, qy); else ic_lite_mask_quad(A, B, p, w, h, W, bw, bh, sl, qx, qy); }
}
// ... the quads on a list (list2), packed; the full kernel's list takes what's the pointer's or dragged
G k_lite_l(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* L, int bw, int bh, int cut, const ic_sublist* sl, float* accY, float* accUV, int hasCur, ic_curpair cp, ic_u8* done, unsigned* list, const unsigned* list2, unsigned* soft) {
    const unsigned i = (unsigned)(gy() * (w / 2) + gx()); if (gx() >= w / 2 || i >= list2[0]) return; const unsigned e = list2[1 + i]; const int q = (int)(e & ~(SMEAR | ALONE)), qx = q % (w / 2), qy = q / (w / 2); const ic_curpair* c = hasCur ? &cp : 0;
    if (soft) { float sf[3]; const int r = ic_lite_quad(A, B, p, w, h, L, bw, bh, cut, sl, accY, accUV, qx, qy, c, false, 2, sf); if (r == 7) ic_put4(soft, (unsigned)q, sf); else if (r != 1) left(done, list, q, r); return; }
    const float s = e & SMEAR ? ic_smear_share(w, h, bw, bh, cut, sl, qx, qy, c) : 0.f; float was[6];
    for (int k = e & ALONE ? 1 : 0; k < (e & SMEAR ? 2 : 1); k++) {     // its own way, then the share
        if (s > 0.f) ic_quad_get(accY, accUV, w, qx, qy, was); const int r = ic_lite_quad(A, B, p, w, h, L, bw, bh, cut, sl, accY, accUV, qx, qy, c, k != 0);
        if (s > 0.f) ic_quad_keep(accY, accUV, w, qx, qy, was, k ? s : 1.f - s); if (!k && r != 1) left(done, list, q, r); }
}
G k_lite_soft(const ic_u8* A, const ic_u8* B, int p, int w, int h, int bw, int bh, const ic_sublist* sl, float* accY, float* accUV, const unsigned* L) {
    if (gx() < 512 && gy() < 128) ic_lite_soft_item(A, B, p, w, h, bw, bh, sl, accY, accUV, L, ITEM);
}
// (a few quads of a long smear at once; what can't be is put on few)
G k_lite_wide(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* L, int bw, int bh, int cut, const ic_sublist* sl, float* accY, float* accUV, int hasCur, ic_curpair cp, ic_u8* done, int dir, unsigned* few) {
    const int qx = dir ? gx() : 4 * gx(), qy = dir ? 4 * gy() : gy(); if (qx >= w / 2 || qy >= h / 2) return; const bool all = ic_lite_few(A, B, p, w, h, L, bw, bh, cut, sl, accY, accUV, qx, qy, hasCur ? &cp : 0, dir);
    for (int i = 0; i < 4; i++) { const int X = qx + (dir ? 0 : i), Y = qy + (dir ? i : 0), q = Y * (w / 2) + X; if (X >= w / 2 || Y >= h / 2) break; if (!all) few[1 + ic_atom_inc(few)] = (unsigned)q; else done[q] = 1; }
}
G k_lite(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* L, int bw, int bh, int cut, const ic_sublist* sl, float* accY, float* accUV, int hasCur, ic_curpair cp, ic_u8* done, unsigned* list, unsigned* list2, unsigned* soft, const unsigned* few) {   // (list2: what takes more than one motion, for k_lite_l, soft: what k_lite_soft has a share of; 0: all of it here)
    int qx = gx(), qy = gy(); if (qx >= w / 2 || qy >= h / 2) return; int q = qy * (w / 2) + qx; if (few) { if ((unsigned)q >= few[0]) return; q = (int)few[1 + q]; qx = q % (w / 2); qy = q / (w / 2); }   // (few: what k_lite_wide left, packed)
    if (!list2) { left(done, list, q, ic_lite_quad(A, B, p, w, h, L, bw, bh, cut, sl, accY, accUV, qx, qy, hasCur ? &cp : 0)); return; }
    float sf[3]; const int r = ic_lite_quad(A, B, p, w, h, L, bw, bh, cut, sl, accY, accUV, qx, qy, hasCur ? &cp : 0, false, 1, sf); if (r == 6) list2[1 + ic_atom_inc(list2)] = (unsigned)q; else { if (r == 7) ic_put4(soft, (unsigned)q, sf); left(done, list, q, r == 7 ? 1 : r); }
}
#endif
G k_synth(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, int cut, const ic_sublist* sl, float* accY, float* accUV,
          int hasCur, ic_curpair cp, const ic_u8* spA, const ic_u8* spB, const ic_u8* bg, const unsigned* list) {
    unsigned i = (unsigned)(gy() * (w / 2) + gx()); if (gx() >= w / 2 || i >= list[0]) return;
    int q = (int)list[1 + i], qx = q % (w / 2), qy = q / (w / 2);
    const float s = ic_smear_share(w, h, bw, bh, cut, sl, qx, qy, hasCur ? &cp : 0); float was[6]; if (s > 0.f) ic_quad_get(accY, accUV, w, qx, qy, was);
    ic_synth_quad(A, B, p, w, h, fab, fba, bw, bh, cut, sl, accY, accUV, qx, qy, hasCur ? &cp : 0, spA, spB, bg); if (s > 0.f) ic_quad_keep(accY, accUV, w, qx, qy, was, 1.f - s);
}
G k_c444(const ic_u8* U, const ic_u8* V, int sp, int w, int h, ic_u8* uv, int dp) {
    int x = gx(), y = gy(); if (x < w / 2 && y < h / 2) { uv[y * dp + 2 * x] = ic_c444(U, sp, w, h, x, y); uv[y * dp + 2 * x + 1] = ic_c444(V, sp, w, h, x, y); }
}
G k_final(const float* accY, const float* accUV, ic_u8* out, int p, int w, int h, int filt, float b, float c, float s) {
    int qx = gx(), qy = gy(); if (qx < w / 2 && qy < h / 2) ic_final_quad(accY, accUV, out, p, w, h, filt, b, c, s, qx, qy);
}
G k_rowdiff(const ic_u8* A, const ic_u8* B, int p, int w, int h, ic_rect2 ex, unsigned* out) {
    int i = gx(); if (i * 4 < h) {
        int d; out[i] = ic_rowdiff(A, B, p, w, i * 4, &ex, &d);
        out[(h+3)/4+i]=(unsigned)d;
    }
}
G k_bg(const ic_u8* F, ic_u8* bg, int p, int w, int h, ic_rect2 ex) {
    int qx = gx(), qy = gy(); if (qx < w / 2 && qy < h / 2) ic_bg_quad(F, bg, p, w, h, &ex, qx, qy);
}
G k_occfill(short* F, const short* G2, const short* T, const short* TG, int bw, int bh, float sc) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_occ_fill_block(F, G2, T, TG, bw, bh, bx, by, sc);
}
G k_drag_sad(const ic_u8* A, const ic_u8* B, int p, int w, int h, int bw, int bh, int c0, int c1, int c2, int c3, int c4, int c5, int n, unsigned short* out) {
    int bx = gx(), by = gy(); int c[6] = {c0, c1, c2, c3, c4, c5};
    if (bx < bw && by < bh) ic_drag_sad_block(A, B, p, w, h, bw, bx, by, c, n, out);
}
G k_drag_ext(const ic_u8* A, const ic_u8* B, int p, int w, int h, int dx, int dy, int bx0, int by0, int bx1, int by1, int* ext) {
    int i = gx(), col = gy(); if (col < 2 && i < (col ? w : h)) ic_drag_ext_line(A, B, p, w, h, dx, dy, i, col, bx0, by0, bx1, by1, ext);
}
G k_drag_mask(const ic_u8* A, const ic_u8* B, int p, int w, int h, const ic_u8* R, int bw, int dx, int dy, ic_u8* M, int bx0, int by0, int bx1, int by1, const int* ext) {
    int x = gx(), y = gy(); if (x < w && y < h) ic_drag_mask_px(A, B, p, w, h, R, bw, dx, dy, M, x, y, bx0, by0, bx1, by1, ext);
}
G k_wide_clean(const short* in, short* out, int bw, int bh, const short* tf, int tbw, int tbh, int ls, float ts, int R, const ic_u8* A, const ic_u8* B, int p, int w, int h) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_wide_clean_block(in, out, bw, bh, bx, by, tf, tbw, tbh, ls, ts, R, A, B, p, w, h);
}
G k_conf(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* F, int bw, int bh, ic_u8* out) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_conf_block(A, B, p, w, h, F, bw, bx, by, out);
}
G k_calm(const short* fab, const short* fba, const ic_u8* cA, const ic_u8* cB, int bw, int bh, ic_u8* out) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_calm_block(fab, fba, cA, cB, bw, bh, out, bx, by);
}
G k_smooth(const short* F, const ic_u8* C, int bw, int bh, short* out) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_smooth_block(F, C, bw, bh, bx, by, out);
}
G k_mid(const ic_u8* A, const ic_u8* M, int p, int w, int h, const short* F, int bw, int bh, float z0, ic_u8* out) { const int x = gx(), y = gy(); if (x < bw / 2 && y < bh) ic_mid_block(A, M, p, w, h, F, bw, z0, x, y, out); }
G k_blk_tex(const ic_u8* A, int p, int w, int h, int bw, int bh, ic_u8* out) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_blk_tex(A, p, w, h, bw, bx, by, out);
}
G k_cam_fix(short* F, const ic_u8* A, const ic_u8* B, int p, int w, int h, int bw, int bh,
             float h0, float h1, float h2, float h3, float h4, float h5, float h6, float h7, float h8, const ic_u8* OM, int strict) {
    int bx = gx(), by = gy(); float Hm[9] = {h0, h1, h2, h3, h4, h5, h6, h7, h8};
    if (bx < bw && by < bh) ic_cam_fix_block(F, A, B, p, w, h, bw, bh, bx, by, Hm, OM, strict);
}
// small things followed as things (ic_trk_*): the patches of a frame, their partners in the other, the tiles' lists
G k_trk_desc(const ic_u8* S, const ic_u8* O, int p, int w, int h, const short* tiles, int sg, short* out, int bw, int bh, unsigned* list, int cap) {
    int bx = gx(), by = gy(); if (bx >= bw || by >= bh) return; ic_trk_desc(S, O, p, w, h, tiles, sg, out, bw, bh, bx, by); const int i = by * bw + bx;
    if (list && out[2 * i] > 0) { const unsigned k = ic_atom_inc(list); if (k < (unsigned)cap) list[1 + k] = (unsigned)i; }
}
G k_trk_match(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* tiles, const short* DA, const short* DB, short* out, int bw, int bh, const unsigned* LA, const unsigned* LB, int cap) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_trk_match(A, B, p, w, h, tiles, DA, DB, out, bw, bh, bx, by, LA, LB, cap);
}
G k_trk_tile(const short* V, const short* DA, short* tiles, int bw, int bh) {
    int tx = gx(), ty = gy(); if (tx < ic_tiles_w(bw) && ty < (bh + IC_TILE - 1) / IC_TILE) ic_trk_tile(V, DA, tiles, bw, bh, tx, ty);
}
G k_tiles(const short* fab, const short* fba, int bw, int bh) {
    int tx = gx(), ty = gy(); int tw = ic_tiles_w(bw), th = (bh + IC_TILE - 1) / IC_TILE;
    if (tx < tw && ty < th) ic_tiles_block(fab, fba, (short*)ic_tiles_of(fab, bw, bh), bw, bh, tx, ty);
}
G k_hud_cell(const short* fab, int bw, int bh, int w, int h) {
    int x = gx(), y = gy(); const int tw = ic_ovl_tw(w); if (x < tw && y < ic_ovl_th(h)) ic_hud_cell(fab, bw, bh, ic_ovl_cells(fab, bw, bh, w, h) + 3 * (y * tw + x), x, y);
}
G k_hud_edge(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, int bw, int bh, ic_u8* C, unsigned* L, int go) {
    int x = gx(), y = gy(); if (go == 2) { if (gx() < 512 && gy() < 128) ic_hud_edge_item(A, B, p, w, h, fab, bw, bh, C, L, ITEM); } else if (8 * x < w && y < h) { if (go) ic_hud_edge_sift(A, B, p, w, h, C, L, x, y); else ic_hud_edge_oct(A, B, p, w, h, fab, bw, bh, C, x, y); }
}
G k_hud_line(const ic_u8* B, int p, int w, int h, ic_u8* C, unsigned* L, int go) {
    int x = gx(), y = gy(); if (go == 2) { if (gx() < 512 && gy() < 128) ic_hud_line_item(B, p, w, h, C, L, ITEM); } else if (8 * x < w && y < h) { if (go) ic_hud_line_sift(w, h, C, L, x, y); else ic_hud_line_oct(B, p, w, h, C, x, y); }
}
G k_ovl_mask(ic_u8* C, const short* fab, int bw, int bh, int w, int h, unsigned* L, int go) {
    int x = gx(), y = gy(); if (go == 2) { if (gx() < 512 && gy() < 128) ic_ovl_mask_item(C, fab, bw, bh, w, h, L, ITEM); } else if (8 * x < w && y < h) { if (go) ic_ovl_mask_sift(C, fab, bw, bh, w, h, L, x, y); else ic_ovl_mask_oct(C, fab, bw, bh, w, h, x, y); }
}
G k_ovl_commit(ic_u8* C, const short* fab, int bw, int bh, int w, int h, unsigned* L, int go) {
    int x = gx(), y = gy(); if (go == 2) { if (gx() < 512 && gy() < 128) ic_ovl_commit_item(C, fab, bw, bh, w, h, L, ITEM); } else if (8 * x < w && y < h) { if (go) ic_ovl_commit_sift(C, fab, bw, bh, w, h, L, x, y); else ic_ovl_commit_oct(C, fab, bw, bh, w, h, x, y); }
}
G k_ovl_scatter(ic_u8* C, const short* fab, int bw, int bh, int w, int h) {
    int x = gx(), y = gy(); if (8 * x < w && y < h) ic_ovl_scatter_oct(ic_ovl_mask(fab, bw, bh), ic_ovl_flags(fab, bw, bh, w, h), ic_ovl_pflags(C, w, h), w, h, x, y);
}
G k_ovl_count(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, int bw, int bh, ic_u8* C, unsigned* L, int go) {
    int x = gx(), y = gy(); if (go == 2) { if (gx() < 512 && gy() < 128) ic_ovl_count_item(A, B, p, w, h, fab, bw, bh, C, L, ITEM); } else if (8 * x < w && y < h) { if (go) ic_ovl_count_sift(A, B, p, w, h, bw, C, L, x, y); else ic_ovl_count_oct(A, B, p, w, h, fab, bw, bh, C, x, y); }
}
G k_ovl_ctx(const short* fab, int bw, int bh, ic_u8* C, int w, int h, const ic_u8* A, const ic_u8* B, int p) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_ovl_ctx_block(fab, bw, bh, C, w, h, A, B, p, bx, by);
}
G k_ovl_fill(const ic_u8* C, const short* fab, int bw, int bh, int w, int h, const ic_u8* A, const ic_u8* B, int p, unsigned* L, int go) {
    int x = gx(), y = gy(); if (go == 2) { if (gx() < 512 && gy() < 128) ic_ovl_fill_item(C, ic_ovl_mask(fab, bw, bh), A, B, p, w, h, L, ITEM); } else if (8 * x < w && y < h) { if (go) ic_ovl_fill_sift(C, w, h, L, x, y); else ic_ovl_fill_oct(C, ic_ovl_mask(fab, bw, bh), A, B, p, w, h, x, y); }
}
// things moving on their own (ic_own_*), step 0 find, 1 fill in, 2 mark their way; side 0: A's blocks, 1: B's
G k_own(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* f, const short* o, int bw, int bh, int gx_, int gy_, ic_u8* m, int side, int step) {
    int bx = gx(), by = gy(); if (bx >= bw || by >= bh) return; const int nb = bw * bh, i = by * bw + bx;
    if (step == 0) m[side * nb + i] = (ic_u8)ic_own_find(A, B, p, w, h, f, o, bw, bh, bx, by, gx_, gy_);
    else if (step == 1) m[(2 + side) * nb + i] = (ic_u8)ic_own_fill(A, B, p, w, h, f, m + side * nb, bw, bh, bx, by, gx_, gy_);
    else if (m[(2 + side) * nb + i]) ic_own_sweep(f, bw, bh, bx, by, m + 4 * nb);
}
G k_blk_grad(const ic_u8* A, int p, int w, int h, int bw, int bh, short* out) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) out[by * bw + bx] = (short)ic_min2(ic_blk_grad(A, p, w, h, bx, by), 32767);
}
G k_refine(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* f, short* o, const short* tiles, int sg, int bw, int bh, const ic_u8* ovl, int col) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_refine_block(A, B, p, w, h, f, o, tiles, sg, bw, bh, bx, by, ovl, col);
}
G k_cam_vote(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, const ic_sublist* sl) {
    int qx = 2 * gx(), qy = 2 * gy(); if (qx < w / 2 && qy < h / 2) ((ic_u8*)sl->camB)[qy * (w / 2) + qx] = (ic_u8)ic_cam_vote(sl, A, B, p, w, h, fab, fba, bw, bh, 2.f * qx + 0.5f, 2.f * qy + 0.5f);
}
#if !defined(__AMDGCN__)
// k_refine and k_ef_9 with their searches shared out (see ic_small_need): the blocks with something to look for on a list (list[0]: how many;
// more than it holds: done here and now, the slow way) ...
G k_refine_l(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* f, short* o, const short* tiles, int sg, int bw, int bh, const ic_u8* ovl, int col, unsigned* list, int cap) {
    int bx = gx(), by = gy(); if (bx >= bw || by >= bh || !ic_refine_block_t<true>(A, B, p, w, h, f, o, tiles, sg, bw, bh, bx, by, ovl, col)) return;
    const int i = by * bw + bx; const unsigned k = ic_atom_inc(list); if (k < (unsigned)cap) { list[1 + k] = (unsigned)i; return; }
    int vx = o[2 * i], vy = o[2 * i + 1]; ic_small_fix(A, B, p, w, h, bx * 8, by * 8, 0, &vx, &vy, f, bw, bh); o[2 * i] = (short)vx; o[2 * i + 1] = (short)vy;
}
G k_obj_l(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, short* out, int bw, int bh, const short* res, unsigned* list, int cap, int R) {
    int bx = gx(), by = gy(); if (bx >= bw || by >= bh) return;
    const int i = by * bw + bx; out[2 * i] = in[2 * i]; out[2 * i + 1] = in[2 * i + 1]; if (ic_obj_skip(R, bx, by)) return; ic_smallq q; if (!ic_obj_px(A, B, p, w, h, in, res, bw, bx, by, &q)) return;
    const unsigned k = ic_atom_inc(list); if (k < (unsigned)cap) list[1 + k] = (unsigned)i; else ic_obj_search_block(A, B, p, w, h, in, res, out, bw, bh, bx, by, R);
}
// ... whose places many threads look at (k_small: x a share of them, y the block's place on the list), each leaving the best it saw ...
G k_small(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* f, const short* o, int bw, int bh, const unsigned* list, int cap, unsigned* best, int step) {
    const int c = gx(), k = gy(); if (c >= IC_SHARE || k >= cap || k >= (int)list[0]) return;
    const int i = (int)list[1 + k]; const unsigned v = ic_small_part(A, B, p, w, h, i % bw, i / bw, o[2 * i], o[2 * i + 1], f, bw, bh, step, c, best[2 * k]); if (v != ~0u) ic_atom_min(best + 2 * k + step, v);
}
G k_obj(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, int bw, int bh, const short* res, const unsigned* list, int cap, unsigned* rows, int R) {
    const int c = gx(), k = gy(); if (c > IC_OBJ_D || k >= cap || k >= (int)list[0]) return;
    const int i = (int)list[1 + k]; ic_obj_part(A, B, p, w, h, in, res, bw, bh, i % bw, i / bw, c, rows + 3 * IC_SHARE * k, R);
}
G k_obj2(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, int bw, int bh, const short* res, const unsigned* list, int cap, const unsigned* rows, unsigned* best, int step) {
    const int c = gx(), k = gy(); if (c >= (step ? 27 : 21) || k >= cap || k >= (int)list[0]) return;
    const int i = (int)list[1 + k]; const unsigned* r = rows + 3 * IC_SHARE * k; unsigned* b = best + 6 * k; const unsigned v = step ? ic_obj_part3(A, B, p, w, h, in, res, bw, bh, i % bw, i / bw, r, b, c / 9, c % 9) : ic_obj_part2(A, B, p, w, h, in, res, bw, bh, i % bw, i / bw, r, c / 7, c % 7);
    if (v != ~0u) ic_atom_min(b + (step ? 3 + c / 9 : c / 7), v);
}
// ... and one thread a block (128 a row) puts together
G k_small_end(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* f, short* o, int bw, int bh, const unsigned* list, int cap, const unsigned* best) {
    const int k = gy() * 128 + gx(); if (gx() >= 128 || k >= cap || k >= (int)list[0]) return;
    const int i = (int)list[1 + k]; ic_small_end(A, B, p, w, h, i % bw, i / bw, f, bw, bh, best + 2 * k, o + 2 * i);
}
G k_obj_end(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, short* out, int bw, int bh, const short* res, const unsigned* list, int cap, const unsigned* rows, const unsigned* best) {
    const int k = gy() * 128 + gx(); if (gx() >= 128 || k >= cap || k >= (int)list[0]) return;
    const int i = (int)list[1 + k]; ic_obj_end(A, B, p, w, h, in, res, out, bw, bh, i % bw, i / bw, rows + 3 * IC_SHARE * k, best + 6 * k);
}
#endif
