// hud_regions.h - the see-through parts of the HUD, worked out on the CPU from a small map of each pair of frames (ic_hud_cell4: per 4x4
// pixels how many belong to the HUD's edges, and the mean colour of the others).
// A panel (chat box, kill feed row, score plate, map) shows the picture behind it through its own colour: value = a * picture + b, the same a
// and b all over it. Its frame is known already (the HUD's edges); what lies inside a closed frame is its surface. a and b come from the
// picture on both sides of the frame, all round it, over as many frames as the panel stays. With them the panel's surface can be taken off
// before anything is moved and put back after: the picture blurs behind it, the panel itself never does.
#pragma once
#include <vector>
#include <array>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <algorithm>
#include "interp_core.h"

struct HudRegions {
    static const int kMax = 250, kGap = 24;                          // panels, and the longest stretch of rim taken as there though not seen (cells: 96 px)
    // Votes for a and b (value = a * picture + b): every pair of spots on both sides of a panel's frame votes for the b that each a would
    // take, and the a whose votes gather round one b wins. The two sides aren't the same spot of the picture, there's writing in the way,
    // something may be passing: those votes scatter, the panel's own always land in the same place, frame after frame
    static const int kA = 21, kB = 256, kW = 2;                      // a in steps of 0.05, b in steps of 2 levels (-256 .. 255), +-5 levels count
    struct Pt { float in[3], out[3]; };
    struct Fit { int a = 0, lo = 0, hi = 0; float b = 0, in = 0; };  // lo..hi: every a that does about as well (a plain wall behind: any)
    struct Reg { int area = 0, prev = 0, miss = 0, seen = 0, dx = 0, dy = 0; bool known = false, fresh = false, soft = false; float a = 1, b[3] = {0, 0, 0}, w = 0, seenOut = 0, seenOut2 = 0, seenOff = 0, beside = 0, besideSame = 0; std::vector<float> h; bool plain() const { return a == 1 && b[0] == 0 && b[1] == 0 && b[2] == 0; } };
    struct Side { int r, q; const uint8_t *in, *out; };
    std::vector<std::vector<Pt>> pts;
    int w4 = 0, h4 = 0, found = 0; bool news = false; std::vector<uint8_t> lab, old, last, gap; std::vector<int32_t> wallAt, knownAt; int32_t tick = 0; static const int kLate = 12; std::vector<Reg> reg, was; std::vector<float> tab; std::vector<int> up, area; std::vector<Side> sides;
    int root(int i) { while (up[i] != i) { up[i] = up[up[i]]; i = up[i]; } return i; }
    static int bin(float r) { return std::min(kB - 1, std::max(0, (int)std::floor(r * 0.5f) + kB / 2)); }
    static float at(const std::vector<float>& h, int a, float b) { const int c = bin(b); float s = 0; for (int k = std::max(0, c - kW); k <= std::min(kB - 1, c + kW); k++) s += h[a * kB + k]; return s; }
    static float score(const std::vector<float>& h, float a, float b) { return h.empty() ? 0.f : at(h, std::min(kA - 1, (int)(a * (kA - 1) + 0.5f)), b); }
    static Fit best(const std::vector<float>& h) {
        Fit f; float top[kA], mid[kA]; for (int a = 0; a < kA; a++) { const float* v = &h[a * kB]; float s = 0; for (int k = 0; k < kW; k++) s += v[k]; int c = 0; top[a] = -1; for (int k = 0; k < kB; k++) { if (k + kW < kB) s += v[k + kW]; if (k - kW - 1 >= 0) s -= v[k - kW - 1]; if (s > top[a] + 1e-4f) { top[a] = s; c = k; } }
            float m = 0, w = 0; for (int k = std::max(0, c - kW); k <= std::min(kB - 1, c + kW); k++) { m += v[k] * (float)((k - kB / 2) * 2 + 1); w += v[k]; } mid[a] = w > 0 ? m / w : 0; if (top[a] > f.in) { f.in = top[a]; f.a = a; } }
        f.lo = f.hi = f.a; while (f.lo > 0 && top[f.lo - 1] >= 0.93f * f.in) f.lo--; while (f.hi < kA - 1 && top[f.hi + 1] >= 0.93f * f.in) f.hi++;
        f.a = f.hi - f.lo >= 8 ? std::min(f.hi, std::max(f.lo, kA / 2)) : (f.lo + f.hi) / 2; f.b = mid[f.a]; return f; }
    // cells: 4 bytes per 4x4 pixels {Y, U, V, edge pixels}, then a byte each, the Y of all their pixels (ic_hud_cell4). Fills out (the map and the table the kernels read); false: no panels
    bool update(const uint8_t* cells, int W, int H, std::vector<uint8_t>& out) {
        const int nw = ic_ovl_b4w(W), nh = ic_ovl_b4h(H), n = nw * nh; if (nw != w4 || nh != h4) { w4 = nw; h4 = nh; old.assign(n, 0); was.assign(1, Reg()); last.clear(); wallAt.clear(); }
        lab.assign(n, 0); reg.assign(1, Reg()); gap.assign(n, 0); sides.clear(); found = 0; news = false;
        auto edge = [&](int i) { return cells[4 * i + 3] != 0 && cells[4 * i + 3] != 255; }; auto wall = [&](int i) { return gap[i] || edge(i); }; auto blind = [&](int i) { return cells[4 * i + 3] == 255; };
        int walls = 0; for (int i = 0; i < n; i++) walls += edge(i);
        // anything there that wasn't lately: the frames before are looked at again (ic_hud_back_px). (Edges come and go with what's behind them:
        // only what hasn't been seen for a while is news)
        tick++; if ((int)wallAt.size() != n) { wallAt.assign(n, INT32_MIN / 2); knownAt.assign(n, INT32_MIN / 2); }
        { int g = 0; for (int i = 0; i < n; i++) if (edge(i)) { g += tick - wallAt[i] > kLate; wallAt[i] = tick; } news = g >= std::max(12, walls / 50); }
        if (walls >= 8) {
            int big = -1; auto parts = [&] {                      // what the walls keep apart; big: the picture itself
                up.resize(n); area.assign(n, 0); for (int i = 0; i < n; i++) up[i] = i; big = -1;
                for (int y = 0; y < nh; y++) for (int x = 0; x < nw; x++) { const int i = y * nw + x; if (wall(i)) continue; if (x && !wall(i - 1)) { const int a = root(i - 1), b = root(i); if (a != b) up[b] = a; } if (y && !wall(i - nw)) { const int a = root(i - nw), b = root(i); if (a != b) up[b] = a; } }
                for (int i = 0; i < n; i++) if (!wall(i)) { const int r = root(i); if (++area[r] > (big < 0 ? 0 : area[big])) big = r; } };
            parts(); if (closeGaps(nw, nh, edge, [&](int i) { return root(i) == big; })) parts();
            std::vector<uint8_t> idx(n, 0); for (int i = 0; i < n; i++) if (!wall(i) && up[i] == i && i != big && area[i] >= 3 && area[i] * 20 <= n * 9 && (int)reg.size() <= kMax) { idx[i] = (uint8_t)reg.size(); Reg g; g.area = area[i]; reg.push_back(g); }
            for (int i = 0; i < n; i++) lab[i] = wall(i) ? 255 : idx[root(i)];
            joinGaps(nw, nh); keepLost(cells, nw, nh, edge); unframed(cells, nw, nh, [&](int i) { return cells[4 * i + 3] > 16 && cells[4 * i + 3] != 255; });
            // the same panels as before: whichever covered most of the same place
            const int R = (int)reg.size() - 1; std::vector<int> hit((size_t)(R + 1) * was.size(), 0); for (int i = 0; i < n; i++) if (lab[i] && lab[i] != 255 && old[i] && old[i] != 255) hit[(size_t)lab[i] * was.size() + old[i]]++;
            for (int r = 1; r <= R; r++) if (!reg[r].prev) { int b = 0, bh = 0; for (size_t q = 1; q < was.size(); q++) if (hit[(size_t)r * was.size() + q] > bh) { bh = hit[(size_t)r * was.size() + q]; b = (int)q; } if (b && bh * 10 >= reg[r].area * 6 && bh * 10 >= was[b].area * 6) reg[r].prev = b; }
            // what goes from one edge of the picture to the other is the picture, cut off by a line of the HUD across it (a banner sweeping by): no panel
            across.assign(R + 1, 0); { std::vector<uint8_t> e(R + 1, 0); auto at = [&](int x, int y, int b) { const int r = lab[y * nw + x]; if (r && r != 255) e[r] |= (uint8_t)b; }; for (int y = 0; y < nh; y++) { at(0, y, 1); at(nw - 1, y, 2); } for (int x = 0; x < nw; x++) { at(x, 0, 4); at(x, nh - 1, 8); } for (int r = 1; r <= R; r++) across[r] = (e[r] & 3) == 3 || (e[r] & 12) == 12; }
            // both sides of every frame
            const int dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1};
            for (int y = 0; y < nh; y++) for (int x = 0; x < nw; x++) { const int i = y * nw + x, r = lab[i]; if (!r || r == 255 || blind(i) || gap[i] || edge(i)) continue;
                for (int d = 0; d < 4; d++) for (int k = 1; k <= 5; k++) { const int X = x + dx[d] * k, Y = y + dy[d] * k; if (X < 0 || Y < 0 || X >= nw || Y >= nh) break; const int j = Y * nw + X, q = lab[j]; if (q == 255 || (q != r && (blind(j) || edge(j)))) continue;
                    if (k > 1 && q != r) sides.push_back({r, q, cells + 4 * i, cells + 4 * j}); break; } }
            if (pts.size() < reg.size()) pts.resize(reg.size()); for (auto& q : pts) q.clear(); passing(cells, nw, nh, R); for (auto& s : sides) if (!s.q && !moved[s.r]) pts[s.r].push_back({{(float)s.in[0], (float)s.in[1], (float)s.in[2]}, {(float)s.out[0], (float)s.out[1], (float)s.out[2]}});
            // (a strip that's new, between a panel's rim and a line of text on it, isn't guessed at: it's the panel's, see below)
            std::vector<uint8_t> strip(R + 1, 0); { std::vector<int> c((size_t)(R + 1) * (R + 1), 0); for (auto& s : sides) if (s.q && reg[s.q].area >= 4 * reg[s.r].area && ++c[(size_t)s.r * (R + 1) + s.q] == 3) strip[s.r] = 1; }
            still(cells); for (int r = 1; r <= R; r++) if (!strip[r] || moved[r] || reg[r].prev) solve(r);
            // holes in letters and frames inside a panel: as the panel round them
            for (int it = 0; it < 3; it++) for (int r = 1; r <= R; r++) if (!reg[r].known) { int cnt[256] = {0}, all = 0; double d[3] = {}; int bq = 0; for (auto& s : sides) if (s.r == r) { all++; if (s.q && reg[s.q].known && ++cnt[s.q] > cnt[bq]) bq = s.q; } if (!bq || cnt[bq] < 3 || cnt[bq] * 10 < all * 6 || shows(r, reg[bq].a)) continue;   // (round them: what only touches one - the picture between the map and the ring round it - isn't a hole in it)
               
                for (auto& s : sides) if (s.r == r && s.q == bq) for (int c = 0; c < 3; c++) d[c] += (double)s.in[c] - s.out[c]; Reg& g = reg[r]; g.known = true; g.fresh = reg[bq].fresh; g.a = reg[bq].a; for (int c = 0; c < 3; c++) { const double m = d[c] / cnt[bq]; g.b[c] = reg[bq].b[c] + (float)(std::fabs(m) > 4 ? m : 0); } }
            // whatever else is closed in and holds still while the picture moves is as good as solid (a row of the kill feed between two others)
            for (int r = 1; r <= R; r++) if (!reg[r].known && !across[r] && cin[r] >= 3 && din[r] <= 2.5 * cin[r] && (cout[r] >= 6 ? dout[r] / cout[r] : going) >= 4 + 2 * din[r] / cin[r]) { reg[r].known = reg[r].soft = true; reg[r].a = 0; }   // (soft: for this pair alone - the sky inside the map's ring held still too, before the turn began)
            pockets(cells, nw, nh, R);
            { std::vector<int> late(R + 1, 0); for (int i = 0; i < n; i++) { const int r = lab[i]; if (!r || r == 255 || !reg[r].known || reg[r].plain()) continue; late[r] += tick - knownAt[i] > kLate; knownAt[i] = tick; }
              for (int r = 1; r <= R; r++) if (reg[r].known && !reg[r].plain() && reg[r].area >= 12 && (reg[r].fresh || late[r] * 2 > reg[r].area)) news = true; }
        }
        switches(cells, nw, nh); gaps(nw, nh); last.assign(cells, cells + 4 * (size_t)n); tab.assign(256 * 4, 0.f);
        for (int r = 0; r < 256; r++) { float* t = &tab[4 * r]; t[0] = 1.f; if (r > 0 && r < (int)reg.size() && reg[r].known && !reg[r].plain()) { const Reg& g = reg[r]; t[0] = g.a < IC_HUD_OPAQUE ? 0.f : g.a; t[1] = g.b[0]; t[2] = g.b[1]; t[3] = g.b[2]; found++; } }
        old = lab; was = reg; out.resize((size_t)ic_hud_reg_bytes(W, H)); memcpy(out.data(), lab.data(), n); memcpy(out.data() + ic_al16(n), tab.data(), 256 * 16); return found > 0;
    }
    // Something of the HUD that pops in, goes, or jumps to another place (a row of the kill feed) is known by its edges only once the picture has
    // moved behind it for a few frames; until then it was taken for scenery and torn to pieces by the search. But such a change has nothing to
    // do with the picture's motion: neither frame has anything like what the other has there. Where that holds for a whole box near the HUD, and
    // the box stands out from what's round it in one of the frames, it's a thing lying on the picture in that frame: as recorded, all of it. In a turn
    // it has to stand there for a frame more as well (a wall coming out from behind a tinted panel changes its colour too)
    // made: boxes of this frame (they stay while they stand there unchanged); lost: of the frame before
    struct Box { int x0, y0, x1, y1; std::vector<uint8_t> v; };        // cells, x1 y1 not in it; what it looked like
    std::vector<uint8_t> whole, whole0, whole1; std::vector<Box> maybe;                                // the cells with everything in them, now and the frame before
    int goX = 0, goY = 0;                                              // how far the picture went between the two frames before (cells): where the next is looked for first
    float pace = 1;                                                    // recorded frames in a drawn one: how far the picture goes in the blur
    std::vector<Box> made, lost, holes, late[2], cand[3];             // late: found out only now, of the frames two and three before; cand: what might have been one, by frame
    static const int kSwitch = IC_HUD_BOX;      // their label: solid
    void switches(const uint8_t* cells4, int nw, int nh) {
        const int n = nw * nh; lost.clear(); for (auto& q : late) q.clear(); whole1.swap(whole0); whole0.swap(whole); whole.assign(cells4, cells4 + 4 * (size_t)n); for (int i = 0; i < n; i++) whole[4 * (size_t)i] = cells4[4 * (size_t)n + i];
        if (whole0.size() != whole.size() || (int)old.size() != n) { made.clear(); maybe.clear(); for (auto& q : cand) q.clear(); return; } const uint8_t *cells = whole.data(), *was0 = whole0.data();
        auto apart = [](const uint8_t* a, const uint8_t* b) { return std::max(std::abs(a[0] - b[0]), std::max(std::abs(a[1] - b[1]), std::abs(a[2] - b[2])) * 3 / 2); };
        auto stands = [&](const Box& b, const uint8_t* m) { int c = 0, off = 0; size_t at = 0; for (int y = b.y0; y < b.y1; y++) for (int x = b.x0; x < b.x1; x++, at += 4) { c++; off += apart(m + 4 * (y * nw + x), &b.v[at]) > 8; } return off * 5 <= c; };
        // ... without the rows and columns at its sides that don't (what's beside it, moving on); false: too little of it does
        auto fit = [&](Box& b, const uint8_t* m) {
            auto off = [&](int x0, int y0, int x1, int y1) { int c = 0; for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) c += apart(m + 4 * (y * nw + x), &b.v[4 * (size_t)((y - b.y0) * (b.x1 - b.x0) + x - b.x0)]) > 8; return c * 2 > (x1 - x0) * (y1 - y0); };
            int X0 = b.x0, Y0 = b.y0, X1 = b.x1, Y1 = b.y1; while (X1 - X0 >= 4 && off(X0, Y0, X0 + 1, Y1)) X0++; while (X1 - X0 >= 4 && off(X1 - 1, Y0, X1, Y1)) X1--; while (Y1 - Y0 >= 3 && off(X0, Y0, X1, Y0 + 1)) Y0++; while (Y1 - Y0 >= 3 && off(X0, Y1 - 1, X1, Y1)) Y1--;
            if (X1 - X0 < 4 || Y1 - Y0 < 3) return false; Box q{X0, Y0, X1, Y1, {}}; for (int y = Y0; y < Y1; y++) { const size_t at = 4 * (size_t)((y - b.y0) * (b.x1 - b.x0) + X0 - b.x0); q.v.insert(q.v.end(), b.v.begin() + (long)at, b.v.begin() + (long)(at + 4 * (size_t)(X1 - X0))); } b = std::move(q); return stands(b, m); };
        // how much of a box's border shows in a frame, 0..1
        auto border = [&](const uint8_t* v, int x0, int y0, int x1, int y1) { int k = 0, on = 0; auto one = [&](int xi, int yi, int xo, int yo) { if (xo < 0 || yo < 0 || xo >= nw || yo >= nh) return; k++; on += apart(v + 4 * (yi * nw + xi), v + 4 * (yo * nw + xo)) > 14; }; for (int x = x0; x < x1; x++) { one(x, y0, x, y0 - 2); one(x, y1 - 1, x, y1 + 1); } for (int y = y0; y < y1; y++) { one(x0, y, x0 - 2, y); one(x1 - 1, y, x1 + 1, y); } return k ? (float)on / k : 0.f; };
        // (known the usual way by now, as a panel the picture shows through: no longer needed)
        auto known = [&](const Box& b) { int c = 0; for (int y = b.y0; y < b.y1; y++) for (int x = b.x0; x < b.x1; x++) { const int r = lab[y * nw + x]; c += r && r != 255 && reg[r].known && !reg[r].plain() && reg[r].a >= IC_HUD_OPAQUE; } return c * 5 > 2 * (b.x1 - b.x0) * (b.y1 - b.y0); };
        for (size_t k = 0; k < made.size(); ) if (!stands(made[k], cells) || known(made[k])) made.erase(made.begin() + (long)k); else k++;
        cand[2].swap(cand[1]); cand[1].swap(cand[0]); cand[0].clear(); std::vector<Box> sure;                       // (there since the frame before, and still set off from what's round it: a stretch of wall that came by and goes on beside the box looks the same a frame later too)
        for (auto& b : maybe) { Box was = b; if (fit(b, cells) && border(cells, b.x0, b.y0, b.x1, b.y1) >= .6f) { sure.push_back(b); lost.push_back(b); if (!known(b)) made.push_back(b); } else cand[0].push_back(std::move(was)); } maybe.clear();
        // what moved into its place (a list's rows go up when one more comes) stood nowhere for a frame: it was the HUD's too where most of it is found again, a bit up or down (or beside), in what stands there now.
        // Without that a weapon turned in the hand, an orb flying past the ammo - in a still view everything that moves is a sudden change - had pieces of it drawn as recorded
        if (!sure.empty()) { std::vector<uint8_t> in(n, 0); for (auto* v : {&sure, &made}) for (auto& b : *v) for (int y = b.y0; y < b.y1; y++) memset(&in[(size_t)y * nw + b.x0], 1, (size_t)(b.x1 - b.x0));
            auto again = [&](const Box& c, int sx, int sy) { int hit = 0; size_t at = 0; for (int y = c.y0 + sy; y < c.y1 + sy; y++) for (int x = c.x0 + sx; x < c.x1 + sx; x++, at += 4) if (x >= 0 && y >= 0 && x < nw && y < nh && in[(size_t)y * nw + x]) hit += apart(cells + 4 * (y * nw + x), &c.v[at]) <= 14; return hit * 2 >= (c.x1 - c.x0) * (c.y1 - c.y0); };
            for (int g = 0; g < 3; g++) for (size_t k = 0; k < cand[g].size(); ) { const Box& c = cand[g][k]; bool found = false; for (int d = 0; d <= 14 && !found; d++) for (int w = 0; w < 4 && !found; w++) { const int s = w & 1 ? -d : d; found = again(c, w < 2 ? 0 : s, w < 2 ? s : 0); }
                if (!found) { k++; continue; } (g ? late[g - 1] : lost).push_back(c); cand[g].erase(cand[g].begin() + (ptrdiff_t)k); } }
        // near the HUD (what there was of it, and is): within 48 px
        std::vector<int> sum((size_t)(nw + 1) * (nh + 1), 0); auto hud = [&](const uint8_t* m, const std::vector<uint8_t>& l, int i) { return l[i] != 0 || (m[4 * i + 3] != 0 && m[4 * i + 3] != 255); };
        for (int y = 0; y < nh; y++) for (int x = 0; x < nw; x++) { const int i = y * nw + x; sum[(size_t)(y + 1) * (nw + 1) + x + 1] = sum[(size_t)y * (nw + 1) + x + 1] + sum[(size_t)(y + 1) * (nw + 1) + x] - sum[(size_t)y * (nw + 1) + x] + (hud(cells, lab, i) || hud(was0, old, i)); }
        auto count = [&](int x0, int y0, int x1, int y1) { x0 = std::max(0, x0); y0 = std::max(0, y0); x1 = std::min(nw, x1); y1 = std::min(nh, y1); return x1 <= x0 || y1 <= y0 ? 0 : sum[(size_t)y1 * (nw + 1) + x1] - sum[(size_t)y0 * (nw + 1) + x1] - sum[(size_t)y1 * (nw + 1) + x0] + sum[(size_t)y0 * (nw + 1) + x0]; };
        std::vector<int> at; std::vector<uint8_t> m(n, 0); for (int y = 0; y < nh; y++) for (int x = 0; x < nw; x++) { const int i = y * nw + x; if (apart(cells + 4 * i, was0 + 4 * i) > 20 && count(x - 12, y - 12, x + 13, y + 13) >= 8) { at.push_back(i); m[i] = 1; } }
        if ((int)at.size() < 24 || (int)at.size() * 4 > n) return;
        // how far the picture went (whole cells), from the open picture round there
        int dx = 0, dy = 0; bool calm = false; { std::vector<std::array<int, 2>> pt; const int st = std::max(1, n / 1500); for (int i = 0; i < n; i += st) { const int x = i % nw, y = i / nw; if (!hud(cells, lab, i) && count(x - 40, y - 40, x + 41, y + 41) >= 8) pt.push_back({x, y}); }
            // (up to: no more than that is of interest - given up once it can't get below)
            std::vector<uint8_t> shut(n); for (int i = 0; i < n; i++) shut[i] = hud(was0, old, i); const int N = (int)pt.size(); std::vector<int> mine(pt.size()); for (int i = 0; i < N; i++) mine[i] = cells[4 * (pt[i][1] * nw + pt[i][0])];
            auto cost = [&](int X, int Y, double upto) { int e = 0, k = 0; for (int i = 0; i < N; ) { for (const int to = std::min(N, i + 64); i < to; i++) { const int x = pt[i][0] - X, y = pt[i][1] - Y; if (x < 0 || y < 0 || x >= nw || y >= nh) continue; const int j = y * nw + x; if (shut[j]) continue; e += std::min(40, std::abs(mine[i] - was0[4 * j])); k++; } if (e > upto * N) return 1e9; } return k * 3 >= N && k ? (double)e / k : 1e9; };
            if (N >= 40) { double best = cost(0, 0, 1e9) - .5; calm = best <= 6.; const double near_ = cost(goX, goY, 1e9); for (int Y = -16; Y <= 16; Y++) for (int X = -30; X <= 30; X++) { const double e = cost(X, Y, std::min(best, near_)); if (e < best) { best = e; dx = X; dy = Y; } } goX = dx; goY = dy; const int go = std::max(std::abs(dx), std::abs(dy)); calm = calm && go * pace <= 1.2f; if (!calm && go < 2) return; } }   // (going too slowly to tell what stands from what goes)
        auto like = [&](const uint8_t* v, const uint8_t* in, int x, int y, int sx, int sy) { for (int k = 0; k < 2; k++) for (int j = -2; j <= 2; j++) for (int i = -2; i <= 2; i++) { const int X = x + i + (k ? sx : 0), Y = y + j + (k ? sy : 0); if (X >= 0 && Y >= 0 && X < nw && Y < nh && apart(v, in + 4 * (Y * nw + X)) <= 14) return true; } return false; };
        for (int i : at) if (like(cells + 4 * i, was0, i % nw, i / nw, -dx, -dy) || like(was0 + 4 * i, cells, i % nw, i / nw, dx, dy)) m[i] = 0;
        // ... in boxes: spots up to two cells apart belong together; what isn't a box is cut where the fewest are (rows of a list)
        std::vector<int> st, in; std::vector<std::array<int, 4>> todo;
        auto look = [&](int x0, int y0, int x1, int y1) {
            int c = 0; { int a = nw, b = nh, X = 0, Y = 0; for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) if (in[y * nw + x]) { c++; a = std::min(a, x); b = std::min(b, y); X = std::max(X, x + 1); Y = std::max(Y, y + 1); } x0 = a; y0 = b; x1 = X; y1 = Y; }
            const int w = x1 - x0, h = y1 - y0; if (c < 24 || w < 4 || h < 3) return;
            if (c * 3 < w * h * 2) {                                    // (a third of it empty: two things, or none)
                int at = -1, way = 0; float least = .35f; for (int y = y0 + 1; y < y1 - 1; y++) { int k = 0; for (int x = x0; x < x1; x++) k += in[y * nw + x]; if ((float)k / w < least) { least = (float)k / w; at = y; way = 1; } } for (int x = x0 + 1; x < x1 - 1; x++) { int k = 0; for (int y = y0; y < y1; y++) k += in[y * nw + x]; if ((float)k / h < least) { least = (float)k / h; at = x; way = 2; } }
                if (at >= 0) { if (way == 1) { todo.push_back({x0, y0, x1, at}); todo.push_back({x0, at + 1, x1, y1}); } else { todo.push_back({x0, y0, at, y1}); todo.push_back({at + 1, y0, x1, y1}); } return; }
                if (c * 2 < w * h) return; }
            if (w * h * 8 > n) return;
            // whose is it: the frame where its border shows
            auto rim = [&](const uint8_t* v) { return border(v, x0, y0, x1, y1); };
            const float a = rim(was0), b = rim(cells);
            const bool now = b >= .6f && b > a - .15f, then = a >= .6f && a > b - .15f; if (!now && !then) return;
            // the cells it covers in part (what they'd leave of it bleeds into the picture filled in behind)
            auto part = [&](int X0, int Y0, int X1, int Y1) { if (X0 < 0 || Y0 < 0 || X1 > nw || Y1 > nh) return false; int k = 0, on = 0; for (int y = Y0; y < Y1; y++) for (int x = X0; x < X1; x++) { const int i = y * nw + x; k++; on += apart(cells + 4 * i, was0 + 4 * i) > 10; } return on * 2 >= k; };
            int X0 = part(x0 - 1, y0, x0, y1) ? x0 - 1 : x0, X1 = part(x1, y0, x1 + 1, y1) ? x1 + 1 : x1, Y0 = part(x0, y0 - 1, x1, y0) ? y0 - 1 : y0, Y1 = part(x0, y1, x1, y1 + 1) ? y1 + 1 : y1;
            // ... and the ends of it that happen to look like what was there (dark hair on a dark wall): on along its long side while that changes and its border goes on
            if (now != then || a != b) { const uint8_t* v = b >= a ? cells : was0; const bool wide = w >= h; auto on = [&](int k) { if (k < 0 || k >= (wide ? nw : nh)) return false; if (!(wide ? part(k, Y0, k + 1, Y1) : part(X0, k, X1, k + 1))) return false;
                    auto step = [&](int s0, int s1) { const int xi = wide ? k : s0, yi = wide ? s0 : k, xo = wide ? k : s1, yo = wide ? s1 : k; return xo >= 0 && yo >= 0 && xo < nw && yo < nh && apart(v + 4 * (yi * nw + xi), v + 4 * (yo * nw + xo)) > 14; }; return wide ? step(y0, y0 - 2) || step(y1 - 1, y1 + 1) : step(x0, x0 - 2) || step(x1 - 1, x1 + 1); };
                for (int d = -1; d <= 1; d += 2) { int& e = wide ? (d < 0 ? X0 : X1) : (d < 0 ? Y0 : Y1); for (int g = 0, miss = 0, k = d < 0 ? e - 1 : e; g < 40 && miss < 3; g++, k += d) if (on(k)) { miss = 0; e = d < 0 ? k : k + 1; } else miss++; } }
            auto box = [&](const uint8_t* v) { Box q{X0, Y0, X1, Y1, {}}; for (int y = Y0; y < Y1; y++) q.v.insert(q.v.end(), v + 4 * (y * nw + X0), v + 4 * (y * nw + X1)); return q; };
            // (a plain one all through - its border unbroken, nearly every cell of it another - needn't stand first: a line fading out is another one every frame)
            bool plain = calm && c * 100 >= w * h * 84 && std::max(a, b) >= .84f; if (plain && !(now && then)) { int k = 0; for (int y = Y0; y < Y1; y++) for (int x = X0; x < X1; x++) k += hud(was0, old, y * nw + x); plain = k * 10 >= (X1 - X0) * (Y1 - Y0) * 9; }   // (in one of the frames only: what had been the HUD's)
            if (now) (plain ? made : maybe).push_back(box(cells)); if (then) { Box q = box(was0), as = q; if (plain) lost.push_back(std::move(as)); else if (whole1.size() == whole.size() && fit(q, whole1.data()) && border(whole1.data(), q.x0, q.y0, q.x1, q.y1) >= .6f) lost.push_back(std::move(q)); else cand[0].push_back(std::move(as)); } };
        for (int s : at) if (m[s] == 1) { int x0 = nw, y0 = nh, x1 = 0, y1 = 0; st.assign(1, s); m[s] = 2; std::vector<int> all; while (!st.empty()) { const int i = st.back(); st.pop_back(); const int x = i % nw, y = i / nw; all.push_back(i); x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x + 1); y1 = std::max(y1, y + 1);
                for (int Y = std::max(0, y - 1); Y <= std::min(nh - 1, y + 1); Y++) for (int X = std::max(0, x - 2); X <= std::min(nw - 1, x + 2); X++) if (m[Y * nw + X] == 1) { m[Y * nw + X] = 2; st.push_back(Y * nw + X); } }
            if (all.size() < 24) continue; if (in.empty()) in.assign(n, 0); for (int i : all) in[i] = 1;
            todo.assign(1, {x0, y0, x1, y1}); for (int k = 0; !todo.empty() && k < 64; k++) { const auto q = todo.back(); todo.pop_back(); look(q[0], q[1], q[2], q[3]); } for (int i : all) in[i] = 0; }
    }
    // gaps in a solid thing of one colour (its writing is changing there, or has only just come): a stretch between solid cells of that very colour,
    // two and more at either end, one of them a box that has just come. (A letter's inside has another colour than the letter)
    void gaps(int nw, int nh) {
        holes.clear(); const int n = nw * nh; if (made.empty() || whole.size() != (size_t)4 * n) return; const uint8_t* c = whole.data(); std::vector<uint8_t> m(n, 0), full(n, 0);
        for (int i = 0; i < n; i++) full[i] = c[4 * i + 3] >= 8 && c[4 * i + 3] <= 16; for (auto& b : made) for (int y = b.y0; y < b.y1; y++) memset(&full[(size_t)y * nw + b.x0], 2, (size_t)(b.x1 - b.x0));
        auto same = [&](int a, int b) { return std::abs(c[4 * a] - c[4 * b]) <= 3 && std::abs(c[4 * a + 1] - c[4 * b + 1]) <= 3 && std::abs(c[4 * a + 2] - c[4 * b + 2]) <= 3; }; bool any = false;
        for (int way = 0; way < 2; way++) { const int L = way ? nw : nh, M = way ? nh : nw, st = way ? nw : 1; for (int l = 0; l < L; l++) { const int b = way ? l : l * nw; int from = -1;   // the last solid cell with one before it, all of its colour since
            for (int k = 1; k < M; k++) { const int i = b + k * st; if (full[i] && full[i - st] && same(i, i - st)) { from = k; continue; }
                if (from < 0) continue; if (!same(b + from * st, i) || k - from > 14) { from = -1; continue; }
                if (full[i] && k + 1 < M && full[i + st] && same(i, i + st)) { if (full[i] == 2 || full[b + from * st] == 2) for (int q = from + 1; q < k; q++) m[b + q * st] = 1; any = any || k > from + 1; from = k; } } } }
        if (any) for (int y = 0; y < nh; y++) for (int x = 0; x < nw; x++) if (m[y * nw + x]) { int e = x; while (e < nw && m[y * nw + e]) e++; holes.push_back({x, y, e, y + 1, {}}); x = e; }
    }
    // a frame's map with its boxes in it
    static void stamp(std::vector<uint8_t>& map, const std::vector<Box>& boxes, int W, int H) {
        if (boxes.empty()) return; const int nw = ic_ovl_b4w(W), n = nw * ic_ovl_b4h(H); if (map.empty()) { map.assign((size_t)ic_hud_reg_bytes(W, H), 0); float* t = (float*)(map.data() + ic_al16(n)); for (int r = 0; r < 256; r++) t[4 * r] = 1.f; }
        for (auto& b : boxes) for (int y = b.y0; y < b.y1; y++) memset(&map[(size_t)y * nw + b.x0], kSwitch, (size_t)(b.x1 - b.x0));
        memset(map.data() + ic_al16(n) + 16 * kSwitch, 0, 16);
    }
    // The picture going by: a spot of it seen beside a panel in one frame is behind it in the next (or the other way round) - the same spot, so
    // what the panel makes of it is known to the level. Two spots at the same moment on both sides of the rim are not the same, and their
    // votes make every panel look less see-through than it is: an empty frame (a white line round nothing) passed for a plate, and stood in
    // the blur as a sharp box. moved: which panels have such pairs in this frame. How far the picture went is found on the map itself, for
    // each panel from what's round it, first near where it went the frame before
    std::vector<uint8_t> moved;
    void passing(const uint8_t* cells, int nw, int nh, int R) {
        moved.assign(R + 1, 0); const int n = nw * nh; if (last.size() != (size_t)4 * n || (int)old.size() != n || (int)knownAt.size() != n) return; const uint8_t* was0 = last.data();
        std::vector<std::array<int, 4>> bx(R + 1, {nw, nh, -1, -1}); for (int y = 0; y < nh; y++) for (int x = 0; x < nw; x++) { const int r = lab[y * nw + x]; if (!r || r == 255) continue; auto& b = bx[r]; b[0] = std::min(b[0], x); b[1] = std::min(b[1], y); b[2] = std::max(b[2], x); b[3] = std::max(b[3], y); }
        auto freeNow = [&](int x, int y) { const int i = y * nw + x; return lab[i] == 0 && cells[4 * i + 3] == 0; }; auto freeWas = [&](int x, int y) { const int i = y * nw + x; return old[i] == 0 && was0[4 * i + 3] == 0; };
        for (int r = 1; r <= R; r++) { Reg& g = reg[r]; if (g.prev) { g.seen = was[g.prev].seen; g.dx = was[g.prev].dx; g.dy = was[g.prev].dy; } if (g.area < 12) continue;
            const auto b = bx[r]; const int M = 6; std::vector<std::array<int, 2>> at; const int per = 2 * (b[2] - b[0] + b[3] - b[1] + 4 * M) * M, step = std::max(1, per / 160); int c = 0;
            for (int y = std::max(0, b[1] - M); y <= std::min(nh - 1, b[3] + M); y++) for (int x = std::max(0, b[0] - M); x <= std::min(nw - 1, b[2] + M); x++) { if (x == b[0] && y >= b[1] && y <= b[3]) x = b[2] + 1; if (x < nw && freeNow(x, y) && !(c++ % step)) at.push_back({x, y}); }
            if (at.size() < 24) continue;
            // how far (whole cells): the least difference, among those that most of the spots can answer for
            auto cost = [&](int dx, int dy) { int e = 0, k = 0; for (auto& a : at) { const int X = a[0] - dx, Y = a[1] - dy; if (X < 0 || Y < 0 || X >= nw || Y >= nh || !freeWas(X, Y)) continue; e += std::abs((int)cells[4 * (a[1] * nw + a[0])] - was0[4 * (Y * nw + X)]); k++; } return k * 3 >= (int)at.size() ? (float)e / k : 1e9f; };
            const float none = cost(0, 0); if (none < 3.f) continue; float e = 1e9f; int dx = 0, dy = 0; auto look = [&](int cx, int cy, int rx, int ry) { for (int y = cy - ry; y <= cy + ry; y++) for (int x = cx - rx; x <= cx + rx; x++) { const float q = cost(x, y); if (q < e) { e = q; dx = x; dy = y; } } };
            look(g.dx, g.dy, 3, 2); if (e > .5f * none) look(0, 0, std::min(28, nw / 6), std::min(16, nh / 6)); if (e > .5f * none || e > 12.f) continue;
            // ... to a quarter of a cell
            auto mix = [&](const uint8_t* m, auto ok, float x, float y, float* o) { const int X = (int)std::floor(x), Y = (int)std::floor(y); if (X < 0 || Y < 0 || X + 1 >= nw || Y + 1 >= nh) return false; const float fx = x - X, fy = y - Y; o[0] = o[1] = o[2] = 0;
                for (int k = 0; k < 4; k++) { const float w = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy); if (w < .02f) continue; if (!ok(X + (k & 1), Y + (k >> 1))) return false; const uint8_t* v = m + 4 * ((Y + (k >> 1)) * nw + X + (k & 1)); for (int c = 0; c < 3; c++) o[c] += w * v[c]; } return true; };
            float fx = (float)dx, fy = (float)dy, fe = 1e9f; const float cx = fx, cy = fy; for (int j = -4; j <= 4; j++) for (int i = -4; i <= 4; i++) { const float X = cx + .25f * i, Y = cy + .25f * j; float s = 0; int k = 0; for (auto& a : at) { float o[3]; if (!mix(was0, freeWas, a[0] - X, a[1] - Y, o)) continue; s += std::fabs(o[0] - cells[4 * (a[1] * nw + a[0])]); k++; } if (k * 3 >= (int)at.size() && s / k < fe) { fe = s / k; fx = X; fy = Y; } }
            if (fe > .35f * none || fe > 6.f) continue; g.dx = dx; g.dy = dy;
            // (same as before: only what the picture has passed counts, not every spot of the panel; both ways, and only spots inside then and now)
            auto& q = pts[r]; const size_t had = q.size();
            for (int y = b[1]; y <= b[3]; y++) for (int x = b[0]; x <= b[2]; x++) { const int i = y * nw + x; float o[3]; if (lab[i] != r) continue; const uint8_t* v = cells + 4 * i;
                if (!v[3] && mix(was0, freeWas, x - fx, y - fy, o)) q.push_back({{(float)v[0], (float)v[1], (float)v[2]}, {o[0], o[1], o[2]}});
                v = was0 + 4 * i; if (!v[3] && g.prev && old[i] == g.prev && mix(cells, freeNow, x + fx, y + fy, o)) q.push_back({{(float)v[0], (float)v[1], (float)v[2]}, {o[0], o[1], o[2]}}); }
            if (q.size() - had >= 12) { moved[r] = 1; g.seen++; } else q.resize(had); }
    }
    // how much a panel's inside changed since the frame before, and the picture right outside it
    std::vector<uint8_t> across; std::vector<double> din, cin, dout, cout, tone, tone2; double going = 0;       // (going: the open picture as a whole)
    void still(const uint8_t* cells) {
        const size_t R = reg.size(); din.assign(R, 0); cin.assign(R, 0); dout.assign(R, 0); cout.assign(R, 0); tone.assign(R, 0); tone2.assign(R, 0); going = 0; const int n = w4 * h4; if (last.size() != (size_t)4 * n) return;
        for (int i = 0; i < n; i++) if (lab[i] && lab[i] != 255 && !cells[4 * i + 3] && !last[4 * i + 3]) { const int v = cells[4 * i], r = lab[i]; din[r] += std::abs(v - last[4 * i]); cin[r]++; tone[r] += v; tone2[r] += v * v; }
        { double c = 0; for (int i = 0; i < n; i += 3) if (!lab[i] && !cells[4 * i + 3] && !last[4 * i + 3]) { going += std::abs((int)cells[4 * i] - last[4 * i]); c++; } if (c > 0) going /= c; }
        for (auto& s : sides) if (!s.q) { const size_t j = s.out - cells; if (!last[j + 3]) { dout[s.r] += std::abs((int)cells[j] - last[j]); cout[s.r]++; } }
    }
    // a stretch of a panel's rim that can't be seen just now (what's behind has its colour): a straight gap between two runs of rim counts as
    // rim. Only out in the picture (what's closed already needs no closing: such a line across a round panel cut it up, one between two lines
    // of text cut a strip out of theirs), and not where the rim turns a corner at both ends (two panels side by side, the picture between them)
    template <class E, class O> bool closeGaps(int nw, int nh, E edge, O outside) {
        std::vector<int> at; auto on = [&](int x, int y) { return x >= 0 && y >= 0 && x < nw && y < nh && edge(y * nw + x); };
        for (int v = 0; v < 2; v++) { const int L = v ? nw : nh, M = v ? nh : nw, st = v ? nw : 1;
            auto turns = [&](int l, int k) { for (int s = -1; s <= 1; s += 2) { int c = 0; for (int j = 1; j <= 4; j++) { bool e = false; for (int q = -1; q <= 1; q++) e = e || (v ? on(l + s * j, k + q) : on(k + q, l + s * j)); c += e; } if (c == 4) return true; } return false; };
            for (int l = 0; l < L; l++) { const int b0 = v ? l : l * nw; int run = 0, end = -1, len = 0;
                for (int k = 0; k < M; k++) { if (!edge(b0 + k * st)) { if (run) { end = k; len = run; } run = 0; continue; }
                    if (++run != 3 || end < 0 || len < 3 || k - 2 - end > kGap || (turns(l, end - 1) && turns(l, k - 2))) continue;
                    for (int g = end; g < k - 2; g++) if (outside(b0 + g * st)) at.push_back(b0 + g * st); } } }
        for (int i : at) gap[i] = 1; return !at.empty();
    }
    // a stretch of picture that only such lines close in (between the crosshair and a line of text under it) isn't a panel: most of a panel's
    // frame has been seen, or it was one before
    template <class G> void unframed(const uint8_t* cells, int nw, int nh, G ghost) {
        std::vector<int> g(reg.size(), 0), e(reg.size(), 0); std::vector<uint8_t> drop(reg.size(), 0); bool any = false;
        for (int y = 0; y < nh; y++) for (int x = 0; x < nw; x++) { const int i = y * nw + x, r = lab[i]; if (!r || r == 255 || gap[i]) continue; for (int d = 0; d < 4; d++) { const int X = x + (d == 0) - (d == 1), Y = y + (d == 2) - (d == 3); if (X < 0 || Y < 0 || X >= nw || Y >= nh) continue; const int j = Y * nw + X; if (gap[j] || ghost(j)) g[r]++; else if (lab[j] == 255) e[r]++; } }
        // (one it was before stays while what's inside still looks like the picture outside through it - better than like the picture itself. Its rim
        //  only remembered and nothing of it to be seen: the panel has gone. It stood there for up to two seconds, a box of its colour torn out of the blur)
        std::vector<int> yes(reg.size(), 0), no(reg.size(), 0); for (int y = 0; y < nh; y++) for (int x = 0; x < nw; x++) { const int i = y * nw + x, r = lab[i], q = old[i]; if (!r || r == 255 || !g[r] || g[r] * 3 <= e[r] * 2 || !q || q == 255 || q >= (int)was.size() || !was[q].known || was[q].plain() || cells[4 * i + 3]) continue; const Reg& p = was[q];
            for (int d = 0; d < 4; d++) for (int k = 1; k <= 6; k++) { const int X = x + k * ((d == 0) - (d == 1)), Y = y + k * ((d == 2) - (d == 3)); if (X < 0 || Y < 0 || X >= nw || Y >= nh) break; const int j = Y * nw + X; if (lab[j] == r || lab[j] == 255 || cells[4 * j + 3]) continue; if (lab[j]) break;
                float dp = 0, dn = 0; for (int c = 0; c < 3; c++) { const float in = cells[4 * i + c], out = cells[4 * j + c]; dp += p.a < IC_HUD_OPAQUE ? 0.f : std::fabs(in - p.a * out - p.b[c]); dn += std::fabs(in - out); } if (p.a < IC_HUD_OPAQUE) { if (dn > 24) yes[r]++; else no[r]++; } else if (dp + 6 < dn) yes[r]++; else no[r]++; break; } }
        for (size_t r = 1; r < reg.size(); r++) if (yes[r] >= 4 && yes[r] > 2 * no[r]) e[r] += 2 * g[r];
        for (size_t r = 1; r < reg.size(); r++) if (reg[r].area && g[r] * 3 > e[r] * 2) { drop[r] = 1; any = true; reg[r].area = 0; }
        if (any) for (int i = 0; i < nw * nh; i++) if (lab[i] && lab[i] != 255 && drop[lab[i]]) lab[i] = 0;
    }
    // ... but only to keep the outside out: a panel such a line ran across stays one
    void joinGaps(int nw, int nh) {
        std::vector<int> to(reg.size()); for (size_t r = 0; r < to.size(); r++) to[r] = (int)r; auto rt = [&](int r) { while (to[r] != r) r = to[r]; return r; };
        auto in = [&](int x, int y) { return x >= 0 && y >= 0 && x < nw && y < nh; };
        for (int i = 0; i < nw * nh; i++) if (gap[i]) for (int v = 0; v < 2; v++) { int s[2] = {0, 0}; for (int d = 0; d < 2; d++) { int x = i % nw, y = i / nw; do { v ? y += d ? 1 : -1 : x += d ? 1 : -1; } while (in(x, y) && gap[y * nw + x]); if (in(x, y) && lab[y * nw + x] != 255) s[d] = lab[y * nw + x]; }
            if (s[0] && s[1]) { const int a = rt(s[0]), b = rt(s[1]), m = std::min(a, b), M = std::max(a, b); if (m != M) { to[M] = m; reg[m].area += reg[M].area; reg[M].area = 0; } lab[i] = (uint8_t)m; } }
        for (int i = 0; i < nw * nh; i++) if (lab[i] && lab[i] != 255) lab[i] = (uint8_t)rt(lab[i]);
    }
    // a panel known a pair ago whose rim has come open: as long as what's inside still looks like the picture outside through it, it's there
    template <class E> void keepLost(const uint8_t* cells, int nw, int nh, E edge) {
        const int n = nw * nh; std::vector<int> out(was.size(), 0), all(was.size(), 0); for (int i = 0; i < n; i++) if (old[i] && old[i] != 255) { all[old[i]]++; if (!lab[i]) out[old[i]]++; }
        for (size_t q = 1; q < was.size(); q++) { const Reg& p = was[q]; if (!p.known || p.plain() || all[q] < 6 || out[q] * 10 < all[q] * 6 || (int)reg.size() > kMax) continue; int cn = 0, as = 0, no = 0;
            const int dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1};
            for (int y = 0; y < nh; y++) for (int x = 0; x < nw; x++) { const int i = y * nw + x; if (old[i] != q || cells[4 * i + 3]) continue; for (int d = 0; d < 4; d++) for (int k = 1; k <= 5; k++) { const int X = x + dx[d] * k, Y = y + dy[d] * k; if (X < 0 || Y < 0 || X >= nw || Y >= nh) break; const int j = Y * nw + X; if (old[j] == q) break; if (cells[4 * j + 3] || old[j] == 255) continue; cn++; as += std::fabs(cells[4 * i] - p.a * cells[4 * j] - p.b[0]) <= 6; no += std::abs((int)cells[4 * i] - cells[4 * j]) <= 6; break; } }
            if (cn < 6 || as * 2 < cn || as <= no) continue;
            Reg g; g.area = p.area; g.prev = (int)q; const uint8_t id = (uint8_t)reg.size(); for (int i = 0; i < n; i++) if (old[i] == q && !lab[i] && !edge(i)) lab[i] = id; reg.push_back(g); }
    }
    // more of the picture's changes inside than a panel this see-through would let in
    // small places closed in by the HUD that nothing is known about, or that no one panel explains (a row of the kill feed is solid at one end and
    // nearly clear in the middle: another panel every few pixels). Drawn as scenery they had the colours round them smeared across, in pieces: as recorded,
    // unless they look like the picture outside (between two icons, inside a crosshair)
    void pockets(const uint8_t* cells, int nw, int nh, int R) {
        const int most = std::max(4, nh * 12 / 270); std::vector<std::array<int, 4>> bx(R + 1, {nw, nh, -1, -1}); for (int y = 0; y < nh; y++) for (int x = 0; x < nw; x++) { const int r = lab[y * nw + x]; if (!r || r == 255) continue; auto& b = bx[r]; b[0] = std::min(b[0], x); b[1] = std::min(b[1], y); b[2] = std::max(b[2], x); b[3] = std::max(b[3], y); }
        for (int r = 1; r <= R; r++) { Reg& g = reg[r]; const auto b = bx[r]; if (!g.area || b[2] < 0) continue; if (g.prev) { g.beside = .9f * was[g.prev].beside; g.besideSame = .9f * was[g.prev].besideSame; }
            const int w = b[2] - b[0] + 1, h = b[3] - b[1] + 1; if (std::min(w, h) > most || w * h > 40 * most || !b[0] || !b[1] || b[2] == nw - 1 || b[3] == nh - 1) continue;
            if (g.known && (g.plain() || g.a < IC_HUD_OPAQUE || g.h.empty() || best(g.h).in >= .7f * g.w)) continue;
            // (closed in for the first time: only where the HUD had been already. The outline of a line that's about to come in is there a frame before it)
            if (!g.prev) { int k = 0; for (int y = b[1]; y <= b[3]; y++) for (int x = b[0]; x <= b[2]; x++) { const int i = y * nw + x; k += lab[i] == r && last.size() == (size_t)4 * nw * nh && (old[i] || last[4 * (size_t)i + 3]); } if (k * 10 < g.area * 6) continue; }
            const int dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1}, step = std::max(1, g.area / 40); int c = 0;
            for (int y = b[1]; y <= b[3]; y++) for (int x = b[0]; x <= b[2]; x++) { const int i = y * nw + x; if (lab[i] != r || c++ % step) continue;
                for (int d = 0; d < 4; d++) for (int k = 2; k <= most + 4; k++) { const int X = x + dx[d] * k, Y = y + dy[d] * k; if (X < 0 || Y < 0 || X >= nw || Y >= nh) break; const int j = Y * nw + X; if (lab[j] || cells[4 * j + 3]) continue;
                    const uint8_t *p = cells + 4 * i, *q = cells + 4 * j; g.beside++; g.besideSame += std::abs(p[0] - q[0]) <= 8 && std::abs(p[1] - q[1]) <= 4 && std::abs(p[2] - q[2]) <= 4; break; } }
            if (g.beside >= 6 && g.besideSame * 2 >= g.beside) continue;
            g.known = g.soft = true; g.a = 0; }
    }
    bool shows(int r, float a) const { return cin[r] >= 12 && cout[r] >= 6 && din[r] / cin[r] > 1.8 * a * dout[r] / cout[r] + 4; }
    // a panel's a and b. What was found stays exactly as it is while it does about as well as anything: a frame is taken apart and put
    // together with the same numbers as the ones it's blended with. Better numbers that fit what was seen before too are for the frames before
    // as well (fresh); a panel fading has its own in every frame
    void solve(int r) {
        // (what was taken for solid and now changes about as much as the picture outside isn't: a thin ring round the map, and all the picture in it stood sharp in the turn)
        Reg& g = reg[r]; const Reg* p = g.prev && was[g.prev].known && !was[g.prev].soft ? &was[g.prev] : nullptr; const auto& q = pts[r]; bool open = false;
        if (p && p->a < IC_HUD_OPAQUE && cin[r] >= 6 && din[r] > 4 * cin[r] && (cout[r] < 6 || din[r] * cout[r] > 0.3 * dout[r] * cin[r])) { p = nullptr; open = true; } const float n = (float)q.size();
        auto keep = [&](int miss) { g.known = true; g.miss = miss; g.a = p->a; for (int c = 0; c < 3; c++) g.b[c] = p->b[c]; };
        if (n < 6) { if (p) { keep(p->miss); g.h = p->h; g.w = p->w; } return; }
        std::vector<float> cur(kA * kB, 0.f); for (auto& s : q) for (int a = 0; a < kA; a++) cur[a * kB + bin(s.in[0] - (float)a / (kA - 1) * s.out[0])] += 1.f;
        const std::vector<float>* ph = g.prev && !open && !was[g.prev].h.empty() ? &was[g.prev].h : nullptr; g.h = cur; g.w = n; if (ph) { for (size_t i = 0; i < g.h.size(); i++) g.h[i] += 0.95f * (*ph)[i]; g.w += 0.95f * was[g.prev].w; }
        for (auto& s : q) { g.seenOut += s.out[0]; g.seenOut2 += s.out[0] * s.out[0]; g.seenOff += std::fabs(s.in[0] - s.out[0]); } if (ph) { const Reg& o = was[g.prev]; g.seenOut += .95f * o.seenOut; g.seenOut2 += .95f * o.seenOut2; g.seenOff += .95f * o.seenOff; }
        // (closed in for the first time it may as well be a thing on its way across, whose outline happens to close on this map for a frame: a
        //  player standing still in a turn lost half its body to what was behind it. A panel is there in the next frame too)
        if (!g.prev && !last.empty()) return;
        Fit f = best(g.h); bool fade = false;
        if (n >= 20 && ph) { const Fit c = best(cur); if (c.in >= 0.6f * n && at(cur, f.a, f.b) < 0.5f * c.in) { fade = true; f = c; g.h = cur; g.w = n; } }   // not what it was: fading in or out, another colour
        // the picture right outside changes, the inside doesn't: nothing of what's behind shows through (something held still in front of a
        // turn) - unless it did, and what's behind is just plain
        const bool still = cin[r] >= 6 && cout[r] >= 6 && dout[r] >= 4 * cout[r] && din[r] / cin[r] - 0.7 < 0.1 * dout[r] / cout[r], thru = p && !p->plain() && p->a >= IC_HUD_OPAQUE;
        // (from edge to edge it takes a bar of one colour: above a banner that ran across the picture the view stood still for a frame, and the whole top of the picture stood sharp in the turn before)
        const bool bar = !across[r] || tone2[r] / cin[r] - tone[r] / cin[r] * (tone[r] / cin[r]) < 36;
        if (still && bar && !(thru && score(g.h, p->a, p->b[0]) >= 0.6f * f.in)) { g.known = true; g.a = 0; g.fresh = p && !p->plain() && p->a > 0; return; }
        if (across[r]) { g.known = true; return; }                                                                    // (black bars above and below a film are solid: that was just now)
        if (f.in < 0.4f * g.w) { if (p && p->miss < 12) keep(p->miss + 1); return; }                             // nothing gathers: nothing like a panel, or something in the way
        const float same = at(g.h, kA - 1, 0.f); if (p && !p->plain() && score(g.h, p->a, p->b[0]) >= std::max(0.7f * f.in, 0.95f * same)) { keep(0); return; }
        if (same >= 0.9f * f.in) { g.known = true; return; }                                         // nothing there but the frame: the picture as it is
        // (a wall of one colour behind it all the time, and the inside nearly that colour too: any panel would fit, and so would none. The middle one was taken - half
        //  see-through, round what lies between the map and its ring - and when the sky came by it stood in the blur as it was recorded)
        if (!p || p->plain()) { const float m = g.seenOut / g.w, sd = std::sqrt(std::max(0.f, g.seenOut2 / g.w - m * m)); if (sd < 8.f && g.seenOff / g.w < 12.f) return; }
        // (what shows through changes as much as the picture outside does, times a: an inside that changes far more isn't behind such a panel, whatever the votes say)
        if (shows(r, (float)f.a / (kA - 1))) return;
        g.known = true; g.a = (float)f.a / (kA - 1); g.b[0] = f.b;
        for (int c = 1; c < 3; c++) { std::vector<float> d; for (auto& s : q) if (std::fabs(s.in[0] - g.a * s.out[0] - f.b) <= 6) d.push_back(s.in[c] - g.a * s.out[c]); if (d.empty()) for (auto& s : q) d.push_back(s.in[c] - g.a * s.out[c]); std::nth_element(d.begin(), d.begin() + d.size() / 2, d.end()); g.b[c] = d[d.size() / 2]; }
        g.fresh = p && !fade && ph && score(*ph, g.a, g.b[0]) >= 0.8f * best(*ph).in;
    }
    // for a frame from before a panel was known: this map, with the frame's own a and b wherever it had them (unless there are better ones now). It had them for
    // that panel, that is: for most of it - a small one lying in a big one's place told the big one what it is, and all the picture above a banner was a panel
    void blend(const std::vector<uint8_t>& now, std::vector<uint8_t>& mine, int W, int H) const {
        const int n = ic_ovl_b4w(W) * ic_ovl_b4h(H); if (mine.size() != now.size()) { mine = now; return; }
        std::vector<int> hit(256 * 256, 0), all(256, 0); for (int i = 0; i < n; i++) all[now[i]]++; for (int i = 0; i < n; i++) if (now[i] && now[i] != 255 && mine[i] && mine[i] != 255) hit[now[i] * 256 + mine[i]]++;
        std::vector<uint8_t> o = now; float* t = (float*)(o.data() + ic_al16(n)); const float* m = (const float*)(mine.data() + ic_al16(n));
        for (int r = 1; r < (int)was.size(); r++) { if (was[r].soft) { t[4 * r] = 1.f; t[4 * r + 1] = t[4 * r + 2] = t[4 * r + 3] = 0.f; } if (was[r].fresh) continue; int b = 0;   // (soft: taken for solid in its own frame alone)
            for (int q = 1; q < 255; q++) if (hit[r * 256 + q] > hit[r * 256 + b]) b = q; if (b && hit[r * 256 + b] * 2 > all[r] && !(m[4 * b] == 1.f && m[4 * b + 1] == 0.f && m[4 * b + 2] == 0.f && m[4 * b + 3] == 0.f)) memcpy(t + 4 * r, m + 4 * b, 16); }
        mine.swap(o);
    }
};
