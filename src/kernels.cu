// kernels.cu - CUDA kernels for frame interpolation / Blur blending. Compiled to PTX at build time (clang, no CUDA toolkit),
// embedded in the exe, JIT-compiled by the NVIDIA driver at runtime.
#define __global__ __attribute__((global))
#define __device__ __attribute__((device))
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

G k_down(const ic_u8* s, int sp, int sw, int sh, ic_u8* d, int dp, int dw, int dh) {
    int x = gx(), y = gy(); if (x < dw && y < dh) ic_down(s, sp, sw, sh, d, dp, x, y);
}
G k_box(const ic_u8* S, ic_u8* D, int p, int w, int h, int b, int vert) {
    int x = gx(), y = gy(); if (x < w && y < h + h / 2) ic_box_px(S, D, p, w, h, b, vert, x, y);
}
G k_box2(const ic_u8* F, const ic_u8* S, ic_u8* D, int p, int w, int h, int b, int vert) {
    int x = gx(), y = gy(); if (x < w && y < h + h / 2) ic_box2_px(F, S, D, p, w, h, b, vert, x, y);
}
G k_ovl_sharp(float* accY, float* accUV, const ic_u8* F, const short* fab, int bw, int bh, int p, int w, int h, int lin) {
    int qx = gx(), qy = gy(); if (qx < w / 2 && qy < h / 2) ic_ovl_sharp_quad(accY, accUV, F, ic_ovl_mask(fab, bw, bh), p, w, h, lin, qx, qy);
}
G k_me(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* par, int pbw, int pbh, short* out, int bw, int bh, int R, int lambda,
       const short* tf, int tbw, int tbh, int ls, float ts, int still, const ic_u8* ovl) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_me_block(A, B, p, w, h, par, pbw, pbh, out, bw, bx, by, R, lambda, tf, tbw, tbh, ls, ts, still, ovl);
}
G k_edge_fix(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* in, short* out, int bw, int bh, int mode, int vx0, int vy0, int vx1, int vy1, const short* other, int gvx, int gvy) {
    int bx = gx(), by = gy(); if (bx >= bw || by >= bh) return;
    if (mode == 6) ic_temporal_block(in, other, out, bw, bh, bx, by, A, B, p, w, h);
    else if (mode == 5) ic_box_smooth_block(in, out, bw, bh, bx, by, (float)vx0 * 0.001f);
    else if (mode == 4) ic_edge_cam_block(A, B, p, w, h, in, out, bw, bh, bx, by, vx0, vy0, vx1, vy1);
    else if (mode == 3) ic_fb_fill_block(in, other, out, bw, bh, bx, by, gvx, gvy);
    else if (mode == 8) ic_resid_block(A, B, p, w, h, in, out, bw, bx, by);
    else if (mode == 9) ic_obj_search_block(A, B, p, w, h, in, other, out, bw, bh, bx, by);
    else if (mode == 11) ic_flat_fill_block(A, B, p, w, h, in, out, bw, bh, bx, by);
    else if (mode == 10) ic_still_keep_block(A, B, p, w, h, in, other, out, bw, bx, by);
    else if (mode == 7) ic_proj_fill_block(A, B, p, w, h, in, other, out, bw, bh, bx, by);
    else if (mode == 2) ic_alias_fix_block(A, B, p, w, h, in, other, out, bw, bh, bx, by, gvx, gvy, vx0, vy0, vx1, vy1);
    else ic_edge_fix_block(A, B, p, w, h, in, out, bw, bh, bx, by, mode, vx0, vy0, vx1, vy1);
}
G k_median(const short* in, short* out, int bw, int bh) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_median_block(in, out, bw, bh, bx, by);
}
G k_synth_fast(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, int cut, const ic_sublist* sl, float* accY, float* accUV,
               int hasCur, ic_curpair cp, ic_u8* done) {
    int qx = gx(), qy = gy();
    if (qx < w / 2 && qy < h / 2) done[qy * (w / 2) + qx] = (ic_u8)ic_synth_fast(A, B, p, w, h, fab, fba, bw, bh, cut, sl, accY, accUV, qx, qy, hasCur ? &cp : 0);
}
G k_synth(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, const short* fba, int bw, int bh, int cut, const ic_sublist* sl, float* accY, float* accUV,
          int hasCur, ic_curpair cp, const ic_u8* spA, const ic_u8* spB, const ic_u8* bg, const ic_u8* done) {
    int qx = gx(), qy = gy();
    if (qx < w / 2 && qy < h / 2 && done[qy * (w / 2) + qx] != 1) ic_synth_quad(A, B, p, w, h, fab, fba, bw, bh, cut, sl, accY, accUV, qx, qy, hasCur ? &cp : 0, spA, spB, bg);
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
G k_smooth(const short* F, const ic_u8* C, int bw, int bh, short* out) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_smooth_block(F, C, bw, bh, bx, by, out);
}
G k_blk_tex(const ic_u8* A, int p, int w, int h, int bw, int bh, ic_u8* out) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_blk_tex(A, p, w, h, bw, bx, by, out);
}
G k_cam_fix(short* F, const ic_u8* A, const ic_u8* B, int p, int w, int h, int bw, int bh,
             float h0, float h1, float h2, float h3, float h4, float h5, float h6, float h7, float h8, const ic_u8* OM, int strict) {
    int bx = gx(), by = gy(); float Hm[9] = {h0, h1, h2, h3, h4, h5, h6, h7, h8};
    if (bx < bw && by < bh) ic_cam_fix_block(F, A, B, p, w, h, bw, bh, bx, by, Hm, OM, strict);
}
G k_tiles(const short* fab, const short* fba, int bw, int bh) {
    int tx = gx(), ty = gy(); int tw = ic_tiles_w(bw), th = (bh + IC_TILE - 1) / IC_TILE;
    if (tx < tw && ty < th) ic_tiles_block(fab, fba, (short*)ic_tiles_of(fab, bw, bh), bw, bh, tx, ty);
}
G k_ovl_count(const ic_u8* A, const ic_u8* B, int p, int w, int h, const short* fab, int bw, int bh, ic_u8* C) {
    int x = gx(), y = gy(); if (x < w && y < h) ic_ovl_count(A, B, p, w, h, fab, bw, bh, C, x, y);
}
G k_ovl_mask(ic_u8* C, const short* fab, int bw, int bh, int w, int h) {
    int x = gx(), y = gy(); if (x < w && y < h) ic_ovl_mask_px(C, ic_ovl_mask(fab, bw, bh), w, h, x, y);
}
G k_ovl_ctx(const short* fab, int bw, int bh, ic_u8* C, int w, int h) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_ovl_ctx_block(fab, bw, bh, C, w, h, bx, by);
}
G k_ovl_fill(const ic_u8* C, const short* fab, int bw, int bh, int w, int h, const ic_u8* A, const ic_u8* B, int p) {
    int x = gx(), y = gy(); if (x < w && y < h) ic_ovl_fill_px(C, ic_ovl_mask(fab, bw, bh), A, B, p, w, h, x, y);
}
G k_ovl_merge(const short* fp, const short* fc, int bw, int bh, int w, int h) {
    int x = gx(), y = gy(); if (x < w && y < h) ic_ovl_merge_px(ic_ovl_mask(fp, bw, bh), ic_ovl_mask(fc, bw, bh), fp, fc, bw, bh, w, h, x, y);
}
G k_ovl_merge2(const short* f2, const short* fc, int bw, int bh, int w, int h) {
    int x = gx(), y = gy(); if (x < w && y < h) ic_ovl_merge2_px(ic_ovl_mask(f2, bw, bh), ic_ovl_mask(fc, bw, bh), f2, bw, bh, w, h, x, y);
}
G k_ovl_self(const short* fab, int bw, int bh, int w, int h) {
    int x = gx(), y = gy(); if (x < w && y < h) ic_ovl_self_px(ic_ovl_mask(fab, bw, bh), w, h, x, y);
}
G k_ovl_scatter(ic_u8* C, const short* fab, int bw, int bh, int w, int h, int withPF) {
    int x = gx(), y = gy(); if (x < w && y < h) ic_ovl_scatter_px(ic_ovl_mask(fab, bw, bh), ic_ovl_flags(fab, bw, bh, w, h), withPF ? ic_ovl_pflags(C, w, h) : 0, ic_ovl_blkA(fab, bw, bh, w, h), w, h, x, y);
}
G k_ovl_blkdil(const short* fab, int bw, int bh, int w, int h) {
    int x = gx(), y = gy(); if (x < ic_ovl_b4w(w) && y < ic_ovl_b4h(h)) ic_ovl_blkdil(ic_ovl_blkA(fab, bw, bh, w, h), ic_ovl_blkD(fab, bw, bh, w, h), w, h, x, y);
}
G k_ovl_link(const short* f2, const short* fp, const short* fc, int bw, int bh, int w, int h) {
    int x = gx(), y = gy();
    if (x < w && y < h) ic_ovl_link_px(f2 ? ic_ovl_mask(f2, bw, bh) : 0, fp ? ic_ovl_mask(fp, bw, bh) : 0, ic_ovl_mask(fc, bw, bh), f2, fp, fc, bw, bh, w, h, x, y);
}
G k_ovl_scatter3(ic_u8* C, const short* f2, const short* fp, const short* fc, int bw, int bh, int w, int h) {   // the three pairs' maps in one pass
    int x = gx(), y = gy(); if (x >= w || y >= h) return;
    if (f2) ic_ovl_scatter_px(ic_ovl_mask(f2, bw, bh), ic_ovl_flags(f2, bw, bh, w, h), 0, ic_ovl_blkA(f2, bw, bh, w, h), w, h, x, y);
    if (fp) ic_ovl_scatter_px(ic_ovl_mask(fp, bw, bh), ic_ovl_flags(fp, bw, bh, w, h), 0, ic_ovl_blkA(fp, bw, bh, w, h), w, h, x, y);
    ic_ovl_scatter_px(ic_ovl_mask(fc, bw, bh), ic_ovl_flags(fc, bw, bh, w, h), ic_ovl_pflags(C, w, h), ic_ovl_blkA(fc, bw, bh, w, h), w, h, x, y);
}
G k_ovl_blkdil3(const short* f2, const short* fp, const short* fc, int bw, int bh, int w, int h) {
    int x = gx(), y = gy(); if (x >= ic_ovl_b4w(w) || y >= ic_ovl_b4h(h)) return;
    if (f2) ic_ovl_blkdil(ic_ovl_blkA(f2, bw, bh, w, h), ic_ovl_blkD(f2, bw, bh, w, h), w, h, x, y);
    if (fp) ic_ovl_blkdil(ic_ovl_blkA(fp, bw, bh, w, h), ic_ovl_blkD(fp, bw, bh, w, h), w, h, x, y);
    ic_ovl_blkdil(ic_ovl_blkA(fc, bw, bh, w, h), ic_ovl_blkD(fc, bw, bh, w, h), w, h, x, y);
}
G k_ovl_dil(const short* fab, int bw, int bh, int w, int h) {
    int x = gx(), y = gy(); if (x < w && y < h) ic_ovl_dil_px(ic_ovl_mask(fab, bw, bh), w, h, x, y);
}
G k_ovl_commit(ic_u8* C, const short* fab, int bw, int bh, int w, int h) {
    int x = gx(), y = gy(); if (x < w && y < h) ic_ovl_commit_px(C, ic_ovl_mask(fab, bw, bh), w, h, x, y);
}
G k_ovl_flag(ic_u8* C, const short* fab, int bw, int bh, int w, int h) {
    int tx = gx(), ty = gy(); if (tx < ic_ovl_tw(w) && ty < ic_ovl_th(h)) ic_ovl_flag_tile(ic_ovl_mask(fab, bw, bh), ic_ovl_flags(fab, bw, bh, w, h), ic_ovl_pflags(C, w, h), w, h, tx, ty);
}
G k_refine(const ic_u8* A, const ic_u8* B, int p, int w, int h, short* f, const short* tiles, int sg, int bw, int bh, const ic_u8* ovl) {
    int bx = gx(), by = gy(); if (bx < bw && by < bh) ic_refine_block(A, B, p, w, h, f, tiles, sg, bw, bh, bx, by, ovl);
}
