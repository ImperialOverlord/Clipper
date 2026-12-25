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
    struct Reg { int area = 0, prev = 0, miss = 0, seen = 0, dx = 0, dy = 0; bool known = false, fresh = false; float a = 1, b[3] = {0, 0, 0}, w = 0; std::vector<float> h; bool plain() const { return a == 1 && b[0] == 0 && b[1] == 0 && b[2] == 0; } };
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
    // cells: 4 bytes per 4x4 pixels {Y, U, V, edge pixels}. Fills out (the map and the table the kernels read); false: no panels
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
            joinGaps(nw, nh); keepLost(cells, nw, nh, edge); unframed(nw, nh);
            // the same panels as before: whichever covered most of the same place
            const int R = (int)reg.size() - 1; std::vector<int> hit((size_t)(R + 1) * was.size(), 0); for (int i = 0; i < n; i++) if (lab[i] && lab[i] != 255 && old[i] && old[i] != 255) hit[(size_t)lab[i] * was.size() + old[i]]++;
            for (int r = 1; r <= R; r++) if (!reg[r].prev) { int b = 0, bh = 0; for (size_t q = 1; q < was.size(); q++) if (hit[(size_t)r * was.size() + q] > bh) { bh = hit[(size_t)r * was.size() + q]; b = (int)q; } if (b && bh * 10 >= reg[r].area * 6 && bh * 10 >= was[b].area * 6) reg[r].prev = b; }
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
            for (int it = 0; it < 3; it++) for (int r = 1; r <= R; r++) if (!reg[r].known) { int cnt[256] = {0}; double d[3] = {}; int bq = 0; for (auto& s : sides) if (s.r == r && s.q && reg[s.q].known && ++cnt[s.q] > cnt[bq]) bq = s.q; if (!bq || cnt[bq] < 3) continue;
                for (auto& s : sides) if (s.r == r && s.q == bq) for (int c = 0; c < 3; c++) d[c] += (double)s.in[c] - s.out[c]; Reg& g = reg[r]; g.known = true; g.fresh = reg[bq].fresh; g.a = reg[bq].a; for (int c = 0; c < 3; c++) { const double m = d[c] / cnt[bq]; g.b[c] = reg[bq].b[c] + (float)(std::fabs(m) > 4 ? m : 0); } }
            // whatever else is closed in and holds still while the picture moves is as good as solid (a row of the kill feed between two others)
            for (int r = 1; r <= R; r++) if (!reg[r].known && cin[r] >= 3 && din[r] <= 2.5 * cin[r]) { reg[r].known = true; reg[r].a = 0; }
            { std::vector<int> late(R + 1, 0); for (int i = 0; i < n; i++) { const int r = lab[i]; if (!r || r == 255 || !reg[r].known || reg[r].plain()) continue; late[r] += tick - knownAt[i] > kLate; knownAt[i] = tick; }
              for (int r = 1; r <= R; r++) if (reg[r].known && !reg[r].plain() && reg[r].area >= 12 && (reg[r].fresh || late[r] * 2 > reg[r].area)) news = true; }
        }
        last.assign(cells, cells + 4 * (size_t)n); tab.assign(256 * 4, 0.f);
        for (int r = 0; r < 256; r++) { float* t = &tab[4 * r]; t[0] = 1.f; if (r > 0 && r < (int)reg.size() && reg[r].known && !reg[r].plain()) { const Reg& g = reg[r]; t[0] = g.a < IC_HUD_OPAQUE ? 0.f : g.a; t[1] = g.b[0]; t[2] = g.b[1]; t[3] = g.b[2]; found++; } }
        old = lab; was = reg; out.resize((size_t)ic_hud_reg_bytes(W, H)); memcpy(out.data(), lab.data(), n); memcpy(out.data() + ic_al16(n), tab.data(), 256 * 16); return found > 0;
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
    std::vector<double> din, cin, dout, cout;
    void still(const uint8_t* cells) {
        const size_t R = reg.size(); din.assign(R, 0); cin.assign(R, 0); dout.assign(R, 0); cout.assign(R, 0); const int n = w4 * h4; if (last.size() != (size_t)4 * n) return;
        for (int i = 0; i < n; i++) if (lab[i] && lab[i] != 255 && !cells[4 * i + 3] && !last[4 * i + 3]) { din[lab[i]] += std::abs((int)cells[4 * i] - last[4 * i]); cin[lab[i]]++; }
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
    void unframed(int nw, int nh) {
        std::vector<int> g(reg.size(), 0), e(reg.size(), 0); std::vector<uint8_t> drop(reg.size(), 0); bool any = false;
        for (int y = 0; y < nh; y++) for (int x = 0; x < nw; x++) { const int i = y * nw + x, r = lab[i]; if (!r || r == 255 || gap[i]) continue; for (int d = 0; d < 4; d++) { const int X = x + (d == 0) - (d == 1), Y = y + (d == 2) - (d == 3); if (X < 0 || Y < 0 || X >= nw || Y >= nh) continue; const int j = Y * nw + X; if (gap[j]) g[r]++; else if (lab[j] == 255) e[r]++; } }
        for (int i = 0; i < nw * nh; i++) { const int r = lab[i], q = old[i]; if (r && r != 255 && q && q != 255 && q < (int)was.size() && was[q].known) e[r] += g[r] ? 1 : 0; }   // (seen before: every cell speaks for it)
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
    // a panel's a and b. What was found stays exactly as it is while it does about as well as anything: a frame is taken apart and put
    // together with the same numbers as the ones it's blended with. Better numbers that fit what was seen before too are for the frames before
    // as well (fresh); a panel fading has its own in every frame
    void solve(int r) {
        Reg& g = reg[r]; const Reg* p = g.prev && was[g.prev].known ? &was[g.prev] : nullptr; const auto& q = pts[r]; const float n = (float)q.size();
        auto keep = [&](int miss) { g.known = true; g.miss = miss; g.a = p->a; for (int c = 0; c < 3; c++) g.b[c] = p->b[c]; };
        if (n < 6) { if (p) { keep(p->miss); g.h = p->h; g.w = p->w; } return; }
        std::vector<float> cur(kA * kB, 0.f); for (auto& s : q) for (int a = 0; a < kA; a++) cur[a * kB + bin(s.in[0] - (float)a / (kA - 1) * s.out[0])] += 1.f;
        const std::vector<float>* ph = g.prev && !was[g.prev].h.empty() ? &was[g.prev].h : nullptr; g.h = cur; g.w = n; if (ph) { for (size_t i = 0; i < g.h.size(); i++) g.h[i] += 0.95f * (*ph)[i]; g.w += 0.95f * was[g.prev].w; }
        // (closed in for the first time it may as well be a thing on its way across, whose outline happens to close on this map for a frame: a
        //  player standing still in a turn lost half its body to what was behind it. A panel is there in the next frame too)
        if (!g.prev && !last.empty()) return;
        Fit f = best(g.h); bool fade = false;
        if (n >= 20 && ph) { const Fit c = best(cur); if (c.in >= 0.6f * n && at(cur, f.a, f.b) < 0.5f * c.in) { fade = true; f = c; g.h = cur; g.w = n; } }   // not what it was: fading in or out, another colour
        // the picture right outside changes, the inside doesn't: nothing of what's behind shows through (something held still in front of a
        // turn) - unless it did, and what's behind is just plain
        const bool still = cin[r] >= 6 && cout[r] >= 6 && dout[r] >= 4 * cout[r] && din[r] / cin[r] - 0.7 < 0.1 * dout[r] / cout[r], thru = p && !p->plain() && p->a >= IC_HUD_OPAQUE;
        if (still && !(thru && score(g.h, p->a, p->b[0]) >= 0.6f * f.in)) { g.known = true; g.a = 0; g.fresh = p && !p->plain() && p->a > 0; return; }
        if (f.in < 0.4f * g.w) { if (p && p->miss < 12) keep(p->miss + 1); return; }                             // nothing gathers: nothing like a panel, or something in the way
        if (p && !p->plain() && score(g.h, p->a, p->b[0]) >= 0.7f * f.in) { keep(0); return; }
        g.known = true; if (at(g.h, kA - 1, 0.f) >= 0.9f * f.in) return;                                         // nothing there but the frame: the picture as it is
        g.a = (float)f.a / (kA - 1); g.b[0] = f.b;
        for (int c = 1; c < 3; c++) { std::vector<float> d; for (auto& s : q) if (std::fabs(s.in[0] - g.a * s.out[0] - f.b) <= 6) d.push_back(s.in[c] - g.a * s.out[c]); if (d.empty()) for (auto& s : q) d.push_back(s.in[c] - g.a * s.out[c]); std::nth_element(d.begin(), d.begin() + d.size() / 2, d.end()); g.b[c] = d[d.size() / 2]; }
        g.fresh = p && !fade && ph && score(*ph, g.a, g.b[0]) >= 0.8f * best(*ph).in;
    }
    // for a frame from before a panel was known: this map, with the frame's own a and b wherever it had them (unless there are better ones now)
    void blend(const std::vector<uint8_t>& now, std::vector<uint8_t>& mine, int W, int H) const {
        const int n = ic_ovl_b4w(W) * ic_ovl_b4h(H); if (mine.size() != now.size()) { mine = now; return; }
        std::vector<int> hit(256 * 256, 0); for (int i = 0; i < n; i++) if (now[i] && now[i] != 255 && mine[i] && mine[i] != 255) hit[now[i] * 256 + mine[i]]++;
        std::vector<uint8_t> o = now; float* t = (float*)(o.data() + ic_al16(n)); const float* m = (const float*)(mine.data() + ic_al16(n));
        for (int r = 1; r < (int)was.size(); r++) { if (was[r].fresh) continue; int b = 0; for (int q = 1; q < 255; q++) if (hit[r * 256 + q] > hit[r * 256 + b]) b = q; if (b && !(m[4 * b] == 1.f && m[4 * b + 1] == 0.f && m[4 * b + 2] == 0.f && m[4 * b + 3] == 0.f)) memcpy(t + 4 * r, m + 4 * b, 16); }
        mine.swap(o);
    }
};
