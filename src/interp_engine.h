// interp_engine.h - Blur-equivalent pipeline: [deduplicate] -> interpolate to "interpolated fps" -> weighted blend -> output fps.
// Device work goes through ICBackend (CPU loops for tests/fallback, CUDA kernels for the real thing).
#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <deque>
#include <map>
#include <vector>
#include <unordered_map>
#include <memory>
#include <functional>
#include <algorithm>
#include <string>
#include "interp_core.h"
#include "interp_lite.h"
#include "interp_sift.h"
#include "hud_regions.h"

// A change to a different dark or bright scene can have a low mean
// absolute difference. Require a coherent shift across nearly every row.
struct SceneDelta {
    int64_t signedSum=0;
    int up=0,down=0;
    void add(int d,int n){signedSum+=d; up+=d>12*n; down+=d< -12*n;}
    bool boundary(int rows,int n,double mean) const {
        return rows>0 && mean>=19 && std::max(up,down)*10>=9*rows &&
            std::abs((double)signedSum)>=rows*(double)n*std::max(18.,.68*mean);
    }
};

// switches for the tests (built with -DCLIPPER_DEV); the app has none of them
static inline const char* icEnv(const char* n) {
#ifdef CLIPPER_DEV
    return getenv(n);
#else
    (void)n; return nullptr;
#endif
}
// the turn of a pair's view (ic_cam_pt) for thirds of its way, each as one matrix: x' = (m0 x + m1 y + m2) / (m6 x + m7 y + m8), y' alike
static inline void ic_cam_mats(ic_sublist* sl) {
    for (int i = 0; i < 6; i++) { const double a = (i % 3 + 1) / 3. * (i < 3 ? 1 : -1), wx = sl->cw[0] * a, wy = sl->cw[1] * a, wz = sl->cw[2] * a, th = std::sqrt(wx * wx + wy * wy + wz * wz), f = sl->cf, k[3] = {th > 1e-9 ? wx / th : 0, th > 1e-9 ? wy / th : 0, th > 1e-9 ? wz / th : 0}, c = std::cos(th), n = std::sin(th);
        double R[3][3]; for (int r = 0; r < 3; r++) for (int q = 0; q < 3; q++) R[r][q] = (r == q ? c : 0) + k[r] * k[q] * (1 - c) + (r == q ? 0 : (q == (r + 1) % 3 ? -1 : 1) * k[3 - r - q] * n);
        const double z0 = R[2][0] / f, z1 = R[2][1] / f, z2 = R[2][2] - z0 * sl->ccx - z1 * sl->ccy; float* m = sl->ch[i]; m[6] = (float)z0; m[7] = (float)z1; m[8] = (float)z2;
        for (int r = 0; r < 2; r++) { const double cc = r ? sl->ccy : sl->ccx; m[3 * r] = (float)(cc * z0 + R[r][0]); m[3 * r + 1] = (float)(cc * z1 + R[r][1]); m[3 * r + 2] = (float)(cc * z2 + R[r][2] * f - R[r][0] * sl->ccx - R[r][1] * sl->ccy); } }
}
struct ICBackend {
    bool sceneJump=false;
    virtual ~ICBackend() {}
    static const size_t kPad = 64;                            // spare bytes after every buffer: pictures are read in whole words (ic_px5), the last ones past the end
    virtual bool alloc(uint64_t& h, size_t bytes) = 0;
    virtual void release(uint64_t h) = 0;
    virtual bool zero(uint64_t h, size_t bytes, int to = 0) = 0;
    // a pair's motion field (8x8 block vectors, int16 x/y) read back for frame timing: start a copy into slot (no waiting), then
    // read it (waits only for that copy; by then the GPU is usually well past it)
    virtual bool fieldCopy(int slot, uint64_t fab, size_t bytes) = 0;
    virtual bool fieldRead(int slot, void* dst, size_t bytes) = 0;
    virtual bool fieldReady(int slot) { (void)slot; return true; }   // its copy is done (fieldRead wouldn't wait)
    virtual bool down(uint64_t src, int sp, int sw, int sh, uint64_t dst, int dp, int dw, int dh) = 0;
    virtual bool hudSee(uint64_t S, uint64_t V, uint64_t f0, uint64_t f1, uint64_t R, int p, int w, int h, int bw, int bh) = 0;                      // what of S the HUD leaves to be seen (V: W * H bytes; ic_hud_see_word)
    virtual bool hudVec(uint64_t S, uint64_t O, uint64_t f, uint64_t V, int sg, int p, int w, int h, int bw, int bh, uint64_t out) = 0;                          // where to look for the picture behind it (ic_hud_vec_block)
    virtual bool hudPlate(uint64_t S, uint64_t D, uint64_t V, uint64_t O0, uint64_t O1, uint64_t V0, uint64_t V1, uint64_t R, int how, int p, int w, int h, int bw, int bh) = 0;   // S without its HUD (ic_hud_plate_quad)
    virtual bool hudBack(uint64_t A, uint64_t B, uint64_t fq, uint64_t fn, int p, int w, int h, int bw, int bh) = 0;                               // what's known now, a pair earlier (ic_hud_back_px)
    virtual bool hudCells(uint64_t F, uint64_t fab, int p, int w, int h, int bw, int bh, uint64_t out) = 0;                                          // the small map for its panels (ic_hud_cell4)
    virtual bool ovlHold(uint64_t N, const ic_hold& q, int p, int w, int h, int bw, int bh, uint64_t H) = 0;   // where frame N has the HUD (ic_ovl_hold_px)
    virtual bool ovlSharp(uint64_t accY, uint64_t accUV, uint64_t F, uint64_t L, uint64_t H, uint64_t R, uint64_t f0, uint64_t f1, int p, int w, int h, int bw, int bh, int lin, int dbg) = 0;   // ... painted from it (ic_ovl_sharp_quad)
    virtual bool box(uint64_t src, uint64_t prev, uint64_t dst, int p, int w, int h, int b, int vert) = 0;   // streak copy (prev: the copy at b/2, see ic_box2_px)
    virtual bool me(uint64_t A, uint64_t B, int p, int w, int h, uint64_t par, int pbw, int pbh, uint64_t out, int bw, int bh, int R, int lambda,
                    uint64_t tf, int tbw, int tbh, int ls, float ts, int still, uint64_t ovl, uint64_t turn = 0, int back = 0) = 0;
    virtual bool thing(const uint32_t* L, int n, uint64_t A, uint64_t B, int p, const uint8_t* smallB, const uint8_t* WB, int W, int H, bool side, float* S) { return false; }   // ... and what it leaves over, taken as one thing
    virtual bool view(uint64_t A, uint64_t B, int p, int W, int H, bool side, float* S, uint8_t* small) { return false; }   // how the view as a whole went (interp_turn.h: S), and the two as small pictures
    virtual bool median(uint64_t in, uint64_t out, int bw, int bh) = 0;
    virtual bool edgeFix(uint64_t A, uint64_t B, int p, int w, int h, uint64_t in, uint64_t out, int bw, int bh, int mode, const int* vp, uint64_t other = 0) = 0;   // mode 2: repeating textures (ic_alias_fix_block)   // the picture's edges (ic_edge_fix_block)
    virtual bool tiles(uint64_t fab, uint64_t fba, int bw, int bh) = 0;
    // small things (ic_trk_*): both frames' patches, their pairs, the tiles' lists (in F, after the candidates); on = false: empty lists
    virtual bool track(uint64_t A, uint64_t B, int p, int w, int h, uint64_t F, int bw, int bh, uint64_t t0, uint64_t t1, uint64_t t2, bool on) = 0;
    virtual bool occFill(uint64_t F, uint64_t G, uint64_t T, uint64_t TG, int bw, int bh, float sc) = 0;
    // dragged objects (see ic_warp_drag): per-block SADs for up to 3 shifts + unshifted, the object's pixel mask, a small upload
    virtual bool dragSad(uint64_t A, uint64_t B, int p, int w, int h, const int* c, int n, uint64_t out, int bw, int bh) = 0;
    virtual bool dragMask(uint64_t A, uint64_t B, int p, int w, int h, uint64_t R, int bw, int dx, int dy, uint64_t M, int bx0, int by0, int bx1, int by1, uint64_t ext) = 0;
    virtual bool upload(uint64_t dst, const void* src, size_t bytes) = 0;
    virtual bool midAt(uint64_t A, uint64_t M, int p, int w, int h, uint64_t F, int bw, int bh, float z0, uint64_t out) { return false; }   // how far a frame between A and B has come (ic_mid_block)
    virtual bool blkTex(uint64_t A, int p, int w, int h, int bw, int bh, uint64_t out) = 0;
    virtual bool conf(uint64_t A, uint64_t B, int p, int w, int h, uint64_t F, int bw, int bh, uint64_t out) = 0;
    virtual bool smooth(uint64_t F, uint64_t C, int bw, int bh, uint64_t out) = 0;
    virtual bool calm(uint64_t fab, uint64_t fba, uint64_t cA, uint64_t cB, int bw, int bh, uint64_t out) = 0;   // where the picture moves as one (ic_calm_block)
    virtual bool camFix(uint64_t F, uint64_t A, uint64_t B, int p, int w, int h, int bw, int bh, const float* Hm, uint64_t OM, int strict) = 0;
    virtual bool wideClean(uint64_t in, uint64_t out, int bw, int bh, uint64_t tf, int tbw, int tbh, int ls, float ts, int R, uint64_t A, uint64_t B, int p, int w, int h) = 0;
    // things moving on their own through a fast moment (ic_own_find / _fill / _sweep) -> map (5 x bw x bh bytes)
    virtual bool own(uint64_t A, uint64_t B, int p, int w, int h, uint64_t fab, uint64_t fba, int bw, int bh, int gx, int gy, uint64_t map) = 0;
    virtual bool blkGrad(uint64_t A, int p, int w, int h, int bw, int bh, uint64_t out) = 0;   // ic_blk_grad of every block (int16)
    virtual bool refine(uint64_t A, uint64_t B, int p, int w, int h, uint64_t f, uint64_t out, uint64_t tiles, int sg, int bw, int bh, uint64_t ovl, int col) = 0;
    virtual bool overlay(uint64_t A, uint64_t B, int p, int w, int h, uint64_t fab, int bw, int bh, uint64_t C) = 0;   // static overlay mask
    virtual bool synth(uint64_t A, uint64_t B, int p, int w, int h, uint64_t fab, uint64_t fba, int bw, int bh, int cut, const ic_sublist& sl, uint64_t accY, uint64_t accUV,
                       int hasCur, const ic_curpair& cp, uint64_t spA, uint64_t spB, uint64_t bg) = 0;
    virtual bool bgUpdate(uint64_t F, uint64_t bg, int p, int w, int h, const ic_rect2& ex) = 0;
    virtual bool strip(uint64_t S, uint64_t D, int p, int w, int h, int vert, int k) = 0;   // a level of a frame's strips (ic_strip_word)
    virtual bool hasLite() const { return true; }                      // Fast's own way of drawing (interp_lite.h)
    virtual bool finalq(uint64_t accY, uint64_t accUV, uint64_t out, int p, int w, int h, int filt, float b, float c, float s) = 0;
    virtual bool meanDiff(uint64_t A, uint64_t B, int p, int w, int h, const ic_rect2& ex, double& mean, bool side) = 0;
    virtual bool copy(uint64_t dst, uint64_t src, size_t bytes) = 0;   // on the main queue
    // GPU backends: a marker after all work queued so far; waiting on it before reusing a buffer from another queue
    virtual uint64_t fence() { return 0; }
    virtual void waitFence(uint64_t) {}
};

#ifndef REFINE_IT
#define REFINE_IT 3
#ifndef IC_RT_DB
#define IC_RT_DB 0.2                                       // frame timing: step deviations below this (px) are vector rounding
#endif
#ifndef IC_LOWFPS
#ifndef IC_KEYFPS
#define IC_KEYFPS 110.0
#endif
#ifndef IC_CUT_LOOK
#define IC_CUT_LOOK 18.0
#define IC_CUT_SAME .62
#endif
#ifndef IC_THING_MIN
#define IC_THING_MIN 10
#endif
#ifndef IC_TURN_MD
#define IC_TURN_MD 3.0                                      // levels the picture has to change by, for a turn to be looked for
#endif
#define IC_LOWFPS 100.0                                    // source frame rates up to this count as low (big motion per frame)
#endif                                          // cleanup rounds after the motion search
#endif
#ifndef IC_STEP_DEF
#define IC_STEP_DEF 1.0f
#endif
#ifndef IC_COARSE_R
#define IC_COARSE_R 8
#endif
// Smart Blur Quality, the slider's three stops: how much looking goes into a blur, all of it scaled together. Fast and Perfect are set, Middle is
// halfway between them. The blur itself - how long, how the frames are weighted, the mouse's and the camera's turn, the HUD - is the same at each
struct ICQual {
    int lite = 0;                                                    // interp_lite.h: 1 draws everything (Fast), and only the looking that needs is done; 2 what the plan has no plain answer for; 0 nothing
    int look, refine, small, fine, search, window, hold, edge, sharp;            // 1: frames that are only looked at get the picture behind their HUD from around it, not from the frames beside them; cleanup passes over the motion, and how many of them look for small things too; how far each block looks round its guess (px) at full size and at the smaller ones; how far
                                                                     // off a fast small thing is looked for (blocks); frames the HUD is judged by; motion per pixel at edges; sharp sampling (ic_sublist)
    float copyFrom, copyCam, copyPart, farFrom, farRate, step;       // the samples along a streak (ic_sublist); step: InterpSettings::sampleStep times this
    static ICQual at(int q) {
        const ICQual fast = {1, 0, 1, 0, 0, 4, 10, 4, 0, 1, 2.f, .5f, .5f, 8.f, .2f, 2.f}, best = {2, 0, 2, 1, 4, 4, 30, 8, 2, 3, 8.f, .125f, .25f, 24.f, .5f, 1.f}; if (q <= 0) return fast; if (q >= 2) return best;
        auto i = [](int a, int b) { return (a + b + 1) / 2; }; auto f = [](float a, float b) { return .5f * (a + b); };
        return {2, 1, 1, 0, i(fast.fine, best.fine), i(fast.search, best.search), i(fast.window, best.window), i(fast.hold, best.hold), i(fast.edge, best.edge), i(fast.sharp, best.sharp),
                f(fast.copyFrom, best.copyFrom), f(fast.copyCam, best.copyCam), f(fast.copyPart, best.copyPart), f(fast.farFrom, best.farFrom), f(fast.farRate, best.farRate), f(fast.step, best.step)};
    }
};
// Configs in a row, each on what comes out of the one before. A blur of a blur is one blur whose shutter opens and closes more slowly: every frame the
// last config makes is a weighted mean of moments of the clip itself, and that mean is what's drawn - from the recorded frames, in one pass. The picture
// isn't taken from a picture of a picture, so nothing is lost on the way: the HUD is lifted off and put back once, motion is looked for once, the mouse
// and the clip's own timing hold for all of it. shutter(): those moments, on the grid of `rate` a second, as weights round a middle one
struct ICChain {
    struct Step { double src = 0, interp = 0, out = 0; bool cont = false, dyn = false; double floor = .3; std::vector<double> w; std::function<void(int, std::vector<double>&)> wFor; double last = -1; };
    std::vector<Step> s; double rate = 0; int r = 0;
    bool smooth() const { for (auto& q : s) if (q.cont) return true; return false; }
    bool on() const { return s.size() > 1; }
    // rate for a clip of src fps, and r, the most moments either side of the middle there can be
    void init(double src, double gapless) {
        const double out = s.back().out; double half = 0; for (auto& q : s) half += .5 * (double)q.w.size() / q.interp + (!q.cont && q.interp <= q.src + 0.5 ? 1. / q.src : 0.);
        if (smooth()) rate = std::ceil(gapless / out - 1e-6) * out;
        else if (s[0].interp <= src + 0.5) { rate = src; for (auto& q : s) half += 1. / q.src; }
        else {                                                         // every moment on a step of its own, where there's a rate they all share
            auto gcd = [](long long a, long long b) { while (b) { const long long t = a % b; a = b; b = t; } return a; }; long long l = 1; for (auto& q : s) { const long long n = std::max(1LL, std::llround(q.interp)); l = l / gcd(l, n) * n; if (l > 30000) break; }
            rate = l <= 30000 ? (double)l : std::ceil(9600. / s[0].interp) * s[0].interp; for (auto& q : s) half += 1. / q.src; }
        r = (int)std::ceil(half * rate) + 1; }
    typedef std::vector<double> V; std::map<std::vector<int>, std::pair<int, V>> made;   // (the smooth ones, by how long each config's shutter is: first moment, weights)
    // the k-th frame out; px: how far the fastest thing moves in a second (0: nothing does, < 0: not known), g: a gap too small to be seen
    void shutter(int64_t k, double px, double g, int64_t& c, V& w) {
        double t = (double)k / s.back().out; w.clear();
        if (smooth()) {
            for (size_t i = s.size(); i-- > 1; ) { if (s[i].cont || s[i].interp > s[i].src + 0.5) break; t = std::floor(t * s[i].src + 1e-6) / s[i].src; }
            std::vector<int> n; for (auto& q : s) { int m = (int)q.w.size(); if (q.cont && q.dyn && q.wFor) {
                    double a = q.last < 0 ? 1. : q.last; if (px >= 0) { const double M = px / q.out; a = std::min(1., std::max(q.floor, M > g ? 1. - g / M : 0.)); if (a > .9) a = 1.; if (q.last >= 0 && a < q.last - .06) a = q.last - .06; } q.last = a;   // (InterpEngine::dynAmount)
                    m = std::max(1, std::min(m, (int)((double)m * a + .5) | 1)); } n.push_back(m); }
            auto it = made.find(n); if (it == made.end()) {
                const int F = 9; const double G = rate * F; V d(1, 1.);        // nine steps to one of rate's
                for (size_t i = 0; i < s.size(); i++) { const Step& q = s[i]; if (!q.cont) continue; V z; if (n[i] == (int)q.w.size()) z = q.w; else q.wFor(n[i], z);
                    const bool ends = z.size() >= 3 && (int)z.size() == (int)(q.interp / q.out + 1e-6) + 1;   // (one more than the frame's time: half of each end - InterpEngine::render)
                    const double h = .5 * (double)(z.size() - (ends ? 1 : 0)) / q.interp; const int R = (int)std::ceil(h * G - .5); V e((size_t)(2 * R + 1), 0.);
                    for (size_t j = 0; j < z.size(); j++) { double a = ((double)j - (double)(z.size() / 2) - .5) / q.interp, b = a + 1. / q.interp, m = z[j]; if (ends && (j == 0 || j + 1 == z.size())) { m *= .5; (j ? b : a) = ((double)j - (double)(z.size() / 2)) / q.interp; }
                        for (int x = std::max(0, (int)std::floor(a * G + .5) + R); x <= 2 * R && x - R - .5 < b * G; x++) { const double lo = std::max(a * G, x - R - .5), hi = std::min(b * G, x - R + .5); if (hi > lo) e[(size_t)x] += m * (hi - lo) / ((b - a) * G); } }
                    V o(d.size() + e.size() - 1, 0.); for (size_t x = 0; x < d.size(); x++) if (d[x] != 0) for (size_t y = 0; y < e.size(); y++) o[x + y] += d[x] * e[y]; d.swap(o); }
                const int D = (int)d.size() / 2, R = (D + F / 2) / F; V z((size_t)(2 * R + 1), 0.); double all = 0; for (int x = 0; x < (int)d.size(); x++) { const int m = (x - D + R * F + F / 2) / F; z[(size_t)std::max(0, std::min(2 * R, m))] += d[(size_t)x]; all += d[(size_t)x]; }
                // the tips, where the shutter is all but closed: a sliver of the next recorded frame's time costs a whole pass and can't be seen
                size_t a = 0, b = z.size(); double x = 0; while (a + 1 < b && x + z[a] < .002 * all) x += z[a++]; double y = 0; while (b > a + 1 && y + z[b - 1] < .002 * all) y += z[--b]; V v(z.begin() + (long)a, z.begin() + (long)b); for (double& u : v) u /= all - x - y;
                if (made.size() > 256) made.clear(); it = made.emplace(n, std::make_pair((int)a - R, std::move(v))).first; }
            c = std::llround(std::floor(t * rate + 1e-6)) + it->second.first; w = it->second.second;
        } else {                                                       // moments one by one, as Blur's frames are
            std::vector<std::pair<double, double>> p, q; const Step& z = s.back(); p.push_back({std::floor(t * z.interp + 1e-6) / z.interp, 1.});
            for (size_t i = s.size(); i-- > 0; ) { const Step& e = s[i]; q.clear(); const int R = (int)e.w.size() / 2; const bool in = e.interp > e.src + 0.5;
                for (auto& u : p) for (int j = -R; j <= R; j++) { double x = u.first + j / e.interp; if (i && !in) { const double f = std::max(0., std::floor(x * e.src + 1e-6)); x = std::floor(f * s[i - 1].interp / e.src + 1e-6) / s[i - 1].interp; } q.push_back({x, u.second * e.w[(size_t)(j + R)]}); }   // (in: between the frames of the config before, wherever that is)
                std::sort(q.begin(), q.end()); p.clear(); for (auto& u : q) if (!p.empty() && u.first - p.back().first < 1e-7) p.back().second += u.second; else p.push_back(u); }
            const bool in = s[0].interp > s[0].src + 0.5; auto at = [&](double x) { return x * rate + 1e-5; }; c = (int64_t)std::floor(at(p[0].first)); const int64_t e = (int64_t)std::floor(at(p.back().first)) + 1; w.assign((size_t)(e - c + 1), 0.);
            for (auto& u : p) { const double x = at(u.first), f = in ? std::max(0., x - std::floor(x) - 2e-5) : 0.; const size_t i = (size_t)((int64_t)std::floor(x) - c); w[i] += u.second * (1. - f); if (f > 0) w[i + 1] += u.second * f; }
            while (w.size() > 1 && w.back() == 0) w.pop_back(); }
        if (w.size() % 2 == 0) w.push_back(0.); c += (int64_t)(w.size() / 2);   // (c: the middle one)
    }
};
struct InterpSettings {
    std::shared_ptr<ICChain> chain;                     // configs in a row: instead of weights
    int quality = 2;                                    // with hq: 0 Fast, 1 Middle, 2 Perfect (ICQual)
    bool manualBlend = false;
    double rgbGamma = 1.0;
    double srcFps = 240, interpFps = 240, outFps = 60;  // interpFps == srcFps -> plain Blur blending of real frames
    std::vector<double> weights;                        // Blur weights over the window (odd count)
    int noBlocks = 1;                                   // "Never show blocks": 0 off, 1 auto (fast moments), 2 on (see smoothK)
    bool dynamic = false; double dynFloor = 0.3;        // dynamic blur: per output frame window (InterpEngine::dynAmount), at least dynFloor of the full one
    std::function<void(int, std::vector<double>&)> weightsFor;   // the weights for an n-frame window (n odd)
    bool dedup = false; double dedupThreshold = 0.001;  // Blur: frame vs previous frame, normalized mean luma difference
    int dedupRange = 2;                                 // Blur: how far ahead to look for a changed frame (-1 = unlimited)
    int filt = 0; float bright = 0, cont = 1, sat = 1;
    bool accurate = false;                              // slower, wider motion search (pre-interpolation stage)
    float sampleStep = IC_STEP_DEF;                            // samples are at most this many pixels apart along the motion (0 = one per sub-frame)
    int stillSad = 96;                                  // 8x8 block changed by <= 1.5 levels on average: still (no motion search)
    bool hq = false;                                    // high quality blur: candidate motions near moving objects (slower)
#ifndef IC_LINEAR_DEFAULT
#define IC_LINEAR_DEFAULT false
#endif
    bool dither = false;                                // smart blur's output: slow gradients dithered instead of banded (ic_dither); never in manual blending
    bool linear = IC_LINEAR_DEFAULT;                    // blend in linear light: true brightness/contrast in motion-blurred areas
    int linearMode = 1;                                 // with linear: 1 balanced (default), 2 full true light
    bool overlayDebug = false;                          // paint pixels treated as overlay magenta (diagnosis)
    bool confFallback = true;   // fade to a plain mix where a block's motion doesn't explain it (no squares)
    bool sharp = false;                                  // sharp detail: bicubic luma sampling in the warps (Auto blur)
    bool pathDebug = false;                              // debug: tint every pixel by how it was drawn (ic_path_tint)
    bool camDraw = true;                                 // camera-model pairs: draw the in-between moments from the turn itself (ic_warp_cam)
    int camModel = 1;                                   // camera model (fast turns): 0 off, 1 auto (sources up to IC_LOWFPS fps: big motion per frame), 2 on
    bool dragLock = true;                               // objects dragged with the mouse move exactly with it (needs the cursor track)
    bool occFill = true;                                // fix the motion of covered/uncovered background from the neighbouring pairs
    bool retime = true;                                 // frame timing from the motion (uneven captures: uncapped games, frame-rate wobble)
    bool hudSharp = false;                              // solid overlays from the real frame nearest the output's centre (no mixing); clipper hud: sharp
    bool overlay = true;                                // keep static overlays (crosshair, small HUD bits) sharp over a moving picture
    bool continuous = true;                             // each sub-frame stands for its whole 1/interpFps slice of time: gap-free motion blur
};

#ifndef IC_DRAG_PTR_WARP
#define IC_DRAG_PTR_WARP 1
#endif
struct InterpEngine {
    ICBackend* be = nullptr; int W = 0, H = 0, P = 0; InterpSettings st; ICQual ql = ICQual::at(2); int r = 0;
    std::vector<uint64_t> freeGrad;
    struct Pd { uint64_t buf; int64_t pos; };
    int plateTick = 0;
    struct Fr { int made = 0, times = 0; bool cutBefore=false, fin=false, stale=false, sbOld=false; int sbHas = 0; std::vector<uint8_t> map, lum; std::vector<HudRegions::Box> boxes; uint64_t buf = 0, pl = 0, reg = 0, grad = 0;   // pl: the frame without its HUD (0: has none), reg: the panels of the HUD in it, fin: both final, stale: pl still has to be made (Fast: fresh()), sbOld: the strips too
        int64_t pos = 0; double tau = 0; bool tauOk = false; uint64_t pyr[4] = {0, 0, 0, 0}; uint64_t sb[10] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0}; ic_cursor cur{0, 0, 0, 0, 0}; uint64_t sprite = 0; std::vector<Pd> mids; };   // mids: recorded frames between the one before and this (keyStep)
    // the tiles' lists (candidate motions per 32x32): Fast draws without them - but round a painted pointer, and where something is dragged
    // (Fast: once, for the HUD; none of what comes after reads them but round a painted pointer and where something is dragged)
    bool lists() const { return !lite() || hasCursor || dragOn(); }
    bool tilesOf(uint64_t a, uint64_t b) { return !lists() || be->tiles(a, b, bw[0], bh[0]); }
    bool hasCursor = false;                             // clip carries exact cursor data
    // 0: frames have the cursor painted in - lift it off and redraw it on its true path
    // 1: lift it off and leave it off (first stage of a two-stage pipeline)
    // 2: frames are cursor-free - draw it on every output frame (second stage)
    int curMode = 0;
    // cursor per source frame: 'drawn' = exactly where the recorder painted it (masking), 'path' = smooth sub-pixel path (redraw)
    std::vector<ic_cursor> curDrawn, curPath; std::vector<uint64_t> curSpr;
    std::deque<Pd> pend; int64_t lastIn = -1;
    std::deque<int64_t> dupPos, stillPos;                  // dedup: dropped repeats / repeats kept (still stretches), by slot
    uint64_t bgBuf = 0; bool bgInit = false;            // last clean (cursor-free) view of every pixel   // dedup: duplicates waiting for a changed frame
    std::vector<uint64_t> freeOwn;
    struct Pr { int vk = 0; float vh[2][9]; int nth = 0; float th[IC_WAYS - 1][13]; int midSlot = -1, midN = 0; double midZ[IC_MIDS] = {}, midU[IC_MIDS] = {}, midK[IC_MIDS + 2] = {}, midD[IC_MIDS] = {}; bool midRd = false; int64_t p0, p1; mutable uint64_t hv[2] = {0, 0}; uint64_t own = 0, fab = 0, fba = 0, cA = 0, cB = 0, sA = 0, sB = 0; bool cut = false, camDone = false, camFix = false, confDone = false, calm = false; int need = 1023; int slot = -1, texSlot = -1, imgSlot = -1; double m = -1, mx = 0, my = 0, mf = 0; float smk = 0.f, gx = 0.f, gy = 0.f;
                int tOk = 0, fOk = -1; double tx = 0, ty = 0, fx = 0, fy = 0;   // how far the view went (px at the picture's middle): by the turn found, by most of the picture's blocks (see easeOf)
                bool camOn = false, camSure = false; float camW[3] = {0, 0, 0}, camF = 0, camH[9], camHi[9];   // the camera turn applied to the fields (camFinish): rotation vector, focal length
                // dragged object: candidate shifts (dc, dn), their block SADs (dsad, read back via dslot), the decision (drag, d, box,
                // block map dR, pixel mask dM)
                int dn = 0, dc[6] = {0, 0, 0, 0, 0, 0}, dslot = -1; uint64_t dsad = 0, dR = 0, dM = 0; bool dragDone = false, drag = false; int ddx = 0, ddy = 0, dbox[4] = {0, 0, 0, 0}; };   // m: typical motion (px), from slot
    std::deque<Fr> frames; std::deque<Pr> pairs; std::vector<uint64_t> freeFrames, freeFields, freePyr[4], freeSb, freeDsad, freeDR, freeDM, freeConf;
    std::vector<uint64_t> freeFence;                    // per freeFrames entry: work that may still read it
    bool sideDiff = false;                              // frames arrive on the backend's side queue (decoder input)
    int L = 0; int lw[5], lh[5], bw[5], bh[5]; uint64_t tmpF[2][5] = {{0}}; uint64_t tmpW[2] = {0, 0};   // per-level temp fields, 2 directions
    uint64_t accY = 0, accUV = 0;
    std::vector<float> gammaTables;
    size_t colourBytes() const { return (size_t)W*H*(st.rgbGamma==1.0 ? 2 : 8); }
    uint64_t edgeTmp = 0, edgeTmp2 = 0, objTmp = 0, srch = 0, stillA = 0, stillB = 0;                // scratch fields for the edge / repeating-texture fixes
    // the moving part of the picture: the frame less still bars along its sides (taskbar, title bar, the surroundings of a
    // windowed game), found from the motion: the rows / columns at each side where nearly every block holds still while the
    // middle moves. Read from the previous pair's field (copied back meanwhile: no wait); the bars barely ever change.
    float vpFast = 0.f, vpLost = 1.f, smkLast = 0.f;   // the last pair's fastest motion, and the smoothing it got (smoothK)
    int vp[6] = {0, 0, 0, 0, 0, 0};   // viewport l,t,r,b + the picture's overall motion (median, last pair) for ic_alias_fix_block
    int vpPar = 0; bool vpPend = false; std::vector<short> vpF;
    void viewport() {
        if (!vp[2]) { vp[0] = 0; vp[1] = 0; vp[2] = W; vp[3] = H; }
        const int BW = bw[0], BH = bh[0]; const size_t nb = (size_t)BW * BH;
        if (vpPend && (vpF.resize(nb * 2), be->fieldRead(9000 + (vpPar ^ 1), vpF.data(), nb * 4))) {
            auto still = [&](int x, int y) { const short* v = &vpF[2 * ((size_t)y * BW + x)]; return std::abs(v[0]) <= 1 && std::abs(v[1]) <= 1; };
            std::vector<float> mid; for (int y = BH / 4; y < 3 * BH / 4; y += 2) for (int x = BW / 4; x < 3 * BW / 4; x += 2) { const short* v = &vpF[2 * ((size_t)y * BW + x)]; mid.push_back(std::max(std::abs(v[0]), std::abs(v[1]))); }
            {   // the overall motion: a candidate the repeating-texture fix can't get from the neighbourhood when a whole region aliased
                std::vector<int> gx, gy; for (int y = BH / 8; y < 7 * BH / 8; y += 2) for (int x = BW / 8; x < 7 * BW / 8; x += 2) { const short* v = &vpF[2 * ((size_t)y * BW + x)]; gx.push_back(v[0]); gy.push_back(v[1]); }
                if (!gx.empty()) { std::nth_element(gx.begin(), gx.begin() + gx.size() / 2, gx.end()); std::nth_element(gy.begin(), gy.begin() + gy.size() / 2, gy.end()); vp[4] = gx[gx.size() / 2]; vp[5] = gy[gy.size() / 2]; }
            }
            {   // the fast motion of the picture (80th percentile of block lengths: a fifth of the picture or more - a turn, not a casing,
                // a pole going by
                // or a particle flying past, which would smooth away the very motion that moves it): "Never show blocks" on Auto (smoothK)
                std::vector<float> mg; mg.reserve((size_t)BW * BH / 4);
                for (int y = 0; y < BH; y += 2) for (int x = 0; x < BW; x += 2) { const short* v = &vpF[2 * ((size_t)y * BW + x)]; mg.push_back(std::hypot((float)v[0], (float)v[1])); }
                if (!mg.empty()) { const size_t k = std::min(mg.size() - 1, mg.size() * 80 / 100); std::nth_element(mg.begin(), mg.begin() + k, mg.end()); vpFast = mg[k]; }
                // and how much of it the search lost: blocks that go another way than most of the eight around them
                size_t lost = 0, all = 0;
                for (int y = 1; y + 1 < BH; y += 2) for (int x = 1; x + 1 < BW; x += 2) {
                    const short* v = &vpF[2 * ((size_t)y * BW + x)]; const int tol = std::max(2, std::max(std::abs((int)v[0]), std::abs((int)v[1])) / 8); int like = 0;
                    for (int k = 0; k < 9; k++) { const short* u = &vpF[2 * ((size_t)(y + k / 3 - 1) * BW + x + k % 3 - 1)]; like += std::abs(u[0] - v[0]) <= tol && std::abs(u[1] - v[1]) <= tol; }
                    all++; lost += like < 5;
                }
                vpLost = all ? (float)lost / (float)all : 1.f;
            }
            std::nth_element(mid.begin(), mid.begin() + mid.size() / 2, mid.end());
            if (!mid.empty() && mid[mid.size() / 2] >= 3.f) {          // the middle moves: the bars can be told
                auto rowStill = [&](int y) { int n = 0; for (int x = 0; x < BW; x++) n += still(x, y); return n >= BW * 9 / 10; };
                auto colStill = [&](int x) { int n = 0; for (int y = 0; y < BH; y++) n += still(x, y); return n >= BH * 9 / 10; };
                int t = 0, b = BH, l = 0, r = BW;
                while (t < BH / 12 && rowStill(t)) t++;
                while (b > BH - BH / 12 && rowStill(b - 1)) b--;
                while (l < BW / 12 && colStill(l)) l++;
                while (r > BW - BW / 12 && colStill(r - 1)) r--;
                if (icEnv("VPDBG")) fprintf(stderr, "vp %d %d %d %d g %d %d\n", l * 8, t * 8, r * 8, b * 8, vp[4], vp[5]);
                vp[0] = l * 8; vp[1] = t * 8; vp[2] = std::min(W, r * 8); vp[3] = std::min(H, b * 8);
            }
        }
        vpPend = false;
    }
    // which streak copies (ic_box_px) the pair's motion has a use for: bit 0..4 along x, 5..9 along y - a copy stands for its width's worth of
    // samples from four times that travel on. At 240 fps and up most moments move too little for any, and all ten were made for every frame.
    int streakNeed() const {
        const size_t nb = (size_t)bw[0] * bh[0]; if (vpF.size() < nb * 2) return 1023;
        size_t n[10] = {}, all = 0;
        for (size_t k = 0; k < nb; k += 3) { const int x = std::abs((int)vpF[2 * k]), y = std::abs((int)vpF[2 * k + 1]), m = std::max(x, y), a = y > x ? 5 : 0; all++; for (int i = 0; i < 5 && m >= (i ? (int)((7 << i) * .25f / ql.copyPart) : (int)ql.copyFrom); i++) n[a + i]++; }
        int need = 0; for (int i = 0; i < 10; i++) if (n[i] * (lite() ? IC_LT_STRIPPED : 200) >= all && n[i] && (i % 5 < 4 || !st.hq)) need |= 1 << i;   // (half a percent of the picture; the widest one is the plain path's only)
        return need;
    }
    // ---- the whole picture's motion, found directly. A fast flick moves everything further than the block search reaches; the
    // field then comes out smoothly wrong (no jumps to catch) and the in-between frames break into blocks. The shift that lays
    // the two frames best on each other is found on the smallest pyramid level by trying every shift (up to a third of the
    // picture), then refined two levels finer - it can't miss, whatever the speed. It becomes the "overall motion" every
    // cleanup pass offers each block (ic_alias_fix_block takes it where it matches, ic_fb_fill_block where nothing agrees).
    std::vector<uint8_t> gsA, gsB;
    // only where the picture changed between the two (what stands still - the HUD, a hand, a taskbar - would vote for "no
    // motion" and hide the turn)
    static int64_t gsSad(const uint8_t* A, const uint8_t* B, int w, int h, int dx, int dy, int st, int64_t& n) {
        int64_t s = 0; n = 0;
        const int x0 = std::max(0, -dx), x1 = std::min(w, w - dx), y0 = std::max(0, -dy), y1 = std::min(h, h - dy);
        for (int y = y0; y < y1; y += st) { const uint8_t* a = A + (size_t)y * w; const uint8_t* b = B + (size_t)(y + dy) * w + dx; const uint8_t* b0 = B + (size_t)y * w;
            for (int x = x0; x < x1; x += st) { if (std::abs((int)a[x] - (int)b0[x]) < 6) continue; s += std::abs((int)a[x] - (int)b[x]); n++; } }
        return s;
    }
    bool readLvl(const Fr& F, int l, std::vector<uint8_t>& out, int slot) {
        const size_t n = (size_t)lw[l] * lh[l]; out.resize(n);
        if (l == 0) return false;
        return be->fieldCopy(slot, lvl(F, l), n) && be->fieldRead(slot, out.data(), n);
    }
    void globalShift(const Fr& A, const Fr& B) {
        if (L < 2) return;
        const int l = L, w = lw[l], h = lh[l];
        if (!readLvl(A, l, gsA, 9200) || !readLvl(B, l, gsB, 9201)) return;
        const int Rx = w / 3, Ry = h / 3; int64_t best = INT64_MAX; int bx = 0, by = 0, n0 = 1;
        for (int dy = -Ry; dy <= Ry; dy += 2) for (int dx = -Rx; dx <= Rx; dx += 2) {   // every other shift, every other pixel
            int64_t n; const int64_t sd = gsSad(gsA.data(), gsB.data(), w, h, dx, dy, 2, n);
            if (n < (int64_t)(w / 2) * (h / 2) / 12) continue;              // (enough changed picture overlapping to judge)
            const int64_t sc2 = sd * 1024 / n + 60 * (std::abs(dx) + std::abs(dy));   // (a far shift must match clearly better: repeating ground matches itself far away)
            if (sc2 < best) { best = sc2; bx = dx; by = dy; }
        }
        best = INT64_MAX; int cx = bx, cy = by;
        for (int dy = by - 2; dy <= by + 2; dy++) for (int dx = bx - 2; dx <= bx + 2; dx++) {
            int64_t n; const int64_t sd = gsSad(gsA.data(), gsB.data(), w, h, dx, dy, 1, n); if (!n) continue;
            if (sd * 1024 / n < best) { best = sd * 1024 / n; cx = dx; cy = dy; }
        }
        // two levels finer (4x the detail): around the coarse answer
        const int lf = l - 2, wf = lw[lf], hf = lh[lf];
        int fx = cx * 4, fy = cy * 4;
        if (lf >= 1 && readLvl(A, lf, gsA, 9200) && readLvl(B, lf, gsB, 9201)) {
            best = INT64_MAX; int ex = fx, ey = fy;
            for (int dy = fy - 5; dy <= fy + 5; dy++) for (int dx = fx - 5; dx <= fx + 5; dx++) {
                int64_t n; const int64_t sd = gsSad(gsA.data(), gsB.data(), wf, hf, dx, dy, 2, n); if (!n) continue;
                if (sd * 1024 / n < best) { best = sd * 1024 / n; ex = dx; ey = dy; }
            }
            fx = ex; fy = ey;
            // only if it clearly beats what the motion field already says (the field's median) - else that stays
            const int sc0 = (W + wf - 1) / wf, px = vp[4] / sc0, py = vp[5] / sc0;
            int64_t n1, n2; const int64_t s1 = gsSad(gsA.data(), gsB.data(), wf, hf, fx, fy, 2, n1), s2 = gsSad(gsA.data(), gsB.data(), wf, hf, px, py, 2, n2);
            if (!n1 || (n2 && s1 * 1024 / n1 * 100 > s2 * 1024 / n2 * 85)) { if (icEnv("GSDBG")) fprintf(stderr, "global shift kept field %d %d\n", vp[4], vp[5]); return; }
        } else return;
        const int sc = (W + wf - 1) / wf;
        vp[4] = fx * sc; vp[5] = fy * sc;
        if (icEnv("GSDBG")) fprintf(stderr, "global shift %d %d (level %d)\n", vp[4], vp[5], lf >= 1 ? lf : l);
    }
    // "Never show blocks" for this pair: On 1, Off 0; Auto from the clip's own motion - the fastest things in the picture (last
    // pair's 80th percentile, full-resolution px per frame) against what the block search follows cleanly. Up to 1.5% of the
    // width per frame (29 px at 1080p) the detailed field is kept; from 3% it's fully smoothed; between, partly. So a slow
    // stretch keeps every edge, a flick never shows blocks - decided moment by moment, from this clip's own frame rate and
    // speed (a 360 fps clip almost never gets there, a 60 fps one in every fast turn). Eases off over a few pairs.
    float smoothK() {
        if (st.noBlocks == 0) return 0.f;
        if (st.noBlocks == 2) return 1.f;
        const float t0 = 0.015f * (float)W, t1 = 0.03f * (float)W;   // (29 / 58 px at 1080p: turns get smooth a little sooner)
        float k = std::min(1.f, std::max(0.f, (vpFast - t0) / (t1 - t0)));
        // ... and only as far as the search really is lost (none up to 5% of the blocks, all of it from 10%): a fast moment it follows well has
        // no blocks to hide, and the smoothing then only blurs each thing's motion into its neighbour's
        k *= std::min(1.f, std::max(0.f, (vpLost - 0.05f) * 20.f));
        k = std::max(k, smkLast - 0.25f); smkLast = k;
        return k;
    }
    uint64_t holdBuf = 0;                               // the HUD's place in the frame shown (ic_ovl_hold_px)
    int hudRate = 0, hudTick = 0; uint64_t ovlC = 0;                                  // static overlay detector state per pixel (see ic_ovl_count)
    int64_t nextOut = 0, srcCount = 0, lastPos = -1; bool ended = false;
    std::function<uint64_t(int64_t)> outBuf;           // where to render output k (NV12, pitch P)
    std::function<bool(uint64_t, int64_t)> emit;
    std::string err; int64_t dupDropped = 0, cuts = 0;

    size_t frameBytes() const { return (size_t)P * H * 3 / 2; }
    size_t fieldBytes() const {                         // field + room for the high quality mode's per-tile motion candidates
        return (size_t)bw[0] * bh[0] * 4 + (size_t)ic_tiles_w(bw[0]) * ((bh[0] + IC_TILE - 1) / IC_TILE) * IC_TSTRIDE * 2
             + (st.overlay ? (size_t)ic_ovl_pair_bytes(W, H) : 0);   // + static overlay mask and its tile flags
    }
    bool init(ICBackend* b, int w, int h, int pitch, const InterpSettings& s) {
        be = b; W = w; H = h; P = pitch; st = s; if (st.hq) { ql = ICQual::at(st.quality); st.sampleStep *= ql.step; }
        if (lite()) st.confFallback = st.occFill = false;            // (its drawing asks for neither)
        // auto at high frame rates: the motion search alone does better on the fields, so the camera model only runs when the clip
        // has raw mouse data - then for turns the picture can't tell, and to draw big turns exactly (camFinish)
        camMouseOnly = st.camModel == 1 && st.srcFps > IC_LOWFPS;
        if (st.interpFps < st.srcFps) st.interpFps = st.srcFps;
        r = st.chain ? st.chain->r : (int)st.weights.size() / 2;
        lw[0] = W; lh[0] = H; L = 0;
        // pyramid down to 1/8 (a 1/16 level was tested: too coarse, its wrong guesses spread down and cost time)
        // low frame-rate sources (60 fps: 4x the motion per frame of 240) get one level more: the same search, relative to the motion
        const int maxL = st.manualBlend && !st.dedup && st.interpFps==st.srcFps ? 0 : st.srcFps <= IC_LOWFPS ? 4 : 3, minW = maxL > 3 ? 32 : 64, minH = maxL > 3 ? 18 : 36;
        while (L < maxL && lw[L] / 2 >= minW && lh[L] / 2 >= minH) { lw[L + 1] = (lw[L] + 1) / 2; lh[L + 1] = (lh[L] + 1) / 2; L++; }
        for (int i = 0; i <= L; i++) { bw[i] = (lw[i] + 7) / 8; bh[i] = (lh[i] + 7) / 8; }
        for (int d = 0; d < 2; d++) for (int i = 0; i <= L; i++) if (!be->alloc(tmpF[d][i], (size_t)bw[i] * bh[i] * 4)) return fail("out of GPU memory");
        for (int d = 0; d < 2; d++) if (!be->alloc(tmpW[d], (size_t)bw[L] * bh[L] * 4)) return fail("out of GPU memory");
        if (!be->alloc(accY, (size_t)W * H * 4) || !be->alloc(accUV, colourBytes() + (st.rgbGamma==1.0 ? 0 : 2*IC_GAMMA_SIZE*sizeof(float)))) return fail("out of GPU memory");
        if(st.rgbGamma!=1.0) {
            gammaTables.resize(2*IC_GAMMA_SIZE);
            for(int i=0;i<IC_GAMMA_SIZE;i++){
                double x=(double)i/(IC_GAMMA_SIZE-1);
                gammaTables[i]=(float)std::pow(x,st.rgbGamma);
                gammaTables[i+IC_GAMMA_SIZE]=(float)std::pow(x,1.0/st.rgbGamma);
            }
            if(!be->upload(accUV+colourBytes(),gammaTables.data(),gammaTables.size()*sizeof(float))) return fail("gamma table upload failed");
        }
        if (st.overlay && (!be->alloc(ovlC, (size_t)ic_ovl_state_bytes(W, H)) || !be->zero(ovlC, (size_t)ic_ovl_state_bytes(W, H)))) return fail("out of GPU memory");
        if (hudOn() && !be->alloc(holdBuf, (size_t)W * H)) return fail("out of GPU memory");
        return true;
    }
    ~InterpEngine() { if (icEnv("PLDBG")) fprintf(stderr, "plates %ld again %ld plans %lld\n", platesAll, replates, (long long)planMade);
        if (!be) return;
        for (auto& f : frames) relFrame(f);
        for (auto& d : pend) be->release(d.buf); for (auto& d : midPend) be->release(d.buf); for (auto& f : frames) for (auto& d : f.mids) be->release(d.buf);
        for (auto& p : pairs) { be->release(p.fab); be->release(p.fba); relDrag(p); relConf(p); }
        for (auto h : freeConf) be->release(h); for (auto h : freeSm) be->release(h);
        be->release(camTexBuf); for (auto& q : plans) be->release(q.buf);
        for (auto h : freeDsad) be->release(h); for (auto h : freeDR) be->release(h); for (auto h : freeDM) be->release(h); be->release(dragExt);
        for (auto f : freeFence) if (f) be->waitFence(f);
        for (auto h : freeFrames) be->release(h);
        for (auto h : freeFields) be->release(h);
        for (int i = 0; i < 4; i++) for (auto h : freePyr[i]) be->release(h);
        for (auto h : freeSb) be->release(h); for (auto h : freeGrad) be->release(h); for (auto h : freeOwn) be->release(h); for (auto h : freeHv) be->release(h);
        for (int d = 0; d < 2; d++) for (int i = 0; i <= L; i++) be->release(tmpF[d][i]);
        for (int d = 0; d < 2; d++) be->release(tmpW[d]);
        be->release(turnBuf); be->release(midBuf);
        be->release(accY); be->release(accUV); be->release(bgBuf); be->release(ovlC); be->release(holdBuf); be->release(cell4); be->release(hudV[0]); be->release(hudV[1]); be->release(seeBuf); for (auto h : freePl) be->release(h); for (auto h : freeReg) be->release(h);
        for (uint64_t h : {edgeTmp, edgeTmp2, objTmp, srch, stillA, stillB}) be->release(h);
    }
    bool fail(const char* m) { err = m; return false; }
    // caller fills this NV12 buffer (pitch P) and hands it back with pushFrame()
    void recycle(uint64_t b) { freeFrames.push_back(b); freeFence.push_back(sideDiff ? be->fence() : 0); }
    uint64_t acquireFrame() {
        // the frame freed longest ago first: its fence (the blending that last read it) is the one most likely done already, so
        // the decoder doesn't wait for the whole blending queue (taking the newest one serialised decoding behind blending)
        if (freeFrames.size() > (sideDiff ? 2u : 0u)) {
            uint64_t h = freeFrames.front(); freeFrames.erase(freeFrames.begin());
            uint64_t f = freeFence.front(); freeFence.erase(freeFence.begin()); if (f) be->waitFence(f);
            return h;
        }
        uint64_t h = 0; return be->alloc(h, frameBytes()) ? h : 0;
    }
    void relFrame(Fr& f) {
        if (f.pl) freePl.push_back(f.pl); if (f.reg) freeReg.push_back(f.reg); f.pl = f.reg = 0;
        if (f.buf) recycle(f.buf); for (auto& d : f.mids) recycle(d.buf); f.mids.clear();
        for (int i = 0; i < 4; i++) if (f.pyr[i]) freePyr[i].push_back(f.pyr[i]);   // pooled: a GPU free waits for the whole GPU to go idle
        for (int i = 0; i < 10; i++) if (f.sb[i]) freeSb.push_back(f.sb[i]);
        for (auto& q : f.sb) q = 0;
        if (f.grad) freeGrad.push_back(f.grad); f.grad = 0;
        f.buf = 0; for (auto& q : f.pyr) q = 0;
    }
    uint64_t getField() { if (!freeFields.empty()) { uint64_t h = freeFields.back(); freeFields.pop_back(); return h; } uint64_t h = 0; return be->alloc(h, fieldBytes()) ? h : 0; }
    uint64_t lvl(const Fr& f, int i) const { return i == 0 ? img(f) : f.pyr[i - 1]; }
    static uint64_t img(const Fr& f) { return f.pl ? f.pl : f.buf; }
    // the frame without its HUD, from what the pair before it and the one after found (either 0: none yet)
    // (what's asked for again, stage 1, is only done when the frame is drawn from - fresh() - so once and not each time something new is known. 0 both at once)
    bool plate(Fr& f, const Fr* before, const Pr* q0, const Fr* after, const Pr* q1, bool again = false, int stage = 0) {
        if (stage != 2) { std::vector<uint8_t> was; if (lite() && f.pl && stage == 1) was = f.map; if (again) { if (hudAny) hud.blend(hudOut, f.map, W, H); } else if (hudAny) f.map = hudOut; else f.map.clear(); HudRegions::stamp(f.map, f.boxes, W, H); if (stage == 1) { if (lite() && f.pl && !f.stale && (f.times >= 2 || sameMap(was, f.map, f.lum))) f.map.swap(was); else f.stale = true; return true; } }   // (Fast: only where it makes a difference)
        if (!f.pl) { if (!freePl.empty()) { f.pl = freePl.back(); freePl.pop_back(); } else if (!be->alloc(f.pl, frameBytes() + (size_t)ic_hud_tail(bw[0], bh[0]))) return fail("out of GPU memory"); }
        f.stale = false; f.made = ++plateTick; f.times++; platesAll++; replates += again;
        if (!f.map.empty()) { if (!f.reg) { f.reg = poolGet(freeReg, (size_t)ic_hud_reg_bytes(W, H)); if (!f.reg) return fail("out of GPU memory"); } if (!be->upload(f.reg, f.map.data(), f.map.size())) return fail("upload failed"); }
        else if (f.reg) { freeReg.push_back(f.reg); f.reg = 0; }
        if (f.grad) { freeGrad.push_back(f.grad); f.grad = 0; }      // (its blocks' detail: of the new copy)
        const size_t vb = (size_t)bw[0] * bh[0] * 4; if ((!hudV[0] && !be->alloc(hudV[0], vb)) || (!hudV[1] && !be->alloc(hudV[1], vb)) || (!seeBuf && !be->alloc(seeBuf, (size_t)W * H))) return fail("out of GPU memory");
        uint64_t v0 = hudV[0], v1 = hudV[1]; bool n0 = q0 != nullptr, n1 = q1 != nullptr;
        if (lite()) {                                                  // (Fast: each looked for once - what's found out about the HUD later hardly moves them)
            if (q0 && !(n0 = !q0->hv[1])) v0 = q0->hv[1]; else if (q0) { v0 = q0->hv[1] = poolGet(freeHv, vb); if (!v0) return fail("out of GPU memory"); }
            if (q1 && !(n1 = !q1->hv[0])) v1 = q1->hv[0]; else if (q1) { v1 = q1->hv[0] = poolGet(freeHv, vb); if (!v1) return fail("out of GPU memory"); }
        }
        const bool lk = stage == 3 && ql.look; if (lk) { n0 = n1 = false; v0 = v1 = 0; }
        if (!be->hudSee(f.buf, seeBuf, q0 ? q0->fab : 0, q1 ? q1->fab : 0, f.reg, P, W, H, bw[0], bh[0])) return fail("picture behind the HUD failed"); const uint64_t see = lite() ? 0 : seeBuf;
        if ((n0 && !be->hudVec(f.buf, before->buf, q0->fab, see, -1, P, W, H, bw[0], bh[0], v0)) || (n1 && !be->hudVec(f.buf, after->buf, q1->fab, see, 1, P, W, H, bw[0], bh[0], v1))) return fail("picture behind the HUD failed");
        return be->hudPlate(f.buf, f.pl, seeBuf, before ? img(*before) : 0, after ? img(*after) : 0, q0 && !lk ? v0 : 0, q1 && !lk ? v1 : 0, f.reg, mixed() ? (lk ? 10 : 2) : lite() ? 10 | (after && !after->pl ? 1 : 0) | (before && !before->pl ? 4 : 0) : 0, P, W, H, bw[0], bh[0]) || fail("picture behind the HUD failed");
    }
    long replates = 0, platesAll = 0;
    // would map b take the HUD off a frame (v: how bright it is, by cells) as a did? Next to nothing new is known of; what a panel showed through it stays about what it was -
    // a shutter that mixes a frame whose panel was taken for see-through with one where it wasn't has a dark patch in it. (Where the edges are changes all the time and hardly matters)
    bool sameMap(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, const std::vector<uint8_t>& v) const {
        const size_t n = (size_t)ic_ovl_b4w(W) * ic_ovl_b4h(H); if (a.empty() || b.empty() || v.size() != n) return a.size() == b.size() && a.empty(); size_t more = 0, less = 0, other = 0;
        const float *x = (const float*)(a.data() + ic_al16((ic_sz)n)), *y = (const float*)(b.data() + ic_al16((ic_sz)n)); auto behind = [](const float* t, float q) { return t[0] < IC_HUD_OPAQUE ? -99.f : (q - t[1]) / t[0]; };   // (-99: nothing, solid)
        for (size_t i = 0; i < n; i++) { const int p = a[i], q = b[i]; if (p == q && !p) continue; more += !p && q; less += p && !q; if (p != 255 && q != 255 && std::fabs(behind(x + 4 * p, v[i]) - behind(y + 4 * q, v[i])) > 6.f) other++; }
        return more <= n / 400 && less <= n / 50 && other <= 12;
    }
    // the first n frames for good: every pair that sees their HUD is in. Something known only now goes back through the pairs first, and the
    // frames that had been settled without it are done again (outputs still to come use them)
    bool settle(size_t n) {
        const bool news = hudAny0 && hud.news; hudAny0 = false;
        if (news) for (size_t i = pairs.size(); i-- > 1; ) { Pr &q = pairs[i - 1], &x = pairs[i]; if (q.cut || x.cut || q.p1 != x.p0) continue; const Fr *A = nullptr, *B = nullptr; for (auto& f : frames) { if (f.pos == q.p0) A = &f; if (f.pos == q.p1) B = &f; } if (!A || !B) break;
            if (!be->hudBack(A->buf, B->buf, q.fab, x.fab, P, W, H, bw[0], bh[0])) return fail("overlay detection failed"); }
        for (size_t i = 0; i < n && i < frames.size(); i++) { Fr& f = frames[i]; const bool again = f.fin; if (f.fin && !news) continue; const Pr *a = nullptr, *b = nullptr;
            for (auto& q : pairs) if (!q.cut) { if (q.p1 == f.pos && i && frames[i - 1].pos == q.p0) a = &q; if (q.p0 == f.pos && i + 1 < frames.size() && frames[i + 1].pos == q.p1) b = &q; }
            if (again || lite() || f.pl) {                                 // (the copy it has does for the looking until it's drawn from; Fast looks at the frames as they are)
                if (!plate(f, nullptr, nullptr, nullptr, nullptr, again, 1)) return false; f.fin = f.sbOld = true; continue; }
            if (!plate(f, a ? &frames[i - 1] : nullptr, a, b ? &frames[i + 1] : nullptr, b)) return false; f.fin = f.sbOld = true; }
        if (news) planTick0 = true;
        return true;
    }
    // before a frame is drawn from (look: only looked at, no streak copies): what was put off until now
    bool fresh(const Fr* g, bool look = false) {
        if (!g || !(g->stale || (g->sbOld && !look))) return true; size_t i = 0; while (i < frames.size() && &frames[i] != g) i++; if (i >= frames.size()) return true; Fr& f = frames[i]; const Pr *a = nullptr, *b = nullptr;
        for (auto& q : pairs) if (!q.cut) { if (q.p1 == f.pos && i && frames[i - 1].pos == q.p0) a = &q; if (q.p0 == f.pos && i + 1 < frames.size() && frames[i + 1].pos == q.p1) b = &q; }
        if (!look) f.sbOld = false; return (!f.stale || plate(f, a ? &frames[i - 1] : nullptr, a, b ? &frames[i + 1] : nullptr, b, true, 2)) && (look || streaks(f, lite() && !camActive() && (!a || !f.mids.empty()) && (!b || !frames[i + 1].mids.empty()) ? 0 : (a ? a->need : 0) | (b ? b->need : 0)));   // (with recorded frames between, and no turn of its own to follow, nobody reads them: ic_lite_quad)
    }
    // the HUD's panels: their map is made by the GPU with each pair and worked out here one pair later (no waiting)
    HudRegions hud; std::vector<uint8_t> hudIn, hudOut, hudOut0; bool hudNew = false, hudRead = false, hudBoxes = false, hudAny = false, hudAny0 = false, hudPend = false, planTick0 = false; int hudPar = 0; uint64_t cell4 = 0; std::vector<uint64_t> freeReg;
    // what the last pair's cells say. Asked for once all of that pair's work is with the GPU (commit), so that the two are busy at the same time
    void hudLook() {
        if (!hudPend) return; const size_t n = (size_t)ic_ovl_b4w(W) * ic_ovl_b4h(H) * 5;
        hudIn.resize(n); hudPend = false; const bool read = be->fieldRead(9200 + (hudPar ^ 1), hudIn.data(), n); hud.pace = (float)(keyFps() / st.outFps); hudNew = read && hud.update(hudIn.data(), W, H, hudOut0); hudRead = true;
        hudBoxes = read && !frames.empty(); }
    bool panels(uint64_t F, uint64_t fab, bool next) {
        const size_t n = (size_t)ic_ovl_b4w(W) * ic_ovl_b4h(H) * 5; hudLook();
        if (hudRead) { hudRead = false; hudAny = hudNew; if (hudBoxes) hudOut.swap(hudOut0); hudAny0 = true;
            if (hudBoxes) { if (lite()) frames.back().lum.assign(hudIn.begin() + (ptrdiff_t)(4 * n / 5), hudIn.begin() + (ptrdiff_t)n); frames.back().boxes = hud.made; frames.back().boxes.insert(frames.back().boxes.end(), hud.holes.begin(), hud.holes.end()); if (frames.size() > 1) { auto& q = frames[frames.size() - 2].boxes; q.insert(q.end(), hud.lost.begin(), hud.lost.end()); }
                for (size_t g = 0; g < 2; g++) if (!hud.late[g].empty() && frames.size() > g + 2) { auto& q = frames[frames.size() - 3 - g].boxes; q.insert(q.end(), hud.late[g].begin(), hud.late[g].end()); hud.news = true; } } }
        if (!next) return true;
        if (!cell4 && !be->alloc(cell4, n)) return fail("out of GPU memory");
        hudPend = be->hudCells(F, fab, P, W, H, bw[0], bh[0], cell4) && be->fieldCopy(9200 + hudPar, cell4, n); hudPar ^= 1; return true;
    }
    std::vector<uint64_t> freePl; uint64_t hudV[2] = {0, 0}, seeBuf = 0;
    int lp(int i) const { return i == 0 ? P : lw[i]; }

    // field: a(x) ~ b(x + v), at full resolution, 8x8 blocks. tf/ts: previous pair's field in the same direction and the gap ratio
    bool motion(const Fr& a, const Fr& b, uint64_t out, int d, uint64_t tf, float ts) {
        for (int i = L; i >= 0; i--) {
            int R = i == L ? IC_COARSE_R : (!st.accurate ? 2 : !st.hq ? 4 : i ? ql.search : ql.fine), lambda = i == L ? 4 : 8;
            if (lite() && i < L && i < 2) R |= 1 << 9;
            if (i == L && L > 0 && st.srcFps <= IC_LOWFPS) R |= 1 << 8;   // wide search: only where motion can exceed the normal reach (low frame rates)
            if (!be->me(lvl(a, i), lvl(b, i), lp(i), lw[i], lh[i], i == L ? 0 : tmpF[d][i + 1], i == L ? 0 : bw[i + 1], i == L ? 0 : bh[i + 1],
                        i == L && L > 0 && st.srcFps <= IC_LOWFPS ? tmpW[d] : tmpF[d][i], bw[i], bh[i], R, lambda, tf, bw[0], bh[0], i, ts, i == 0 ? st.stillSad : 0, i == 0 ? ovlC : 0, turnOn ? turnBuf : 0, d)) return fail("motion search failed");
            if (i == L && L > 0 && st.srcFps <= IC_LOWFPS && !be->wideClean(tmpW[d], tmpF[d][i], bw[i], bh[i], tf, bw[0], bh[0], i, ts, R, lvl(a, i), lvl(b, i), lp(i), lw[i], lh[i])) return fail("motion search failed");
        }
        return be->median(tmpF[d][0], out, bw[0], bh[0]) || fail("median failed");
    }

    // ---- cursor track (set once by the caller, one entry per source frame index). vis 2: painted in the frame, but not a pointer that's really
    // there: lifted off and not drawn again
    void setCursorTrack(std::vector<ic_cursor> drawn, std::vector<uint64_t> spr) {
        curDrawn = std::move(drawn); curSpr = std::move(spr); curPath = curDrawn;
        curSpr.resize(curDrawn.size(), 0); for (auto& c : curPath) if (c.vis == 2) c.vis = 0;
        // Windows only reports a new pointer position when it composes a frame, so older recordings (and moments where the
        // desktop ran slower than the capture) show the pointer moving in steps: move, hold, hold, move. Short holds that sit
        // inside a continuous movement are timing artefacts, not real stops - spread the motion evenly across them.
        size_t n = curPath.size();
        auto same = [&](size_t a, size_t b) { return curPath[a].vis && curPath[b].vis && curSpr[a] == curSpr[b] && curPath[a].x == curPath[b].x && curPath[a].y == curPath[b].y; };
        auto link = [&](size_t a, size_t b) { return curPath[a].vis && curPath[b].vis && curSpr[a] && curSpr[b]; };   // (its image may change on the way)
        size_t i = 1;
        while (i + 1 < n) {
            if (!same(i, i - 1)) { i++; continue; }
            size_t a = i - 1, b = i;                                   // hold: a .. b-1 identical
            while (b < n && same(b, a)) b++;
            if (b < n && a >= 1 && b - a - 1 <= 3 && link(a - 1, a) && link(a, b) && !same(a - 1, a)) {
                for (size_t k = a + 1; k < b; k++) {
                    float f = (float)(k - a) / (float)(b - a);
                    curPath[k].x = curDrawn[a].x + (curDrawn[b].x - curDrawn[a].x) * f;
                    curPath[k].y = curDrawn[a].y + (curDrawn[b].y - curDrawn[a].y) * f;
                }
            }
            i = b;
        }
        // Short stretches where the pointer wasn't found (up to 4 frames: a software pointer whose image just changed, a missed
        // readback) between two known positions: the redraw path goes straight through them instead of stopping - a stop
        // and a jump is a gap in the streak. (Nothing is lifted there: where it wasn't found, it isn't known where it was.)
        // Holds next to such a stretch are spread over it as well.
        for (size_t k = 1; k + 1 < n; k++) {
            if (curPath[k].vis && curSpr[k]) continue;
            size_t a = k - 1; if (!curPath[a].vis || !curSpr[a]) continue;
            while (a > 0 && curPath[a - 1].vis && curSpr[a - 1] && curPath[a - 1].x == curPath[a].x && curPath[a - 1].y == curPath[a].y && k - a < 4) a--;   // a hold just before
            size_t b = k; while (b < n && (!curPath[b].vis || !curSpr[b])) b++;
            if (b >= n || b - k > 4) { k = b; continue; }
            // only a pointer that kept moving the same way through it: one a game hid (Minecraft taking the mouse, a menu
            // closing) comes back somewhere else or not moving alike - drawing it there showed a mouse the recording never had
            {   const float sx = (curPath[b].x - curPath[a].x) / (float)(b - a), sy = (curPath[b].y - curPath[a].y) / (float)(b - a);
                float px = 0, py = 0; if (a > 0 && curPath[a - 1].vis && curSpr[a - 1]) { px = curPath[a].x - curPath[a - 1].x; py = curPath[a].y - curPath[a - 1].y; }
                const float st = std::hypot(sx, sy), pv = std::hypot(px, py);
                if (st > 3.f * pv + 6.f || curSpr[a] != curSpr[b]) { k = b; continue; } }
            for (size_t m = a + 1; m < b; m++) {
                const float f = (float)(m - a) / (float)(b - a); const size_t src = f < 0.5f ? a : b;
                curPath[m] = curPath[src]; curSpr[m] = curSpr[src];
                curPath[m].x = curPath[a].x + (curPath[b].x - curPath[a].x) * f; curPath[m].y = curPath[a].y + (curPath[b].y - curPath[a].y) * f;
            }
            k = b;
        }
        if (!icEnv("NOCURSMOOTH")) smoothCursorPath();
    }
    // The pointer's position is read when the desktop composes a frame, and that isn't in step with the capture: a pointer
    // moving evenly is recorded 3, 8, 7, 4, 4, 8, 3 px apart. Drawn as it was recorded, its streak is bright where the steps
    // are short and faint where they're long - lumps along it that read as separate pointers. Where it moves continuously
    // (visible, no stop, no jump of its image's hotspot) its path is smoothed over +-2 frames (binomial weights): the same
    // trajectory, even speed. Stops, starts and turns of a few frames stay as they were (a window of 5 can't span them).
    void smoothCursorPath() {
        const size_t n = curPath.size(); if (n < 5) return;
        std::vector<ic_cursor> sm = curPath;
        const int R = icEnv("CURSM") ? atoi(icEnv("CURSM")) : 2; std::vector<float> wt(2 * R + 1); float ws = 0;
        for (int j = -R; j <= R; j++) { wt[j + R] = std::exp(-0.5f * (float)(j * j) / (0.25f * R * R + 0.25f)); ws += wt[j + R]; }
        for (auto& v : wt) v /= ws;
        for (size_t k = R; k + R < n; k++) {
            bool ok = true; int still = 0;
            for (size_t j = k - R; j <= k + R && ok; j++) {
                if (!curPath[j].vis || !curSpr[j]) ok = false;
                else if (j > k - R) {
                    const float dx = curPath[j].x - curPath[j - 1].x, dy = curPath[j].y - curPath[j - 1].y;
                    if (dx == 0 && dy == 0) still++;
                    if (dx * dx + dy * dy > 400.f * 400.f) ok = false;   // a jump (teleport), not motion
                }
            }
            if (!ok || still >= 2) continue;                           // a stop (or the start of one): as recorded
            float x = 0, y = 0; for (int j = 0; j <= 2 * R; j++) { x += wt[j] * curPath[k - R + j].x; y += wt[j] * curPath[k - R + j].y; }
            sm[k].x = x; sm[k].y = y;
        }
        curPath.swap(sm);
    }
    // Painted in the frames and not really there (vis 2): with the HUD kept out of the blur it's taken out with it - what's behind comes from the
    // frames around (ic_hud_plate_quad) - and left out when the HUD is drawn on again. (Without that: lifted off like the pointer is.)
    std::map<uint64_t, std::vector<std::array<int, 2>>> goneRows;      // per image: from..to of what it paints, row by row
    template <class F> bool gone(int64_t pos, F row) const {           // row(y, from, to), a little more all round: its soft edge and what the encoder made of it
        if (goneRows.empty() || pos < 0 || pos >= (int64_t)curDrawn.size() || curDrawn[(size_t)pos].vis != 2) return true;
        const auto it = goneRows.find(curSpr[(size_t)pos]); if (it == goneRows.end()) return true;
        const int X = (int)curDrawn[(size_t)pos].x, Y = (int)curDrawn[(size_t)pos].y, n = (int)it->second.size();
        for (int y = std::max(-2, -Y); y < std::min(n + 2, H - Y); y++) {
            int a = W, b = 0; for (int k = std::max(0, y - 2); k <= std::min(n - 1, y + 2); k++) if (it->second[(size_t)k][1] > it->second[(size_t)k][0]) { a = std::min(a, X + it->second[(size_t)k][0] - 2); b = std::max(b, X + it->second[(size_t)k][1] + 2); }
            a = std::max(a, 0); b = std::min(b, W); if (a < b && !row(Y + y, a, b)) return false;
        }
        return true;
    }
    bool goneOut(const Pr& pr) {                                       // a pair's HUD: this belongs to it
        ic_u8* M = ic_ovl_mask((const short*)(uintptr_t)pr.fab, bw[0], bh[0]); ic_u8* T = ic_ovl_flags((const short*)(uintptr_t)pr.fab, bw[0], bh[0], W, H); const int tw = ic_ovl_tw(W), th = ic_ovl_th(H);
        for (int64_t at : {pr.p0, pr.p1}) {
            int x0 = W, x1 = 0, y0 = H, y1 = 0;
            if (!gone(at, [&](int y, int a, int b) { x0 = std::min(x0, a); x1 = std::max(x1, b); y0 = std::min(y0, y); y1 = std::max(y1, y); return be->zero((uint64_t)(uintptr_t)(M + (size_t)y * W + a), (size_t)(b - a), 255); })) return false;
            if (x0 < x1) for (int t = std::max(0, (y0 - 16) >> 5); t <= std::min(th - 1, (y1 + 16) >> 5); t++) { const int a = std::max(0, (x0 - 16) >> 5), b = std::min(tw - 1, (x1 + 16) >> 5); if (!be->zero((uint64_t)(uintptr_t)(T + t * tw + a), (size_t)(b - a + 1), 1)) return false; }
        }
        return true;
    }
    void cursorOf(int64_t pos, ic_cursor& c, uint64_t& sp) const {
        c = ic_cursor{0, 0, 0, 0, 0}; sp = 0;
        if (pos >= 0 && pos < (int64_t)curDrawn.size()) { c = curDrawn[(size_t)pos]; sp = curSpr[(size_t)pos]; if (!sp) c.vis = 0; }
    }
    // ---- the pointer between frames. New recordings carry the pointer as the mouse moved it (every mouse report, up to its
    // polling rate: "path" in the cursor data, positions in source frames); between two frames the redrawn cursor follows
    // that, so a fast curve stays a curve at any frame rate. The live pointer leads where Windows draws it in the frames by
    // a fraction of a frame: that lag is measured from the clip (the shift that best lays the path over the drawn
    // positions) and so is the small offset left (the hotspot mapping), smoothed over a few frames - the timing stays the
    // mouse's own, even. Clips without it: a smooth curve (centripetal Catmull-Rom) through the frames' positions instead of
    // straight lines between them.
    std::vector<double> fpPos; std::vector<float> fpX, fpY, fpCx, fpCy; std::vector<uint8_t> fpOk; double fpLag = 0; bool hasFine = false;
    bool fineRaw(double s, float& x, float& y) const {
        if (fpPos.empty() || s < fpPos.front() || s > fpPos.back() + 0.5) return false;
        size_t k = (size_t)(std::upper_bound(fpPos.begin(), fpPos.end(), s) - fpPos.begin());
        if (k == 0) return false;
        const size_t a = k - 1;
        // no report for a whole frame: it stood still (reports only come when it moves). Otherwise a curve through the reports
        // (Catmull-Rom: older clips have only a couple per frame, and straight pieces between them showed as corners)
        if (k >= fpPos.size() || fpPos[k] - fpPos[a] > 1.0) { x = fpX[a]; y = fpY[a]; return true; }
        const float f = (float)((s - fpPos[a]) / std::max(1e-9, fpPos[k] - fpPos[a]));
        const bool hp = a > 0 && fpPos[a] - fpPos[a - 1] <= 1.0, hn = k + 1 < fpPos.size() && fpPos[k + 1] - fpPos[k] <= 1.0;
        auto cr = [&](const std::vector<float>& v) {
            const float p1 = v[a], p2 = v[k], p0 = hp ? v[a - 1] : 2 * p1 - p2, p3 = hn ? v[k + 1] : 2 * p2 - p1;
            const float f2 = f * f, f3 = f2 * f;
            return 0.5f * (2 * p1 + (p2 - p0) * f + (2 * p0 - 5 * p1 + 4 * p2 - p3) * f2 + (3 * p1 - p0 - 3 * p2 + p3) * f3);
        };
        x = cr(fpX); y = cr(fpY); return true;
    }
    void setCursorFine(std::vector<double> pos, std::vector<float> x, std::vector<float> y) {
        fpPos = std::move(pos); fpX = std::move(x); fpY = std::move(y); hasFine = false;
        const size_t n = curDrawn.size();
        if (fpPos.size() < 8 || n < 3) return;
        // only a path finer than the frames helps: a pointer polled slower than the recording's fps (here ~125 Hz at 360 fps)
        // has fewer points than the frames themselves, and laying the streak along it broke it into lumps and gaps
        { const double span = fpPos.back() - fpPos.front(); if (span <= 0 || (double)fpPos.size() < span * 1.5) return; }
        // the lag: the shift that lays the path best over where the frames show the cursor, while it moves
        double best = 1e30, bestLag = 0.5;
        for (int li = -50; li <= 200; li++) {
            const double lag = li * 0.01; double e = 0; int m = 0;
            for (size_t k = 1; k < n; k++) {
                const ic_cursor& d = curDrawn[k]; const ic_cursor& p = curDrawn[k - 1];
                if (!d.vis || !p.vis || !curSpr[k] || std::fabs(d.x - p.x) + std::fabs(d.y - p.y) < 3) continue;
                float lx, ly; if (!fineRaw((double)k - lag, lx, ly)) continue;
                const double dx = d.x - lx, dy = d.y - ly; e += std::min(dx * dx + dy * dy, 400.0 * 400.0); m++;
            }
            if (m >= 6 && e / m < best) { best = e / m; bestLag = lag; }
        }
        if (best >= 1e29) return;
        fpLag = bestLag;
        // the offset left, per frame, exactly (not smoothed): at every real frame the path goes through where that frame shows
        // the cursor - that's where it's lifted off; a smoothed offset missed it by a few px and left the painted copies standing
        std::vector<float> cx(n, 0), cy(n, 0); std::vector<uint8_t> ok(n, 0);
        for (size_t k = 0; k < n; k++) {
            const ic_cursor& d = curDrawn[k]; float lx, ly;
            if (!d.vis || !curSpr[k] || !fineRaw((double)k - fpLag, lx, ly)) continue;
            cx[k] = d.x - lx; cy[k] = d.y - ly; ok[k] = std::fabs(cx[k]) + std::fabs(cy[k]) < 60.f;
        }
        fpCx.assign(n, 0); fpCy.assign(n, 0); fpOk.assign(n, 0);
        for (size_t k = 0; k < n; k++) {
            if (!ok[k]) continue;
            fpCx[k] = cx[k]; fpCy[k] = cy[k]; fpOk[k] = 1;
        }
        hasFine = true;
        if (icEnv("CURDBG")) fprintf(stderr, "cursor path: %zu reports, lag %.2f frames, fit %.1f px\n", fpPos.size(), fpLag, std::sqrt(best));
    }
    // the position between frames a (n0) and b (n0 + 1), f of the way
    void pathXY(int64_t n0, float f, const ic_cursor& a, const ic_cursor& b, float& x, float& y) const {
        if (f <= 0.f) { x = a.x; y = a.y; return; }               // the real frames: exactly where they show it
        if (f >= 1.f) { x = b.x; y = b.y; return; }
        if (hasFine && n0 >= 0 && n0 + 1 < (int64_t)fpOk.size() && fpOk[(size_t)n0] && fpOk[(size_t)n0 + 1]) {
            float lx, ly;
            if (fineRaw((double)n0 + f - fpLag, lx, ly)) {
                x = lx + fpCx[(size_t)n0] + (fpCx[(size_t)n0 + 1] - fpCx[(size_t)n0]) * f;
                y = ly + fpCy[(size_t)n0] + (fpCy[(size_t)n0 + 1] - fpCy[(size_t)n0]) * f;
                return;
            }
        }
        // centripetal Catmull-Rom through the neighbours (a missing or unlinked one: continued straight)
        auto linked = [&](int64_t i) { return i >= 0 && i < (int64_t)curPath.size() && curPath[(size_t)i].vis && curSpr[(size_t)i]; };
        float p0x = 2 * a.x - b.x, p0y = 2 * a.y - b.y, p3x = 2 * b.x - a.x, p3y = 2 * b.y - a.y;
        if (linked(n0 - 1)) { p0x = curPath[(size_t)n0 - 1].x; p0y = curPath[(size_t)n0 - 1].y; }
        if (linked(n0 + 2)) { p3x = curPath[(size_t)n0 + 2].x; p3y = curPath[(size_t)n0 + 2].y; }
        auto dist = [](float ax, float ay, float bx, float by) { return std::max(1e-3f, std::sqrt(std::sqrt((bx - ax) * (bx - ax) + (by - ay) * (by - ay)))); };
        const float t0 = 0, t1 = t0 + dist(p0x, p0y, a.x, a.y), t2 = t1 + dist(a.x, a.y, b.x, b.y), t3 = t2 + dist(b.x, b.y, p3x, p3y);
        if (t2 - t1 < 1e-2f) { x = a.x + (b.x - a.x) * f; y = a.y + (b.y - a.y) * f; return; }   // (not moving)
        const float t = t1 + (t2 - t1) * f;
        auto cr = [&](float P0, float P1, float P2, float P3) {
            const float A1 = (t1 - t) / (t1 - t0) * P0 + (t - t0) / (t1 - t0) * P1;
            const float A2 = (t2 - t) / (t2 - t1) * P1 + (t - t1) / (t2 - t1) * P2;
            const float A3 = (t3 - t) / (t3 - t2) * P2 + (t - t2) / (t3 - t2) * P3;
            const float B1 = (t2 - t) / (t2 - t0) * A1 + (t - t0) / (t2 - t0) * A2;
            const float B2 = (t3 - t) / (t3 - t1) * A2 + (t - t1) / (t3 - t1) * A3;
            return (t2 - t) / (t2 - t1) * B1 + (t - t1) / (t2 - t1) * B2;
        };
        x = cr(p0x, a.x, b.x, p3x); y = cr(p0y, a.y, b.y, p3y);
    }
    // the cursor at (fractional) source position s, on the smooth path
    void cursorAt(double s, ic_cursor& c, uint64_t& sp) const {
        c = ic_cursor{0, 0, 0, 0, 0}; sp = 0;
        if (!hasCursor || curPath.empty()) return;
        int64_t n0 = (int64_t)std::floor(s + 1e-9); float f = (float)(s - (double)n0);
        if (n0 < 0) { n0 = 0; f = 0; }
        if (n0 >= (int64_t)curPath.size() - 1) { n0 = (int64_t)curPath.size() - 1; f = 0; }
        const ic_cursor& a = curPath[(size_t)n0];
        if (f <= 1e-6f) { c = a; sp = curSpr[(size_t)n0]; }
        else {
            const ic_cursor& b = curPath[(size_t)n0 + 1]; uint64_t sa = curSpr[(size_t)n0], sb = curSpr[(size_t)n0 + 1];
            if (a.vis && b.vis && sa && sb) { c = f < 0.5f ? a : b; pathXY(n0, f, a, b, c.x, c.y); sp = f < 0.5f ? sa : sb; }   // (image switches halfway, position stays on the path)
            else if (f < 0.5f) { c = a; sp = sa; } else { c = b; sp = sb; }
        }
        if (!sp) c.vis = 0;
    }
    ic_rect2 cursorRects(int64_t p0, int64_t p1) const {
        ic_rect2 r; r.n = 0;
        for (int64_t q : {p0, p1}) {
            ic_cursor c; uint64_t sp; cursorOf(q, c, sp);
            if (!c.vis) continue;
            r.x0[r.n] = (int)c.x - 1; r.y0[r.n] = (int)c.y - 1; r.x1[r.n] = (int)c.x + c.sw + 1; r.y1[r.n] = (int)c.y + c.sh + 1; r.n++;
        }
        return r;
    }

    // ---- input. Deduplication follows Blur: a frame that barely differs from the frame before it is a duplicate; a
    // duplicate is dropped and rebuilt by interpolation only if a changed frame follows within 'range' frames, so still
    // or slowly-changing stretches (a selection box growing, the slow end of a scroll) keep their real frames.
    // a clip without a frame rate of its own: frame pos (pushed next) is really shown at t (in frames), not on its slot
    std::unordered_map<int64_t, double> vfrTau; void exactTau(int64_t pos, double t) { vfrTau[pos] = t; }
    bool pushFrame(uint64_t buf, int64_t pos) {
        if (pos <= lastIn) { recycle(buf); return true; }
        lastIn = pos; srcCount = pos + 1;
        if ((frames.empty() && pend.empty()) || (st.manualBlend && !st.dedup && st.interpFps==st.srcFps)) return commit(buf, pos, false);
        Pd prev = !pend.empty() ? pend.back() : !midPend.empty() ? midPend.back() : Pd{frames.back().buf, frames.back().pos};
        double md = 0;
        if (!be->meanDiff(prev.buf, buf, P, W, H, cursorRects(prev.pos, pos), md, sideDiff)) return fail("diff failed");
        if (icEnv("DEDUPDBG")) fprintf(stderr, "md %lld %.3f\n", (long long)pos, md);
        mdSum += md; bool cut = md>48. || (!st.manualBlend && be->sceneJump);
        // another scene, or the same one far on? A flick of the mouse changes the picture as much as a cut does (and was taken for one: a sharp frame in the middle of the smear).
        // What's still the same place can be laid over the last frame, however far it turned or however bright it got - and two shots alike in brightness can't
        if (!st.manualBlend && (cut || md >= IC_CUT_LOOK) && lookView(prev.buf, prev.pos, buf, pos)) {
            const double c = std::min(viewS[4], viewS[5]); const bool same = c < IC_CUT_SAME * (viewTex + 2) || viewFlat < IC_CUT_SAME; cut = !same && (cut || md >= IC_CUT_LOOK);
            if (icEnv("CUTDBG")) fprintf(stderr, "view %lld md %.1f u %.3f v %.3f k %.2f r %.3f cost %.1f of %.1f tex %.1f flat %.2f -> %s\n", (long long)pos, md, viewS[0], viewS[1], viewS[2], viewS[3], viewS[4], viewS[5], viewTex, viewFlat, cut ? "CUT" : ""); }
        int range = st.dedupRange < 0 ? 32 : st.dedupRange;          // "unlimited": capped so held frames stay bounded
        if (!cut && st.dedup && range > 0 && md < st.dedupThreshold * 255.0) {
            pend.push_back({buf, pos});                                // wait: does a changed frame come within 'range'?
            if ((int)pend.size() > range) { Pd d = pend.front(); pend.pop_front(); stillPos.push_back(d.pos); return commit(d.buf, d.pos, false); }   // no: keep it
            return true;
        }
        // A cut cannot interpolate the preceding hold. Keep its real duration.
        if (cut && !pend.empty() && !flushPend()) return false;
        for (auto& d : pend) { recycle(d.buf); dupDropped++; dupPos.push_back(d.pos); }
        pend.clear();
        // Fast: motion and HUD from every few frames only, the ones between just drawn from (IC_KEYFPS)
        if (const int ks = keyStep(); ks > 1) {
            if (!midPend.empty() && (cut || pos - midPend.back().pos > 2)) { Pd d = midPend.back(); midPend.pop_back(); if (!commit(d.buf, d.pos, false)) return false; }   // (a cut, frames missing: right up to there)
            if (!cut && pos - frames.back().pos < ks) { midPend.push_back({buf, pos}); return true; } }
        return commit(buf, pos, cut);                            // big jump: scene cut, don't morph
    }
    // How many recorded frames one step of the motion takes. The way things go within 1/110 s is as good as straight, so past that rate the search, the HUD's
    // detection and all else that's done once a pair needn't be done more often; what the frames between show is not lost, each moment is drawn from the nearest one
    std::vector<Pd> midPend; int keyStep() const { return lite() && st.interpFps > st.srcFps + 1e-6 ? std::max(1, (int)(st.srcFps / IC_KEYFPS)) : 1; }
    double keyFps() const { return st.srcFps / keyStep(); }
    bool flushPend() {
        std::deque<Pd> q; q.swap(pend);
        for (auto& d : q) { stillPos.push_back(d.pos); if (!commit(d.buf, d.pos, false)) return false; }
        if (!midPend.empty()) { Pd d = midPend.back(); midPend.pop_back(); return commit(d.buf, d.pos, false); }
        return true;
    }
    // streak copies of a frame (fast sampling of long smears, see ic_box_px): 2..32 px, along x then y. Of the frame without its HUD, so not
    // before the pair after it is known.
    // Both synthesis paths require !sl.lin before sampling streak copies.
    bool streaks(Fr& f, int need = 1023) {
        if (!cont() || (st.linear && st.linearMode)) return true;
        if (lite()) {                                                  // Fast: strips (ic_strip_word), those the pairs' motion can use
            int have = 0; f.sbHas = 0;
            for (int v = 0; v < 2; v++) { int top = 0; for (int i = 0; i < 5; i++) if (need >> (5 * v + i) & 1) top = i + 1; top = std::min(top, IC_STRIPS); while (top && !ic_strip_ok(W, H, top)) top--; if (!top) continue;
                if (f.sb[v]) {} else if (!freeSb.empty()) { f.sb[v] = freeSb.back(); freeSb.pop_back(); } else if (!be->alloc(f.sb[v], frameBytes())) return fail("out of GPU memory");
                for (int k = 1; k <= top; k++) { if (!be->strip(img(f), f.sb[v], P, W, H, v, k)) return fail("streak copy failed"); have |= 1 << (4 * v + k - 1); } }
            f.sbHas = have; return true;
        }
        for (int i = 8; i >= 0; i--) if (i != 4 && (need >> (i + 1) & 1)) need |= 1 << i;   // (each is made from the one half as wide)
        f.sbHas = need;
        for (int i = 0; i < 10; i++) if (need >> i & 1) {
            if (f.sb[i]) {} else if (!freeSb.empty()) { f.sb[i] = freeSb.back(); freeSb.pop_back(); }
            else if (!be->alloc(f.sb[i], frameBytes())) return fail("out of GPU memory");
            if (!be->box(img(f), (i % 5) ? f.sb[i - 1] : 0, f.sb[i], P, W, H, 2 << (i % 5), i >= 5)) return fail("streak copy failed");
        }
        return true;
    }
    bool commit(uint64_t buf, int64_t pos, bool cut) {
        Fr f; f.cutBefore=cut; if(cut) {cuts++; bgInit=false;} f.buf = buf; f.pos = pos;
        if (!midPend.empty()) { std::vector<Pd> q; q.swap(midPend); const size_t n = q.size(), k = std::min<size_t>(n, IC_MIDS); size_t u = 0; for (size_t i = 0; i < n; i++) if (u < k && i == (2 * u + 1) * n / (2 * k)) { f.mids.push_back(q[i]); u++; } else recycle(q[i].buf); }
        cursorOf(pos, f.cur, f.sprite); if (f.cur.vis == 2 && hudOn() && (st.interpFps > st.srcFps + 1e-6 || st.dedup) && goneRows.count(f.sprite)) { f.cur.vis = 0; f.sprite = 0; }
        if (hasCursor && curMode != 2) {
            if (!bgBuf && !be->alloc(bgBuf, frameBytes())) return fail("out of GPU memory");
            ic_rect2 ex; ex.n = 0; if (bgInit) ex = cursorRects(pos, pos); ex.n = std::min(ex.n, 1);
            if (!be->bgUpdate(buf, bgBuf, P, W, H, ex)) return fail("background update failed");
            bgInit = true;
        }
        for (int i = 1; i <= L; i++) {
            if (!freePyr[i - 1].empty()) { f.pyr[i - 1] = freePyr[i - 1].back(); freePyr[i - 1].pop_back(); }   // same queue: reuse is ordered
            else if (!be->alloc(f.pyr[i - 1], (size_t)lw[i] * lh[i])) return fail("out of GPU memory");
            if (!be->down(lvl(f, i - 1), lp(i - 1), lw[i - 1], lh[i - 1], f.pyr[i - 1], lw[i], lw[i], lh[i])) return fail("downsample failed");
        }
        turnOn = false;                                                // the view's way as a whole, for the search (interp_turn.h)
        if (st.hq && !st.manualBlend && !cut && !frames.empty() && mdSum >= IC_TURN_MD && !icEnv("NOTURN") && (viewA == frames.back().pos && viewB == pos || lookView(frames.back().buf, frames.back().pos, buf, pos))) {
            if (!icEnv("NOTHING")) lookThing(frames.back().buf, buf); else memset(thingS, 0, sizeof thingS);
            if (viewS[6] > 0 || thingS[6] > 0) { float both[IC_WAYS * IC_TURN_FL]; memcpy(both, viewS, sizeof viewS); memcpy(both + IC_TURN_FL, thingS, sizeof thingS);
                if ((!turnBuf && !be->alloc(turnBuf, sizeof both)) || !be->upload(turnBuf, both, sizeof both)) return fail("out of GPU memory"); turnOn = true; } }
        mdSum = 0;
        if (!hudOn() && !streaks(f)) return false;
        if (!frames.empty() && (st.interpFps > st.srcFps + 1e-6 || st.dedup)) {
            Pr pr; pr.p0 = frames.back().pos; pr.p1 = pos; pr.cut = cut; if (cut) { smkLast = vpFast = 0; vpPend = false; std::fill(vp, vp + 6, 0); }
            const Pr* tp = (!pairs.empty() && pairs.back().p1 == pr.p0 && !pairs.back().cut) ? &pairs.back() : nullptr;
            float ts = tp ? (float)(pr.p1 - pr.p0) / (float)(tp->p1 - tp->p0) : 0.f;
            if (auto it = vfrTau.find(pos); tp && it != vfrTau.end() && frames.size() >= 2) ts = (float)std::min(8.0, std::max(0.05, (it->second - frames.back().tau) / std::max(0.05, frames.back().tau - frames[frames.size() - 2].tau)));
            pr.fab = getField(); pr.fba = getField();
            if (!pr.fab || !pr.fba) return fail("out of GPU memory");
            if (cut) { if (!be->zero(pr.fab, fieldBytes()) || !be->zero(pr.fba, fieldBytes())) return fail("cut reset failed"); if (hudOn() && (!panels(0, 0, false) || !settle(frames.size()))) return false; }
            else if (!motion(frames.back(), f, pr.fab, 0, tp ? tp->fab : 0, ts) || !motion(f, frames.back(), pr.fba, 1, tp ? tp->fba : 0, ts)) return false;
            else {
                // neighbourhood motion candidates, then the cleanup pass on both fields (fixes repeating content), then the
                // candidates again from the cleaned fields (used by high quality mode)
                uint64_t T = pr.fab + (uint64_t)bw[0] * bh[0] * 4;
                Fr& fa = frames.back(); const size_t fb0 = (size_t)bw[0] * bh[0] * 4;
                if ((!srch && !be->alloc(srch, 2 * fb0)) || (!lite() && (!be->copy(srch, pr.fab, fb0) || !be->copy(srch + fb0, pr.fba, fb0)))) return fail("out of GPU memory");   // (what the search found: ic_search_keep_block)
                // the HUD first: what holds still while the picture moves. From here on both frames are the picture without it
                if (st.overlay) {
                    { const int q = std::min(64, std::max(4, (int)std::lround(st.srcFps / (double)std::max<int64_t>(1, pr.p1 - pr.p0) / 15.))); if (q != hudRate) { hudRate = q; if (!be->zero(ovlC + ic_hud_off_rate(W, H), 1, q)) return fail("overlay detection failed"); }
                      if (q >= 12) { hudTick = hudTick >= 239 ? 0 : hudTick + 1; if (!be->zero(ovlC + ic_hud_off_rate(W, H) + 1, 1, hudTick)) return fail("overlay detection failed"); } }
                    if (!be->tiles(pr.fab, pr.fba, bw[0], bh[0]) || !be->overlay(fa.buf, f.buf, P, W, H, pr.fab, bw[0], bh[0], ovlC) || !goneOut(pr)) return fail("overlay detection failed");
                    if (hudOn()) {                                 // (the panels of the pair before are known now: the frame before last is settled, then this pair's two for now)
                        if (!panels(f.buf, pr.fab, true) || (frames.size() >= 2 && !settle(frames.size() - 1))) return false;
                        if (!lite() && !icEnv("NOPL")) if (!plate(fa, tp ? &frames[frames.size() - 2] : nullptr, tp, &f, &pr, false, 3) || !plate(f, &fa, &pr, nullptr, nullptr, false, 3)) return false;
                    }
                }
                if ((!edgeTmp && !be->alloc(edgeTmp, fb0)) || (!edgeTmp2 && !be->alloc(edgeTmp2, fb0))) return fail("out of GPU memory");
                for (int it = 0; it < (lite() ? 0 : mixed() ? ql.refine : REFINE_IT); it++) {
                    const int sm = mixed() && it < ql.refine - ql.small ? 2 : 0;   // (small things: in the last ones)
                    if (!be->tiles(pr.fab, pr.fba, bw[0], bh[0]) ||
                        !be->refine(lvl(fa, 0), lvl(f, 0), P, W, H, pr.fab, edgeTmp, T, 1, bw[0], bh[0], ovlC, sm) || !be->refine(lvl(fa, 0), lvl(f, 0), P, W, H, edgeTmp, pr.fab, T, 1, bw[0], bh[0], ovlC, sm | 1) ||
                        !be->refine(lvl(f, 0), lvl(fa, 0), P, W, H, pr.fba, edgeTmp, T, -1, bw[0], bh[0], ovlC, sm) || !be->refine(lvl(f, 0), lvl(fa, 0), P, W, H, edgeTmp, pr.fba, T, -1, bw[0], bh[0], ovlC, sm | 1)) return fail("motion cleanup failed"); }
                // flat blocks take the motion of the textured ones round them (ic_flat_fill_block): both fields
                if (!icEnv("NOFLATFILL") && !lite()) {
                    const size_t fb = (size_t)bw[0] * bh[0] * 4;
                    for (Fr* q : {&fa, &f}) if (!q->grad) { q->grad = poolGet(freeGrad, fb / 2); if (!q->grad) return fail("out of GPU memory"); if (!be->blkGrad(img(*q), P, W, H, bw[0], bh[0], q->grad)) return fail("motion cleanup failed"); }
                    if (!be->edgeFix(lvl(fa, 0), lvl(f, 0), P, W, H, pr.fab, edgeTmp, bw[0], bh[0], 11, vp, fa.grad) || !be->copy(pr.fab, edgeTmp, fb) ||
                        !be->edgeFix(lvl(f, 0), lvl(fa, 0), P, W, H, pr.fba, edgeTmp, bw[0], bh[0], 11, vp, f.grad) || !be->copy(pr.fba, edgeTmp, fb)) return fail("motion cleanup failed");
                }
                // Copy this pair before the object/overlay passes so the transfer can overlap host submission.
                if (!icEnv("NOEDGEFIX")) {
                    vpPend = be->fieldCopy(9000 + vpPar, pr.fab, (size_t)bw[0] * bh[0] * 4);
                    vpPar ^= 1;
                }
                // things flying fast on their own (ic_obj_search_block): where each frame's motion leaves pixels unexplained, then
                // the jumps between those places. Before the candidates, so the quads get the thing's motion to try
                // (with or without Auto blur: duplicates are never wanted. Fast: not in a turn, by the pair before - there everything smears, a casing with the rest)
                if (!icEnv("NOOBJ") && !(lite() && std::max(std::abs(vp[4]), std::abs(vp[5])) > 12)) {
                    const size_t fb = (size_t)bw[0] * bh[0] * 4; const bool quick = lite() || mixed(); const int vw[6] = {quick ? ql.window | (lite() ? IC_OBJ_QUARTER : IC_OBJ_HALF) : ql.window, 0, 0, 0, 0, 0}, vn[6] = {lite() ? IC_OBJ_NEAR : quick ? 0 : ql.window, 0, 0, 0, 0, 0};
                    if ((!edgeTmp && !be->alloc(edgeTmp, fb)) || (!edgeTmp2 && !be->alloc(edgeTmp2, fb)) || (!objTmp && !be->alloc(objTmp, fb))) return fail("out of GPU memory");
                    if (!be->edgeFix(lvl(fa, 0), lvl(f, 0), P, W, H, pr.fab, edgeTmp, bw[0], bh[0], 8, vp) ||
                        !be->edgeFix(lvl(f, 0), lvl(fa, 0), P, W, H, pr.fba, edgeTmp2, bw[0], bh[0], 8, vp) ||
                        !be->edgeFix(lvl(fa, 0), lvl(f, 0), P, W, H, pr.fab, objTmp, bw[0], bh[0], 9, vw, edgeTmp2) ||   // (twice, there and back: spreads over the thing)
                        !be->edgeFix(lvl(fa, 0), lvl(f, 0), P, W, H, objTmp, pr.fab, bw[0], bh[0], 9, vn, edgeTmp2) ||
                        !be->edgeFix(lvl(f, 0), lvl(fa, 0), P, W, H, pr.fba, objTmp, bw[0], bh[0], 9, vw, edgeTmp) ||
                        !be->edgeFix(lvl(f, 0), lvl(fa, 0), P, W, H, objTmp, pr.fba, bw[0], bh[0], 9, vn, edgeTmp)) return fail("motion cleanup failed");
                }
            }
            if (!cut && !icEnv("NOEDGEFIX")) {
                // the fields as the search left them: blocks it held still (the crosshair, HUD pieces) are put back after the fixes
                // below if still matches their pixels at least as well (ic_still_keep_block) - smoothing a turn, carrying motion
                // in from the edges or the area's steadiness all spread the turn's motion over them, and the crosshair smeared
                const size_t sfb = (size_t)bw[0] * bh[0] * 4;
                if ((!stillA && !be->alloc(stillA, sfb)) || (!stillB && !be->alloc(stillB, sfb))) return fail("out of GPU memory");
                if (!lite() && (!be->copy(stillA, pr.fab, sfb) || !be->copy(stillB, pr.fba, sfb))) return fail("motion cleanup failed");
                if ((!edgeTmp && !be->alloc(edgeTmp, sfb)) || (!edgeTmp2 && !be->alloc(edgeTmp2, sfb))) return fail("out of GPU memory");
                const Fr& fa = frames.back();
                if (tp && camActive()) camSolve(pairs.back());        // (viewport() has to wait for the GPU: meanwhile)
                vpFast = 0; vp[4] = vp[5] = 0; viewport();
                pr.need = streakNeed(); pr.gx = (float)vp[4]; pr.gy = (float)vp[5];             // the picture's overall motion (for ic_cf_init where nothing matches)
                // Every fix reads both fields as they were and writes new ones: they go back and forth between the pair's own buffers
                // and the scratch pair (no copying in between), and end up in the pair's own
                uint64_t cur[2] = {pr.fab, pr.fba}, alt[2] = {edgeTmp, edgeTmp2};
                auto fix = [&](int mode, const int* va, const int* vb, uint64_t oa, uint64_t ob, bool pics = true) -> bool {
                    const uint64_t a0 = pics ? lvl(fa, 0) : 0, b0 = pics ? lvl(f, 0) : 0;
                    if (!be->edgeFix(a0, b0, P, W, H, cur[0], alt[0], bw[0], bh[0], mode, va, oa) || !be->edgeFix(b0, a0, P, W, H, cur[1], alt[1], bw[0], bh[0], mode, vb, ob)) return fail("motion cleanup failed");
                    std::swap(cur[0], alt[0]); std::swap(cur[1], alt[1]); return true;
                };
                const bool li = lite();                                // (Fast: the search's look-alikes sorted out, the rest is ic_lite_own's)
                const int d0[6] = {0, 0, 0, 0, 0, 0}, d1[6] = {1, 0, 0, 0, 0, 0}; if (!li && !icEnv("NOKEEP1") && !fix(1, d0, d1, srch, srch)) return false;
                // repeating textures first (ic_alias_fix_block): each field decided again with the other one's help
                if (!icEnv("NOALIASFIX")) {
                    if (st.srcFps <= 150.0 && icEnv("GLOBALSHIFT")) globalShift(fa, f);   // (off: on repeating ground it found far look-alikes - kept to try)   // the whole picture's real motion (big flicks)
                    const int vq[6] = {vp[0], vp[1], vp[2], vp[3], -vp[4], -vp[5]};
                    if (st.srcFps <= IC_LOWFPS && !icEnv("NOFBFILL") && !fix(3, vp, vq, cur[1], cur[0], false)) return false;   // low frame rates: plain stretches first (ic_fb_fill_block)
                    if (!fix(2, vp, vq, cur[1], cur[0])) return false;
                }
                // The coarse outer 10% band replaces individual blocks with a single
                // interior translation. HQ already fits perspective and protects the HUD.
                if (!(st.hq && camActive() && st.srcFps<=IC_LOWFPS) && !li && !icEnv("NOEDGECAM") && !fix(4, vp, vp, cur[1], cur[0])) return false;   // the screen's edges follow the camera (ic_edge_cam_block)
                // steady over time (ic_temporal_block): against the previous pair's fields, when it's the pair just before
                if (!li && !icEnv("NOTEMPORAL") && !pairs.empty() && pairs.back().p1 == pr.p0 && !pairs.back().cut && pairs.back().fab && pairs.back().fba &&
                    !fix(6, vp, vp, pairs.back().fab, pairs.back().fba)) return false;
                // small things moving on their own get their motion in both fields (ic_proj_fill_block): each field from the other's view
                if (!li && !icEnv("NOPROJFILL") && !fix(7, vp, vp, cur[1], cur[0])) return false;
                // "Never show blocks" (ic_box_smooth_block): how far, for this pair
                pr.smk = smoothK();
                if (pr.smk > 0.f) {
                    const int kv[6] = {(int)(pr.smk * 1000.f), li ? 1 : 0, 0, 0, 0, 0};
                    const size_t nb = (size_t)bw[0] * bh[0];
                    if (!li && !icEnv("NOOWN")) { pr.own = poolGet(freeOwn, 5 * nb); if (!pr.own) return fail("out of GPU memory"); if (!be->own(lvl(fa, 0), lvl(f, 0), P, W, H, cur[0], cur[1], bw[0], bh[0], vp[4], vp[5], pr.own)) return fail("motion cleanup failed"); }
                    for (int pass = 0; pass < 2; pass++) if (!fix(5, kv, kv, pr.own ? pr.own + 2 * nb : 0, pr.own ? pr.own + 3 * nb : 0, false)) return false;   // twice: a 9x9 block bell, no jumps left
                }
                if (!li && !icEnv("NOSTILLKEEP") && !fix(10, vp, vp, stillA, stillB)) return false;
                if (!li && !icEnv("NOKEEP2") && !fix(1, d0, d1, srch, srch)) return false;
                if (!fix(0, vp, vp, 0, 0)) return false;                   // the picture's edges: the motion just inside carried on (ic_edge_fix_block)
                if (cur[0] != pr.fab && (!be->copy(pr.fab, cur[0], sfb) || !be->copy(pr.fba, cur[1], sfb))) return fail("motion cleanup failed");
                if (!tilesOf(pr.fab, pr.fba)) return fail("edge motion failed");
            }
            // small things, followed as things (ic_trk_*): their ways into the tiles' lists - read by the drawing, untouched by the
            // field's later fixes
            if (!cut && !lite()) {
                const size_t tb = (size_t)bw[0] * bh[0] * 4;
                if ((!edgeTmp && !be->alloc(edgeTmp, tb)) || (!edgeTmp2 && !be->alloc(edgeTmp2, tb)) || (!objTmp && !be->alloc(objTmp, tb))) return fail("out of GPU memory");
                if (!be->track(lvl(frames.back(), 0), lvl(f, 0), P, W, H, pr.fab, bw[0], bh[0], edgeTmp, edgeTmp2, objTmp, st.hq && !icEnv("NOTRK"))) return fail("small object search failed");
            }
            // the frames between: how far along each really is (the view hardly ever turns at one speed). Read back when the pair is drawn, two pairs on
            if (!cut && !f.mids.empty() && std::max(std::abs(vp[4]), std::abs(vp[5])) >= 5) {
                const Fr& fa = frames.back(); const size_t mb = (size_t)(bw[0] / 2) * bh[0]; if (!midBuf && !be->alloc(midBuf, mb * IC_MIDS)) return fail("out of GPU memory"); bool ok = true;
                for (size_t j = 0; j < f.mids.size() && ok; j++) ok = be->midAt(fa.buf, f.mids[j].buf, P, W, H, pr.fab, bw[0], bh[0], (float)((double)(f.mids[j].pos - fa.pos) / (double)(pos - fa.pos)), midBuf + j * mb);
                const int s = 9400 + (int)(midTick++ % kSlots); if (ok && be->fieldCopy(s, midBuf, mb * f.mids.size())) { pr.midSlot = s; pr.midN = (int)f.mids.size(); }
            }
            if (icEnv("FIELDDUMP") && !cut) {                         // (debugging: both fields of each pair to /tmp/fd_<p0>.bin)
                size_t nb = (size_t)bw[0] * bh[0]; std::vector<short> fa2(nb * 2), fb2(nb * 2);
                be->fieldCopy(9100, pr.fab, nb * 4); be->fieldRead(9100, fa2.data(), nb * 4); be->fieldCopy(9100, pr.fba, nb * 4); be->fieldRead(9100, fb2.data(), nb * 4);
                char fn[64]; snprintf(fn, sizeof fn, "/tmp/fd_%lld.bin", (long long)pr.p0); if (FILE* q = fopen(fn, "wb")) { fwrite(fa2.data(), 4, nb, q); fwrite(fb2.data(), 4, nb, q); fclose(q); }
            }
            if (tp && camActive()) camFinish(pairs.back(), !cut && st.occFill && !lite());    // the previous pair's camera model (its field was read back meanwhile)
            // occlusion fill (see ic_occ_fill_block): this pair's covered blocks from the previous pair, the previous pair's
            // uncovered blocks from this one; then the neighbourhood candidate lists again
            if (!cut && tp && st.occFill && !lite()) {
                if (!be->occFill(pr.fab, pr.fba, tp->fba, tp->fab, bw[0], bh[0], ts) ||
                    !be->occFill(tp->fba, tp->fab, pr.fab, pr.fba, bw[0], bh[0], ts > 0.f ? 1.f / ts : 1.f) ||
                    !tilesOf(pr.fab, pr.fba) || !tilesOf(tp->fab, tp->fba)) return fail("occlusion fill failed");
            }
            if (!pairs.empty() && !confFinish(pairs.back())) return false;   // the previous pair's fields are final now
            if (dragOn()) { if (!pairs.empty()) dragFinish(pairs.back()); if (!cut && !dragStart(pr, frames.back().buf, f.buf)) return false; }
            if (((st.retime && st.srcFps > IC_LOWFPS) || camActive() || st.dynamic) && !cut) { pr.slot = (int)(nextSlot++ % kSlots); if (!be->fieldCopy(pr.slot, pr.fab, trackBytes())) pr.slot = -1; }
            if (camActive() && !cut && pr.slot >= 0) {                 // block detail for the camera fit, read back with the field
                if (!camTexBuf) be->alloc(camTexBuf, (size_t)bw[0] * bh[0]);
                if (camTexBuf && be->blkTex(frames.back().buf, P, W, H, bw[0], bh[0], camTexBuf)) { pr.texSlot = 2000 + pr.slot; if (!be->fieldCopy(pr.texSlot, camTexBuf, (size_t)bw[0] * bh[0])) pr.texSlot = -1; }
                // both pictures at half size, for the photometric refinement of the turn (camRefine)
                if (st.camDraw && L >= 1 && frames.back().pyr[0] && f.pyr[0] && (st.srcFps <= IC_LOWFPS || hasMouse)) {
                    size_t ib = (size_t)lw[1] * lh[1];
                    pr.imgSlot = 4000 + pr.slot; if (!be->fieldCopy(pr.imgSlot, frames.back().pyr[0], ib) || !be->fieldCopy(pr.imgSlot + 2000, f.pyr[0], ib)) pr.imgSlot = -1;
                }
            }
            if (turnOn && !cut) { if (viewS[6] > 0) { pr.vk = 1; memcpy(pr.vh, viewS + 8, sizeof pr.vh); } pr.nth = thingN; memcpy(pr.th, thingT, sizeof pr.th); }
            pairs.push_back(pr);
        }
        if (frames.empty()) { f.tau = (double)pos; f.tauOk = true; }
        else f.tau = (double)pos;
        if (auto it = vfrTau.find(pos); it != vfrTau.end()) { f.tau = frames.empty() ? it->second : std::max(it->second, frames.back().tau + 0.02); f.tauOk = true; vfrTau.erase(it); }
        frames.push_back(f); lastPos = pos;
        if (!pump()) return false; hudLook(); return true;
    }
    bool liteOk = !icEnv("NOLITE");
    uint64_t turnBuf = 0; bool turnOn = false; double mdSum = 0; float viewS[IC_TURN_FL] = {}; int64_t viewA = -1, viewB = -1; std::vector<uint8_t> viewP; double viewTex = 0, viewFlat = 0;
    // what the view's way doesn't explain in the last two pictures looked at, nor standing still (thingS: a weapon drawn or put away; interp_turn.h)
    std::vector<uint8_t> bgB; int64_t bgAt = -2; float thingWas[4] = {};
    float thingS[(IC_WAYS - 1) * IC_TURN_FL] = {}, thingT[IC_WAYS - 1][13] = {}; int thingN = 0; bool viewAll = false;
    void lookThing(uint64_t fa, uint64_t fb) {
        if (viewAll) return; viewAll = true; thingN = 0; memset(thingS, 0, sizeof thingS); const int w = IC_PIC_W, h = ic_small_h(W, H); const uint8_t *A = viewP.data(), *B = A + w * h; float q[4] = {0, 0, .05f, 0}; if (viewS[6] > 0) for (int k = 0; k < 4; k++) q[k] = viewS[k];
        std::vector<uint8_t> wa((size_t)w * h), wb(wa), wd(wa), bg(wa); const float in = 1.f / w, cx = .5f * (w - 1), cy = .5f * (h - 1);
        for (int s = 0; s < 2; s++) { float m[9]; ic_turn_mat(q, s, m); const uint8_t *P = s ? B : A, *Q = s ? A : B; uint8_t* o = s ? wb.data() : wa.data();
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { const int v = P[y * w + x]; auto off = [&](int u, int z) { int d = 255; for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) { const int U = u + i, Z = z + j; if (U >= 0 && Z >= 0 && U < w && Z < h) d = std::min(d, std::abs(v - Q[Z * w + U])); } return d; };
                const float X = (x - cx) * in, Y = (y - cy) * in, z = m[6] * X + m[7] * Y + m[8]; if (z < .2f) continue; const int u = (int)std::lround((m[0] * X + m[1] * Y + m[2]) / z * w + cx), t = (int)std::lround((m[3] * X + m[4] * Y + m[5]) / z * w + cy); if (u < 0 || t < 0 || u >= w || t >= h) continue;
                const int dv = off(u, t), ds = (std::abs(v - Q[y * w + x]) + off(x, y)) / 2, d = std::min(dv, ds); o[y * w + x] = (uint8_t)std::min(255, std::max(0, (d - 6) * 16)); if (s) bg[y * w + x] = dv < 6 && ds >= 10; } }
        // (what went with the view up to A and is gone in B was only covered up: not the thing)
        if (bgAt == viewA && bgB.size() == bg.size()) for (size_t i = 0; i < wa.size(); i++) if (bgB[i]) wa[i] = 0; bgB.swap(bg); bgAt = viewB;
        std::vector<uint32_t> l; for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (wa[y * w + x]) l.push_back((uint32_t)x | (uint32_t)y << 8 | (uint32_t)A[y * w + x] << 16 | (uint32_t)wa[y * w + x] << 24);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) for (int k = 0; k < 9 && !wd[y * w + x]; k++) { const int X = x + k % 3 - 1, Y = y + k / 3 - 1; if (X >= 0 && Y >= 0 && X < w && Y < h && wb[Y * w + X]) wd[y * w + x] = 1; }
        for (int k = 0; k + 1 < IC_WAYS && l.size() >= IC_THING_MIN; k++) {
            float* S = thingS + k * IC_TURN_FL; std::vector<uint32_t> some; const std::vector<uint32_t>* u = &l; if (l.size() > IC_THING_MAX) { for (size_t i = 0; i < IC_THING_MAX; i++) some.push_back(l[i * l.size() / IC_THING_MAX]); u = &some; }
            memcpy(S, thingWas, sizeof thingWas); S[31] = (float)std::min(1., std::max(.2, 30. * (double)(viewB - viewA) / st.srcFps)); if (!be->thing(u->data(), (int)u->size(), fa, fb, P, B, wd.data(), W, H, sideDiff, S)) S[6] = 0;
            if (icEnv("TURNDBG")) fprintf(stderr, "thing%d %zu places: u %.3f v %.3f r %.3f cost %.1f -> %.0f\n", k, l.size(), S[0], S[1], S[3], S[4], S[6]);
            if (!(S[6] > 0)) return;
            { // borne out there and back? Places that match (A's in B, B's in A), those among their like only
              int c[2] = {0, 0}, all[2] = {0, 0}; for (int d = 0; d < 2; d++) { float m[9]; ic_turn_mat(S, d, m); const uint8_t *P = d ? B : A, *Q = d ? A : B; const std::vector<uint8_t>&pw = d ? wb : wa, &qw = d ? wa : wb; std::vector<uint8_t> hit((size_t)w * h);
                for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (pw[y * w + x] > 64) { all[d]++; const float X = (x - cx) * in, Y = (y - cy) * in, z = m[6] * X + m[7] * Y + m[8]; if (z < .2f) continue; const float u = (m[0] * X + m[1] * Y + m[2]) / z * w + cx, v = (m[3] * X + m[4] * Y + m[5]) / z * w + cy; if (u < 0 || v < 0 || u > w - 1 || v > h - 1) continue; const int U = (int)(u + .5f), V = (int)(v + .5f);
                    if (std::fabs(ic_bilin(Q, w, w, h, u, v) - P[y * w + x]) < 9 && qw[V * w + U] > 32) hit[y * w + x] = 1; }
                for (int y = 1; y < h - 1; y++) for (int x = 1; x < w - 1; x++) if (hit[y * w + x]) { int n = 0; for (int k = 0; k < 9; k++) n += hit[(y + k / 3 - 1) * w + x + k % 3 - 1]; c[d] += n >= 5; } }
              if (!(S[7] < .71f - 1.2f / std::sqrt((float)l.size()) || (S[7] < .7f && std::min(c[0], c[1]) >= 15))) S[6] = 0;   // (what matches by chance stays above .72 of the most there can be)
              if (icEnv("TURNDBG")) fprintf(stderr, "   fine %.3f borne out %d of %d, %d of %d\n", S[7], c[0], all[0], c[1], all[1]); }
            if (!(S[6] > 0)) return; if (!k) memcpy(thingWas, S, sizeof thingWas);
            // the rest without it: something else may be moving there too
            float* T = thingT[k]; const float a = std::atan(S[3]), tx = S[0] * W, ty = S[1] * W, px = (float)W / w; T[2] = std::fabs(a) < .004f ? 0.f : a; T[3] = tx; T[4] = ty; T[0] = T[1] = 0; if (T[2] != 0.f) { const float c = 1.f / std::tan(.5f * a); T[0] = .5f * (W - 1) + .5f * (tx - c * ty); T[1] = .5f * (H - 1) + .5f * (ty + c * tx); }
            T[5] = T[6] = T[9] = T[10] = 1e9f; T[7] = T[8] = T[11] = T[12] = -1e9f; auto grow = [&](float* b, float x, float y) { b[0] = std::min(b[0], x * px); b[1] = std::min(b[1], y * px); b[2] = std::max(b[2], (x + 1) * px); b[3] = std::max(b[3], (y + 1) * px); };
            float m[9]; ic_turn_mat(S, 0, m); std::vector<uint32_t> rest; for (uint32_t p : l) { const float X = ((p & 255) - cx) * in, Y = ((p >> 8 & 255) - cy) * in, z = m[6] * X + m[7] * Y + m[8]; bool is = false;
                if (z > .2f) { const int x = (int)std::lround((m[0] * X + m[1] * Y + m[2]) / z * w + cx), y = (int)std::lround((m[3] * X + m[4] * Y + m[5]) / z * w + cy); for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) if (x + i >= 0 && y + j >= 0 && x + i < w && y + j < h && std::abs((int)B[(y + j) * w + x + i] - (int)(p >> 16 & 255)) < 8) is = true; }
                if (!is) rest.push_back(p); else { grow(T + 5, (float)(p & 255), (float)(p >> 8 & 255)); const float X1 = (m[0] * X + m[1] * Y + m[2]) / z * w + cx, Y1 = (m[3] * X + m[4] * Y + m[5]) / z * w + cy; grow(T + 9, X1, Y1); } }
            thingN = k + 1;
            if (rest.size() * 4 < l.size()) return; l.swap(rest); }
    }
    bool lookView(uint64_t a, int64_t pa, uint64_t b, int64_t pb) {
        viewA = viewB = -1; viewP.resize(2 * (size_t)IC_PIC_W * 128); if (!be->view(a, b, P, W, H, sideDiff, viewS, viewP.data())) return false; viewA = pa; viewB = pb;
        // how much there is in the two (viewTex: levels off their means), and how different they are laid over each other the best way there is, whatever their brightness (viewFlat: of that)
        const int w = IC_PIC_W, h = ic_small_h(W, H); const uint8_t *A = viewP.data(), *B = A + w * h; float m[9], q[4] = {0, 0, .2f, 0}; if (viewS[6] > 0) for (int k = 0; k < 4; k++) q[k] = viewS[k]; ic_turn_mat(q, 0, m); const float in = 1.f / w, cx = .5f * (w - 1), cy = .5f * (h - 1);
        std::vector<float> x, y; for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) { const float X = (i - cx) * in, Y = (j - cy) * in, z = m[6] * X + m[7] * Y + m[8]; if (z < .2f) continue; const int u = (int)std::lround((m[0] * X + m[1] * Y + m[2]) / z * w + cx), v = (int)std::lround((m[3] * X + m[4] * Y + m[5]) / z * w + cy); if (u < 0 || v < 0 || u >= w || v >= h) continue; x.push_back(A[j * w + i]); y.push_back(B[v * w + u]); }
        const size_t n = std::max<size_t>(1, x.size()); double ma = 0, mb = 0, ta = 0, tb = 0, d = 0; for (float v : x) ma += v / n; for (float v : y) mb += v / n; for (float v : x) ta += std::fabs(v - ma) / n; for (float v : y) tb += std::fabs(v - mb) / n;
        viewAll = false; const double g = std::min(4., std::max(.25, (tb + .5) / (ta + .5))); for (size_t i = 0; i < x.size(); i++) d += std::fabs((x[i] - ma) * g - (y[i] - mb)) / n; viewTex = .5 * (ta + tb); viewFlat = d / (tb + 2.);
        return true;
    }
    bool lite() const { return st.hq && ql.lite == 1 && liteOk && be->hasLite() && !(st.linear && st.linearMode) && st.rgbGamma == 1.0 && !st.manualBlend; }
    bool mixed() const { return st.hq && ql.lite == 2 && liteOk && planOk && be->hasLite() && !(st.linear && st.linearMode) && st.rgbGamma == 1.0; }   // (Middle: that way for what the plan can't draw plainly)
    bool finish() { if (!flushPend()) return false; if (hudOn() && (!panels(0, 0, false) || !settle(frames.size()))) return false; if (camActive() && !pairs.empty()) camFinish(pairs.back()); if (!pairs.empty() && !confFinish(pairs.back())) return false; if (dragOn() && !pairs.empty()) dragFinish(pairs.back()); ended = true; return pump(); }

    // ---- camera model (see ic_cam_fix_block). The field (block centre c in A -> c + v in B) is fitted with one projective
    // transform by RANSAC (4-point DLT, 160 tries, inliers within max(1.5 px, 4%)), refined on all inliers. Used when at least
    // 35% of the blocks follow it and it moves things (else: still or no camera motion - nothing to gain).
    int64_t camPairs = 0, camDrawn = 0; std::vector<short> camTmp; std::vector<uint8_t> camTex; uint32_t camRng = 12345; uint64_t camTexBuf = 0;
    static bool solve8(double M[8][9], double* x) {               // Gaussian elimination, 8 unknowns
        for (int c = 0; c < 8; c++) {
            int pv = c; for (int r = c + 1; r < 8; r++) if (std::fabs(M[r][c]) > std::fabs(M[pv][c])) pv = r;
            if (std::fabs(M[pv][c]) < 1e-12) return false;
            if (pv != c) for (int k = 0; k < 9; k++) std::swap(M[c][k], M[pv][k]);
            for (int r = 0; r < 8; r++) { if (r == c) continue; double f = M[r][c] / M[c][c]; for (int k = c; k < 9; k++) M[r][k] -= f * M[c][k]; }
        }
        for (int c = 0; c < 8; c++) x[c] = M[c][8] / M[c][c];
        return true;
    }
    // least squares H (h8 = 1) from n correspondences (normal equations; coordinates centred and scaled for conditioning)
    static bool fitH(const float* ax, const float* ay, const float* bx, const float* by, const int* idx, int n, double sx, double sy, double sc, double* Hout) {
        double N[8][9] = {{0}};
        for (int k = 0; k < n; k++) {
            int i = idx[k]; double x = (ax[i] - sx) * sc, y = (ay[i] - sy) * sc, u = (bx[i] - sx) * sc, v = (by[i] - sy) * sc;
            double r1[9] = {x, y, 1, 0, 0, 0, -u * x, -u * y, u}, r2[9] = {0, 0, 0, x, y, 1, -v * x, -v * y, v};
            for (int a = 0; a < 8; a++) for (int b = 0; b < 9; b++) N[a][b] += r1[a] * r1[b] + r2[a] * r2[b];
        }
        double h[8]; if (!solve8(N, h)) return false;
        // undo the normalisation: H = T^-1 Hn T, T = [sc 0 -sc*sx; 0 sc -sc*sy; 0 0 1]
        double Hn[9] = {h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7], 1}, T[9] = {sc, 0, -sc * sx, 0, sc, -sc * sy, 0, 0, 1}, Ti[9] = {1 / sc, 0, sx, 0, 1 / sc, sy, 0, 0, 1}, Q[9];
        for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) { Q[r * 3 + c] = 0; for (int k = 0; k < 3; k++) Q[r * 3 + c] += Hn[r * 3 + k] * T[k * 3 + c]; }
        for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) { Hout[r * 3 + c] = 0; for (int k = 0; k < 3; k++) Hout[r * 3 + c] += Ti[r * 3 + k] * Q[k * 3 + c]; }
        return true;
    }
    static bool invH(const double* m, double* o) {
        double d = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
        if (std::fabs(d) < 1e-12) return false;
        o[0] = (m[4] * m[8] - m[5] * m[7]) / d; o[1] = (m[2] * m[7] - m[1] * m[8]) / d; o[2] = (m[1] * m[5] - m[2] * m[4]) / d;
        o[3] = (m[5] * m[6] - m[3] * m[8]) / d; o[4] = (m[0] * m[8] - m[2] * m[6]) / d; o[5] = (m[2] * m[3] - m[0] * m[5]) / d;
        o[6] = (m[3] * m[7] - m[4] * m[6]) / d; o[7] = (m[1] * m[6] - m[0] * m[7]) / d; o[8] = (m[0] * m[4] - m[1] * m[3]) / d;
        return true;
    }
    // rotation (Horn: unit quaternion from the 4x4 matrix of sum a b^T, largest eigenvector by Jacobi) mapping rays a -> b
    static void jacobi4(double A[4][4], double V[4][4]) {
        for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) V[i][j] = i == j;
        for (int sweep = 0; sweep < 24; sweep++) {
            double off = 0; for (int i = 0; i < 4; i++) for (int j = i + 1; j < 4; j++) off += A[i][j] * A[i][j];
            if (off < 1e-22) break;
            for (int p2 = 0; p2 < 4; p2++) for (int q2 = p2 + 1; q2 < 4; q2++) {
                if (std::fabs(A[p2][q2]) < 1e-30) continue;
                double th = (A[q2][q2] - A[p2][p2]) / (2 * A[p2][q2]), t = (th >= 0 ? 1 : -1) / (std::fabs(th) + std::sqrt(th * th + 1)), c = 1 / std::sqrt(t * t + 1), sn = t * c;
                for (int k = 0; k < 4; k++) { double akp = A[k][p2], akq = A[k][q2]; A[k][p2] = c * akp - sn * akq; A[k][q2] = sn * akp + c * akq; }
                for (int k = 0; k < 4; k++) { double apk = A[p2][k], aqk = A[q2][k]; A[p2][k] = c * apk - sn * aqk; A[q2][k] = sn * apk + c * aqk; }
                for (int k = 0; k < 4; k++) { double vkp = V[k][p2], vkq = V[k][q2]; V[k][p2] = c * vkp - sn * vkq; V[k][q2] = sn * vkp + c * vkq; }
            }
        }
    }
    static void rotFit(const double* ra, const double* rb, const int* idx, int n, double* R) {
        double S[3][3] = {{0}};
        for (int k = 0; k < n; k++) { const double* a = ra + 3 * idx[k]; const double* b = rb + 3 * idx[k]; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) S[i][j] += a[i] * b[j]; }
        double N[4][4] = {{S[0][0] + S[1][1] + S[2][2], S[1][2] - S[2][1], S[2][0] - S[0][2], S[0][1] - S[1][0]},
                          {S[1][2] - S[2][1], S[0][0] - S[1][1] - S[2][2], S[0][1] + S[1][0], S[2][0] + S[0][2]},
                          {S[2][0] - S[0][2], S[0][1] + S[1][0], -S[0][0] + S[1][1] - S[2][2], S[1][2] + S[2][1]},
                          {S[0][1] - S[1][0], S[2][0] + S[0][2], S[1][2] + S[2][1], -S[0][0] - S[1][1] + S[2][2]}}, V[4][4];
        jacobi4(N, V); int bi = 0; for (int i = 1; i < 4; i++) if (N[i][i] > N[bi][bi]) bi = i;
        double w = V[0][bi], x = V[1][bi], y = V[2][bi], z = V[3][bi], l = std::sqrt(w * w + x * x + y * y + z * z); w /= l; x /= l; y /= l; z /= l;
        double Rm[9] = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), 2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), 2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)};
        memcpy(R, Rm, sizeof Rm);
    }
    // the camera turn from the picture (see camFinish); false: no clear single turn (or too little detail to tell)
    bool camFit(Pr& q, double* Rout, double& fout) {
        const int BW = bw[0], BH = bh[0]; size_t nb = (size_t)BW * BH; camTmp.resize(nb * 2); camTex.resize(nb);
        if (!be->fieldRead(q.slot, camTmp.data(), nb * 4) || !be->fieldRead(q.texSlot, camTex.data(), nb)) return false;
        std::vector<float> ax, ay, bx, by; ax.reserve(nb); ay.reserve(nb); bx.reserve(nb); by.reserve(nb);
        double mv = 0;
        for (int y = 0; y < BH; y++) for (int x = 0; x < BW; x++) {
            size_t i = (size_t)y * BW + x; if (camTex[i] < 24) continue;   // flat: any motion fits, no evidence
            float u = camTmp[2 * i], v = camTmp[2 * i + 1], cx = x * 8.f + 3.5f, cy = y * 8.f + 3.5f;
            ax.push_back(cx); ay.push_back(cy); bx.push_back(cx + u); by.push_back(cy + v); mv += std::fabs(u) + std::fabs(v);
        }
        int n = (int)ax.size(); if (n < 64 || n < (int)(nb / 8) || mv / n < 1.5) return false;   // too little detail to tell, or no real camera motion
        if (n > 1500) {                                              // 4 numbers to fit: 1500 spread-out blocks are plenty (and keep the CPU free)
            int k = (n + 1499) / 1500, m = 0;
            for (int i = 0; i < n; i += k) { ax[m] = ax[i]; ay[m] = ay[i]; bx[m] = bx[i]; by[m] = by[i]; m++; }
            ax.resize(m); ay.resize(m); bx.resize(m); by.resize(m); n = m;
        }
        // a camera turning: B = K R K^-1 A (focal length f, centre in the middle). Fitted over a range of fields of view (games
        // differ): rays from 2 random blocks give R (RANSAC), inliers within max(1.5 px, 4%), the best (f, R) refined on its inliers
        const double cx0 = W * 0.5, cy0 = H * 0.5;
        auto tol = [&](int i) { double l = std::max(std::fabs(bx[i] - ax[i]), std::fabs(by[i] - ay[i])); return std::max(1.5, 0.04 * l); };
        std::vector<double> ra(3 * (size_t)n), rb(3 * (size_t)n);
        double bestF = 0, bestR[9]; int bestN = -1; std::vector<int> inl; inl.reserve(n);
        auto proj = [&](const double* R, double f, int i, double* px, double* py) {
            double X = ax[i] - cx0, Y = ay[i] - cy0, Z = f, x2 = R[0] * X + R[1] * Y + R[2] * Z, y2 = R[3] * X + R[4] * Y + R[5] * Z, z2 = R[6] * X + R[7] * Y + R[8] * Z;
            if (z2 < 1e-6) return false; *px = cx0 + f * x2 / z2; *py = cy0 + f * y2 / z2; return true;
        };
        auto count = [&](const double* R, double f, int step) { int c = 0; for (int i = 0; i < n; i += step) { double px, py; if (proj(R, f, i, &px, &py) && std::max(std::fabs(px - bx[i]), std::fabs(py - by[i])) <= tol(i)) c++; } return c; };
        auto rays = [&](double f) {
            for (int i = 0; i < n; i++) {
                double a0 = ax[i] - cx0, a1 = ay[i] - cy0, la = std::sqrt(a0 * a0 + a1 * a1 + f * f), b0 = bx[i] - cx0, b1 = by[i] - cy0, lb = std::sqrt(b0 * b0 + b1 * b1 + f * f);
                ra[3 * i] = a0 / la; ra[3 * i + 1] = a1 / la; ra[3 * i + 2] = f / la; rb[3 * i] = b0 / lb; rb[3 * i + 1] = b1 / lb; rb[3 * i + 2] = f / lb;
            }
        };
        const double fovs[] = {60, 70, 80, 90, 100, 110, 120};
        for (double fov : fovs) {
            double f = (W * 0.5) / std::tan(fov * M_PI / 360.0); rays(f);
            for (int it = 0; it < 60; it++) {
                int pk[2];
                for (int k = 0; k < 2; k++) { camRng = camRng * 1664525u + 1013904223u; pk[k] = (int)((camRng >> 8) % (uint32_t)n); }
                if (std::fabs(ax[pk[0]] - ax[pk[1]]) + std::fabs(ay[pk[0]] - ay[pk[1]]) < 64) continue;
                double R[9]; rotFit(ra.data(), rb.data(), pk, 2, R);
                int c = count(R, f, 3);
                if (c > bestN) { bestN = c; bestF = f; memcpy(bestR, R, sizeof bestR); }
            }
        }
        if (bestN < 0) return false;
        // refine: R on the inliers, then the focal length around the best (+-15%, golden steps), R again
        auto refineR = [&](double f, double* R) {
            rays(f);
            for (int pass = 0; pass < 3; pass++) {
                inl.clear(); for (int i = 0; i < n; i++) { double px, py; if (proj(R, f, i, &px, &py) && std::max(std::fabs(px - bx[i]), std::fabs(py - by[i])) <= tol(i)) inl.push_back(i); }
                if ((int)inl.size() < 16) return 0;
                rotFit(ra.data(), rb.data(), inl.data(), (int)inl.size(), R);
            }
            return count(R, f, 1);
        };
        int bc = refineR(bestF, bestR);
        // focal length: the edges' motion depends strongly on it - minimise the (capped) residual, 1% steps over +-12%
        auto cost = [&](const double* R, double f) { double c = 0; for (int i = 0; i < n; i++) { double px, py, t2 = tol(i) * 2; double e2 = proj(R, f, i, &px, &py) ? std::min(t2 * t2, (px - bx[i]) * (px - bx[i]) + (py - by[i]) * (py - by[i])) : t2 * t2; c += e2 / (t2 * t2); } return c; };
        double bestC = cost(bestR, bestF), f0 = bestF;
        for (int k = -12; k <= 12; k++) {
            if (!k) continue;
            double f = f0 * (1 + 0.01 * k), R[9]; memcpy(R, bestR, sizeof R); int c = refineR(f, R); if (c < 16) continue;
            double cc = cost(R, f); if (cc < bestC) { bestC = cc; bestF = f; memcpy(bestR, R, sizeof R); bc = c; }
        }
        bc = refineR(bestF, bestR);
        if (bc < 0.35 * n) return false;                                   // not one camera turn (strafing parallax, several movers)
        memcpy(Rout, bestR, sizeof bestR); fout = bestF; return true;
    }
    // ---- raw mouse (recorded with the clip, see startRawMouse in main.cpp). Counts -> rotation is learned from the pairs where the
    // picture gives a clear turn (yaw and pitch per count, and how many frames the picture trails the mouse: 0..2); then a pair
    // where the picture can't tell (smoke, a flat wall, too little detail) gets its turn from the mouse.
    std::vector<int64_t> mouseX, mouseY; bool hasMouse = false; int64_t mousePairs = 0, mouseOther = 0;
    double camLastR[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}; int64_t camLastP1 = -1, camPredicted = 0; int camPredRun = 0;
    double mSxx[3] = {0, 0, 0}, mSxy[3] = {0, 0, 0}, mSyy[3] = {0, 0, 0}, mPxx[3] = {0, 0, 0}, mPxy[3] = {0, 0, 0}, mPyy[3] = {0, 0, 0}; int mN[3] = {0, 0, 0}; double lastF = 0;
    bool camMouseOnly = false;                                       // auto above IC_LOWFPS fps: only with mouse data
    bool camActive() const { return st.camModel && (!camMouseOnly || hasMouse); }
    void setMouse(const std::vector<int64_t>& x, const std::vector<int64_t>& y) { mouseX = x; mouseY = y; hasMouse = !x.empty() && x.size() == y.size(); }
    // the live pointer per source frame (where the mouse was when the frame was taken; vis 0 = unknown): with a software pointer
    // the painted one only moves on desktop updates and a dragged window may follow the live one instead - another candidate
    std::vector<ic_cursor> curLive;
    // Content times. A software pointer (WacOS) is painted by Windows when it composes the desktop, where the mouse was at that
    // moment; the live pointer is where the mouse was when Clipper took the frame. So the moment a frame's picture shows is the
    // moment the live path passed the painted pointer - and the whole desktop in that frame shows that same moment. Windows
    // composes unevenly (a held frame, then a double step), so placing frames at their capture slots makes a dragged window
    // judder in the blur; placing them at their content times makes it move exactly as the mouse moved. Measured where the
    // mouse moves (>= 2 px a frame, the painted pointer on the live path within 2.5 px), the lag in between interpolated.
    // With content times in use, the redraw path is the live pointer (the mouse's true path, every frame) - consistent,
    // since each frame is shown at the moment its painted pointer was on that path.
    static constexpr bool kContentTimes = false;
    std::vector<float> curTau; bool tauOn = false; int64_t tauMeasured = 0;
    void setLive(const std::vector<ic_cursor>& l) {
        curLive = l; curTau.clear(); tauOn = false;
        if (!kContentTimes) return;                                        // off: retiming frames from the painted pointer made text judder in drags (the old look is cleaner)
        const size_t n = std::min(curDrawn.size(), l.size()); if (n < 8) return;
        std::vector<float> lag(n, NAN); int64_t moving = 0, known = 0;
        auto lv = [&](size_t k) { return k < n && l[k].vis; };
        for (size_t j = 2; j < n; j++) {
            if (!curDrawn[j].vis || !curSpr[j] || !lv(j) || !lv(j - 2)) continue;
            const float sp = 0.5f * std::hypot(l[j].x - l[j - 2].x, l[j].y - l[j - 2].y); if (sp < 2.f) continue;
            moving++;
            float best = 1e9f, bt = 0;
            for (float t = (float)j - 4.f; t <= (float)j + 1e-3f; t += 0.05f) {
                if (t < 0) continue; const size_t k = (size_t)t; const float f = t - (float)k;
                if (!lv(k) || (f > 0 && !lv(k + 1))) continue;
                const float px = f > 0 ? l[k].x + (l[k + 1].x - l[k].x) * f : l[k].x, py = f > 0 ? l[k].y + (l[k + 1].y - l[k].y) * f : l[k].y;
                const float d = std::hypot(px - curDrawn[j].x, py - curDrawn[j].y); if (d < best) { best = d; bt = t; }
            }
            if (best <= 2.5f) { lag[j] = (float)j - bt; known++; }
        }
        if (moving < 20 || known * 10 < moving * 5) return;                // not a software pointer (or not enough to go on)
        std::vector<float> ks; for (float v : lag) if (!std::isnan(v)) ks.push_back(v);
        std::nth_element(ks.begin(), ks.begin() + ks.size() / 2, ks.end()); const float med = ks[ks.size() / 2];
        { double ma = 0; for (float v : ks) ma += std::fabs(v); if (ma / ks.size() < 0.2) return; }   // painted = live (a hardware pointer): nothing to fix
        curTau.assign(n, NAN);
        size_t prev = SIZE_MAX;
        for (size_t j = 0; j < n; j++) {
            if (std::isnan(lag[j])) continue;
            if (prev != SIZE_MAX && j - prev <= 12) for (size_t m = prev + 1; m < j; m++) { const float f = (float)(m - prev) / (float)(j - prev); lag[m] = lag[prev] + (lag[j] - lag[prev]) * f; }
            prev = j;
        }
        for (size_t j = 0; j < n; j++) curTau[j] = (float)j - (std::isnan(lag[j]) ? med : lag[j]);
        tauOn = true; tauMeasured = known;
        for (size_t i = 0; i < curPath.size() && i < n; i++)
            if (curPath[i].vis && l[i].vis && std::fabs(l[i].x - curDrawn[i].x) < 256 && std::fabs(l[i].y - curDrawn[i].y) < 256) { curPath[i].x = l[i].x; curPath[i].y = l[i].y; }
    }
    bool mouseDelta(int64_t p0, int64_t p1, int L, double& dx, double& dy) const {
        int64_t a = p0 - L, b = p1 - L; if (!hasMouse || a < 0 || b >= (int64_t)mouseX.size()) return false;
        dx = (double)(mouseX[(size_t)b] - mouseX[(size_t)a]); dy = (double)(mouseY[(size_t)b] - mouseY[(size_t)a]); return true;
    }
    static void yawPitch(const double* R, double& yaw, double& pitch) { yaw = std::atan2(R[2], R[8]); pitch = std::asin(std::max(-1.0, std::min(1.0, -R[5]))); }
    int mouseLag(double& r) const {                                 // best-correlated lag (yaw vs horizontal counts)
        int best = -1; r = 0;
        for (int L = 0; L < 3; L++) { if (mN[L] < (st.hq ? 3 : 6) || mSxx[L] <= 0 || mSyy[L] <= 0) continue; double c = mSxy[L] / std::sqrt(mSxx[L] * mSyy[L]); if (mN[L] < 6 && std::fabs(c) < 0.98) continue; if (std::fabs(c) > std::fabs(r)) { r = c; best = L; } }
        return best;
    }
    // the view's turn over a pair by the mouse alone: the counts it sent, by what they were found to turn. false: not learned yet, or no counts
    bool mouseTurn(const Pr& q, double* R) const {
        double r; const int L = mouseLag(r); double dx, dy; if (L < 0 || std::fabs(r) < 0.9 || !mouseDelta(q.p0, q.p1, L, dx, dy) || (!st.hq && std::fabs(dx) < 1 && std::fabs(dy) < 1)) return false;
        const double yaw = mSxy[L] / mSxx[L] * dx, pr = mPxx[L] > 0 && mPyy[L] > 0 ? mPxy[L] / std::sqrt(mPxx[L] * mPyy[L]) : 0, pitch = std::fabs(pr) >= 0.8 ? mPxy[L] / mPxx[L] * dy : 0;
        const double c = std::cos(yaw), s = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch), Ry[9] = {c, 0, s, 0, 1, 0, -s, 0, c}, Rx[9] = {1, 0, 0, 0, cp, -sp, 0, sp, cp};
        for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) { R[a * 3 + b] = 0; for (int k = 0; k < 3; k++) R[a * 3 + b] += Ry[a * 3 + k] * Rx[k * 3 + b]; }
        return true;
    }
    static double turnPx(const double* R, double f) { return std::acos(std::max(-1.0, std::min(1.0, (R[0] + R[4] + R[8] - 1) * 0.5))) * f; }   // at the picture's middle
    // what a count turns, learned from the pairs the pictures were clear about. Old pairs count less and less (half after 17), and where the pictures
    // say something else twice in a row - another sensitivity, looking through a scope - it's learned anew at once
    int mOff = 0;
    void mouseLearn(const Pr& q, const double* R, double f, bool byPicture) {
        double yaw, pitch, mR[9]; yawPitch(R, yaw, pitch);
        if (st.hq && byPicture && turnPx(R, f) >= 6 && mouseTurn(q, mR)) {
            const double ex = f * (R[2] / R[8] - mR[2] / mR[8]), ey = f * (R[5] / R[8] - mR[5] / mR[8]);
            mOff = std::hypot(ex, ey) > std::max(3.0, 0.2 * turnPx(R, f)) ? mOff + 1 : 0;
            if (mOff >= 2) { mOff = 0; for (int L = 0; L < 3; L++) { mSxx[L] = mSxy[L] = mSyy[L] = mPxx[L] = mPxy[L] = mPyy[L] = 0; mN[L] = 0; } }
        }
        for (int L = 0; L < 3; L++) { double dx, dy; if (!mouseDelta(q.p0, q.p1, L, dx, dy) || (dx == 0 && dy == 0)) continue;
            if (st.hq) for (double* v : {&mSxx[L], &mSxy[L], &mSyy[L], &mPxx[L], &mPxy[L], &mPyy[L]}) *v *= 0.96;
            mSxx[L] += dx * dx; mSxy[L] += dx * yaw; mSyy[L] += yaw * yaw; mPxx[L] += dy * dy; mPxy[L] += dy * pitch; mPyy[L] += pitch * pitch; mN[L]++; }
    }
    // ---- the turn, refined on the pictures themselves. The fit above works from the 8x8 search's whole-pixel vectors, which drift
    // where the picture grows or shrinks between frames (the edges of a fast turn): its turn is off by ~0.3 degrees and its focal
    // length by a few %, 1-3 px at the edges - enough for the exact drawing (ic_warp_cam) to miss there. Gauss-Newton on the
    // brightness difference (B at the turned spot - A), over the detailed pixels of half- then quarter-size copies: rotation
    // (3 numbers, left update exp([d]x) R) and focal length; robust (Huber) weights, so moving things and the HUD don't pull it.
    // Pixels in blocks the field says hold still while the turn moves them (HUD, gun) are left out. q: 0..1 how well it fits.
    std::vector<uint8_t> crA, crB, crA2, crB2; std::vector<float> crPts, crRes;
    bool camRefine(const Pr& q, double* R, double& f, double& quality) {
        quality = 0; if (q.imgSlot < 0 || L < 1) return false;
        const int w1 = lw[1], h1 = lh[1]; size_t ib = (size_t)w1 * h1; crA.resize(ib); crB.resize(ib);
        if (!be->fieldRead(q.imgSlot, crA.data(), ib) || !be->fieldRead(q.imgSlot + 2000, crB.data(), ib)) return false;
        const int w2 = (w1 + 1) / 2, h2 = (h1 + 1) / 2; crA2.resize((size_t)w2 * h2); crB2.resize((size_t)w2 * h2);
        for (int y = 0; y < h2; y++) for (int x = 0; x < w2; x++) {
            int x0 = std::min(2 * x, w1 - 1), x1 = std::min(2 * x + 1, w1 - 1), y0 = std::min(2 * y, h1 - 1), y1 = std::min(2 * y + 1, h1 - 1);
            crA2[(size_t)y * w2 + x] = (uint8_t)((crA[(size_t)y0 * w1 + x0] + crA[(size_t)y0 * w1 + x1] + crA[(size_t)y1 * w1 + x0] + crA[(size_t)y1 * w1 + x1] + 2) >> 2);
            crB2[(size_t)y * w2 + x] = (uint8_t)((crB[(size_t)y0 * w1 + x0] + crB[(size_t)y0 * w1 + x1] + crB[(size_t)y1 * w1 + x0] + crB[(size_t)y1 * w1 + x1] + 2) >> 2);
        }
        const double cx0 = W * 0.5, cy0 = H * 0.5, f0 = f; const int BW = bw[0], BH = bh[0];
        const bool haveField = camTmp.size() >= (size_t)BW * BH * 2;
        auto proj = [&](const double* Rm, double ff, double X, double Y, double& ox, double& oy, double& u, double& v) {
            double a = X - cx0, b = Y - cy0, dX = Rm[0] * a + Rm[1] * b + Rm[2] * ff, dY = Rm[3] * a + Rm[4] * b + Rm[5] * ff, dZ = Rm[6] * a + Rm[7] * b + Rm[8] * ff;
            if (dZ < 1e-3 * ff) return false; u = dX / dZ; v = dY / dZ; ox = cx0 + ff * u; oy = cy0 + ff * v; return true;
        };
        double med = 0;
        for (int lev = 2; lev >= 1; lev--) {
            const uint8_t* IA = lev == 2 ? crA2.data() : crA.data(); const uint8_t* IB = lev == 2 ? crB2.data() : crB.data();
            const int lw_ = lev == 2 ? w2 : w1, lh_ = lev == 2 ? h2 : h1; const double sc = lev == 2 ? 4.0 : 2.0, off = (sc - 1) * 0.5;
            auto at = [&](const uint8_t* I, double x, double y) {
                x = std::max(0.0, std::min(x, lw_ - 1.001)); y = std::max(0.0, std::min(y, lh_ - 1.001)); int ix = (int)x, iy = (int)y; double fx = x - ix, fy = y - iy;
                const uint8_t* r0 = I + (size_t)iy * lw_ + ix; const uint8_t* r1 = r0 + lw_;
                return (1 - fy) * ((1 - fx) * r0[0] + fx * r0[1]) + fy * ((1 - fx) * r1[0] + fx * r1[1]);
            };
            // the pixels: detailed ones (gradient), spread out, not in still blocks the turn would move
            crPts.clear(); int step = 1; { long long cnt = 0; for (int y = 2; y < lh_ - 2; y++) for (int x = 2; x < lw_ - 2; x++) { int gx = IA[(size_t)y * lw_ + x + 1] - IA[(size_t)y * lw_ + x - 1], gy = IA[(size_t)(y + 1) * lw_ + x] - IA[(size_t)(y - 1) * lw_ + x]; if (std::abs(gx) + std::abs(gy) >= 12) cnt++; }
                while (cnt / ((long long)step * step) > (lev == 2 ? 6000 : 12000) / (lite() ? 3 : 1)) step++; }
            for (int y = 2; y < lh_ - 2; y += step) for (int x = 2 + (y / step) % step; x < lw_ - 2; x += step) {
                int gx = IA[(size_t)y * lw_ + x + 1] - IA[(size_t)y * lw_ + x - 1], gy = IA[(size_t)(y + 1) * lw_ + x] - IA[(size_t)(y - 1) * lw_ + x];
                if (std::abs(gx) + std::abs(gy) < 12) continue;
                double X = x * sc + off, Y = y * sc + off;
                if (haveField) { int bx = std::min(BW - 1, (int)(X / 8)), by = std::min(BH - 1, (int)(Y / 8)); short fx = camTmp[2 * ((size_t)by * BW + bx)], fy = camTmp[2 * ((size_t)by * BW + bx) + 1];
                    double ox, oy, u, v; if (std::abs(fx) <= 1 && std::abs(fy) <= 1 && proj(R, f, X, Y, ox, oy, u, v) && std::fabs(ox - X) + std::fabs(oy - Y) > 4) continue; }
                crPts.push_back((float)X); crPts.push_back((float)Y); crPts.push_back((float)IA[(size_t)y * lw_ + x]);
            }
            const int np = (int)crPts.size() / 3; if (np < 200) return false;
            for (int it = 0; it < (lev == 2 ? 6 : 4); it++) {
                // robust scale from this round's residuals
                crRes.resize(np); int nv = 0;
                for (int i = 0; i < np; i++) { double ox, oy, u, v; if (!proj(R, f, crPts[3 * i], crPts[3 * i + 1], ox, oy, u, v)) continue; double xl = (ox - off) / sc, yl = (oy - off) / sc;
                    if (xl < 1 || yl < 1 || xl > lw_ - 2 || yl > lh_ - 2) continue; crRes[nv++] = (float)std::fabs(at(IB, xl, yl) - crPts[3 * i + 2]); }
                if (nv < 200) return false;
                std::nth_element(crRes.begin(), crRes.begin() + nv / 2, crRes.begin() + nv); med = crRes[nv / 2];
                const double sig = std::max(2.0, 1.4826 * med), hk = 1.345 * sig;
                double JtJ[16] = {0}, Jtr[4] = {0};
                for (int i = 0; i < np; i++) {
                    double X = crPts[3 * i], Y = crPts[3 * i + 1], ox, oy, u, v, ox2, oy2, u2, v2;
                    if (!proj(R, f, X, Y, ox, oy, u, v) || !proj(R, f * 1.001, X, Y, ox2, oy2, u2, v2)) continue;
                    double xl = (ox - off) / sc, yl = (oy - off) / sc; if (xl < 1 || yl < 1 || xl > lw_ - 2 || yl > lh_ - 2) continue;
                    double r = at(IB, xl, yl) - crPts[3 * i + 2];
                    double gx = (at(IB, xl + 0.5, yl) - at(IB, xl - 0.5, yl)) / sc, gy = (at(IB, xl, yl + 0.5) - at(IB, xl, yl - 0.5)) / sc;   // per full-size pixel
                    double J[4] = { f * (gx * (-u * v) + gy * (-(1 + v * v))), f * (gx * (1 + u * u) + gy * (u * v)), f * (gx * (-v) + gy * u),
                                    (gx * (ox2 - ox) + gy * (oy2 - oy)) / 0.001 };   // d/d(log f)
                    double ar = std::fabs(r), wgt = ar <= hk ? 1.0 : hk / ar;
                    for (int a = 0; a < 4; a++) { Jtr[a] += wgt * J[a] * r; for (int b = 0; b < 4; b++) JtJ[a * 4 + b] += wgt * J[a] * J[b]; }
                }
                for (int a = 0; a < 4; a++) JtJ[a * 5] *= 1.0 + 1e-3;   // a little damping
                // solve JtJ d = -Jtr (4x4, Gaussian elimination with pivoting)
                double M[4][5]; for (int a = 0; a < 4; a++) { for (int b = 0; b < 4; b++) M[a][b] = JtJ[a * 4 + b]; M[a][4] = -Jtr[a]; }
                bool sing = false;
                for (int c = 0; c < 4 && !sing; c++) { int pv = c; for (int r2 = c + 1; r2 < 4; r2++) if (std::fabs(M[r2][c]) > std::fabs(M[pv][c])) pv = r2;
                    if (std::fabs(M[pv][c]) < 1e-12) { sing = true; break; } if (pv != c) for (int k = 0; k < 5; k++) std::swap(M[c][k], M[pv][k]);
                    for (int r2 = 0; r2 < 4; r2++) if (r2 != c) { double m = M[r2][c] / M[c][c]; for (int k = c; k < 5; k++) M[r2][k] -= m * M[c][k]; } }
                if (sing) return false;
                double d[4]; for (int a = 0; a < 4; a++) d[a] = M[a][4] / M[a][a];
                double th = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                if (th > 0.05 || std::fabs(d[3]) > 0.1) { double k = std::min(0.05 / std::max(th, 1e-12), 0.1 / std::max(std::fabs(d[3]), 1e-12)); k = std::min(k, 1.0); for (auto& x : d) x *= k; th *= k; }
                double E[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
                if (th > 1e-12) { double kx = d[0] / th, ky = d[1] / th, kz = d[2] / th, c = std::cos(th), s2 = std::sin(th), C = 1 - c;
                    double Em[9] = {c + kx * kx * C, kx * ky * C - kz * s2, kx * kz * C + ky * s2, ky * kx * C + kz * s2, c + ky * ky * C, ky * kz * C - kx * s2, kz * kx * C - ky * s2, kz * ky * C + kx * s2, c + kz * kz * C};
                    memcpy(E, Em, sizeof E); }
                double Rn[9]; for (int r2 = 0; r2 < 3; r2++) for (int c = 0; c < 3; c++) { Rn[r2 * 3 + c] = 0; for (int k = 0; k < 3; k++) Rn[r2 * 3 + c] += E[r2 * 3 + k] * R[k * 3 + c]; }
                memcpy(R, Rn, sizeof Rn); f = std::max(f0 * 0.85, std::min(f0 * 1.15, f * std::exp(d[3])));
                if (th < 2e-6 && std::fabs(d[3]) < 1e-4) break;
            }
        }
        quality = std::max(0.0, std::min(1.0, 1.0 - (med - 2.0) / 8.0));   // median brightness miss at half size: <= 2 fine, >= 10 no fit
        return true;
    }
    // ---- the turn by direct search on the pictures, for the pairs where the block search is lost (peak flick speed: nearly every
    // block's vector is wrong, so the fit has nothing to work with). Turns along the previous pair's turn, 0.3x..3x as big, with
    // small pitch changes, are tried on quarter-size copies; the one under which A turned lands on B best wins (median brightness
    // miss over detailed pixels, the gun / HUD - blocks the field holds still - left out). camRefine then fine-tunes it.
    static void rotOf(const double* w, double* R) {
        double th = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
        if (th < 1e-12) { double I[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}; memcpy(R, I, sizeof I); return; }
        double kx = w[0] / th, ky = w[1] / th, kz = w[2] / th, c = std::cos(th), s2 = std::sin(th), C = 1 - c;
        double Rm[9] = {c + kx * kx * C, kx * ky * C - kz * s2, kx * kz * C + ky * s2, ky * kx * C + kz * s2, c + ky * ky * C, ky * kz * C - kx * s2, kz * kx * C - ky * s2, kz * ky * C + kx * s2, c + kz * kz * C};
        memcpy(R, Rm, sizeof Rm);
    }
    static void vecOf(const double* R, double* w) {
        double c = std::max(-1.0, std::min(1.0, (R[0] + R[4] + R[8] - 1) * 0.5)), th = std::acos(c), s2 = std::sin(th), k = th < 1e-6 ? 0.5 : th / (2 * s2);
        w[0] = (R[7] - R[5]) * k; w[1] = (R[2] - R[6]) * k; w[2] = (R[3] - R[1]) * k;
    }
    bool camScan(const Pr& q, double f, const double* Rprev, double* Rout) {
        if (q.imgSlot < 0 || L < 1) return false;
        const int w1 = lw[1], h1 = lh[1]; size_t ib = (size_t)w1 * h1; crA.resize(ib); crB.resize(ib);
        if (!be->fieldRead(q.imgSlot, crA.data(), ib) || !be->fieldRead(q.imgSlot + 2000, crB.data(), ib)) return false;
        const int w2 = (w1 + 1) / 2, h2 = (h1 + 1) / 2; crA2.resize((size_t)w2 * h2); crB2.resize((size_t)w2 * h2);
        for (int y = 0; y < h2; y++) for (int x = 0; x < w2; x++) {
            int x0 = std::min(2 * x, w1 - 1), x1 = std::min(2 * x + 1, w1 - 1), y0 = std::min(2 * y, h1 - 1), y1 = std::min(2 * y + 1, h1 - 1);
            crA2[(size_t)y * w2 + x] = (uint8_t)((crA[(size_t)y0 * w1 + x0] + crA[(size_t)y0 * w1 + x1] + crA[(size_t)y1 * w1 + x0] + crA[(size_t)y1 * w1 + x1] + 2) >> 2);
            crB2[(size_t)y * w2 + x] = (uint8_t)((crB[(size_t)y0 * w1 + x0] + crB[(size_t)y0 * w1 + x1] + crB[(size_t)y1 * w1 + x0] + crB[(size_t)y1 * w1 + x1] + 2) >> 2);
        }
        const double cx0 = W * 0.5, cy0 = H * 0.5, sc = 4.0, off = 1.5; const int BW = bw[0], BH = bh[0];
        const bool haveField = camTmp.size() >= (size_t)BW * BH * 2;
        std::vector<float> pts; pts.reserve(12000);
        int step = 1; { long long cnt = 0; for (int y = 2; y < h2 - 2; y++) for (int x = 2; x < w2 - 2; x++) { int gx = crA2[(size_t)y * w2 + x + 1] - crA2[(size_t)y * w2 + x - 1], gy = crA2[(size_t)(y + 1) * w2 + x] - crA2[(size_t)(y - 1) * w2 + x]; if (std::abs(gx) + std::abs(gy) >= 12) cnt++; }
            while (cnt / ((long long)step * step) > 4000) step++; }
        for (int y = 2; y < h2 - 2; y += step) for (int x = 2 + (y / step) % step; x < w2 - 2; x += step) {
            int gx = crA2[(size_t)y * w2 + x + 1] - crA2[(size_t)y * w2 + x - 1], gy = crA2[(size_t)(y + 1) * w2 + x] - crA2[(size_t)(y - 1) * w2 + x];
            if (std::abs(gx) + std::abs(gy) < 12) continue;
            double X = x * sc + off, Y = y * sc + off;
            if (haveField) { int bx = std::min(BW - 1, (int)(X / 8)), by = std::min(BH - 1, (int)(Y / 8)); if (std::abs(camTmp[2 * ((size_t)by * BW + bx)]) <= 1 && std::abs(camTmp[2 * ((size_t)by * BW + bx) + 1]) <= 1) continue; }   // gun / HUD
            pts.push_back((float)X); pts.push_back((float)Y); pts.push_back((float)crA2[(size_t)y * w2 + x]);
        }
        const int np = (int)pts.size() / 3; if (np < 300) return false;
        auto at = [&](double x, double y) {
            x = std::max(0.0, std::min(x, w2 - 1.001)); y = std::max(0.0, std::min(y, h2 - 1.001)); int ix = (int)x, iy = (int)y; double fx = x - ix, fy = y - iy;
            const uint8_t* r0 = crB2.data() + (size_t)iy * w2 + ix; const uint8_t* r1 = r0 + w2;
            return (1 - fy) * ((1 - fx) * r0[0] + fx * r0[1]) + fy * ((1 - fx) * r1[0] + fx * r1[1]);
        };
        std::vector<float> res(np);
        auto score = [&](const double* Rm) {                              // median miss (only pixels that land inside B; at least 40% must)
            int nv = 0;
            for (int i = 0; i < np; i++) {
                double a = pts[3 * i] - cx0, b = pts[3 * i + 1] - cy0, dX = Rm[0] * a + Rm[1] * b + Rm[2] * f, dY = Rm[3] * a + Rm[4] * b + Rm[5] * f, dZ = Rm[6] * a + Rm[7] * b + Rm[8] * f;
                if (dZ < 1e-3 * f) continue; double xl = (cx0 + f * dX / dZ - off) / sc, yl = (cy0 + f * dY / dZ - off) / sc;
                if (xl < 1 || yl < 1 || xl > w2 - 2 || yl > h2 - 2) continue; res[nv++] = (float)std::fabs(at(xl, yl) - pts[3 * i + 2]);
            }
            if (nv < np * 2 / 5) return 1e9;
            std::nth_element(res.begin(), res.begin() + nv / 2, res.begin() + nv); return (double)res[nv / 2];
        };
        double w0[3]; vecOf(Rprev, w0);
        const double pitchStep = 0.004;                                   // ~0.23 degrees
        double best = 1e9, bw_[3] = {0, 0, 0};
        for (int k = 0; k < 36; k++) {
            const double m = 0.3 * std::pow(10.0, k / 35.0);              // 0.3 .. 3.0, geometric
            for (int pdx = -3; pdx <= 3; pdx++) {
                double w[3] = {w0[0] * m + pdx * pitchStep, w0[1] * m, w0[2] * m}, Rm[9]; rotOf(w, Rm);
                double sc2 = score(Rm); if (sc2 < best) { best = sc2; memcpy(bw_, w, sizeof bw_); }
            }
        }
        if (best > 12.0) return false;                                    // nothing lines up: not a turn (or the view changed)
        rotOf(bw_, Rout); return true;
    }
    std::function<bool(int64_t, int64_t, double*, double&)> camOracle; int camStrict = 0;   // tests: the true turn / replace every block
    void camFinish(Pr& q, bool more = false) {                       // more: its fields change once more right after (the occlusion fill), and the candidates are looked up then
        camSolve(q); if (!q.camFix) return; q.camFix = false; const uint64_t A = frameOf(q.p0), B = frameOf(q.p1); const int BW = bw[0], BH = bh[0], strict = camStrict;
        // (HUD pixels: the render mask, A's grid for the forward field; for the backward one the same mask - the HUD doesn't move)
        if (A && B && be->camFix(q.fab, A, B, P, W, H, BW, BH, q.camH, 0, strict) && be->camFix(q.fba, B, A, P, W, H, BW, BH, q.camHi, 0, strict)) { if (!more && lists()) be->tiles(q.fab, q.fba, BW, BH); camPairs++; } else q.camOn = false;
    }
    // ... the CPU's part of it: done while the GPU is busy with the pair after it (commit), not after
    void camSolve(Pr& q) {
        if (q.camDone || q.cut || q.slot < 0 || q.texSlot < 0) { q.camDone = true; return; }
        q.camDone = true;
        // the mouse knows how far the view turned (once what a count turns is learned): it says where to look, the pictures put it right - unless
        // most of the picture clearly moved another way (another sensitivity, a cutscene, a kick from the weapon): then they're asked alone, as without it
        // (Smart Blur only. Without it the mouse just fills in where the pictures can't tell, as further down)
        double mR[9]; const bool knows = st.hq && lastF > 0 && !camOracle && mouseTurn(q, mR); const double mTurn = knows ? turnPx(mR, lastF) : 0;
        double lagR = 0; const int lagL = hasMouse && !st.hq ? mouseLag(lagR) : -1; const bool fills = lagL >= 0 && std::fabs(lagR) >= 0.9;
        if (camMouseOnly && fills && lastF > 0) { double dx, dy; if (mouseDelta(q.p0, q.p1, lagL, dx, dy) && (std::fabs(mSxy[lagL] / mSxx[lagL] * dx) + (mPxx[lagL] > 0 ? std::fabs(mPxy[lagL] / mPxx[lagL] * dy) : 0)) * lastF < 4.0) return; }
        if (camMouseOnly && knows && mTurn < 4.0) return;               // high fps, mouse data: skip pairs the mouse says barely turn (the fit costs CPU)
        double bestR[9], bestF = 0, camQual = 0.0; bool ok = false, led = false, fromMouse = false, other = false;   // other: the picture moved, or stood still, against the mouse
        if (knows) { double fx, fy; const double mx = lastF * mR[2] / mR[8], my = lastF * mR[5] / mR[8]; other = fieldTurn(q, fx, fy) && std::hypot(fx - mx, fy - my) > std::max(4.0, 0.25 * mTurn); }
        mouseOther += other;
        if (knows && !other && mTurn >= 2.0) { memcpy(bestR, mR, sizeof bestR); bestF = lastF; if (camRefine(q, bestR, bestF, camQual) && camQual >= 0.7) { ok = led = true; mousePairs++; } }
        if (!led) { camQual = 0; ok = camOracle ? camOracle(q.p0, q.p1, bestR, bestF) : camFit(q, bestR, bestF); }   // camOracle: tests only
        bool predicted = false;
        // at peak turn speed nearly every block's motion is wrong and only the gun and the HUD (still on screen) agree: the fit
        // then says "no turn" right after a big one. A camera doesn't stop dead between two frames: if the previous pair turned
        // a lot, take its turn instead, as long as the frames confirm it (camRefine below, and the q check before drawing)
        // (the mouse says it did stop: then it did)
        if (ok && !led && !(knows && mTurn < 0.25 * turnPx(camLastR, lastF)) && camLastP1 == q.p0 && lastF > 0 && turnPx(camLastR, lastF) >= 12.0 && turnPx(bestR, bestF) < 0.25 * turnPx(camLastR, lastF)) ok = false;
        if (icEnv("CAMPRINT")) { double r0 = 0; int L0 = mouseLag(r0); double dx = 0, dy = 0; mouseDelta(q.p0, q.p1, 0, dx, dy); printf("pair %lld mouse: lag %d r %.2f dx %.0f dy %.0f fit %d\n", (long long)q.p0, L0, r0, dx, dy, (int)ok); }
        if (icEnv("CAMPRINT") && ok) { double yw, pt; yawPitch(bestR, yw, pt); printf("pair %lld: f %.1f yaw %.3f pitch %.3f deg R02 %.4f R12 %.4f R10 %.4f\n", (long long)q.p0, bestF, yw * 180 / M_PI, pt * 180 / M_PI, bestR[2], bestR[5], bestR[3]); }
        if (!ok && !knows && camLastP1 == q.p0 && lastF > 0 && turnPx(camLastR, lastF) >= 12.0 && camScan(q, lastF, camLastR, bestR)) {
            bestF = lastF; ok = true;                                     // measured on the pictures (not a guess): carries on to the next pair
            if (icEnv("CAMPRINT")) { double yw, pt; yawPitch(bestR, yw, pt); printf("   scanned: yaw %.3f pitch %.3f\n", yw * 180 / M_PI, pt * 180 / M_PI); }
        }
        if (!ok && !knows && !fills && camLastP1 == q.p0 && camPredRun < 2 && lastF > 0) {
            // the fit fails most where it's needed most - at peak turn speed the plain search is at its worst and too few blocks
            // agree. A turn doesn't change speed abruptly between two frames: the previous pair's turn predicts this one (the
            // per-block rule still keeps each block's own motion where that clearly fits better)
            memcpy(bestR, camLastR, sizeof bestR); bestF = lastF; ok = true; predicted = true; camPredicted++;
        }
        // above IC_LOWFPS fps the turn is only drawn exactly (with mouse data) where it's big enough for straight motion vectors to
        // miss: >= 6 px per frame at the picture's middle (the misplacement grows with the square of the turn per frame)
        const bool high = st.srcFps > IC_LOWFPS;
        const bool mouseCal = knows || fills;
        // a big turn the picture itself shows clearly (>= 12 px per frame at the middle) is drawn from the model too, mouse data or
        // not: there the block search fails (wrong vectors everywhere: doubles and squares across the screen), while the model
        // (checked against the frames by camRefine, and per pixel by ic_warp_cam) follows it exactly
        const bool bigTurn = turnPx(bestR, bestF) >= 12.0;
        if (ok && !led && st.camDraw && (!high || ((mouseCal || bigTurn) && turnPx(bestR, bestF) >= 6.0))) { double R2[9], f2 = bestF; memcpy(R2, bestR, sizeof R2);
            if (camRefine(q, R2, f2, camQual)) { memcpy(bestR, R2, sizeof R2); bestF = f2; } else camQual = 0;
            if (predicted && camQual >= 0.7) { predicted = false; camPredicted--; }   // the pictures confirm it: as good as a fit
        }
        if (icEnv("CAMPRINT") && ok) { double yw, pt; yawPitch(bestR, yw, pt); printf("   refined: f %.1f yaw %.3f pitch %.3f q %.2f%s\n", bestF, yw * 180 / M_PI, pt * 180 / M_PI, camQual, predicted ? " (predicted)" : ""); }
        if (ok && !predicted && !fromMouse) { memcpy(camLastR, bestR, sizeof bestR); }
        if (ok) camLastP1 = q.p1; else camLastP1 = -1;
        camPredRun = predicted ? camPredRun + 1 : 0;
        if (ok && !predicted) {                                       // learn counts -> rotation
            lastF = bestF; if (hasMouse) mouseLearn(q, bestR, bestF, !led);
        } else if (!ok && (knows || (fills && lastF > 0 && mouseTurn(q, mR)))) {   // the pictures can't tell: the mouse can (not in a menu, where it moves a pointer over a still picture)
            if (knows && (mTurn < 1.0 || other)) return;
            memcpy(bestR, mR, sizeof bestR);
            bestF = lastF; ok = true; fromMouse = true; mousePairs++;
            if (st.camDraw && (!high || turnPx(bestR, bestF) >= 6.0)) { double R2[9], f2 = bestF; memcpy(R2, bestR, sizeof R2); if (camRefine(q, R2, f2, camQual)) { memcpy(bestR, R2, sizeof R2); bestF = f2; } else camQual = 0; }
        }
        if (!ok) return;
        { double yw, pt; yawPitch(bestR, yw, pt); q.tx = yw * bestF; q.ty = pt * bestF; q.tOk = camQual >= 0.5; }
        // high frame rates: the motion search already follows the camera (overriding its fields measurably costs) - the fields take
        // the model only where the picture couldn't tell and the mouse could. Drawing the turn exactly (ic_warp_cam, which per pixel
        // only takes the turn where the picture matches along it at least as well) is used there too, for big turns, with mouse data.
        const bool fixFields = !high || fromMouse;
        const bool drawIt = st.camDraw && camQual >= 0.5 && (!high || ((mouseCal || fromMouse || turnPx(bestR, bestF) >= 12.0) && turnPx(bestR, bestF) >= 6.0));
        if (!fixFields && !drawIt) return;
        const double cx0 = W * 0.5, cy0 = H * 0.5;
        // H = K R K^-1
        double f = bestF, K[9] = {f, 0, cx0, 0, f, cy0, 0, 0, 1}, Ki[9] = {1 / f, 0, -cx0 / f, 0, 1 / f, -cy0 / f, 0, 0, 1}, T1[9], Hm[9], inv[9];
        for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) { T1[r * 3 + c] = 0; for (int k = 0; k < 3; k++) T1[r * 3 + c] += bestR[r * 3 + k] * Ki[k * 3 + c]; }
        for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) { Hm[r * 3 + c] = 0; for (int k = 0; k < 3; k++) Hm[r * 3 + c] += K[r * 3 + k] * T1[k * 3 + c]; }
        if (!invH(Hm, inv)) return;
        for (int k = 0; k < 9; k++) { q.camH[k] = (float)Hm[k]; q.camHi[k] = (float)inv[k]; }
        q.camFix = fixFields;
        if (drawIt) {   // the turn itself, for drawing (ic_warp_cam): rotation vector of R (axis * angle)
            const double* R = bestR; double c = std::max(-1.0, std::min(1.0, (R[0] + R[4] + R[8] - 1) * 0.5)), th = std::acos(c), s = std::sin(th);
            double k = th < 1e-6 ? 0.5 : th / (2 * s);
            q.camW[0] = (float)((R[7] - R[5]) * k); q.camW[1] = (float)((R[2] - R[6]) * k); q.camW[2] = (float)((R[3] - R[1]) * k);
            q.camF = (float)bestF; q.camOn = true; q.camSure = camQual >= 0.8; camDrawn++;
        }
    }

    // ---- a view speeding up or slowing down between two frames. A flick eases in and out: drawn at a steady speed from frame to frame its
    // streak is as bright at the slow end as at the fast one, and changes speed with a jerk at every recorded frame. How far the view went in
    // the pairs before and after says how fast it was at A and at B (a: the speed at A, b: at B, as shares of this pair's own average), and
    // the moments between are placed on the curve through them (easeT). Only where the view moves as one, and only for Smart Blur.
    bool fieldTurn(Pr& q, double& x, double& y) {
        if (q.fOk < 0) { q.fOk = 0; const size_t nb = (size_t)bw[0] * bh[0]; easeF.resize(trackBytes() / 2);
            if (!q.cut && q.slot >= 0 && be->fieldRead(q.slot, easeF.data(), trackBytes())) {
                easeX.clear(); easeY.clear(); for (size_t i = 0; i < nb; i++) { const short vx = easeF[2 * i], vy = easeF[2 * i + 1]; if (std::abs(vx) > 1 || std::abs(vy) > 1) { easeX.push_back(vx); easeY.push_back(vy); } }
                const size_t n = easeX.size(); if (n * 10 >= nb * 3) {
                    auto mid = [](std::vector<short> v) { std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end()); return (int)v[v.size() / 2]; };
                    const int mx = mid(easeX), my = mid(easeY), tol = std::max(2, std::max(std::abs(mx), std::abs(my)) / 4); size_t c = 0; double sx = 0, sy = 0;
                    for (size_t i = 0; i < n; i++) if (std::abs(easeX[i] - mx) <= tol && std::abs(easeY[i] - my) <= tol) { c++; sx += easeX[i]; sy += easeY[i]; }
                    if (c * 10 >= n * 6) { q.fx = sx / (double)c; q.fy = sy / (double)c; q.fOk = 1; } }
                else if (n * 20 <= nb) q.fOk = 1; } }                    // (nearly all of it stands still: the view does)
        x = q.fx; y = q.fy; return q.fOk == 1;
    }
    std::vector<short> easeF, easeX, easeY; int64_t eased = 0;
    void easeOf(const Pr* p, const Fr& A, const Fr& B, double& a, double& b) {
        a = b = 1; if (!st.hq || !p || p->cut || p->drag || icEnv("NOEASE")) return;
        size_t i = 0; for (; i < pairs.size(); i++) if (&pairs[i] == p) break; if (i >= pairs.size()) return;
        Pr* P0 = i && !pairs[i - 1].cut && pairs[i - 1].p1 == p->p0 ? &pairs[i - 1] : nullptr; Pr* P1 = i + 1 < pairs.size() && !pairs[i + 1].cut && pairs[i + 1].p0 == p->p1 ? &pairs[i + 1] : nullptr;
        if (!P0 && !P1) return;
        double x[3] = {}, y[3] = {}, d[3] = {1, B.tau - A.tau, 1}; bool h[3] = {P0 != nullptr, true, P1 != nullptr}; Pr* q[3] = {P0, &pairs[i], P1};
        for (const auto& f : frames) { if (P0 && f.pos == P0->p0) d[0] = A.tau - f.tau; if (P1 && f.pos == P1->p1 && f.tauOk) d[2] = f.tau - B.tau; }
        // (all three from the picture's blocks, or all three from the turn found - the two don't measure quite the same)
        bool blocks = true; for (int k = 0; k < 3; k++) if (h[k] && !fieldTurn(*q[k], x[k], y[k])) blocks = false;
        if (!blocks) for (int k = 0; k < 3; k++) if (h[k]) { if (q[k]->tOk == 1) { x[k] = q[k]->tx; y[k] = q[k]->ty; } else return; }
        for (int k = 0; k < 3; k++) if (d[k] < 0.05) h[k] = false;
        if (!h[1] || (!h[0] && !h[2])) return;
        const double l2 = x[1] * x[1] + y[1] * y[1], len = std::sqrt(l2), rel = std::min(1., (len - 2.) / 4.); if (rel <= 0) return;
        // the speed at a frame: of the two pairs meeting there, each the more the shorter it is (Catmull-Rom for uneven steps)
        auto at = [&](int k) { const double vx = x[k] / d[k], vy = y[k] / d[k], v = (vx * x[1] + vy * y[1]) * d[1] / l2; return (v * d[1] + d[k]) / (d[1] + d[k]); };
        if (h[0]) a = at(0); if (h[2]) b = at(2); if (!h[0]) a = 1.5 - .5 * b; if (!h[2]) b = 1.5 - .5 * a;
        a = std::min(3., std::max(0., 1 + rel * (a - 1))); b = std::min(3., std::max(0., 1 + rel * (b - 1)));
        { const double n = std::sqrt(a * a + b * b); if (n > 3) { a *= 3 / n; b *= 3 / n; } }   // (never backwards)
        if (std::fabs(a - 1) < .01 && std::fabs(b - 1) < .01) a = b = 1; else eased++;
    }
    static float easeT(double t, double a, double b) {
        if ((a == 1 && b == 1) || t <= 0 || t >= 1) return (float)t;
        const double t2 = t * t, t3 = t2 * t, g = (t3 - 2 * t2 + t) * a - 2 * t3 + 3 * t2 + (t3 - t2) * b;
        return (float)std::min(1., std::max(1e-5, .98 * g + .02 * t));           // (never quite standing still: every moment has its own place)
    }

    // ---- motion confidence per block (ic_conf_block), once a pair's fields are final (after the next pair's occlusion fill and the
    // camera model)
    std::vector<uint64_t> freeSm;
    struct PlanBuf { uint64_t buf = 0, fab = 0, used = 0; int va = 0, vb = 0; int64_t p0 = 0, p1 = 0; int mask = 0; }; PlanBuf plans[2]; uint64_t planTick = 0; bool planOk = !icEnv("NOPLAN"); int64_t planMade = 0, planReused = 0;
    std::vector<uint64_t> freeHv;
    void relConf(Pr& q) { for (auto& h : q.hv) if (h) { freeHv.push_back(h); h = 0; } if (q.own) freeOwn.push_back(q.own); q.own = 0; if (q.cA) freeConf.push_back(q.cA); if (q.cB) freeConf.push_back(q.cB); if (q.sA) freeSm.push_back(q.sA); if (q.sB) freeSm.push_back(q.sB); q.cA = q.cB = q.sA = q.sB = 0; }
    bool confFinish(Pr& q) {
        if (q.confDone || q.cut || !st.confFallback) { q.confDone = true; return true; }
        q.confDone = true;
        uint64_t A = frameOf(q.p0), B = frameOf(q.p1); if (!A || !B) return true;
        size_t nb = (size_t)bw[0] * bh[0];
        q.cA = poolGet(freeConf, nb * 2); q.cB = poolGet(freeConf, nb * 2); if (!q.cA || !q.cB) { relConf(q); return fail("out of GPU memory"); }
        if (!be->conf(A, B, P, W, H, q.fab, bw[0], bh[0], q.cA) || !be->conf(B, A, P, W, H, q.fba, bw[0], bh[0], q.cB)) { relConf(q); return fail("motion confidence failed"); }
        q.sA = poolGet(freeSm, nb * 4); q.sB = poolGet(freeSm, nb * 4); if (!q.sA || !q.sB) { relConf(q); return fail("out of GPU memory"); }
        if (!be->smooth(q.fab, q.cA, bw[0], bh[0], q.sA) || !be->smooth(q.fba, q.cB, bw[0], bh[0], q.sB)) { relConf(q); return fail("motion confidence failed"); }
        q.calm = st.hq && !icEnv("NOCALM"); if (q.calm && !be->calm(q.fab, q.fba, q.cA, q.cB, bw[0], bh[0], q.cA + nb)) { relConf(q); return fail("motion confidence failed"); }
        return true;
    }

    // ---- dragged objects (see ic_warp_drag in interp_core.h). Needs the cursor track. Per pair: the mouse's movement now and one
    // or two frames earlier (a dragged window can trail the pointer) are the candidate shifts; the GPU scores every block of A
    // against B shifted by each (dragSad), read back a pair later. dragFinish: the shift that explains the blocks around the
    // pointer, the connected piece it grabbed (plus enclosed flat parts), a ring of edge blocks decided per pixel (dragMask).
    // Only where the background around it holds still (desktop, menus); otherwise the normal path.
    int64_t dragNext = 0, dragPairs = 0, dragFrames = 0, dragRejected = 0; std::vector<unsigned short> dragTmp; uint64_t dragExt = 0;
    bool dragOn() const { return st.dragLock && hasCursor && curMode != 2 && (st.interpFps > st.srcFps + 1e-6 || st.dedup); }
    uint64_t poolGet(std::vector<uint64_t>& pool, size_t bytes) { if (!pool.empty()) { uint64_t h = pool.back(); pool.pop_back(); return h; } uint64_t h = 0; return be->alloc(h, bytes) ? h : 0; }
    void relDrag(Pr& q) {
        if (q.dsad) freeDsad.push_back(q.dsad); if (q.dR) freeDR.push_back(q.dR); if (q.dM) freeDM.push_back(q.dM);
        q.dsad = q.dR = q.dM = 0; q.drag = false;
    }
    bool curOk(int64_t i) const { return i >= 0 && i < (int64_t)curDrawn.size() && curDrawn[(size_t)i].vis == 1 && curSpr[(size_t)i]; }
    bool dragStart(Pr& q, uint64_t A, uint64_t B) {
        q.dn = 0;
        // candidates, first three different ones: the painted pointer's step, the live pointer's step now and a frame earlier
        // (when recorded), the painted one's a frame or two earlier (a dragged window can trail the pointer). dragFinish keeps
        // one only if it explains the window (else the normal path)
        auto liveOk = [&](int64_t i) { return i >= 0 && i < (int64_t)curLive.size() && curLive[(size_t)i].vis; };
        const int cand[5][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}, {0, 2}};   // {live?, frames earlier}
        for (int c = 0; c < 5 && q.dn < 3; c++) {
            const bool lv = cand[c][0] != 0; const int L = cand[c][1];
            int64_t ia = q.p0 - L, ib = q.p1 - L;
            if (lv ? (!liveOk(ia) || !liveOk(ib)) : (!curOk(ia) || !curOk(ib))) continue;
            const std::vector<ic_cursor>& tr = lv ? curLive : curDrawn;
            int dx = (int)std::lround(tr[(size_t)ib].x - tr[(size_t)ia].x), dy = (int)std::lround(tr[(size_t)ib].y - tr[(size_t)ia].y);
            if (!dx && !dy) continue;
            bool dup = false; for (int k = 0; k < q.dn; k++) if (q.dc[2 * k] == dx && q.dc[2 * k + 1] == dy) dup = true;
            if (!dup) { q.dc[2 * q.dn] = dx; q.dc[2 * q.dn + 1] = dy; q.dn++; }
        }
        if (!q.dn || !curOk(q.p0)) return true;                       // the pointer didn't move: nothing to drag
        size_t bytes = (size_t)bw[0] * bh[0] * (q.dn + 1) * 2;
        q.dsad = poolGet(freeDsad, (size_t)bw[0] * bh[0] * 4 * 2); if (!q.dsad) return fail("out of GPU memory");
        if (!be->dragSad(A, B, P, W, H, q.dc, q.dn, q.dsad, bw[0], bh[0])) return fail("drag detection failed");
        q.dslot = 1000 + (int)(dragNext++ % 16);
        if (!be->fieldCopy(q.dslot, q.dsad, bytes)) q.dslot = -1;
        return true;
    }
    // The pointer's step didn't explain the window (dragDecide == 1): measure the window's own step instead - the median of the
    // motion field over the blocks that changed in its box (its edges and icons are tracked well even where its text rows
    // repeat and fool single blocks) - and try that, and its neighbours, the same way. Synchronous (a few small GPU jobs).
    bool dragLoose = false, dragPrevOk = false; int64_t dragPrevEnd = -1, dragPrevLen = 1; int dragPrevDx = 0, dragPrevDy = 0; int dragBox[4] = {0, 0, 0, 0}; std::vector<short> dragFld; int64_t dragRefined = 0;
    void dragFinish(Pr& q) {
        if (q.dragDone || q.dslot < 0 || q.cut) { q.dragDone = true; return; }
        q.dragDone = true;
        int r = dragDecide(q);
        if (icEnv("DRAGDBG")) fprintf(stderr, "decide %lld-%lld r=%d drag=%d cand %d:(%d,%d)(%d,%d)(%d,%d)\n", (long long)q.p0, (long long)q.p1, r, (int)q.drag, q.dn, q.dc[0], q.dc[1], q.dc[2], q.dc[3], q.dc[4], q.dc[5]);
        // the step found in the pictures is the best rigid match of the whole window, so it may leave more unexplained: glass
        // (85% when the pair before was locked: a drag in progress keeps going - the step is still the best rigid match)
        // (WacOS's translucent sidebars show the wallpaper behind, which doesn't move with the window) - up to 45%
        // (and a drag in progress whose pointer step found nothing near it - the pointer on a flat title bar - is measured too)
        if ((r == 1 || (r == 0 && !q.drag && dragPrevOk && dragPrevEnd == q.p0)) && dragRefine(q)) { dragLoose = true; r = dragDecide(q); dragLoose = false; dragExact = false; if (q.drag) dragRefined++; }
        dragExact = false;
        if (!q.drag) relDrag(q);
    }
    // The window's own step, found in the pictures: half-size luma of A and B (read back), the changed, textured pixels of A
    // around the pointer, matched into B over shifts up to +-512 px around the pointer's step (a robust sum: each pixel's
    // difference capped, so the background it uncovers can't outvote it) - at 1/8 size first, then +-6 half-px around the best.
    // Then the result and its +-1 px neighbours go through the same block check as a pointer step.
    std::vector<uint8_t> dsA, dsB, fA, fB; bool dragExact = false;   // full-size bands for the exact step; the step being tried was measured exactly
    bool dragRefine(Pr& q) {
        const int BW = bw[0], BH = bh[0]; const size_t nb = (size_t)BW * BH;
        if (!q.dsad || L < 1) return false;
        auto prevOnly = [&]() -> bool {                                   // no usable picture match: the window's step just before
            if (!dragPrevOk || dragPrevEnd != q.p0) return false;
            const double g = (double)(q.p1 - q.p0) / std::max<int64_t>(1, dragPrevLen);
            const int px2 = (int)std::lround(dragPrevDx * g), py2 = (int)std::lround(dragPrevDy * g); if (!px2 && !py2) return false;
            q.dc[0] = px2; q.dc[1] = py2; q.dn = 1;
            if (!be->dragSad(frameOf(q.p0), frameOf(q.p1), P, W, H, q.dc, q.dn, q.dsad, BW, BH)) return false;
            return be->fieldCopy(q.dslot, q.dsad, nb * (q.dn + 1) * 2); };
        const Fr* FA = nullptr; const Fr* FB = nullptr; for (auto& f : frames) { if (f.pos == q.p0) FA = &f; if (f.pos == q.p1) FB = &f; }
        if (!FA || !FB || !FA->pyr[0] || !FB->pyr[0]) return false;
        const int w = lw[1], h = lh[1]; const size_t ib = (size_t)w * h; dsA.resize(ib); dsB.resize(ib);
        if (!be->fieldCopy(5001, FA->pyr[0], ib) || !be->fieldCopy(5002, FB->pyr[0], ib) || !be->fieldRead(5001, dsA.data(), ib) || !be->fieldRead(5002, dsB.data(), ib)) return false;
        const double k = (double)w / W;                                   // half size
        const ic_cursor& ca = curDrawn[(size_t)q.p0]; const ic_cursor& cb = curDrawn[(size_t)q.p1];
        // where to look: the box found so far, and at least 640 x 400 px around the pointer either way (the box can be a sliver of a
        // big window whose textured part - a sidebar - is far from the pointer)
        const int hbx = (int)ca.x >> 3, hby = (int)ca.y >> 3;
        const int b0 = std::max(0, std::min(dragBox[0], hbx - 80)), b1 = std::max(0, std::min(dragBox[1], hby - 50)), b2 = std::min(BW - 1, std::max(dragBox[2], hbx + 80)), b3 = std::min(BH - 1, std::max(dragBox[3], hby + 50));
        const int x0 = std::max(1, (int)(b0 * 8 * k)), y0 = std::max(1, (int)(b1 * 8 * k)), x1 = std::min(w - 2, (int)((b2 * 8 + 8) * k)), y1 = std::min(h - 2, (int)((b3 * 8 + 8) * k));
        const int cxa = (int)(ca.x * k), cya = (int)(ca.y * k), cw = (int)(ca.sw * k) + 2, chh = (int)(ca.sh * k) + 2;
        std::vector<int> pts;                                             // textured pixels that changed (not the pointer)
        for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
            if (x >= cxa - 2 && x < cxa + cw && y >= cya - 2 && y < cya + chh) continue;
            const size_t i = (size_t)y * w + x; const int a = dsA[i];
            if (std::abs(a - dsB[i]) < 12) continue;
            if (std::abs(a - dsA[i + 1]) + std::abs(a - dsA[i + w]) < 16) continue;
            pts.push_back((int)i);
        }
        if (pts.size() < 40) return prevOnly();
        if (pts.size() > 4000) { std::vector<int> t2; const size_t st = pts.size() / 4000 + 1; for (size_t i = 0; i < pts.size(); i += st) t2.push_back(pts[i]); pts.swap(t2); }
        auto cost = [&](int dx, int dy, const std::vector<int>& P, int step, int lim) {
            int c = 0;
            for (size_t j = 0; j < P.size(); j += step) {
                const int i = P[j], x = i % w + dx, y = i / w + dy;
                c += (x < 0 || y < 0 || x >= w || y >= h) ? 30 : std::min(30, std::abs((int)dsA[(size_t)i] - (int)dsB[(size_t)y * w + x]));
                if (c >= lim) return lim;
            }
            return c; };
        const int px = (int)std::lround((cb.x - ca.x) * k), py = (int)std::lround((cb.y - ca.y) * k);   // the pointer's step (half px)
        const int R = (int)(512 * k), stp = std::max(1, (int)pts.size() / 400);
        int bx = px, by = py, best = cost(px, py, pts, stp, INT32_MAX);
        for (int dy = py - R; dy <= py + R; dy += 2) for (int dx = px - R; dx <= px + R; dx += 2) { int c = cost(dx, dy, pts, stp, best); if (c < best) { best = c; bx = dx; by = dy; } }
        int fx = bx, fy = by; best = cost(bx, by, pts, 1, INT32_MAX);
        for (int dy = by - 6; dy <= by + 6; dy++) for (int dx = bx - 6; dx <= bx + 6; dx++) { int c = cost(dx, dy, pts, 1, best); if (c < best) { best = c; fx = dx; fy = dy; } }
        // half-size steps are 2 px apart: thin text 1 px off already scores badly here, so the bar is loose
        if (best > (int)pts.size() * 22) return prevOnly();               // no match at all: not one rigid thing
        // the exact step at full size. The desktop moves a window by whole pixels, so the right step matches its pixels
        // exactly (an encoder's noise apart) and every other one, even 1 px off, leaves its edges and text unexplained -
        // which is what put copies of a dragged window apart: a step 1-2 px off still "mostly" explained it, and the
        // two frames drawn towards each other by it disagreed. Searched +-3 px around the half-size match, around the
        // window's step just before and around the pointer's step (whichever explains the most).
        {
            int minY = H, maxY = 0; for (int i : pts) { const int y = (i / w) * 2; minY = std::min(minY, y); maxY = std::max(maxY, y); }
            const int ex0 = (int)std::lround(fx / k), ey0 = (int)std::lround(fy / k);
            std::vector<std::pair<int, int>> starts = {{ex0, ey0}, {(int)std::lround(cb.x - ca.x), (int)std::lround(cb.y - ca.y)}};
            if (dragPrevOk && dragPrevEnd == q.p0) { const double g = (double)(q.p1 - q.p0) / std::max<int64_t>(1, dragPrevLen); starts.push_back({(int)std::lround(dragPrevDx * g), (int)std::lround(dragPrevDy * g)}); }
            int reach = 0; for (auto& st2 : starts) reach = std::max(reach, std::abs(st2.second));
            const int Y0 = std::max(0, minY - reach - 8), Y1 = std::min(H, maxY + 2 + reach + 8);
            if (Y1 - Y0 < 8) return prevOnly();
            const size_t band = (size_t)(Y1 - Y0) * P; fA.resize(band); fB.resize(band);
            if (!be->fieldCopy(5003, frameOf(q.p0) + (uint64_t)Y0 * P, band) || !be->fieldCopy(5004, frameOf(q.p1) + (uint64_t)Y0 * P, band) ||
                !be->fieldRead(5003, fA.data(), band) || !be->fieldRead(5004, fB.data(), band)) return prevOnly();
            std::vector<int> fp; fp.reserve(pts.size());               // the same points at full size (textured there too)
            for (int i : pts) { const int X = (i % w) * 2, Y = (i / w) * 2 - Y0; if (X < 1 || X >= W - 1 || Y < 1 || Y >= Y1 - Y0 - 1) continue;
                const int a0 = fA[(size_t)Y * P + X]; if (std::abs(a0 - fA[(size_t)Y * P + X + 1]) + std::abs(a0 - fA[(size_t)(Y + 1) * P + X]) < 12) continue; fp.push_back(Y * P + X); }
            if (fp.size() < 40) return prevOnly();
            auto fcost = [&](int dx, int dy, int lim) { int c = 0;
                for (int i : fp) { const int X = i % P + dx, Y = i / P + dy;
                    c += (X < 0 || Y < 0 || X >= W || Y >= Y1 - Y0) ? 30 : std::min(30, std::abs((int)fA[(size_t)i] - (int)fB[(size_t)Y * P + X])); if (c >= lim) return lim; }
                return c; };
            int bx2 = ex0, by2 = ey0, bc = INT32_MAX;
            for (auto& st2 : starts) for (int dy = st2.second - 3; dy <= st2.second + 3; dy++) for (int dx = st2.first - 3; dx <= st2.first + 3; dx++) {
                const int c = fcost(dx, dy, bc); if (c < bc) { bc = c; bx2 = dx; by2 = dy; } }
            if (!bx2 && !by2) return prevOnly();
            if (bc > (int)fp.size() * 8) return prevOnly();                   // nothing rigid moved that way (mean miss over 8 levels)
            q.dc[0] = bx2; q.dc[1] = by2; q.dn = 1; dragExact = true;
        }
        if (!be->dragSad(frameOf(q.p0), frameOf(q.p1), P, W, H, q.dc, q.dn, q.dsad, BW, BH)) return false;
        return be->fieldCopy(q.dslot, q.dsad, nb * (q.dn + 1) * 2);
    }
    // 0: decided (q.drag says whether it's locked), 1: the best step doesn't explain the object (try the measured one)
    int dragDecide(Pr& q) {
        const int n = q.dn, BW = bw[0], BH = bh[0], K = n + 1; size_t nb = (size_t)BW * BH;
        dragTmp.resize(nb * K);
        if (!be->fieldRead(q.dslot, dragTmp.data(), nb * K * 2) || std::max(q.p0, q.p1) >= (int64_t)curDrawn.size()) return 0;
        auto S = [&](int bx, int by, int k) { return (int)dragTmp[((size_t)by * BW + bx) * K + k]; };
        const ic_cursor& ca = curDrawn[(size_t)q.p0]; const ic_cursor& cb = curDrawn[(size_t)q.p1];
        int hx = ic_clampi((int)ca.x >> 3, 0, BW - 1), hy = ic_clampi((int)ca.y >> 3, 0, BH - 1);
        auto underCur = [&](int bx, int by) {                       // block overlaps the painted pointer in A or B
            for (int k = 0; k < 2; k++) { const ic_cursor& c = k ? cb : ca;
                if (bx * 8 + 8 > (int)c.x - 1 && bx * 8 < (int)c.x + c.sw + 1 && by * 8 + 8 > (int)c.y - 1 && by * 8 < (int)c.y + c.sh + 1) return true; }
            return false;
        };
        const int Tm = 64 * 5, Tc = 64 * 4;
        auto core = [&](int bx, int by, int k) { int sd = S(bx, by, k), s0 = S(bx, by, n); return sd <= Tm && s0 >= 2 * sd + Tc && !underCur(bx, by); };   // the painted pointer itself is no evidence
        int best = -1, bestN = 0;
        // where the evidence may be: next to the pointer; for a step measured exactly from the window itself, anywhere in
        // the region it was measured in (the pointer can sit on a flat title bar with nothing to judge around it)
        const int ex0 = dragExact ? std::max(0, std::min(dragBox[0], hx - 80)) : std::max(0, hx - 8), ey0 = dragExact ? std::max(0, std::min(dragBox[1], hy - 50)) : std::max(0, hy - 8);
        const int ex1 = dragExact ? std::min(BW - 1, std::max(dragBox[2], hx + 80)) : std::min(BW - 1, hx + 8), ey1 = dragExact ? std::min(BH - 1, std::max(dragBox[3], hy + 50)) : std::min(BH - 1, hy + 8);
        for (int k = 0; k < n; k++) {
            int cnt = 0;
            for (int by = ey0; by <= ey1; by++) for (int bx = ex0; bx <= ex1; bx++)
                if (core(bx, by, k)) cnt++;
            if (cnt > bestN) { bestN = cnt; best = k; }
        }
        if (best < 0 || bestN < 3) {                                   // no candidate fits: is something big moving under the pointer?
            int ch = 0;
            for (int by = std::max(0, hy - 12); by <= std::min(BH - 1, hy + 12); by++) for (int bx = std::max(0, hx - 12); bx <= std::min(BW - 1, hx + 12); bx++)
                if (S(bx, by, n) >= 2 * Tc && !underCur(bx, by)) ch++;
            if (ch >= 24) { dragBox[0] = std::max(0, hx - 40); dragBox[1] = std::max(0, hy - 30); dragBox[2] = std::min(BW - 1, hx + 40); dragBox[3] = std::min(BH - 1, hy + 30); return 1; }
            return 0;
        }
        int dx = q.dc[2 * best], dy = q.dc[2 * best + 1];
        // the grabbed piece: core blocks connected (gaps of one block allowed) to the ones next to the pointer
        std::vector<uint8_t> R(nb, 0); std::vector<int> st_; st_.reserve(256);
        for (int r = 1; r <= 8 && st_.empty(); r++)
            for (int by = std::max(0, hy - r); by <= std::min(BH - 1, hy + r); by++) for (int bx = std::max(0, hx - r); bx <= std::min(BW - 1, hx + r); bx++)
                if (!R[(size_t)by * BW + bx] && core(bx, by, best)) { R[(size_t)by * BW + bx] = 2; st_.push_back(by * BW + bx); }
        if (st_.empty() && dragExact)                                  // (measured: every block it explains in the region seeds the piece)
            for (int by = ey0; by <= ey1; by++) for (int bx = ex0; bx <= ex1; bx++)
                if (!R[(size_t)by * BW + bx] && core(bx, by, best)) { R[(size_t)by * BW + bx] = 2; st_.push_back(by * BW + bx); }
        while (!st_.empty()) {
            int i = st_.back(); st_.pop_back(); int bx = i % BW, by = i / BW;
            for (int oy = -2; oy <= 2; oy++) for (int ox = -2; ox <= 2; ox++) {
                int x = bx + ox, y = by + oy; if (x < 0 || y < 0 || x >= BW || y >= BH) continue;
                size_t j = (size_t)y * BW + x; if (R[j] || !core(x, y, best)) continue;
                R[j] = 2; st_.push_back((int)j);
            }
        }
        int x0 = BW, y0 = BH, x1 = -1, y1 = -1, cnt = 0;
        for (int by = 0; by < BH; by++) for (int bx = 0; bx < BW; bx++) if (R[(size_t)by * BW + bx]) { cnt++; x0 = std::min(x0, bx); y0 = std::min(y0, by); x1 = std::max(x1, bx); y1 = std::max(y1, by); }
        if (cnt < 4) return 0;
        // flat stretches inside the object (a window's empty right side) cut it into pieces: the moving blocks within 4 blocks
        // of its box belong to it too (borders, title bar), until nothing more joins
        for (bool grew = true; grew;) {
            grew = false;
            for (int by = std::max(0, y0 - 4); by <= std::min(BH - 1, y1 + 4); by++) for (int bx = std::max(0, x0 - 4); bx <= std::min(BW - 1, x1 + 4); bx++) {
                size_t j = (size_t)by * BW + bx; if (R[j] || !core(bx, by, best)) continue;
                R[j] = 2; cnt++; grew = true; x0 = std::min(x0, bx); y0 = std::min(y0, by); x1 = std::max(x1, bx); y1 = std::max(y1, by);
            }
        }
        const int pm = dragExact ? 12 : 1;                          // (a measured step: the pointer may hold the window by an edge just outside it)
        if (hx < x0 - pm || hx > x1 + pm || hy < y0 - pm || hy > y1 + pm) return 0;   // a dragged thing is under the pointer (else: something else moving the same way)
        const int cx0 = x0, cy0 = y0, cx1 = x1, cy1 = y1;           // box of the clearly moving blocks
        // everything inside its box that the shift explains too: flat parts (a flat area matches any shift) and content that
        // happens to repeat at the shift (text, tiles: looks the same moved or not), and the pointer's own blocks
        for (int by = y0; by <= y1; by++) for (int bx = x0; bx <= x1; bx++) {
            size_t j = (size_t)by * BW + bx; if (R[j]) continue;
            if (S(bx, by, best) <= Tm || underCur(bx, by)) { R[j] = 2; cnt++; }
        }
        // a window is solid: blocks inside its outline (within both its row's and its column's extent) belong to it even where
        // the shift didn't explain them - glass (a translucent sidebar shows the wallpaper behind, which doesn't move with it)
        // would otherwise go the motion-estimated way, and two layers moving differently come out as copies of its text
        { std::vector<int> rx0(BH, INT32_MAX), rx1(BH, -1), cy0v(BW, INT32_MAX), cy1v(BW, -1);
          for (int by = y0; by <= y1; by++) for (int bx = x0; bx <= x1; bx++) if (R[(size_t)by * BW + bx] == 2) {
              rx0[by] = std::min(rx0[by], bx); rx1[by] = std::max(rx1[by], bx); cy0v[bx] = std::min(cy0v[bx], by); cy1v[bx] = std::max(cy1v[bx], by); }
          for (int by = y0; by <= y1; by++) for (int bx = x0; bx <= x1; bx++) {
              size_t j = (size_t)by * BW + bx;
              if (!R[j] && bx > rx0[by] && bx < rx1[by] && by > cy0v[bx] && by < cy1v[bx]) { R[j] = 2; cnt++; }
          } }
        // its inside (blocks with all 8 neighbours its own) moves with it as a whole, pixel by pixel decisions only at its edge
        for (int by = y0 + 1; by < y1; by++) for (int bx = x0 + 1; bx < x1; bx++) {
            size_t j = (size_t)by * BW + bx; if (R[j] != 2) continue;
            bool in = true; for (int oy = -1; oy <= 1 && in; oy++) for (int ox = -1; ox <= 1; ox++) if (!R[(size_t)(by + oy) * BW + bx + ox]) { in = false; break; }
            if (in) R[j] = 3;
        }
        // the edge: one ring of blocks around it, decided per pixel
        std::vector<uint8_t> R2 = R;
        for (int by = 0; by < BH; by++) for (int bx = 0; bx < BW; bx++) {
            if (R[(size_t)by * BW + bx]) continue;
            bool nbr = false; for (int oy = -1; oy <= 1 && !nbr; oy++) for (int ox = -1; ox <= 1; ox++) { int x = bx + ox, y = by + oy; if (x >= 0 && y >= 0 && x < BW && y < BH && R[(size_t)y * BW + x] >= 2) { nbr = true; break; } }
            if (nbr) R2[(size_t)by * BW + bx] = 1;
        }
        // the background around it must hold still (else leave it to the normal path): blocks 2 out, not under the object in
        // A or B, mostly unchanged
        if ((size_t)(x1 - x0 + 1) * (y1 - y0 + 1) * 10 > nb * 6) return 0;   // most of the picture moving as one: a pan or a scroll, not a dragged thing
        int bgN = 0, bgS = 0, sbx = (int)std::lround(dx / 8.0), sby = (int)std::lround(dy / 8.0);
        for (int by = std::max(0, y0 - 2); by <= std::min(BH - 1, y1 + 2); by++) for (int bx = std::max(0, x0 - 2); bx <= std::min(BW - 1, x1 + 2); bx++) {
            if (R2[(size_t)by * BW + bx]) continue;
            int px = bx - sbx, py = by - sby; bool underB = false;
            for (int oy = -1; oy <= 1 && !underB; oy++) for (int ox = -1; ox <= 1; ox++) { int x = px + ox, y = py + oy; if (x >= 0 && y >= 0 && x < BW && y < BH && R2[(size_t)y * BW + x]) { underB = true; break; } }
            if (underB || underCur(bx, by)) continue;
            bgN++; if (S(bx, by, n) <= Tm || (dragLoose && S(bx, by, best) <= Tm)) bgS++;   // still, or (measured step) moving with it: its shadow, more of a window the core missed
        }
        if (!dragLoose && bgN >= 4 && bgS * 10 < bgN * 7) {   // (a step measured in the pictures: the window's own sweep and shadow change its surroundings - its block check decides)
            dragBox[0] = x0; dragBox[1] = y0; dragBox[2] = x1; dragBox[3] = y1; return 1; }   // (a window's soft shadow and glass change too: the measured step is held to half)
        // upload, pixel mask, the swept box (both positions + the edge ring, 4 px spare)
        q.dR = poolGet(freeDR, nb); q.dM = poolGet(freeDM, (size_t)W * H);
        if (!dragExt && !be->alloc(dragExt, (size_t)(2 * H + 2 * W) * 4)) dragExt = 0;
        if (!dragExt) { relDrag(q); return 0; }
        if (!q.dR || !q.dM || !be->upload(q.dR, R2.data(), nb) || !be->dragMask(frameOf(q.p0), frameOf(q.p1), P, W, H, q.dR, BW, dx, dy, q.dM, std::max(0, cx0 * 8 - 16), std::max(0, cy0 * 8 - 16), std::min(W, cx1 * 8 + 24), std::min(H, cy1 * 8 + 24), dragExt)) { relDrag(q); return 0; }
        int px0 = (x0 - 1) * 8, py0 = (y0 - 1) * 8, px1 = (x1 + 2) * 8, py1 = (y1 + 2) * 8;
        q.dbox[0] = std::max(0, std::min(px0, px0 + dx) - 4); q.dbox[1] = std::max(0, std::min(py0, py0 + dy) - 4);
        q.dbox[2] = std::min(W, std::max(px1, px1 + dx) + 4); q.dbox[3] = std::min(H, std::max(py1, py1 + dy) + 4);
        // the shift must explain the object it moves: of the blocks in its box that changed, at most 8% may not match it. The
        // pointer and the window don't always change on the same desktop update (a software pointer - WacOS - is painted on
        // the newest one, the window can come a frame later), and then the pointer's step is the wrong shift: moving the
        // window by it puts copies of it apart. Those pairs go the normal (motion-estimated) way, which follows the window.
        // (inside the box only: its edges hold background the object uncovers or covers, which no shift explains)
        { int mov = 0, unexp = 0; const int ex = std::abs(dx) / 8 + 2, ey = std::abs(dy) / 8 + 2;
          for (int by = cy0 + ey; by <= cy1 - ey; by++) for (int bx = cx0 + ex; bx <= cx1 - ex; bx++) if (S(bx, by, n) >= Tc && !underCur(bx, by)) { mov++; if (S(bx, by, best) > Tm) unexp++; }
          if (icEnv("DRAGDBG")) fprintf(stderr, "  check %lld shift %d,%d mov %d unexp %d loose %d\n", (long long)q.p0, dx, dy, mov, unexp, (int)dragLoose);
          if (mov < 24 || unexp * 100 > mov * (dragExact ? 25 : dragLoose ? (dragPrevOk && dragPrevEnd == q.p0 ? 85 : 60) : 8)) { dragRejected++;   // (too little inside to judge: no lock on faith)
                                                  if (q.dR) freeDR.push_back(q.dR); if (q.dM) freeDM.push_back(q.dM); q.dR = q.dM = 0;
                                                  dragBox[0] = cx0; dragBox[1] = cy0; dragBox[2] = cx1; dragBox[3] = cy1; return 1; } }
        if (icEnv("DRAGDBG")) fprintf(stderr, "drag %lld-%lld shift %d,%d loose %d\n", (long long)q.p0, (long long)q.p1, dx, dy, (int)dragLoose);
        q.ddx = dx; q.ddy = dy; q.drag = true; dragPairs++; dragPrevOk = true; dragPrevEnd = q.p1; dragPrevLen = q.p1 - q.p0; dragPrevDx = dx; dragPrevDy = dy;
        return 0;
    }
    uint64_t frameOf(int64_t pos) const { for (auto& f : frames) if (f.pos == pos) return img(f); return 0; }

    // ---- frame timing from the motion. A capture of a game running at a rate that isn't locked to the recording's (365 fps
    // recorded at 240, frame-rate wobble) holds a new game frame that can be up to a game frame old: the steps between recorded
    // frames are uneven (here alternately 1 and 2 game frames), while the blend assumes even steps - the streak gets dense and
    // thin bands (gaps). Each pair's typical motion (the middle half of its block vectors' lengths) over the local camera speed
    // (the motion of the pairs around it per recorded frame) gives that step's real duration; frames are then blended at those
    // "content times" instead of their slot numbers. No measurable motion (still, slow) or a cut: even steps. Content times stay
    // within 0.9 frame of the slot (the game's clock runs with the recording's), steps are clamped to 0.3..1.8 of a slot.
    static const int kSlots = 48, kWin = 3;
    int64_t nextSlot = 0; double retimeSum = 0; int64_t retimeN = 0, retimeUsed = 0; std::vector<short> fieldTmp;
    size_t trackBytes() const { return ((size_t)bw[0] * bh[0] * 2 + (size_t)ic_tiles_w(bw[0]) * ((bh[0] + IC_TILE - 1) / IC_TILE) * IC_TSTRIDE) * 2; }   // a field and its tiles' lists
    double pairMotion(Pr& q) {
        if (q.m >= 0) return q.m;
        q.m = 0; if (q.slot < 0) return 0;
        size_t nb = (size_t)bw[0] * bh[0]; fieldTmp.resize(nb * 2);
        fieldTmp.resize(trackBytes() / 2);
        if (!be->fieldRead(q.slot, fieldTmp.data(), trackBytes())) return 0;
        std::vector<float> mag; mag.reserve(nb);
        for (size_t i = 0; i < nb; i++) { float x = fieldTmp[2 * i], y = fieldTmp[2 * i + 1]; mag.push_back(std::sqrt(x * x + y * y)); }
        std::sort(mag.begin(), mag.end());
        size_t a = nb / 4, z = nb * 3 / 4; double sum = 0; for (size_t i = a; i < z; i++) sum += mag[i];
        q.mf = nb ? mag[std::min(nb - 1, nb * 995 / 1000)] : 0;   // the fastest motion in the picture (99.5th percentile: any fast thing, not stray vectors), for dynamic blur
        // and the small things followed on their own (ic_trk_*): a bullet over a still scene is far under that percentile - it got the calm
        // scene's short shutter and came out as a row of dashes
        for (size_t i = nb * 2; i + IC_TSTRIDE <= fieldTmp.size(); i += IC_TSTRIDE) for (int k = 0; k < fieldTmp[i + IC_TRK0] && k < IC_TRK; k++) {
            const short* e = &fieldTmp[i + IC_TRK0 + 2 + 6 * k]; q.mf = std::max(q.mf, std::hypot((double)e[2], (double)e[3])); }
        q.m = z > a ? sum / (double)(z - a) : 0;
        // typical motion as a vector (mean of the blocks whose length is in that middle half): signed, so a camera reversing
        // passes smoothly through zero instead of a V in the length
        if (z > a) { float lo = mag[a], hi = mag[z - 1]; double sx2 = 0, sy2 = 0; int n2 = 0;
            for (size_t i = 0; i < nb; i++) { float x = fieldTmp[2 * i], y = fieldTmp[2 * i + 1], l = std::sqrt(x * x + y * y); if (l >= lo && l <= hi) { sx2 += x; sy2 += y; n2++; } }
            if (n2) { q.mx = sx2 / n2; q.my = sy2 / n2; } }
        return q.m;
    }
    Pr* pairAt(int64_t p0, int64_t p1, size_t* idx) { for (size_t i = 0; i < pairs.size(); i++) if (pairs[i].p0 == p0 && pairs[i].p1 == p1) { if (idx) *idx = i; return &pairs[i]; } return nullptr; }
    static bool cubicFit(const double* x, const double* w, const double* y, int n, double* c) {   // least squares, y = c0 + c1 x + c2 x^2 + c3 x^3
        double M[4][5] = {}; for (int q = 0; q < n; q++) { const double p[4] = {1, x[q], x[q] * x[q], x[q] * x[q] * x[q]}; for (int a = 0; a < 4; a++) { for (int b = 0; b < 4; b++) M[a][b] += w[q] * p[a] * p[b]; M[a][4] += w[q] * p[a] * y[q]; } }
        for (int a = 0; a < 4; a++) { int pv = a; for (int b = a + 1; b < 4; b++) if (std::fabs(M[b][a]) > std::fabs(M[pv][a])) pv = b; if (std::fabs(M[pv][a]) < 1e-9) return false;
            if (pv != a) for (int k = 0; k < 5; k++) std::swap(M[a][k], M[pv][k]);
            for (int b = 0; b < 4; b++) if (b != a) { const double m = M[b][a] / M[a][a]; for (int k = a; k < 5; k++) M[b][k] -= m * M[a][k]; } }
        for (int a = 0; a < 4; a++) c[a] = M[a][4] / M[a][a]; return true;
    }
    void updateTau() {
        for (size_t i = 1; i < frames.size(); i++) {
            Fr& B = frames[i]; if (B.tauOk) continue;
            Fr& A = frames[i - 1]; if (!A.tauOk) { A.tau = (tauOn && A.pos >= 0 && A.pos < (int64_t)curTau.size()) ? std::min((double)A.pos + 0.5, std::max((double)A.pos - 3.0, (double)curTau[(size_t)A.pos])) : (double)A.pos; A.tauOk = true; }
            double e = (double)(B.pos - A.pos), d = 0; size_t pi = 0; Pr* pr = pairAt(A.pos, B.pos, &pi);
            if (tauOn && B.pos >= 0 && B.pos < (int64_t)curTau.size()) {   // content time from the pointer (see setLive)
                const double t = std::min((double)B.pos + 0.5, std::max((double)B.pos - 3.0, (double)curTau[(size_t)B.pos]));
                B.tau = std::max(t, A.tau + 0.2 * e); B.tauOk = true; continue;
            }
            double ft = 0; bool fitOk = false, rtUsed = false;
            if (st.dedup && deskOn) {                                    // desktop refreshing slower than the capture (repeats)?
                if (!ended && i + kDesk >= frames.size()) break;          // needs the frames after it
                fitOk = deskFit(i, ft);
            }
            // (Fast, with recorded frames between: the same by every recorded frame there is, those between too)
            if (st.retime && keyStep() > 1 && pr && !pr->cut && pr->slot >= 0) {
                if (!ended && pi + 2 >= pairs.size()) break; size_t lo = pi, hi = pi;
                while (lo > 0 && lo + 2 > pi && !pairs[lo - 1].cut && pairs[lo - 1].slot >= 0 && pairs[lo - 1].p1 == pairs[lo].p0) lo--; while (hi + 1 < pairs.size() && hi < pi + 2 && !pairs[hi + 1].cut && pairs[hi + 1].slot >= 0 && pairs[hi + 1].p0 == pairs[hi].p1) hi++;
                std::vector<double> t{(double)pairs[lo].p0}, X{0}, Y{0}; std::vector<int> own; int at = -1;
                for (size_t q = lo; q <= hi; q++) { Pr& z = pairs[q]; pairMotion(z); const double x0 = X.back(), y0 = Y.back(); for (auto& f : frames) if (f.pos == z.p1) { midRead(z, f.mids); for (size_t j = 0; j < f.mids.size(); j++) { if (q == pi) own.push_back((int)t.size()); t.push_back((double)f.mids[j].pos); X.push_back(x0 + z.midU[j] * z.mx); Y.push_back(y0 + z.midU[j] * z.my); } }
                    if (q == pi) at = (int)t.size(); t.push_back((double)z.p1); X.push_back(x0 + z.mx); Y.push_back(y0 + z.my); }
                auto off = [&](int i) -> double { double px[7], x[7], y[7], w1[7], cx[4], cy[4]; int a = std::max(0, i - 3), b = std::min((int)t.size() - 1, i + 3), n = 0; for (int q = a; q <= b; q++, n++) { px[n] = t[q] - t[i]; x[n] = X[q]; y[n] = Y[q]; w1[n] = 1; }
                    if (n < 6 || t[b] - t[a] > 12 || !cubicFit(px, w1, x, n, cx) || !cubicFit(px, w1, y, n, cy)) return 0; const double sp = std::hypot(cx[1], cy[1]), rel = sp < 3 ? 0. : std::min(1., (sp - 3) / 5); if (rel <= 0) return 0; double r[7], V = 0, C = 0;
                    for (int q = 0; q < n; q++) { auto val = [&](const double* c) { return c[0] + px[q] * (c[1] + px[q] * (c[2] + px[q] * c[3])); }; r[q] = ((x[q] - val(cx)) * cx[1] + (y[q] - val(cy)) * cy[1]) / sp; V += r[q] * r[q] / n; if (q) C += r[q] * r[q - 1] / (n - 1); }
                    const double k = std::min(1., std::max(0., -C / std::max(V - .25, 1e-6)) / .2), z = r[i - a]; return std::min(.9, rel * k * std::max(0., std::fabs(z) - IC_RT_DB) / sp) * (z > 0 ? 1 : -1); };
                const double z = at > 0 ? off(at) : 0; if (z != 0) { retimeSum += std::fabs(z); retimeN++; retimeUsed++; } for (size_t j = 0; j < own.size() && j < IC_MIDS; j++) pr->midD[j] = off(own[j]);
                if (!fitOk) { B.tau = std::max((double)B.pos + z, A.tau + .2 * e); B.tauOk = true; continue; }
            } else if (st.retime && st.srcFps > IC_LOWFPS && pr && !pr->cut && pr->slot >= 0) {   // low fps: +-3 pairs is too long to tell timing from camera moves
                if (!ended && pi + kWin >= pairs.size()) break;            // need the pairs after it too
                // the picture's way through the frames around this one, and the smooth curve (a cubic) that comes nearest to it: a frame off that curve
                // was taken early or late, by as long as the view takes to go that far. (It was the length of each step against a straight line
                // of speeds before, each step's error added to the last: a flick starts, peaks and stops within these few frames, and that was
                // taken for uneven timing - its frames ended up to a frame off.) What the curve leaves over is only taken for timing as far as it
                // goes up and down from frame to frame, as early and late frames do: what a hand does carries on from one to the next
                double px[2 * kWin + 1], X[2 * kWin + 1], Y[2 * kWin + 1]; int n = 0, at = 0;
                size_t lo = pi, hi = pi; while (lo > 0 && lo + kWin > pi + 1 && !pairs[lo - 1].cut && pairs[lo - 1].slot >= 0 && pairs[lo - 1].p1 == pairs[lo].p0) lo--;
                while (hi + 1 < pairs.size() && hi < pi + kWin && !pairs[hi + 1].cut && pairs[hi + 1].slot >= 0 && pairs[hi + 1].p0 == pairs[hi].p1) hi++;
                px[0] = (double)(pairs[lo].p0 - B.pos); X[0] = Y[0] = 0; n = 1;
                for (size_t q = lo; q <= hi && n < 2 * kWin + 1; q++) { pairMotion(pairs[q]); px[n] = (double)(pairs[q].p1 - B.pos); X[n] = X[n - 1] + pairs[q].mx; Y[n] = Y[n - 1] + pairs[q].my; if (q == pi) at = n; n++; }
                double cx[4], cy[4], w1[2 * kWin + 1]; for (double& v : w1) v = 1;
                if (n >= 6 && cubicFit(px, w1, X, n, cx) && cubicFit(px, w1, Y, n, cy)) {
                    const double v2 = cx[1] * cx[1] + cy[1] * cy[1], speed = std::sqrt(v2), rel = speed < 3.0 ? 0.0 : std::min(1.0, (speed - 3.0) / 5.0);   // whole-pixel vectors: reliable from 3 px per recorded frame, fully at 8
                    if (rel > 0) {
                        double r[2 * kWin + 1], V = 0, C = 0;          // how far off the curve, along the way (px)
                        for (int q = 0; q < n; q++) { auto val = [&](const double* c) { return c[0] + px[q] * (c[1] + px[q] * (c[2] + px[q] * c[3])); }; r[q] = ((X[q] - val(cx)) * cx[1] + (Y[q] - val(cy)) * cy[1]) / speed; V += r[q] * r[q] / n; if (q) C += r[q] * r[q - 1] / (n - 1); }
                        const double k = std::min(1.0, std::max(0.0, -C / std::max(V - 0.25, 1e-6)) / 0.2), dv = std::max(0.0, std::fabs(r[at]) - IC_RT_DB);
                        d = std::min(0.9, rel * k * dv / speed) * (r[at] > 0 ? 1 : -1);
                        retimeSum += std::fabs(d); retimeN++; retimeUsed++; rtUsed = true;
                        B.tau = std::max((double)B.pos + d, A.tau + 0.2 * e); B.tauOk = true; continue;
                    }
                }
            }
            if (fitOk && !rtUsed) {                                      // measured camera timing wins; otherwise the even updates
                ft = std::min((double)B.pos + 0.9, std::max((double)B.pos - 0.9, ft));
                B.tau = std::max(ft, A.tau + 0.2 * e); B.tauOk = true; deskUsed++;
                continue;
            }
            double t = (double)B.pos;                                    // on its place - from an offset before it (the desktop's, above) back to it slowly
            if (!st.retime || deskOn) { t = A.tau + e; t += 0.1 * ((double)B.pos - t); t = std::min((double)B.pos + 0.9, std::max((double)B.pos - 0.9, t)); }
            B.tau = std::max(t, A.tau + 0.2 * e); B.tauOk = true;
        }
    }
    // A desktop that refreshes slower than the capture shows some frames twice; dedup drops the repeat, and the frames left
    // are then evenly spaced in content time but not in slot time (144 fps of a 120 Hz desktop: slots 0 2 3 4 5 7 ... hold
    // updates 0 1 2 3 4 5 ...). Placing them at their slots puts the moving content up to a frame off - a visible judder in
    // the blur. Here the updates are counted (a kept frame is one; a slot lost by the encoder counts as the local share of
    // slots that are updates) and the slots are fitted as a straight line of the count over the neighbouring frames: the
    // line gives each frame its even content time. Applies only where repeats were dropped; still stretches (repeats kept)
    // and cuts bound the window.
    static const int kDesk = 6; int64_t deskUsed = 0;
#ifdef IC_NODESK
    bool deskOn = false;
#else
    bool deskOn = true;
#endif
    bool isIn(const std::deque<int64_t>& q, int64_t a, int64_t b, int& n) const { n = 0; for (int64_t v : q) if (v > a && v < b) n++; return n > 0; }
    // the frames between A and B of a pair, in the pair's time (midZ) and how far each has come (midU, by most of the blocks), and the curve through them (pathU)
    uint64_t midBuf = 0; int64_t midTick = 0; std::vector<uint8_t> midIn;
    void midRead(Pr& q, const std::vector<Pd>& m) {                   // midU: 0..1 of the pair's way, by the recorded frames' places if the picture says nothing
        if (q.midRd) return; q.midRd = true; const int n = (int)m.size(); const size_t mb = (size_t)(bw[0] / 2) * bh[0]; bool have = false;
        if (n && q.midSlot >= 0 && q.midN == n) { midIn.resize(mb * n); have = be->fieldRead(q.midSlot, midIn.data(), midIn.size()); }
        for (int j = 0; j < n; j++) { const double lin = (double)(m[j].pos - q.p0) / (double)(q.p1 - q.p0); q.midU[j] = lin; if (!have) continue;
            int H[256] = {}, all = 0, c = 0, m = 0; const uint8_t* v = midIn.data() + j * mb; for (size_t i = 0; i < mb; i++) H[v[i]]++; for (int i = 1; i < 256; i++) all += H[i]; if (all < 40) continue; for (m = 1; m < 255 && 2 * (c += H[m]) < all; m++) {}
            double s = 0, w = 0; for (int i = std::max(1, m - 6); i <= std::min(255, m + 6); i++) { s += (double)H[i] * i; w += H[i]; } if (w * 2 >= all) q.midU[j] = std::min(.99, std::max(.01, lin + (s / w - 128.) / 256.)); }
    }
    void midPath(Pr& q, const Fr& A, const Fr& B) {
        if (q.midN < 0) return; const int n = (int)B.mids.size(); const double g = B.tau - A.tau; midRead(q, B.mids);
        for (int j = 0; j < n; j++) q.midZ[j] = g > 0 ? std::min(.99, std::max(.01, (midTau(B.mids[j].pos, A, B) + q.midD[j] - A.tau) / g)) : (double)(j + 1) / (n + 1);
        for (int j = 1; j < n; j++) { q.midZ[j] = std::max(q.midZ[j], q.midZ[j - 1] + .001); q.midU[j] = std::max(q.midU[j], q.midU[j - 1] + .001); }
        double x[IC_MIDS + 2], y[IC_MIDS + 2]; const int N = n + 2; x[0] = y[0] = 0; x[N - 1] = y[N - 1] = 1; for (int j = 0; j < n; j++) { x[j + 1] = q.midZ[j]; y[j + 1] = q.midU[j]; }
        // (slopes: by the parabola through each three, never backwards)
        auto d = [&](int i) { return (y[i + 1] - y[i]) / std::max(1e-4, x[i + 1] - x[i]); }; for (int i = 0; i < N; i++) { const int a = std::min(std::max(i - 1, 0), N - 3); if (N < 3) { q.midK[i] = 1; continue; } const double d0 = d(a), d1 = d(a + 1), h0 = x[a + 1] - x[a], h1 = x[a + 2] - x[a + 1], c = (d1 - d0) / (h0 + h1);
            q.midK[i] = i == a ? d0 - c * h0 : i == a + 1 ? d0 + c * h0 : d1 + c * h1; const double l = std::min(i ? d(i - 1) : 1e9, i + 1 < N ? d(i) : 1e9); q.midK[i] = std::min(3 * l, std::max(0., q.midK[i])); }
        if (icEnv("MIDDBG")) fprintf(stderr, "mid %lld..%lld have %d gx %.0f gy %.0f u %.4f z %.4f k %.3f %.3f tau %.3f %.3f\n", (long long)q.p0, (long long)q.p1, (int)q.midRd, q.gx, q.gy, q.midU[0], q.midZ[0], q.midK[0], q.midK[n + 1], A.tau, B.tau);
        q.midN = -1 - n;
    }
    float pathU(const Pr& q, double t) const {
        const int n = -1 - q.midN; if (n <= 0 || t <= 0 || t >= 1) return (float)t; int i = 0; while (i < n && t > q.midZ[i]) i++; const double x0 = i ? q.midZ[i - 1] : 0, y0 = i ? q.midU[i - 1] : 0, x1 = i < n ? q.midZ[i] : 1, y1 = i < n ? q.midU[i] : 1, h = x1 - x0, z = (t - x0) / h, z2 = z * z, z3 = z2 * z;
        return (float)std::min(1., std::max(1e-5, (2 * z3 - 3 * z2 + 1) * y0 + (3 * z2 - 2 * z3) * y1 + h * ((z3 - 2 * z2 + z) * q.midK[i] + (z3 - z2) * q.midK[i + 1]))); }
    double midTau(int64_t pos, const Fr& A, const Fr& B) { if (auto it = vfrTau.find(pos); it != vfrTau.end()) return std::min(B.tau - .01, std::max(A.tau + .01, it->second)); return A.tau + (double)(pos - A.pos) / (double)(B.pos - A.pos) * (B.tau - A.tau); }
    bool deskFit(size_t i, double& out) {
        auto brk = [&](size_t a, size_t b) {                        // no fitting across: a cut, a kept repeat, a long loss
            int n; const Pr* q = pairAt(frames[a].pos, frames[b].pos, nullptr);
            if (q && q->cut) return true;
            if (frames[b].pos - frames[a].pos > 4) return true;
            for (int64_t v : stillPos) if (v == frames[a].pos || v == frames[b].pos) return true;
            (void)n; return false; };
        size_t lo = i, hi = i;
        while (lo > 0 && i - lo < (size_t)kDesk && !brk(lo - 1, lo)) lo--;
        while (hi + 1 < frames.size() && hi - i < (size_t)kDesk && !brk(hi, hi + 1)) hi++;
        if (hi - lo < 3) return false;
        int nd = 0; isIn(dupPos, frames[lo].pos, frames[hi].pos, nd);
        if (nd == 0) return false;
        int64_t slots = frames[hi].pos - frames[lo].pos; int steps = (int)(hi - lo);
        int nm = (int)slots - steps - nd; if (nm < 0) nm = 0;
        if (nm > 0) return false;                                     // slots the encoder lost: the update count is a guess there (real losses come in bursts), keep the slots
        double r = (double)steps / (double)(steps + nd);             // share of observed slots that are new updates
        std::vector<double> u(hi - lo + 1, 0.0);
        for (size_t k = lo + 1; k <= hi; k++) {
            int dk = 0; isIn(dupPos, frames[k - 1].pos, frames[k].pos, dk);
            int mk = (int)(frames[k].pos - frames[k - 1].pos - 1) - dk; if (mk < 0) mk = 0;
            u[k - lo] = u[k - 1 - lo] + 1.0 + r * mk;
        }
        double sw = 0, su = 0, sp = 0, suu = 0, sup = 0;
        for (size_t k = lo; k <= hi; k++) { double x = u[k - lo], y = (double)frames[k].pos; sw++; su += x; sp += y; suu += x * x; sup += x * y; }
        double den = sw * suu - su * su; if (den < 1e-9) return false;
        double b = (sw * sup - su * sp) / den, a = (sp - b * su) / sw;
        if (b < 1.0 || b > 2.5) return false;                         // not a slower desktop (or not a steady one)
        // a steady desktop rate puts every kept slot within half a slot of the line (each update shows at the next capture,
        // a lost slot adds its own uncertainty); repeats from slow motion (a selection box growing by a pixel now and then) are irregular: left alone
        double mr = 0; for (size_t k = lo; k <= hi; k++) mr = std::max(mr, std::fabs((double)frames[k].pos - (a + b * u[k - lo])));
        if (mr > 0.55 + 0.25 * std::min(nm, 2)) return false;           // (slots are whole: up to half a slot off the line)
        out = a + b * u[i - lo];
        while (!dupPos.empty() && dupPos.front() < frames.front().pos) dupPos.pop_front();
        while (!stillPos.empty() && stillPos.front() < frames.front().pos) stillPos.pop_front();
        return true;
    }
    double lastTau() const { for (size_t i = frames.size(); i-- > 0;) if (frames[i].tauOk) return (double)frames[i].pos; return -1e18; }
    double avgRetime() const { return retimeN ? retimeSum / retimeN : 0; }

    // number of interpolated frames / outputs (known once the clip has ended)
    int64_t interpCount() const { return (int64_t)std::floor(srcCount * st.interpFps / st.srcFps + 1e-9); }
    int64_t outCount() const { return srcCount ? std::max<int64_t>(1,(int64_t)std::floor(srcCount * st.outFps / st.srcFps + 1e-9)) : 0; }
    double posOf(int64_t m) const { return m * st.srcFps / st.interpFps; }
    bool cont() const { return st.continuous && st.interpFps > st.srcFps + 1e-6 && st.sampleStep > 0.f; }
    bool hudOn() const { return st.overlay; }                // the HUD kept out of the blur, painted on at the end
    double halfCell() const { return cont() ? 0.5 * st.srcFps / st.interpFps : 0.0; }   // in source frames

    // drop frames / pairs no longer needed by future windows
    void dropOld() {
        int64_t c2 = (int64_t)std::floor(nextOut * st.interpFps / st.outFps + 1e-9);
        double smin = posOf(std::max<int64_t>(0, c2 - r)) - halfCell(); if (lookOnly) smin = std::min(smin, (double)frames.back().pos - 8);   // (the newest pairs look at the few before them)
        while (frames.size() > 1 && (double)frames[1].pos <= smin - 1.0 && frames[1].tau <= smin) { relFrame(frames.front()); frames.pop_front(); }
        while (!pairs.empty() && (double)pairs.front().p1 <= smin - 1.0 - kWin && (pairs.size() < 2 || frames.front().pos >= pairs[1].p0)) { freeFields.push_back(pairs.front().fab); freeFields.push_back(pairs.front().fba); relDrag(pairs.front()); relConf(pairs.front()); pairs.pop_front(); }
    }
    // the frames before output k0 are only looked at, not drawn (a part of a clip, Turbo): what is known of the HUD, the camera, the pointer when k0's turn comes
    // is what it would be had it all been drawn
    bool lookOnly = false; void startAt(int64_t k0) { nextOut = k0; lookOnly = k0 > 0; }
    bool pump() {
        for (;;) {
            if (frames.empty()) return true;
            updateTau(); if (lookOnly) dropOld();
            int64_t c = (int64_t)std::floor(nextOut * st.interpFps / st.outFps + 1e-9);
            if (ended) { if (nextOut >= outCount()) return true; }
            else {
                double need = posOf(c + r) + halfCell();
                if (need > (double)lastPos) return true;
#ifndef IC_NODELAY
                if (st.overlay && (frames.size() < 3 || need > (double)frames[frames.size() - 3].pos)) return true;   // wait for the next two pairs' overlay masks
                // ... and up to 100 fps three frames more: what has only just come up on the HUD is known by then
                if (hudOn() && st.srcFps <= 100 && (frames.size() < 6 || need > (double)frames[frames.size() - 6].pos)) return true;
                if (hudOn()) { bool ok = true; for (size_t i = 1; i < frames.size() && ok; i++) if (!frames[i].fin && need > frames[i - 1].tau) ok = false; if (!ok) return true; }
#endif
                if ((st.occFill || dragOn() || camActive()) && (frames.size() < 3 || need + 1.0 > (double)frames[frames.size() - 2].pos)) return true;   // pairs are finished by the next one's occlusion fill
                if ((st.retime || st.dedup) && need + 1.0 > lastTau()) return true;   // frames are placed at their content times (up to 0.9 frame off the slot)
                // lifting the cursor off a real frame needs the frame after it too
                if (hasCursor && curMode != 2 && need >= (double)lastPos - 1e-9) return true;
            }
            if (!render(nextOut, c)) return false;
            nextOut++; lookOnly = false;
            dropOld();
        }
    }
    // ---- dynamic blur. An output frame's streak covers amount * M px of a motion of M px per output frame, the next frame's
    // streak starts M px on: (1 - amount) * M px are left uncovered. Below g px (1 px per 1000 of width) the gap can't be seen,
    // so each frame gets amount = 1 - g / M for the fastest motion around it (anything moving in the picture, the pointer) - fast
    // motion the full frame time, slow motion sharp, never a gap at any output rate or speed. It rises at once and falls
    // gently (no pumping), and never below the floor.
    double dynLast = -1; std::map<int, std::vector<double>> dynW; std::map<const std::vector<double>*, std::vector<double>> trapW;
    double dynAmount(double s, double* px = nullptr) {         // px: only how far the fastest thing moves in a source frame (< 0: not known yet)
        double sf = st.srcFps / st.outFps;                     // source frames per output frame
        if (px) for (auto& q : st.chain->s) sf = std::max(sf, st.srcFps / q.out); double v = 0;
        // only the pairs whose motion is already back from the GPU: waiting for the newest one stalled the CPU until the GPU
        // ran dry, every output frame (the GPU then idled while the next frame was set up). A pair not back yet counts as the
        // newest one that is (motion carries on).
        double newest = -1; bool waiting = false;
        double left = -1, right = 1e30;
        for (const auto& q : pairs) if (q.cut) {
            const double mid = 0.5 * (q.p0 + q.p1);
            if (mid <= s) left = mid; else { right = mid; break; }
        }
        if (left >= 0 && s - left < sf) { dynLast = -1; if (px) for (auto& q : st.chain->s) q.last = -1; }
        for (auto& q : pairs) {
            if (q.cut || q.p0 < left || q.p1 > right || (double)q.p1 < s - sf - 1 || (double)q.p0 > s + sf + 1) continue;
            if (q.m < 0 && q.slot >= 0 && !be->fieldReady(q.slot)) { if (newest >= 0) v = std::max(v, newest); else waiting = true; continue; }
            pairMotion(q);
            newest = q.mf / std::max(1.0, double(q.p1 - q.p0));
            v = std::max(v, newest);
        }
        if (hasCursor) {
            ic_cursor a, b; uint64_t pa, pb; cursorAt(s - 0.5 * sf, a, pa); cursorAt(s + 0.5 * sf, b, pb);
            if (a.vis && b.vis) v = std::max(v, std::hypot((double)(b.x - a.x), (double)(b.y - a.y)) / sf);
        }
        if (px) { *px = waiting && newest < 0 && v == 0 ? -1. : v; return 1.; }
        if (waiting && newest < 0 && v == 0) { const double keep = dynLast >= 0 ? dynLast : 1.0; dynLast = keep; return keep; }   // nothing back yet: as the last frame
        const double M = v * sf, g = std::max(1.0, W / 1000.0);
        double amt = M > g ? 1.0 - g / M : 0.0;
        amt = std::min(1.0, std::max(st.dynFloor, amt));
        // fast motion takes the whole frame time, exactly: just under it the window lost a whole sub-frame (1/36 of the step:
        // ~5 px of a pointer moving 180 px a frame) - a gap between every two frames, seen as dashes in playback
        if (amt > 0.9) amt = 1.0;
        if (dynLast >= 0 && amt < dynLast - 0.06) amt = dynLast - 0.06;
        dynLast = amt; return amt;
    }
    bool render(int64_t k, int64_t c) {
        const std::vector<double>* wv = &st.weights; int r = this->r; bool ends = false; std::vector<double> cw;
        if (st.chain) { double px = 0; if (st.chain->smooth()) { bool d = false; for (auto& q : st.chain->s) d = d || q.dyn; if (d) dynAmount(posOf(c), &px); }
            st.chain->shutter(k, px < 0 ? px : px * st.srcFps, std::max(1.0, W / 1000.0), c, cw); wv = &cw; r = (int)cw.size() / 2; }
        else if (st.dynamic && st.weightsFor) {
            const double a = dynAmount(posOf(c));
            int n = (int)((double)st.weights.size() * a + 0.5); if (n < 1) n = 1; if (n % 2 == 0) n++; if (n > (int)st.weights.size()) n = (int)st.weights.size();
            auto it = dynW.find(n); if (it == dynW.end()) { std::vector<double> w; st.weightsFor(n, w); if ((int)w.size() != n) w.assign((size_t)n, 1.0 / n); it = dynW.emplace(n, std::move(w)).first; }
            wv = &it->second; r = n / 2;
        }
        // the full window, one sub-frame more than the frame time (made odd: 37 for 36): its two end sub-frames are shared with
        // the frames before and after, so they count half here - each frame covers exactly its own time, the streaks of two
        // frames meet end to end (a full end sub-frame in both drew a brighter overlap at every join). In gap-free blur they are cut in half
        // instead (ends): the shutter is the frame's own time exactly, and reaches into no recorded frame beyond it for a sliver - at 240,
        // 360, 480 fps each such sliver cost a whole pass over the picture, two in every output frame
        if (!st.chain && !st.manualBlend && wv->size() >= 3 && (int)wv->size() == (int)(st.interpFps / st.outFps + 1e-6) + 1) {
            auto it = trapW.find(wv); if (it == trapW.end()) {
                std::vector<double> w = *wv; w.front() *= 0.5; w.back() *= 0.5; double t = 0; for (double x : w) t += x; if (!(t > 0)) return fail("invalid exposure weights"); for (double& x : w) x /= t;
                it = trapW.emplace(wv, std::move(w)).first; }
            wv = &it->second; ends = true;
        }
        if (!be->zero(accY, (size_t)W * H * 4) || !be->zero(accUV, colourBytes())) return fail("clear failed");
        int64_t mmax = ended ? interpCount() - 1 : INT64_MAX;
        // the HUD of this output frame: as it stands in the real frame nearest the shutter's middle, whole (ic_ovl_hold_px)
        const Fr* nf = nullptr;
        const int hn = std::min(IC_HOLD_N, ql.hold);
        if (hudOn() && frames.size() > 1) {
            const double s = posOf(c); size_t ni = 0; for (size_t i = 1; i < frames.size(); i++) if (std::fabs(frames[i].tau - s) < std::fabs(frames[ni].tau - s)) ni = i;
            const double lo = posOf(c - r) - halfCell(), hi = posOf(c + r) + halfCell(); size_t a = ni, b = ni;   // frames a..b: the shutter's and two more each side, of the same scene
            for (int more = 2; a > 0 && !frames[a].cutBefore && b - a < (size_t)hn; ) { if (frames[a].tau <= lo && more-- <= 0) break; a--; if (ni - a >= (size_t)hn / 2) break; }
            for (int more = 2; b + 1 < frames.size() && !frames[b + 1].cutBefore && b - a < (size_t)hn; ) { if (frames[b].tau >= hi && more-- <= 0) break; b++; }
            ic_hold q{}; bool still = true; for (size_t i = a; i <= b; i++) if ((i == ni || !frames[i].pl || !lite()) && !fresh(&frames[i], i != ni)) return false;   // (Fast: the others as they were known)
            for (size_t i = a; i < b; i++) { const Pr* pr = nullptr; for (auto& x : pairs) if (x.p0 == frames[i].pos && x.p1 == frames[i + 1].pos && !x.cut) pr = &x; q.A[q.n] = frames[i].buf; q.L[q.n] = img(frames[i]); q.f[q.n++] = pr ? pr->fab : 0; if (!pr) still = false; }
            q.A[q.n] = frames[b].buf; q.L[q.n] = img(frames[b]); q.still = still ? 1 : 0; q.at = (int)(ni - a);
            if (q.n) { nf = &frames[ni]; if (!be->ovlHold(nf->buf, q, P, W, H, bw[0], bh[0], holdBuf) || !gone(nf->pos, [&](int y, int a, int b) { return be->zero(holdBuf + (uint64_t)y * W + a, (size_t)(b - a)); })) return fail("HUD state failed"); }
        }
        // group sub-frames by the frame pair they fall in
        const Fr* gA = nullptr; const Fr* gB = nullptr; const Pr* gP = nullptr; ic_sublist sl{}; sl.n = 0; sl.cover = nf ? holdBuf : 0; sl.smk = 0.f; sl.fP = sl.fN = 0; sl.gvx = sl.gvy = 0.f; sl.drag = 0; sl.confA = sl.confB = sl.smA = sl.smB = 0; sl.cam = 0; sl.rgbGamma = st.rgbGamma != 1.0; sl.step = st.sampleStep; sl.hq = st.hq ? 1 : 0; sl.lin = st.linear ? st.linearMode : 0; sl.sharp = st.sharp ? ql.sharp : 0; sl.copyFrom = ql.copyFrom; sl.copyCam = ql.copyCam; sl.copyPart = ql.copyPart; sl.farFrom = ql.farFrom; sl.farRate = ql.farRate; sl.edge = ql.edge; sl.pathDbg = st.pathDebug ? 1 : 0;
        const Pr* eP = nullptr; double ea = 1, eb = 1;                 // the pair being drawn, and how the view's speed changes in it (easeOf)
        auto flush = [&]() -> bool {
            if (!sl.n) return true; if (nf && (!fresh(gA) || !fresh(gB))) return false;
            ic_curpair cp; cp.a = gA->cur; cp.b = gB->cur;
            sl.drag = 0; sl.confA = gP ? gP->cA : 0; sl.confB = gP ? gP->cB : 0; sl.calm = gP && gP->calm && gP->cA ? gP->cA + (uint64_t)bw[0] * bh[0] : 0; sl.smA = gP ? gP->sA : 0; sl.smB = gP ? gP->sB : 0;
            sl.gvx = gP ? gP->gx : 0.f; sl.gvy = gP ? gP->gy : 0.f; sl.wide = lite() ? std::fabs(sl.gvy) > std::fabs(sl.gvx) ? 2 : 1 : 0;
            sl.fP = sl.fN = 0;                                         // the neighbouring pairs, for the curved paths of things (ic_objl_curve)
            if (gP) for (const Pr& q : pairs) { if (q.cut) continue; if (q.p1 == gP->p0 && q.fba) sl.fP = q.fba; if (q.p0 == gP->p1 && q.fab) sl.fN = q.fab; }
            sl.cam = gP && gP->camOn ? (st.hq && gP->camSure ? 2 : 1) : 0; if (sl.cam) { sl.cw[0] = gP->camW[0]; sl.cw[1] = gP->camW[1]; sl.cw[2] = gP->camW[2]; sl.cf = gP->camF; sl.ccx = W * 0.5f; sl.ccy = H * 0.5f; ic_cam_mats(&sl); }
            if (gP && gP->drag && gP->dM) { sl.drag = 1; sl.dgx = (float)gP->ddx; sl.dgy = (float)gP->ddy; sl.dbx0 = gP->dbox[0]; sl.dby0 = gP->dbox[1]; sl.dbx1 = gP->dbox[2]; sl.dby1 = gP->dbox[3]; sl.dmask = gP->dM; dragFrames++; }
            sl.smk = gP ? gP->smk : 0.f; sl.own = gP && gP->own ? gP->own + 4 * (uint64_t)bw[0] * bh[0] : 0;
            sl.strips = 0; if (lite()) { sl.sbOk = 0; sl.strips = gA->sbHas & gB->sbHas; for (int v = 0; v < 2; v++) { sl.sA[v] = gA->sb[v]; sl.sB[v] = gB->sb[v]; } }
            else { sl.sbOk = gA->sbHas & gB->sbHas ? 1 : 0; for (int i = 0; i < 10; i++) { sl.sA[i] = gA->sbHas >> i & 1 ? gA->sb[i] : 0; sl.sB[i] = gB->sbHas >> i & 1 ? gB->sb[i] : 0; } }
            int mask = hasCursor && curMode != 2 ? 1 : 0;
            // Dragging a window: the pointer rides on it (moves exactly with it), so the window's pixels under it are never seen
            // in any frame - lifting it could only put stale background there. Here the painted pointer is simply part of the
            // dragged object: warped and blurred with it, exactly like the real pointer moved, and not drawn a second time.
            // (only with IC_DRAG_PTR_WARP: the warp drew the pointer as fading copies wherever the drag mask missed part of it - a
            //  selection box being drawn counted as a drag - so the exact path, which is known, draws it: one continuous streak)
            if (IC_DRAG_PTR_WARP && sl.drag && curMode == 0 && gA->cur.vis && gB->cur.vis && gA->sprite && gA->sprite == gB->sprite &&
                gB->cur.x - gA->cur.x == (float)gP->ddx && gB->cur.y - gA->cur.y == (float)gP->ddy) {
                mask = 0; for (int j = 0; j < sl.n; j++) { sl.c0[j].vis = sl.c1[j].vis = 0; sl.s0[j] = sl.s1[j] = 0; }
            }
            // Smart Blur: the pair's plan, made the first time the pair is drawn and used again by the next output frame that shares it.
            // (final by then: pump() waits until the pairs after this one have finished its fields and masks)
            sl.plan = 0; sl.planNew = 0; sl.camB = 0; sl.sum = 0;
            if (planTick0 && !lite()) { for (auto& q : plans) q.fab = 0; } planTick0 = false;
            sl.nb[0] = sl.nb[1] = 0; if ((lite() || mixed()) && gP && !gP->cut && !icEnv("NOPAST")) {
                auto way = [&](const Pr& q, bool back, float* m) { if (q.camOn) memcpy(m, back ? q.camHi : q.camH, 36); else if (q.vk) memcpy(m, q.vh[back], 36); else { const float g = back ? -1.f : 1.f, t[9] = {1, 0, g * q.gx, 0, 1, g * q.gy, 0, 0, 1}; memcpy(m, t, 36); } };
                for (const Pr& q : pairs) if (!q.cut) { const bool b4 = q.p1 == gP->p0, af = q.p0 == gP->p1; if (!b4 && !af) continue; const int64_t at = b4 ? q.p0 : q.p1; for (auto& f : frames) if (f.pos == at) {   // (with recorded frames between: the nearest of them)
                    const Fr& e = b4 ? *gA : f; const bool md = !e.mids.empty(); if (md) { const auto& d = b4 ? e.mids.back() : e.mids.front(); sl.nb[af] = d.buf; sl.nz[af] = (float)((double)std::llabs(d.pos - (b4 ? q.p1 : q.p0)) / (double)(q.p1 - q.p0)); } else { sl.nb[af] = nf ? img(f) : f.buf; sl.nz[af] = 1.f; }
                    way(q, b4, sl.nbm[af]); } } }
            if (icEnv("CAMDBG") && gP && !gP->cut) { const float c[2] = {W * .5f, W * .98f}; for (float x : c) { auto at = [&](const float* m) { const float y = H * .5f, z = m[6] * x + m[7] * y + m[8]; return (m[0] * x + m[1] * y + m[2]) / z - x; }; fprintf(stderr, "pair %lld x %.0f: cam %d sure %d f %.0f -> %.1f  turn %d -> %.1f  gx %.0f\n", (long long)gP->p0, x, gP->camOn, gP->camSure, gP->camF, gP->camOn ? at(gP->camH) : 0.f, gP->vk, gP->vk ? at(gP->vh[0]) : 0.f, gP->gx); } }
            sl.lite = 0; sl.liteNew = 0; sl.nm = 0; sl.vk = gP && !gP->cut ? gP->vk : 0; if (sl.vk) memcpy(sl.vh, gP->vh, sizeof sl.vh); sl.nth = gP && !gP->cut ? gP->nth : 0; if (sl.nth) memcpy(sl.th, gP->th, sizeof sl.th);
            if (gP && !gP->cut && gB != gA && gP->midN < 0) for (auto& d : gB->mids) { if (sl.nm == IC_MIDS) break; const int j = sl.nm++; sl.mid[j] = d.buf; sl.mt[j] = (float)gP->midU[j];
                ic_cursor cu{0, 0, 0, 0, 0}; uint64_t sp = 0; if (hasCursor && curMode != 2) cursorOf(d.pos, cu, sp); int* q = sl.mc[j]; if (cu.vis) { q[0] = (int)cu.x - 3; q[1] = (int)cu.y - 3; q[2] = (int)cu.x + cu.sw + 3; q[3] = (int)cu.y + cu.sh + 3; } else q[0] = q[1] = q[2] = q[3] = -9; }
            if (lite()) {                                              // Fast: the pair's two layers instead
                sl.lite = ~0ull;
                if (gP && !gP->cut) {
                    PlanBuf* b = nullptr; for (auto& q : plans) if (q.buf && q.fab == gP->fab && q.p0 == gP->p0 && q.p1 == gP->p1) b = &q; if (b && (b->va != gA->made || b->vb != gB->made)) { b->fab = 0; b = nullptr; }
                    if (!b) { b = &plans[0]; for (auto& q : plans) if (q.used < b->used) b = &q; if (!b->buf && !be->alloc(b->buf, (size_t)ic_lite_bytes(bw[0], bh[0]))) return fail("out of GPU memory"); b->fab = gP->fab; b->p0 = gP->p0; b->p1 = gP->p1; b->mask = 0; b->va = gA->made; b->vb = gB->made; sl.liteNew = 1; planMade++; } else planReused++;
                    b->used = ++planTick; sl.lite = b->buf; } }
            else if (st.hq && planOk && !sl.lin && !sl.rgbGamma) {
                if (gP && !gP->cut) {
                    PlanBuf* b = nullptr; for (auto& q : plans) if (q.buf && q.fab == gP->fab && q.p0 == gP->p0 && q.p1 == gP->p1 && q.mask == mask) b = &q;
                    if (!b) { b = &plans[0]; for (auto& q : plans) if (q.used < b->used) b = &q;
                        if (!b->buf && !be->alloc(b->buf, (size_t)(W / 2) * (H / 2) * (IC_PLAN * 4 + 1) + (mixed() ? 16 + (size_t)ic_lite_bytes(bw[0], bh[0]) : 0))) { for (auto& q : plans) if (q.buf && (!b->buf || q.used < b->used)) b = &q; if (!b->buf) { planOk = false; b = nullptr; } }   // (short of memory: fewer of them; none at all: the full kernel draws everything)
                        if (b) { b->fab = gP->fab; b->p0 = gP->p0; b->p1 = gP->p1; b->mask = mask; sl.planNew = 1; planMade++; } }
                    else planReused++;
                    if (b) { b->used = ++planTick; sl.plan = b->buf; sl.camB = sl.cam ? b->buf + (uint64_t)(W / 2) * (H / 2) * IC_PLAN * 4 : 0; if (mixed()) { sl.lite = b->buf + (((uint64_t)(W / 2) * (H / 2) * (IC_PLAN * 4 + 1) + 15) & ~15ull); sl.liteNew = sl.planNew; sl.liteFor = st.srcFps <= IC_LOWFPS ? IC_LITE_LOW : IC_LITE_HIGH; } }
                } else sl.plan = ~0ull;                                // (a real frame as it is: needs none)
            }
            sl.liftO = gP ? (gP->cut ? 0 : 1) : (gB != gA ? 1 : 0);    // a real frame's painted cursor: lifted using the neighbour frame
            const uint64_t iA = nf ? img(*gA) : gA->buf, iB = nf ? img(*gB) : gB->buf;
            sl.hidA = (lite() || mixed()) && nf && gA->pl ? gA->pl + frameBytes() : 0; sl.hidB = (lite() || mixed()) && nf && gB->pl ? gB->pl + frameBytes() : 0;
            if (sl.plan || sl.lite) ic_sub_sum(&sl, !gP || gP->cut);
            bool ok = gP ? be->synth(iA, iB, P, W, H, gP->fab, gP->fba, bw[0], bh[0], gP->cut, sl, accY, accUV, mask, cp, gA->sprite, gB->sprite, bgBuf)
                         : be->synth(iA, iB, P, W, H, 0, 0, bw[0], bh[0], 1, sl, accY, accUV, mask, cp, gA->sprite, gB->sprite, mask ? bgBuf : 0);
            sl.n = 0; return ok || fail("synthesis failed");
        };
        auto findPair = [&](const Fr* A, const Fr* B) -> const Pr* { for (auto& q : pairs) if (q.p0 == A->pos && q.p1 == B->pos) return &q; return nullptr; };
        // All cells in a shutter must belong to the scene at its centre. A nearest
        // endpoint per cell still made a dissolve across a hard edit.
        const Fr *sceneFirst=nullptr, *sceneLast=nullptr;
        if (cuts && !st.manualBlend) for (size_t i=1; i<frames.size(); ++i) {
            auto& a=frames[i-1]; auto& b=frames[i];
            if (!b.cutBefore) continue;
            if (posOf(c) >= 0.5*(a.tau+b.tau)) sceneFirst=&b;
            else { sceneLast=&a; break; }
        }
        // keepB: no interpolation between A and B, B only given so A's painted cursor can be lifted using it
        auto add = [&](const Fr* A, const Fr* B, const Pr* pr, float t0, float t1, float wt, double sa, double sb, bool keepB = false) -> bool {
            const Fr* hold=sceneFirst && A->pos<sceneFirst->pos ? sceneFirst :
                sceneLast && B->pos>sceneLast->pos ? sceneLast : nullptr;
            if (hold) {
                A=B=hold; pr=nullptr; t0=t1=0; sa=sb=hold->tau;
            }
            if (!pr && !keepB) B = A;
            if (A != gA || B != gB || pr != gP || sl.n == IC_MAXSUB) { if (!flush()) return false; gA = A; gB = B; gP = pr; sl.ea = pr && pr == eP ? (float)ea : 1.f; sl.eb = pr && pr == eP ? (float)eb : 1.f; }
            int n = sl.n;
            sl.t0[n] = t0; sl.t1[n] = t1; sl.w[n] = wt;
            uint64_t p0 = 0, p1 = 0; cursorAt(sa, sl.c0[n], p0); cursorAt(sb, sl.c1[n], p1); sl.s0[n] = p0; sl.s1[n] = p1;
            bool painted = !pr || pr->cut || t1 <= 0.f;            // a real frame used as is: its own cursor is already in it
            bool keepPainted = curMode == 1;
            if (curMode == 0 && painted) {
                // where the cursor moves during this entry's time it's lifted off the frame (kernel) and drawn as a continuous
                // streak; standing still exactly where the recorder painted it, the frame is used as it is
                const Fr* S = (pr && pr->cut && 0.5f * (t0 + t1) >= 0.5f) ? B : A;
                const ic_cursor& pc = S->cur; const ic_cursor& c0 = sl.c0[n]; const ic_cursor& c1 = sl.c1[n];
                const bool v0 = c0.vis && sl.s0[n], v1 = c1.vis && sl.s1[n], pv = pc.vis && S->sprite;
                keepPainted = v0 == pv && v1 == pv && (!pv || (sl.s0[n] == S->sprite && sl.s1[n] == S->sprite && c0.x == pc.x && c0.y == pc.y && c1.x == pc.x && c1.y == pc.y));
                if (pv && !v0 && !v1) { sl.c0[n] = pc; sl.c0[n].vis = 1; sl.s0[n] = 0; }   // (painted here, nowhere on its path: only lifted off)
            }
            if (keepPainted) { sl.c0[n].vis = sl.c1[n].vis = 0; sl.s0[n] = sl.s1[n] = 0; }
            sl.n++; return true;
        };
        const double hc = halfCell();
        // a real frame a hair (2% of a frame) from the shutter's end, by the timing found from the motion: the shutter ends there (the
        // next output frame's begins there too), not with a pass over the picture for that hair
        auto atFrame = [&](double s) { for (const auto& f : frames) if (std::fabs(f.tau - s) < 0.02) return f.tau; return s; };
        const double s0 = ends && hc > 0 ? atFrame(posOf(c - r)) : 0., s1 = ends && hc > 0 ? atFrame(posOf(c + r)) : 0.;
        for (int j = -r; j <= r; j++) {
            int64_t m = hc > 0 ? c + j : std::min(std::max<int64_t>(0, c + j), mmax);   // (gap-free: time before the first frame and after the last is held below, in one piece)
            double s = posOf(m); float wj = (float)(*wv)[j + r]; if (st.chain && wj == 0.f) continue;
            if (hc > 0) {
                // continuous: this sub-frame covers [s - hc, s + hc]; split it where real frames fall
                double lo = s - hc, hi = s + hc;
                if (ends) { if (j == -r || lo < s0) lo = s0; if (j == r || hi > s1) hi = s1; if (hi <= lo) continue; }
                const double len = hi - lo;
                const Fr& first = frames.front(); const Fr& last = frames.back();
                if (lo < first.tau) {                              // before the first frame: hold it
                    double e = std::min(hi, first.tau);
                    if (!add(&first, &first, nullptr, 0.f, 0.f, wj * (float)((e - lo) / len), lo, e)) return false;
                    lo = e;
                }
                for (size_t fi = 0; fi + 1 < frames.size() && lo < hi; fi++) {
                    const Fr* A = &frames[fi]; const Fr* B = &frames[fi + 1];
                    if (B->tau <= lo) continue;
                    double a = std::max(lo, A->tau), b = std::min(hi, B->tau);
                    if (b <= a) continue;
                    double g = B->tau - A->tau;                    // content times (see updateTau): even motion, even if the capture wasn't
                    const Pr* pr = findPair(A, B);
                    if (pr != eP) { eP = pr; ea = eb = 1; if (pr && B->mids.empty()) easeOf(pr, *A, *B, ea, eb); else if (pr) midPath(const_cast<Pr&>(*pr), *A, *B); }
                    const bool pm = pr && pr->midN < 0;
                    if (!add(A, B, pr, pm ? pathU(*pr, (a - A->tau) / g) : easeT((a - A->tau) / g, ea, eb), pm ? pathU(*pr, (b - A->tau) / g) : easeT((b - A->tau) / g, ea, eb), wj * (float)((b - a) / len), a, b)) return false;
                    lo = b;
                }
                if (lo < hi) {                                     // past the last frame: hold it
                    if (!add(&last, &last, nullptr, 0.f, 0.f, wj * (float)((hi - lo) / len), lo, hi)) return false;
                }
                continue;
            }
            // one instant per sub-frame
            size_t fi = 0; while (fi + 1 < frames.size() && frames[fi + 1].tau <= s + 1e-9) fi++;
            const Fr* A = &frames[fi]; const Fr* B = A; const Pr* pr = nullptr; float t = 0;
            bool exact = s <= A->tau + 1e-9;
            bool moveCur = false;                                  // real frame, but the smooth cursor path isn't where the recorder painted it
            if (exact && hasCursor && curMode != 2 && fi + 1 < frames.size()) {
                ic_cursor pc; uint64_t ps; cursorAt(s, pc, ps);
                moveCur = curMode == 1 ? A->cur.vis != 0 : (pc.vis != A->cur.vis || (pc.vis && (pc.x != A->cur.x || pc.y != A->cur.y)));
            }
            if (fi + 1 < frames.size() && (!exact || moveCur)) {
                B = &frames[fi + 1];
                t = exact ? 1e-4f : (float)((s - A->tau) / (B->tau - A->tau));   // ~A, but cursor lifted off and redrawn
                pr = findPair(A, B);
                if (!pr) t = 0;                                    // no interpolation requested: nearest-previous frame (Blur w/o interp)
            }
            if (!hasCursor || curMode == 1) { if (!add(A, B, pr, t, t, wj, s, s)) return false; continue; }
            // The cursor's path is known exactly, so it's drawn over the whole time this sub-frame stands for - a continuous streak
            // even without interpolation (one instant per sub-frame would leave separate copies). Split where the path has a node
            // (a source frame) so the streak follows its corners. The background stays the frame / in-between frame at s.
            bool keepB = false;
            if (!pr && curMode == 0 && fi + 1 < frames.size()) { B = &frames[fi + 1]; keepB = true; }   // to lift A's painted cursor
            const double hs = 0.5 * st.srcFps / st.interpFps, lo = std::max(0.0, s - hs), hi = s + hs;
            for (double a = lo; a < hi - 1e-9;) {
                double b = std::min(hi, std::floor(a + 1e-9) + 1.0);
                if (!add(A, B, pr, t, t, wj * (float)((b - a) / (hi - lo)), a, b, keepB)) return false;
                a = b;
            }
        }
        if (!flush()) return false;
        if (nf) { uint64_t f0 = 0, f1 = 0; for (auto& q : pairs) if (!q.cut) { if (q.p1 == nf->pos) f0 = q.fab; if (q.p0 == nf->pos) f1 = q.fab; }
            if (!be->ovlSharp(accY, accUV, nf->buf, img(*nf), holdBuf, nf->reg, f0, f1, P, W, H, bw[0], bh[0], st.linear ? st.linearMode : 0, st.overlayDebug ? 1 : 0)) return fail("sharp HUD failed"); }
        uint64_t ob = outBuf(k);
        if (!ob) return fail("no output buffer");
        if (!be->finalq(accY, accUV, ob, P, W, H, (st.filt ? 1 : 0) | (st.rgbGamma!=1.0 ? 8 : 0) | (st.dither && !st.manualBlend ? 16 : 0) | ((st.linear ? st.linearMode : 0) << 1), st.bright, st.cont, st.sat)) return fail("finalize failed");
        return emit(ob, k) || (err.empty() ? fail("output failed") : false);
    }
};

// ------------------------------------------------------------------ Blur's pipeline: [dedup] -> [pre-interpolate] -> interpolate -> blur
// Pre-interpolation (Blur: a slower, more accurate interpolator up to "pre-interpolated fps", then the main one from there)
// runs as a first engine whose every frame feeds the second. The cursor is lifted off in stage 1 and drawn once in stage 2.
struct InterpPipeline {
    std::unique_ptr<InterpEngine> pre, post; std::string err;
    InterpEngine* in() { return pre ? pre.get() : post.get(); }
    bool fail(const std::string& e) { err = e; return false; }
    bool init(ICBackend* be, int W, int H, int P, const InterpSettings& s, double preFps,
              const std::vector<ic_cursor>* drawn = nullptr, const std::vector<uint64_t>* spr = nullptr) {
        bool cur = drawn && spr && !drawn->empty();
        if (preFps > s.srcFps + 0.5) {
            InterpSettings a = s; a.rgbGamma=1.0; a.interpFps = preFps; a.outFps = preFps; a.weights = {1.0}; a.chain.reset(); a.dynamic = false; a.filt = 0; a.accurate = true; a.continuous = false;   // stage 1 makes sharp frames for stage 2, not blur
            pre.reset(new InterpEngine());
            if (!pre->init(be, W, H, P, a)) return fail(pre->err);
            InterpSettings b = s; b.srcFps = preFps; b.interpFps = std::max(s.interpFps, preFps); b.dedup = false;
            post.reset(new InterpEngine());
            if (!post->init(be, W, H, P, b)) return fail(post->err);
            if (cur) {
                pre->hasCursor = true; pre->curMode = 1; pre->setCursorTrack(*drawn, *spr);
                size_t n2 = (size_t)std::ceil(drawn->size() * preFps / s.srcFps) + 2;
                std::vector<ic_cursor> d2(n2); std::vector<uint64_t> s2(n2);
                for (size_t k = 0; k < n2; k++) pre->cursorAt(k * s.srcFps / preFps, d2[k], s2[k]);
                post->hasCursor = true; post->curMode = 2; post->setCursorTrack(std::move(d2), std::move(s2));
            }
            post->st.dragLock = false; post->st.camModel = 0;
            post->st.retime = false;                           // fed by the pre-interpolated (already evenly timed) frames
            pre->outBuf = [this](int64_t) { return post->acquireFrame(); };
            pre->emit = [this](uint64_t b, int64_t k) { if (post->pushFrame(b, k)) return true; pre->err = post->err; return false; };
        } else {
            post.reset(new InterpEngine());
            if (!post->init(be, W, H, P, s)) return fail(post->err);
            if (cur) { post->hasCursor = true; post->curMode = 0; post->setCursorTrack(*drawn, *spr); }
        }
        return true;
    }
    uint64_t acquireFrame() { return in()->acquireFrame(); }
    bool pushFrame(uint64_t buf, int64_t pos) { return in()->pushFrame(buf, pos) || fail(in()->err); }
    void exactTau(int64_t pos, double t) { in()->exactTau(pos, t); }
    bool finish() {
        if (pre && !pre->finish()) return fail(pre->err);
        return post->finish() || fail(post->err);
    }
    int64_t dupDropped() const { return pre ? pre->dupDropped : post->dupDropped; }
    double avgRetime() { return in()->avgRetime(); }
    int64_t dragPairs() { return in()->dragPairs; }
    size_t nFrames() { return in()->frames.size(); } size_t nPairs() { return in()->pairs.size(); }
    int64_t camPairs() { return in()->camPairs; }
    int64_t camDrawn() { return in()->camDrawn; }
    int64_t mousePairs() { return in()->mousePairs; }
    int64_t mouseAgainst() { return in()->mouseOther; } int64_t easedPairs() { return post->eased; }
    bool mouseUsed() { return in()->hasMouse; }
    void setMouse(const std::vector<int64_t>& x, const std::vector<int64_t>& y) { in()->setMouse(x, y); }
    void setLive(const std::vector<ic_cursor>& l) { if (pre) pre->setLive(l); post->setLive(l); }
    void setGone(const std::map<uint64_t, std::vector<std::array<int, 2>>>& r) { if (pre) pre->goneRows = r; else post->goneRows = r; }
    void setCursorFine(const std::vector<double>& p, const std::vector<float>& x, const std::vector<float>& y) { if (pre) pre->setCursorFine(p, x, y); post->setCursorFine(p, x, y); }
    int64_t retimed() { return in()->retimeUsed; }
    int64_t planned() { return post->planMade; } int64_t planReused() { return post->planReused; }
};

// ------------------------------------------------------------------ CPU backend (tests / fallback). Handles are host pointers.
#include <thread>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
struct CpuProf { double t[8] = {}; ~CpuProf() { if (icEnv("CPUPROF")) printf("prof: down %.2f me %.2f median %.2f refine %.2f overlay %.2f tiles %.2f synth %.2f final %.2f s\n", t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7]); } };
static CpuProf g_cpuProf;
struct CpuProfT { int i; std::chrono::steady_clock::time_point s = std::chrono::steady_clock::now(); ~CpuProfT() { g_cpuProf.t[i] += std::chrono::duration<double>(std::chrono::steady_clock::now() - s).count(); } };
#include <condition_variable>
#include <mutex>
struct CpuBackend : ICBackend {
    int threads = 1;
    CpuBackend() { unsigned hc = std::thread::hardware_concurrency(); threads = (int)std::max(1u, std::min(8u, hc)); }
    // Each backend has a single submitting render thread. Reuse its helpers across
    // passes, and let faster cores claim more rows on motion-heavy sections.
    std::mutex gate;
    std::condition_variable ready, done;
    std::vector<std::thread> workers;
    std::atomic<int> nextRow{0};
    int rows = 0, pending = 0;
    uint64_t epoch = 0;
    bool stopping = false;
    void* task = nullptr;
    void (*runRows)(void*, int, int) = nullptr;
    void share() {
        for (;;) {
            int first = nextRow.fetch_add(4, std::memory_order_relaxed);
            if (first >= rows) return;
            runRows(task, first, std::min(rows, first + 4));
        }
    }
    void worker() {
        uint64_t seen = 0;
        std::unique_lock<std::mutex> lock(gate);
        for (;;) {
            ready.wait(lock, [&]{ return stopping || seen != epoch; });
            if (stopping) return;
            seen = epoch;
            lock.unlock();
            share();
            lock.lock();
            if (--pending == 0) done.notify_one();
        }
    }
    void shutdownWorkers() {
        { std::lock_guard<std::mutex> lock(gate); stopping = true; }
        ready.notify_all();
        for (auto& t : workers) t.join();
        workers.clear();
    }
    template <class F> void par(int n, F f) {
        if (threads > 1 && n >= 64 && workers.empty()) {
            try {
                for (int i = 1; i < threads; ++i) workers.emplace_back([this]{ worker(); });
            } catch (...) {
                shutdownWorkers();
                threads = 1;
            }
        }
        if (threads <= 1 || n < 64) { for (int i = 0; i < n; i++) f(i); return; }
        std::unique_lock<std::mutex> lock(gate);
        rows = n;
        nextRow.store(0, std::memory_order_relaxed);
        task = &f;
        runRows = [](void* p, int a, int b) {
            auto& fn = *static_cast<F*>(p);
            for (int y = a; y < b; ++y) fn(y);
        };
        pending = (int)workers.size();
        ++epoch;
        lock.unlock();
        ready.notify_all();
        share();
        lock.lock();
        done.wait(lock, [&]{ return pending == 0; });
        task = nullptr;
    }
    long long nAlloc = 0, liveBytes = 0;   // (counts, for the harness)
    bool alloc(uint64_t& h, size_t bytes) override { CpuProfT pt_{5}; void* p = calloc(1, bytes + kPad); h = (uint64_t)(uintptr_t)p; if (p) { nAlloc++; liveBytes += (long long)bytes; } return p != nullptr; }
    long long nFree = 0;
    void release(uint64_t h) override { if (h) nFree++; free((void*)(uintptr_t)h); }
    bool zero(uint64_t h, size_t bytes, int to = 0) override { CpuProfT pt_{5}; memset((void*)(uintptr_t)h, to, bytes); return true; }
    std::atomic<long long> lstat[5] = {};                             // pixel paths (as the GPU's statistics): LEANSTAT=1 prints them
    const bool countPaths = icEnv("LEANSTAT") != nullptr;
    int leanCount(int r) { if (countPaths) lstat[r < 5 ? r : 0].fetch_add(1, std::memory_order_relaxed); return r; }
    ~CpuBackend() { shutdownWorkers(); if (countPaths) { long long t = 0; for (auto& v : lstat) t += v; if (t) printf("pixels: lean %.1f%% | edges %.1f%% settings %.1f%% cursor %.1f%% drag %.1f%%\n", 100.0 * lstat[1] / t, 100.0 * lstat[0] / t, 100.0 * lstat[2] / t, 100.0 * lstat[3] / t, 100.0 * lstat[4] / t); } }
    std::vector<std::vector<uint8_t>> fslots;
    bool fieldCopy(int slot, uint64_t fab, size_t bytes) override { CpuProfT pt_{5};
        if ((int)fslots.size() <= slot) fslots.resize(slot + 1);
        fslots[slot].assign((const uint8_t*)(uintptr_t)fab, (const uint8_t*)(uintptr_t)fab + bytes); return true;
    }
    bool fieldRead(int slot, void* dst, size_t bytes) override { CpuProfT pt_{5};
        if (slot < 0 || slot >= (int)fslots.size() || fslots[slot].size() < bytes) return false;
        memcpy(dst, fslots[slot].data(), bytes); return true;
    }
    bool strip(uint64_t S, uint64_t D, int p, int w, int h, int vert, int k) override { CpuProfT pt_{6};
        par(vert ? (h >> k) + (h / 2 >> k) : h + h / 2, [&](int y) { for (int x = 0; 4 * x < (vert ? w : (w >> k) + 3); x++) ic_strip_word((const ic_u8*)(uintptr_t)S, (ic_u8*)(uintptr_t)D, p, w, h, vert, k, x, y); }); return true;
    }
    bool hudVec(uint64_t S, uint64_t O, uint64_t f, uint64_t V, int sg, int p, int w, int h, int bw, int bh, uint64_t out) override { CpuProfT pt_{6};
#ifdef IC_SIFTED
        { unsigned* SL = sift(w, h); par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ic_hud_vec_sift((const short*)(uintptr_t)f, (const ic_u8*)(uintptr_t)V, w, h, bw, bh, (short*)(uintptr_t)out, SL, bx, by); });
          par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_hud_vec_item((const ic_u8*)(uintptr_t)S, (const ic_u8*)(uintptr_t)O, (const short*)(uintptr_t)f, (const ic_u8*)(uintptr_t)V, sg, p, w, h, bw, bh, (short*)(uintptr_t)out, SL, 512 * gy + gx); }); } return true;
#else
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ic_hud_vec_block((const ic_u8*)(uintptr_t)S, (const ic_u8*)(uintptr_t)O, (const short*)(uintptr_t)f, (const ic_u8*)(uintptr_t)V, sg, p, w, h, bw, bh, (short*)(uintptr_t)out, bx, by); }); return true;
#endif
    }
    bool hudSee(uint64_t S, uint64_t V, uint64_t f0, uint64_t f1, uint64_t R, int p, int w, int h, int bw, int bh) override { CpuProfT pt_{6};
#ifdef IC_SIFTED
        { unsigned* SL = sift(w, h); par(h, [&](int y) { for (int x = 0; 4 * x < w; x++) ic_hud_see_sift((const short*)(uintptr_t)f0, (const short*)(uintptr_t)f1, (const ic_u8*)(uintptr_t)R, w, h, bw, bh, (ic_u8*)(uintptr_t)V, SL, x, y); });
          par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_hud_see_item((const ic_u8*)(uintptr_t)S, (const short*)(uintptr_t)f0, (const short*)(uintptr_t)f1, (const ic_u8*)(uintptr_t)R, p, w, h, bw, bh, (ic_u8*)(uintptr_t)V, SL, 512 * gy + gx); }); } return true;
#else
        par(h, [&](int y) { for (int x = 0; 4 * x < w; x++) ic_hud_see_word((const ic_u8*)(uintptr_t)S, (const short*)(uintptr_t)f0, (const short*)(uintptr_t)f1, (const ic_u8*)(uintptr_t)R, p, w, h, bw, bh, (ic_u8*)(uintptr_t)V, x, y); }); return true;
#endif
    }
#ifdef IC_SIFTED
    std::vector<unsigned> sieve; unsigned* sift(int w, int h) { sieve.resize((size_t)w * h + 1); sieve[0] = 0; return sieve.data(); }
#endif
    bool hudPlate(uint64_t S, uint64_t D, uint64_t V, uint64_t O0, uint64_t O1, uint64_t V0, uint64_t V1, uint64_t R, int how, int p, int w, int h, int bw, int bh) override { CpuProfT pt_{6};
        if (how & 10) par(bh, [&](int y) { for (int x = 0; x < bw; x++) ic_hud_hid_block((const ic_u8*)(uintptr_t)S, (const ic_u8*)(uintptr_t)V, (ic_u8*)(uintptr_t)D, (const ic_u8*)(uintptr_t)R, p, w, h, bw, bh, x, y); });
        if (how & 2) par(bh, [&](int y) { for (int x = 0; x < bw; x++) ic_hud_fill_block((ic_u8*)(uintptr_t)D, p, h, bw, bh, x, y); });
#ifdef IC_SIFTED
        { unsigned* SL = sift(w, h); par(h / 2, [&](int qy) { for (int qx = 0; 8 * qx < w; qx++) ic_hud_plate_sift((const ic_u8*)(uintptr_t)S, (ic_u8*)(uintptr_t)D, (const ic_u8*)(uintptr_t)V, p, w, h, SL, qx, qy); });
          par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_hud_plate_item((const ic_u8*)(uintptr_t)S, (ic_u8*)(uintptr_t)D, (const ic_u8*)(uintptr_t)V, (const ic_u8*)(uintptr_t)O0, (const ic_u8*)(uintptr_t)O1, (const short*)(uintptr_t)V0, (const short*)(uintptr_t)V1, (const ic_u8*)(uintptr_t)R, how, p, w, h, bw, bh, SL, 512 * gy + gx); }); } return true;
#else
        par(h / 2, [&](int qy) { for (int qx = 0; 8 * qx < w; qx++) ic_hud_plate_oct((const ic_u8*)(uintptr_t)S, (ic_u8*)(uintptr_t)D, (const ic_u8*)(uintptr_t)V, (const ic_u8*)(uintptr_t)O0, (const ic_u8*)(uintptr_t)O1, (const short*)(uintptr_t)V0, (const short*)(uintptr_t)V1, (const ic_u8*)(uintptr_t)R, how, p, w, h, bw, bh, qx, qy); }); return true;
#endif
    }
    bool hudBack(uint64_t A, uint64_t B, uint64_t fq, uint64_t fn, int p, int w, int h, int bw, int bh) override { CpuProfT pt_{6};
#ifdef IC_SIFTED
        { unsigned* SL = sift(w, h); par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_hud_back_sift((short*)(uintptr_t)fq, (const short*)(uintptr_t)fn, w, h, bw, bh, SL, x, y); });
          par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_hud_back_item((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, (short*)(uintptr_t)fq, (const short*)(uintptr_t)fn, p, w, h, bw, bh, SL, 512 * gy + gx); }); } return true;
#else
        par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_hud_back_oct((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, (short*)(uintptr_t)fq, (const short*)(uintptr_t)fn, p, w, h, bw, bh, x, y); }); return true;
#endif
    }
    bool hudCells(uint64_t F, uint64_t fab, int p, int w, int h, int bw, int bh, uint64_t out) override { CpuProfT pt_{6};
        par(ic_ovl_b4h(h), [&](int y) { for (int x = 0; x < ic_ovl_b4w(w); x++) ic_hud_cell4((const ic_u8*)(uintptr_t)F, (const short*)(uintptr_t)fab, p, w, h, bw, bh, (ic_u8*)(uintptr_t)out, x, y); }); return true;
    }
    bool ovlHold(uint64_t N, const ic_hold& q, int p, int w, int h, int bw, int bh, uint64_t H) override { CpuProfT pt_{6};
#ifdef IC_SIFTED
        { unsigned* SL = sift(w, h); par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_ovl_hold_sift((const ic_u8*)(uintptr_t)N, &q, p, w, h, bw, bh, (ic_u8*)(uintptr_t)H, SL, x, y); });
          par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_ovl_hold_item((const ic_u8*)(uintptr_t)N, &q, p, w, h, bw, bh, (ic_u8*)(uintptr_t)H, SL, 512 * gy + gx); }); } return true;
#else
        par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_ovl_hold_oct((const ic_u8*)(uintptr_t)N, &q, p, w, h, bw, bh, (ic_u8*)(uintptr_t)H, x, y); }); return true;
#endif
    }
    bool ovlSharp(uint64_t accY, uint64_t accUV, uint64_t F, uint64_t L, uint64_t H, uint64_t R, uint64_t f0, uint64_t f1, int p, int w, int h, int bw, int bh, int lin, int dbg) override { CpuProfT pt_{6};
#ifdef IC_SIFTED
        { unsigned* SL = sift(w, h); par(h / 2, [&](int qy) { for (int qx = 0; 8 * qx < w; qx++) ic_ovl_sharp_sift((const ic_u8*)(uintptr_t)H, (const ic_u8*)(uintptr_t)R, w, h, SL, qx, qy); });
          par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_ovl_sharp_item((float*)(uintptr_t)accY, (float*)(uintptr_t)accUV, (const ic_u8*)(uintptr_t)F, (const ic_u8*)(uintptr_t)L, (const ic_u8*)(uintptr_t)H, (const ic_u8*)(uintptr_t)R, (const short*)(uintptr_t)f0, (const short*)(uintptr_t)f1, p, w, h, bw, bh, lin, dbg, SL, 512 * gy + gx); }); } return true;
#else
        par(h / 2, [&](int qy) { for (int qx = 0; 8 * qx < w; qx++) ic_ovl_sharp_oct((float*)(uintptr_t)accY, (float*)(uintptr_t)accUV, (const ic_u8*)(uintptr_t)F, (const ic_u8*)(uintptr_t)L, (const ic_u8*)(uintptr_t)H, (const ic_u8*)(uintptr_t)R, (const short*)(uintptr_t)f0, (const short*)(uintptr_t)f1, p, w, h, bw, bh, lin, dbg, qx, qy); }); return true;
#endif
    }
    bool box(uint64_t src, uint64_t prev, uint64_t dst, int p, int w, int h, int b, int vert) override { CpuProfT pt_{0};
        const ic_u8* s = (const ic_u8*)(uintptr_t)src; const ic_u8* pv = (const ic_u8*)(uintptr_t)prev; ic_u8* d = (ic_u8*)(uintptr_t)dst;
        par(h + h / 2, [&](int y) { for (int x = 0; 4 * x < w; x++) ic_box_word(s, pv, d, p, w, h, b, vert, x, y); });
        return true;
    }
    bool down(uint64_t src, int sp, int sw, int sh, uint64_t dst, int dp, int dw, int dh) override { CpuProfT pt_{0};
        const ic_u8* s = (const ic_u8*)(uintptr_t)src; ic_u8* d = (ic_u8*)(uintptr_t)dst;
        par(dh, [&](int y) { for (int x = 0; x < dw; x++) ic_down(s, sp, sw, sh, d, dp, x, y); }); return true;
    }
    bool me(uint64_t A, uint64_t B, int p, int w, int h, uint64_t par_, int pbw, int pbh, uint64_t out, int bw, int bh, int R, int lambda,
            uint64_t tf, int tbw, int tbh, int ls, float ts, int still, uint64_t ovl, uint64_t turn, int back) override { CpuProfT pt_{1};
#ifdef IC_SIFTED
        if (!par_ && !ovl && (R & 255) == 8) { std::vector<unsigned> rows((size_t)bw * bh * IC_MEC); const int n = bw * bh, wd = 2 * IC_WIDE_R / IC_WIDE_STEP + 1;
            auto go = [&](auto f, int ny) { par(n, [&](int i) { for (int y = ny; y-- > 0;) f(i, y); }); };
#define IC_MEC_ON(F, ...) F((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h, (short*)(uintptr_t)out, bw, R, lambda, (const short*)(uintptr_t)tf, tbw, tbh, ls, ts, (const float*)(uintptr_t)turn, back, rows.data(), __VA_ARGS__)
            go([&](int i, int y) { IC_MEC_ON(ic_me_near, i, y); }, 17); go([&](int i, int) { IC_MEC_ON(ic_me_mid, i); }, 1);
            if (R >> 8 & 1) { go([&](int i, int y) { IC_MEC_ON(ic_me_far, i, y); }, wd); go([&](int i, int) { IC_MEC_ON(ic_me_last, i); }, 1); } return true; }
        if (R >> 9 & 1) { unsigned* SL = sift(w, h); par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ic_me_sift((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h, (const short*)(uintptr_t)par_, pbw, pbh, (short*)(uintptr_t)out, bw, R, lambda, (const short*)(uintptr_t)tf, tbw, tbh, ls, ts, still, (const ic_u8*)(uintptr_t)ovl, (const float*)(uintptr_t)turn, back, SL, bx, by); });
            par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_me_item((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h, (const short*)(uintptr_t)par_, pbw, pbh, (short*)(uintptr_t)out, bw, R, lambda, (const short*)(uintptr_t)tf, tbw, tbh, ls, ts, still, (const ic_u8*)(uintptr_t)ovl, (const float*)(uintptr_t)turn, back, SL, 512 * gy + gx); }); return true; }
#endif
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ic_me_block((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h,
                                                                        (const short*)(uintptr_t)par_, pbw, pbh, (short*)(uintptr_t)out, bw, bx, by, R, lambda,
                                                                        (const short*)(uintptr_t)tf, tbw, tbh, ls, ts, still, (const ic_u8*)(uintptr_t)ovl, (const float*)(uintptr_t)turn, back); });
        return true;
    }
    bool view(uint64_t A, uint64_t B, int p, int W, int H, bool, float* S, uint8_t* small) override { CpuProfT pt_{1}; const int w = IC_PIC_W, h = ic_small_h(W, H); float s[IC_TURN_BYTES / 4] = {}; uint8_t *a = small, *b = small + w * h;
        par(h, [&](int y) { for (int x = 0; x < w; x++) { ic_small_px((const ic_u8*)(uintptr_t)A, p, W, H, a, w, h, x, y); ic_small_px((const ic_u8*)(uintptr_t)B, p, W, H, b, w, h, x, y); } });
        for (int r = 0; r <= IC_TURN_ROUNDS; r++) { const int n = r ? IC_TURN_NR : IC_TURN_N; par((n + 63) / 64, [&](int k) { for (int i = 64 * k; i < std::min(n, 64 * k + 64); i++) ic_turn_scan(a, b, w, h, s, r, i); }); ic_turn_pick(s, r, W, H, 0); }
        memcpy(S, s, 4 * IC_TURN_FL); return true; }
    bool thing(const uint32_t* L, int nl, uint64_t FA, uint64_t FB, int p, const uint8_t* B, const uint8_t* WB, int W, int H, bool, float* S) override { CpuProfT pt_{1}; const int w = IC_PIC_W, h = ic_small_h(W, H); float s[IC_TURN_BYTES / 4] = {}; memcpy(s, S, 16); s[31] = S[31];
        for (int r = 0; r <= IC_TURN_ROUNDS; r++) { const int n = r ? IC_THING_NR : IC_THING_N; par((n + 63) / 64, [&](int k) { for (int i = 64 * k; i < std::min(n, 64 * k + 64); i++) ic_thing_scan(L, nl, B, WB, w, h, s, r, i); }); ic_turn_pick(s, r, W, H, 1); }
        for (int r = IC_TURN_ROUNDS + 1; r <= IC_TURN_ROUNDS + IC_THING_FINE; r++) { for (int i = 0; i < IC_THING_NR; i++) ic_thing_fine(L, nl, (const ic_u8*)(uintptr_t)FA, (const ic_u8*)(uintptr_t)FB, p, W, H, w, h, s, r, i); ic_turn_pick(s, r, W, H, 1); }
        memcpy(S, s, 4 * IC_TURN_FL); return true; }
    bool own(uint64_t A, uint64_t B, int p, int w, int h, uint64_t fab, uint64_t fba, int bw, int bh, int gx, int gy, uint64_t map) override { CpuProfT pt_{5};
        const ic_u8* P[2] = {(const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B}; const short* F[2] = {(const short*)(uintptr_t)fab, (const short*)(uintptr_t)fba}; ic_u8* m = (ic_u8*)(uintptr_t)map; const size_t nb = (size_t)bw * bh;
        for (int k = 0; k < 2; k++) par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) m[k * nb + by * bw + bx] = (ic_u8)ic_own_find(P[k], P[!k], p, w, h, F[k], F[!k], bw, bh, bx, by, k ? -gx : gx, k ? -gy : gy); });
        for (int k = 0; k < 2; k++) par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) m[(2 + k) * nb + by * bw + bx] = (ic_u8)ic_own_fill(P[k], P[!k], p, w, h, F[k], m + k * nb, bw, bh, bx, by, k ? -gx : gx, k ? -gy : gy); });
        memset(m + 4 * nb, 0, nb); for (int k = 0; k < 2; k++) for (int by = 0; by < bh; by++) for (int bx = 0; bx < bw; bx++) if (m[(2 + k) * nb + by * bw + bx]) ic_own_sweep(F[k], bw, bh, bx, by, m + 4 * nb);
        return true;
    }
    bool blkGrad(uint64_t A, int p, int w, int h, int bw, int bh, uint64_t out) override { CpuProfT pt_{5};
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ((short*)(uintptr_t)out)[by * bw + bx] = (short)ic_min2(ic_blk_grad((const ic_u8*)(uintptr_t)A, p, w, h, bx, by), 32767); }); return true;
    }
    bool refine(uint64_t A, uint64_t B, int p, int w, int h, uint64_t f, uint64_t out, uint64_t tiles, int sg, int bw, int bh, uint64_t ovl, int col) override { CpuProfT pt_{3};
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ic_refine_block((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h, (const short*)(uintptr_t)f, (short*)(uintptr_t)out, (const short*)(uintptr_t)tiles, sg, bw, bh, bx, by, (const ic_u8*)(uintptr_t)ovl, col); });
        return true;
    }
    bool overlay(uint64_t A, uint64_t B, int p, int w, int h, uint64_t fab, int bw, int bh, uint64_t C) override { CpuProfT pt_{4};
        const ic_u8* a = (const ic_u8*)(uintptr_t)A; const ic_u8* b = (const ic_u8*)(uintptr_t)B; const short* f = (const short*)(uintptr_t)fab; ic_u8* c = (ic_u8*)(uintptr_t)C;
        ic_u8* M = ic_ovl_mask(f, bw, bh); const int tw = ic_ovl_tw(w), th = ic_ovl_th(h); short* cell = ic_ovl_cells(f, bw, bh, w, h); ic_u8 *F = ic_ovl_flags(f, bw, bh, w, h), *PF = ic_ovl_pflags(c, w, h);
        par(th, [&](int ty) { for (int tx = 0; tx < tw; tx++) ic_hud_cell(f, bw, bh, cell + 3 * (ty * tw + tx), tx, ty); });
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ic_ovl_ctx_block(f, bw, bh, c, w, h, a, b, p, bx, by); });
#ifdef IC_SIFTED
        { unsigned* SL = sift(w, h); par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_ovl_count_sift(a, b, p, w, h, bw, c, SL, x, y); });
          par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_ovl_count_item(a, b, p, w, h, f, bw, bh, c, SL, 512 * gy + gx); }); }
#else
        par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_ovl_count_oct(a, b, p, w, h, f, bw, bh, c, x, y); });
#endif
#ifdef IC_SIFTED
        { unsigned* SL = sift(w, h); par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_hud_edge_sift(a, b, p, w, h, c, SL, x, y); });
          par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_hud_edge_item(a, b, p, w, h, f, bw, bh, c, SL, 512 * gy + gx); }); }
#else
        par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_hud_edge_oct(a, b, p, w, h, f, bw, bh, c, x, y); });
#endif
#ifdef IC_SIFTED
        { unsigned* SL = sift(w, h); par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_hud_line_sift(w, h, c, SL, x, y); });
          par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_hud_line_item(b, p, w, h, c, SL, 512 * gy + gx); }); }
#else
        par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_hud_line_oct(b, p, w, h, c, x, y); });
#endif
#ifdef IC_SIFTED
        { unsigned* SL = sift(w, h); par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_ovl_mask_sift(c, f, bw, bh, w, h, SL, x, y); });
          par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_ovl_mask_item(c, f, bw, bh, w, h, SL, 512 * gy + gx); }); }
#else
        par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_ovl_mask_oct(c, f, bw, bh, w, h, x, y); });
#endif
#ifdef IC_SIFTED
        { unsigned* SL = sift(w, h); par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_ovl_fill_sift(c, w, h, SL, x, y); });
          par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_ovl_fill_item(c, M, a, b, p, w, h, SL, 512 * gy + gx); }); }
#else
        par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_ovl_fill_oct(c, M, a, b, p, w, h, x, y); });
#endif
#ifdef IC_SIFTED
        { unsigned* SL = sift(w, h); par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_ovl_commit_sift(c, f, bw, bh, w, h, SL, x, y); });
          par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_ovl_commit_item(c, f, bw, bh, w, h, SL, 512 * gy + gx); }); }
#else
        par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_ovl_commit_oct(c, f, bw, bh, w, h, x, y); });
#endif
        memcpy(M, c + (size_t)w * h, (size_t)w * h); memset(F, 0, (size_t)tw * th); memset(PF, 0, (size_t)tw * th);
        par(h, [&](int y) { for (int x = 0; 8 * x < w; x++) ic_ovl_scatter_oct(M, F, PF, w, h, x, y); });
        return true;
    }
    bool dragSad(uint64_t A, uint64_t B, int p, int w, int h, const int* c, int n, uint64_t out, int bw, int bh) override { CpuProfT pt_{5};
        int cc[6]; for (int i = 0; i < 2 * n; i++) cc[i] = c[i];
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ic_drag_sad_block((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h, bw, bx, by, cc, n, (unsigned short*)(uintptr_t)out); });
        return true;
    }
    bool dragMask(uint64_t A, uint64_t B, int p, int w, int h, uint64_t R, int bw, int dx, int dy, uint64_t M, int bx0, int by0, int bx1, int by1, uint64_t ext) override { CpuProfT pt_{5};
        if (!A || !B) return false;
        const ic_u8* a = (const ic_u8*)(uintptr_t)A; const ic_u8* b = (const ic_u8*)(uintptr_t)B; int* e = (int*)(uintptr_t)ext;
        par(h, [&](int y) { ic_drag_ext_line(a, b, p, w, h, dx, dy, y, 0, bx0, by0, bx1, by1, e); });
        par(w, [&](int x) { ic_drag_ext_line(a, b, p, w, h, dx, dy, x, 1, bx0, by0, bx1, by1, e); });
        par(h, [&](int y) { for (int x = 0; x < w; x++) ic_drag_mask_px(a, b, p, w, h, (const ic_u8*)(uintptr_t)R, bw, dx, dy, (ic_u8*)(uintptr_t)M, x, y, bx0, by0, bx1, by1, e); });
        return true;
    }
    bool wideClean(uint64_t in, uint64_t out, int bw, int bh, uint64_t tf, int tbw, int tbh, int ls, float ts, int R, uint64_t A, uint64_t B, int p, int w, int h) override { CpuProfT pt_{5};
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ic_wide_clean_block((const short*)(uintptr_t)in, (short*)(uintptr_t)out, bw, bh, bx, by, (const short*)(uintptr_t)tf, tbw, tbh, ls, ts, R, (const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h); });
        return true;
    }
    bool calm(uint64_t fab, uint64_t fba, uint64_t cA, uint64_t cB, int bw, int bh, uint64_t out) override { CpuProfT pt_{5};
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ic_calm_block((const short*)(uintptr_t)fab, (const short*)(uintptr_t)fba, (const ic_u8*)(uintptr_t)cA, (const ic_u8*)(uintptr_t)cB, bw, bh, (ic_u8*)(uintptr_t)out, bx, by); }); return true;
    }
    bool smooth(uint64_t F, uint64_t C, int bw, int bh, uint64_t out) override { CpuProfT pt_{5};
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ic_smooth_block((const short*)(uintptr_t)F, (const ic_u8*)(uintptr_t)C, bw, bh, bx, by, (short*)(uintptr_t)out); }); return true;
    }
    bool edgeFix(uint64_t A, uint64_t B, int p, int w, int h, uint64_t in, uint64_t out, int bw, int bh, int mode, const int* vp, uint64_t other) override { CpuProfT pt_{5};
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) {
            if (mode == 6) ic_temporal_block((const short*)(uintptr_t)in, (const short*)(uintptr_t)other, (short*)(uintptr_t)out, bw, bh, bx, by, (const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h);
            else if (mode == 5) ic_box_smooth_block((const short*)(uintptr_t)in, (short*)(uintptr_t)out, bw, bh, bx, by, (float)vp[0] * 0.001f, (const ic_u8*)(uintptr_t)other, vp[1]);
            else if (mode == 4) ic_edge_cam_block((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h, (const short*)(uintptr_t)in, (short*)(uintptr_t)out, bw, bh, bx, by, vp[0], vp[1], vp[2], vp[3], (const short*)(uintptr_t)other);
            else if (mode == 3) ic_fb_fill_block((const short*)(uintptr_t)in, (const short*)(uintptr_t)other, (short*)(uintptr_t)out, bw, bh, bx, by, vp[4], vp[5]);
            else if (mode == 8) ic_resid_block((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h, (const short*)(uintptr_t)in, (short*)(uintptr_t)out, bw, bx, by);
            else if (mode == 9) ic_obj_search_block((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h, (const short*)(uintptr_t)in, (const short*)(uintptr_t)other, (short*)(uintptr_t)out, bw, bh, bx, by, vp[0]);
            else if (mode == 11) ic_flat_fill_block((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h, (const short*)(uintptr_t)in, (const short*)(uintptr_t)other, (short*)(uintptr_t)out, bw, bh, bx, by);
            else if (mode == 1) ic_search_keep_block((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h, (const short*)(uintptr_t)in, (const short*)(uintptr_t)other, (short*)(uintptr_t)out, bw, bh, bx, by, vp[0]);
            else if (mode == 10) ic_still_keep_block((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h, (const short*)(uintptr_t)in, (const short*)(uintptr_t)other, (short*)(uintptr_t)out, bw, bx, by);
            else if (mode == 7) ic_proj_fill_block((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h, (const short*)(uintptr_t)in, (const short*)(uintptr_t)other, (short*)(uintptr_t)out, bw, bh, bx, by);
            else if (mode == 2) ic_alias_fix_block((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h, (const short*)(uintptr_t)in, (const short*)(uintptr_t)other, (short*)(uintptr_t)out, bw, bh, bx, by, vp[4], vp[5], vp[0], vp[1], vp[2], vp[3]);
            else ic_edge_fix_block((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h, (const short*)(uintptr_t)in, (short*)(uintptr_t)out, bw, bh, bx, by, mode, vp[0], vp[1], vp[2], vp[3]); } }); return true;
    }
    bool conf(uint64_t A, uint64_t B, int p, int w, int h, uint64_t F, int bw, int bh, uint64_t out) override { CpuProfT pt_{5};
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ic_conf_block((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h, (const short*)(uintptr_t)F, bw, bx, by, (ic_u8*)(uintptr_t)out); }); return true;
    }
    bool midAt(uint64_t A, uint64_t M, int p, int w, int h, uint64_t F, int bw, int bh, float z0, uint64_t out) override { CpuProfT pt_{5};
        par(bh, [&](int by) { for (int x = 0; x < bw / 2; x++) ic_mid_block((const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)M, p, w, h, (const short*)(uintptr_t)F, bw, z0, x, by, (ic_u8*)(uintptr_t)out); }); return true;
    }
    bool blkTex(uint64_t A, int p, int w, int h, int bw, int bh, uint64_t out) override { CpuProfT pt_{5};
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ic_blk_tex((const ic_u8*)(uintptr_t)A, p, w, h, bw, bx, by, (ic_u8*)(uintptr_t)out); }); return true;
    }
    bool camFix(uint64_t F, uint64_t A, uint64_t B, int p, int w, int h, int bw, int bh, const float* Hm, uint64_t OM, int strict) override { CpuProfT pt_{5};
        float hm[9]; memcpy(hm, Hm, sizeof hm);
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ic_cam_fix_block((short*)(uintptr_t)F, (const ic_u8*)(uintptr_t)A, (const ic_u8*)(uintptr_t)B, p, w, h, bw, bh, bx, by, hm, (const ic_u8*)(uintptr_t)OM, strict); });
        return true;
    }
    bool upload(uint64_t dst, const void* src, size_t bytes) override { CpuProfT pt_{5}; memcpy((void*)(uintptr_t)dst, src, bytes); return true; }
    bool copy(uint64_t dst, uint64_t src, size_t bytes) override { CpuProfT pt_{5}; memcpy((void*)(uintptr_t)dst, (const void*)(uintptr_t)src, bytes); return true; }
    std::vector<unsigned> trkL[2];
    bool track(uint64_t A, uint64_t B, int p, int w, int h, uint64_t F, int bw, int bh, uint64_t t0, uint64_t t1, uint64_t t2, bool on) override { CpuProfT pt_{5};
        const ic_u8 *a = (const ic_u8*)(uintptr_t)A, *b = (const ic_u8*)(uintptr_t)B; short *T = (short*)(uintptr_t)F + 2 * bw * bh, *x = (short*)(uintptr_t)t0, *y = (short*)(uintptr_t)t1, *z = (short*)(uintptr_t)t2;
        const int tw = ic_tiles_w(bw), th = (bh + IC_TILE - 1) / IC_TILE;
        if (!on) { for (int i = 0; i < tw * th; i++) T[i * IC_TSTRIDE + IC_TRK0] = 0; return true; }
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) { ic_trk_desc(a, b, p, w, h, T, 1, x, bw, bh, bx, by); ic_trk_desc(b, a, p, w, h, T, -1, y, bw, bh, bx, by); } });
        const int cap = 4096; trkL[0].assign(1, 0); trkL[1].assign(1, 0); for (int i = 0; i < bw * bh; i++) for (int k = 0; k < 2; k++) if ((k ? y : x)[2 * i] > 0) { trkL[k][0]++; trkL[k].push_back((unsigned)i); }
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ic_trk_match(a, b, p, w, h, T, x, y, z, bw, bh, bx, by, trkL[0].data(), trkL[1].data(), cap); });
        par(th, [&](int ty) { for (int tx = 0; tx < tw; tx++) ic_trk_tile(z, x, T, bw, bh, tx, ty); });
        return true;
    }
    bool occFill(uint64_t F, uint64_t G, uint64_t T, uint64_t TG, int bw, int bh, float sc) override { CpuProfT pt_{5};
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ic_occ_fill_block((short*)(uintptr_t)F, (const short*)(uintptr_t)G, (const short*)(uintptr_t)T, (const short*)(uintptr_t)TG, bw, bh, bx, by, sc); });
        return true;
    }
    bool tiles(uint64_t fab, uint64_t fba, int bw, int bh) override { CpuProfT pt_{5};
        int tw = ic_tiles_w(bw), th = (bh + IC_TILE - 1) / IC_TILE;
        par(th, [&](int ty) { for (int tx = 0; tx < tw; tx++) ic_tiles_block((const short*)(uintptr_t)fab, (const short*)(uintptr_t)fba, (short*)ic_tiles_of((const short*)(uintptr_t)fab, bw, bh), bw, bh, tx, ty); });
        return true;
    }
    bool median(uint64_t in, uint64_t out, int bw, int bh) override { CpuProfT pt_{2};
        par(bh, [&](int by) { for (int bx = 0; bx < bw; bx++) ic_median_block((const short*)(uintptr_t)in, (short*)(uintptr_t)out, bw, bh, bx, by); }); return true;
    }
    bool synth(uint64_t A, uint64_t B, int p, int w, int h, uint64_t fab, uint64_t fba, int bw, int bh, int cut, const ic_sublist& sl, uint64_t accY, uint64_t accUV,
               int hasCur, const ic_curpair& cp, uint64_t spA, uint64_t spB, uint64_t bg) override { CpuProfT pt_{6};
        ic_g_sharp = sl.sharp;                                          // sharp detail (bicubic luma)
        const ic_u8* a_ = (const ic_u8*)(uintptr_t)A; const ic_u8* b_ = (const ic_u8*)(uintptr_t)B; const short* f_ = (const short*)(uintptr_t)fab; const short* g_ = (const short*)(uintptr_t)fba;
        float* ay_ = (float*)(uintptr_t)accY; float* ac_ = (float*)(uintptr_t)accUV; const ic_curpair* c_ = hasCur ? &cp : nullptr; float* pl_ = (float*)(uintptr_t)sl.plan;
        short* L = sl.lite == ~0ull ? nullptr : (short*)(uintptr_t)sl.lite;   // Fast (interp_lite.h), and Middle where the plan has no plain answer
#ifdef IC_SIFTED
#ifndef WM_S
#define WM_S ((void)0)
#define WM_T(n, x, y) ((void)0)
#define WM_L(n) ((void)0)
#endif
        if (sl.liteNew) { par(bh, [&](int y) { for (int x = 0; x < bw; x++) ic_lite_own(a_, b_, p, w, h, f_, g_, bw, bh, &sl, L, 0, x, y); });
            for (int k = 1; k < IC_LT_PASS; k++) { unsigned* SL = sift(w, h); par(bh, [&](int y) { for (int x = 0; x < bw; x++) ic_lite_own_sift(bw, bh, L, k, SL, x, y); });
                par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_lite_own_item(a_, b_, p, w, h, f_, g_, bw, bh, &sl, L, k, SL, 512 * gy + gx); }); }
            par(bh, [&](int y) { for (int x = 0; x < bw; x++) ic_lite_vote(bw, bh, &sl, L, x, y); }); par(bh, [&](int y) { for (int x = 0; x < bw; x++) ic_lite_spread(w, h, bw, bh, &sl, L, x, y); }); par(bh, [&](int y) { for (int x = 0; x < bw; x++) ic_lite_done(bw, bh, &sl, L, x, y); });
            unsigned* SL = sift(w, h); par(h / 2, [&](int qy) { for (int qx = 0; qx < w / 2; qx++) ic_lite_mask_sift(w, h, L, bw, bh, SL, qx, qy); });
            par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_lite_mask_item(a_, b_, p, w, h, L, bw, bh, &sl, SL, 512 * gy + gx); });
            for (int k = 0; k < IC_LT_CLEAN; k++) par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_lite_clean_item(a_, b_, p, w, h, L, bw, bh, &sl, k, SL, 512 * gy + gx); }); }
        if (sl.lite && !sl.plan) {
            unsigned* SL = sift(w, h); static std::vector<unsigned> sf_; sf_.resize((size_t)w * h + 1); unsigned* SF = sf_.data(); SF[0] = 0; auto full = [&](int qx, int qy) { ic_synth_quad(a_, b_, p, w, h, f_, g_, bw, bh, cut, &sl, ay_, ac_, qx, qy, c_, (const ic_u8*)(uintptr_t)spA, (const ic_u8*)(uintptr_t)spB, (const ic_u8*)(uintptr_t)bg); };
            auto one = [&](int qx, int qy) { float sf[3]; const int r = ic_lite_quad(a_, b_, p, w, h, L, bw, bh, cut, &sl, ay_, ac_, qx, qy, c_, false, 1, sf); const unsigned q = (unsigned)(qy * (w / 2) + qx); if (r == 6) ic_put(SL, q); else if (r == 7) ic_put4(SF, q, sf); else if (r != 1) full(qx, qy); };
            if (sl.wide) { static std::vector<unsigned> wl_; wl_.resize((size_t)(w / 2) * (h / 2) + 1); unsigned* W = wl_.data(); W[0] = 0; const int dir = sl.wide - 1, nx = dir ? w / 2 : (w / 2 + 3) / 4, ny = dir ? (h / 2 + 3) / 4 : h / 2;
                par(ny, [&](int y) { for (int x = 0; x < nx; x++) { WM_S; const int qx = dir ? x : 4 * x, qy = dir ? 4 * y : y; const bool all = ic_lite_few(a_, b_, p, w, h, L, bw, bh, cut, &sl, ay_, ac_, qx, qy, c_, dir); for (int i = 0; i < 4 && !all; i++) { const int X = qx + (dir ? 0 : i), Y = qy + (dir ? i : 0); if (X < w / 2 && Y < h / 2) ic_put(W, (unsigned)(Y * (w / 2) + X)); } WM_T("ic_lite_wide", x, y); } });
                par(1, [&](int) { for (unsigned i = 0; i < W[0]; i++) { const int o = (int)W[1 + i]; WM_S; one(o % (w / 2), o / (w / 2)); WM_L("ic_lite_view"); } });
            } else par(h / 2, [&](int qy) { for (int qx = 0; qx < w / 2; qx++) { WM_S; one(qx, qy); WM_T("ic_lite_view", qx, qy); } });
            par(1, [&](int) { for (unsigned i = 0; i < SL[0]; i++) { const int o = (int)SL[1 + i], qx = o % (w / 2), qy = o / (w / 2); WM_S; float sf[3]; const int r = ic_lite_quad(a_, b_, p, w, h, L, bw, bh, cut, &sl, ay_, ac_, qx, qy, c_, false, 2, sf); WM_L("ic_lite_rest"); if (r == 7) ic_put4(SF, (unsigned)o, sf); else if (r != 1) full(qx, qy); } });
            par(128, [&](int gy) { for (int gx = 0; gx < 512; gx++) ic_lite_soft_item(a_, b_, p, w, h, bw, bh, &sl, ay_, ac_, SF, 512 * gy + gx); });
            return true;
        }
#else
        if (sl.liteNew) { for (int k = 0; k < IC_LT_PASS; k++) par(bh, [&](int y) { for (int x = 0; x < bw; x++) ic_lite_own(a_, b_, p, w, h, f_, g_, bw, bh, &sl, L, k, x, y); }); par(bh, [&](int y) { for (int x = 0; x < bw; x++) ic_lite_vote(bw, bh, &sl, L, x, y); }); par(bh, [&](int y) { for (int x = 0; x < bw; x++) ic_lite_spread(w, h, bw, bh, &sl, L, x, y); }); par(bh, [&](int y) { for (int x = 0; x < bw; x++) ic_lite_done(bw, bh, &sl, L, x, y); }); par(h / 2, [&](int qy) { for (int qx = 0; qx < w / 2; qx++) ic_lite_mask_quad(a_, b_, p, w, h, L, bw, bh, &sl, qx, qy); });
            for (int k = 0; k < IC_LT_CLEAN; k++) par(h / 2, [&](int qy) { for (int qx = 0; qx < w / 2; qx++) ic_lite_clean_quad(a_, b_, p, w, h, L, bw, bh, &sl, k, qx, qy); }); }
#endif
        if (sl.lite && !sl.plan && sl.wide) { const int dir = sl.wide - 1;   // (a few quads at once where that's enough)
            auto one = [&](int qx, int qy) { const int r = leanCount(ic_lite_quad(a_, b_, p, w, h, L, bw, bh, cut, &sl, ay_, ac_, qx, qy, c_)); if (r != 1)
                ic_synth_quad(a_, b_, p, w, h, f_, g_, bw, bh, cut, &sl, ay_, ac_, qx, qy, c_, (const ic_u8*)(uintptr_t)spA, (const ic_u8*)(uintptr_t)spB, (const ic_u8*)(uintptr_t)bg); };
            par(dir ? (h / 2 + 3) / 4 : h / 2, [&](int y) { for (int x = 0; x < (dir ? w / 2 : (w / 2 + 3) / 4); x++) { const int qx = dir ? x : 4 * x, qy = dir ? 4 * y : y; const bool all = ic_lite_few(a_, b_, p, w, h, L, bw, bh, cut, &sl, ay_, ac_, qx, qy, c_, dir); for (int i = 0; i < 4; i++) { const int X = qx + (dir ? 0 : i), Y = qy + (dir ? i : 0); if (X >= w / 2 || Y >= h / 2) continue; if (!all) one(X, Y); else leanCount(1); } } });
            return true;
        }
        if (sl.lite && !sl.plan) {
            par(h / 2, [&](int qy) { for (int qx = 0; qx < w / 2; qx++) if (leanCount(ic_lite_quad(a_, b_, p, w, h, L, bw, bh, cut, &sl, ay_, ac_, qx, qy, c_)) != 1)
                ic_synth_quad(a_, b_, p, w, h, f_, g_, bw, bh, cut, &sl, ay_, ac_, qx, qy, c_, (const ic_u8*)(uintptr_t)spA, (const ic_u8*)(uintptr_t)spB, (const ic_u8*)(uintptr_t)bg); });
            return true;
        }
        if (sl.planNew && sl.camB) par((h / 2 + 1) / 2, [&](int y) { const int qy = 2 * y; for (int qx = 0; qx < w / 2; qx += 2) ((ic_u8*)(uintptr_t)sl.camB)[qy * (w / 2) + qx] = (ic_u8)ic_cam_vote(&sl, a_, b_, p, w, h, f_, g_, bw, bh, 2.f * qx + 0.5f, 2.f * qy + 0.5f); });
        if (sl.planNew) { par((h / 2 + 1) / 2, [&](int qy) { for (int qx = 0; qx < w / 2; qx += 2) ic_plan_quad(a_, b_, p, w, h, f_, g_, bw, bh, &sl, qx, 2 * qy, c_, pl_); });
            par(h / 2, [&](int qy) { for (int qx = 0; qx < w / 2; qx++) if ((qx | qy) & 1) if (!ic_plan_fill(w, h, qx, qy, pl_)) ic_plan_quad(a_, b_, p, w, h, f_, g_, bw, bh, &sl, qx, qy, c_, pl_); }); }
        par(h / 2, [&](int qy) { for (int qx = 0; qx < w / 2; qx++) {
            const float s = ic_smear_share(w, h, bw, bh, cut, &sl, qx, qy, c_); float was[6];   // (that share as Fast draws it)
            if (s > 0.f) { ic_quad_get(ay_, ac_, w, qx, qy, was); ic_lite_quad(a_, b_, p, w, h, L, bw, bh, cut, &sl, ay_, ac_, qx, qy, c_, true); ic_quad_keep(ay_, ac_, w, qx, qy, was, s); if (s >= 1.f) { leanCount(1); continue; } ic_quad_get(ay_, ac_, w, qx, qy, was); }
            const int r = leanCount(sl.plan ? (sl.cam && !cut && pl_[((long long)qy * (w / 2) + qx) * IC_PLAN + 15] == 5.f ? ic_draw_quad<true>(a_, b_, p, w, h, f_, g_, bw, bh, cut, &sl, pl_, ay_, ac_, qx, qy, c_) : ic_draw_quad<false>(a_, b_, p, w, h, f_, g_, bw, bh, cut, &sl, pl_, ay_, ac_, qx, qy, c_)) : ic_synth_fast(a_, b_, p, w, h, f_, g_, bw, bh, cut, &sl, ay_, ac_, qx, qy, c_));
            if (r != 1) if (!sl.lite || !(sl.liteFor >> r & 1) || ic_lite_quad(a_, b_, p, w, h, L, bw, bh, cut, &sl, ay_, ac_, qx, qy, c_) != 1) ic_synth_quad(a_, b_, p, w, h, f_, g_, bw, bh, cut, &sl, ay_, ac_, qx, qy, c_, (const ic_u8*)(uintptr_t)spA, (const ic_u8*)(uintptr_t)spB, (const ic_u8*)(uintptr_t)bg); 
            if (s > 0.f) ic_quad_keep(ay_, ac_, w, qx, qy, was, 1.f - s); } });
        return true;
    }
    bool bgUpdate(uint64_t F, uint64_t bg, int p, int w, int h, const ic_rect2& ex) override { CpuProfT pt_{5};
        par(h / 2, [&](int qy) { for (int qx = 0; qx < w / 2; qx++) ic_bg_quad((const ic_u8*)(uintptr_t)F, (ic_u8*)(uintptr_t)bg, p, w, h, &ex, qx, qy); });
        return true;
    }
    bool finalq(uint64_t accY, uint64_t accUV, uint64_t out, int p, int w, int h, int filt, float b, float c, float s) override { CpuProfT pt_{7};
        par(h / 2, [&](int qy) { for (int qx = 0; qx < w / 2; qx++) ic_final_quad((const float*)(uintptr_t)accY, (const float*)(uintptr_t)accUV, (ic_u8*)(uintptr_t)out, p, w, h, filt, b, c, s, qx, qy); });
        return true;
    }
    bool meanDiff(uint64_t A, uint64_t B, int p, int w, int h, const ic_rect2& ex, double& mean, bool) override { CpuProfT pt_{5};
        uint64_t s = 0; int rows = 0, n=(w+1)/2; SceneDelta delta;
        for(int y=0;y<h;y+=4,rows++){
            int d; s+=ic_rowdiff((const ic_u8*)(uintptr_t)A,(const ic_u8*)(uintptr_t)B,p,w,y,&ex,&d);
            delta.add(d,n);
        }
        mean = rows ? (double)s/(rows*n):0;
        sceneJump=delta.boundary(rows,n,mean);
        return true;
    }
};
