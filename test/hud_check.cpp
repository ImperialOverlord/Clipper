// The HUD of a blurred real clip, scored on its own: nobody knows what the true blur of a recording is, but this much is certain whatever the
// game, and none of it is taken from the blur engine:
//   held    what stands still in the recording while the picture round it moves (the HUD) comes out exactly as recorded      -> dB, wrong pixels
//   stray   no pixel is brighter or darker than anything the recording had within reach of it during the exposure            -> pixels
//   off     where the two recorded frames beside it agree on what a blur along the picture's motion looks like, that's what it looks like,
//           colour too (a panel's or an icon's shape left where none is any more)                                              -> pixels
//   sharp   a picture that moved L pixels has no step in the blur steeper than its contrast / L (stray blocks, torn pieces)    -> pixels
// Counted only round the HUD (within 40 px of it, and where any stood in the last half second), worst frames first: a whole picture's average hides all of it.
//   g++ -O3 -march=native -std=c++17 test/hud_check.cpp -o hud_check -lpthread
//   hud_check src.nv12 src.pts out.nv12 out.nv12.txt W H <out fps> [shift=0 (output frame 0 is at this source time)] [from=0] [map=prefix] [v=1] [all=1: the whole picture]
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <map>
#include <thread>
#include <vector>
typedef std::vector<uint8_t> Im; static int W, H;
template <class F> static void par(int n, F f) { std::vector<std::thread> t; const int k = std::max(1u, std::thread::hardware_concurrency()); for (int i = 0; i < k; i++) t.emplace_back([=] { for (int y = n * i / k; y < n * (i + 1) / k; y++) f(y); }); for (auto& x : t) x.join(); }
struct Vid { FILE* f; size_t fb; std::map<int, Im> c; std::map<int, Im> q; int n;
    Vid(const char* p) { f = fopen(p, "rb"); if (!f) { printf("no %s\n", p); exit(2); } fb = (size_t)W * H * 3 / 2; fseeko(f, 0, SEEK_END); n = (int)(ftello(f) / (off_t)fb); }
    const Im& at(int i) { i = std::max(0, std::min(n - 1, i)); auto it = c.find(i); if (it != c.end()) return it->second; if (c.size() > 40) c.erase(c.begin()); Im& m = c[i]; m.resize((size_t)W * H); fseeko(f, (off_t)fb * i, SEEK_SET); if (fread(m.data(), 1, m.size(), f) != m.size()) exit(3); return m; }
    std::map<int, Im> cc; const Im& uv(int i) { i = std::max(0, std::min(n - 1, i)); auto it = cc.find(i); if (it != cc.end()) return it->second; if (cc.size() > 12) cc.erase(cc.begin()); Im& m = cc[i]; m.resize((size_t)W * H / 2); fseeko(f, (off_t)fb * i + (off_t)W * H, SEEK_SET); if (fread(m.data(), 1, m.size(), f) != m.size()) exit(3); return m; }
    const Im& small(int i) { i = std::max(0, std::min(n - 1, i)); auto it = q.find(i); if (it != q.end()) return it->second; const Im& a = at(i); if (q.size() > 60) q.erase(q.begin()); Im& m = q[i]; const int w = W / 4, h = H / 4; m.resize((size_t)w * h);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { int s = 0; for (int k = 0; k < 16; k++) s += a[(size_t)(4 * y + k / 4) * W + 4 * x + k % 4]; m[(size_t)y * w + x] = (uint8_t)(s / 16); } return m; } };
struct V2 { float x, y, e; };
static const int TW = 8, TH = 5;
// how far the picture went between two frames, per tile (px), at a quarter of the size; what's the same in both isn't asked
static std::vector<V2> flow(Vid& s, int a, int b) { std::vector<V2> o(TW * TH); if (a == b) return o; const Im &A = s.small(a), &B = s.small(b); const int w = W / 4, h = H / 4;
    par(TW * TH, [&](int t) { const int x0 = w * (t % TW) / TW, x1 = w * (t % TW + 1) / TW, y0 = h * (t / TW) / TH, y1 = h * (t / TW + 1) / TH; std::vector<int> at; int mv = 0; for (int y = y0; y < y1; y += 2) for (int x = x0; x < x1; x += 2) { const int d = std::abs(A[(size_t)y * w + x] - B[(size_t)y * w + x]); if (d > 3) { at.push_back(y * w + x); mv++; } }
        if (mv < 40) return; const int st = std::max<int>(1, (int)at.size() / 300); auto cost = [&](int vx, int vy) { double e = 0; int n = 0; for (size_t i = 0; i < at.size(); i += st) { const int x = at[i] % w - vx, y = at[i] / w - vy; if (x < 0 || y < 0 || x >= w || y >= h) continue; e += std::min(40, std::abs(A[(size_t)y * w + x] - B[at[i]])); n++; } return n * st * 2 >= (int)at.size() ? e / n : 1e9; };
        double be = 1e9; int bx = 0, by = 0; for (int vy = -30; vy <= 30; vy += 2) for (int vx = -70; vx <= 70; vx += 2) { const double e = cost(vx, vy) + .01 * (std::abs(vx) + std::abs(vy)); if (e < be) { be = e; bx = vx; by = vy; } }
        const int cx = bx, cy = by; for (int vy = cy - 1; vy <= cy + 1; vy++) for (int vx = cx - 1; vx <= cx + 1; vx++) { const double e = cost(vx, vy) + .01 * (std::abs(vx) + std::abs(vy)); if (e < be) { be = e; bx = vx; by = vy; } }
        o[t] = {4.f * bx, 4.f * by, (float)be}; }); return o; }
static void boxMM(const Im& a, const Im& skip, int rx, int ry, Im& lo, Im& hi) {   // min and max over a box, leaving out what's marked
    Im l((size_t)W * H), g((size_t)W * H); lo.resize(l.size()); hi.resize(l.size());
    auto run = [](const uint8_t* s, int n, int st, int r, uint8_t* d, bool mx) { std::vector<int> q(n); int h = 0, t = 0, k = 0; for (int i = 0; i < n; i++) { for (; k < n && k <= i + r; k++) { const int v = s[(size_t)k * st]; while (t > h && (mx ? s[(size_t)q[t - 1] * st] <= v : s[(size_t)q[t - 1] * st] >= v)) t--; q[t++] = k; } while (q[h] < i - r) h++; d[(size_t)i * st] = s[(size_t)q[h] * st]; } };
    Im A(l.size()), B(l.size()); for (size_t i = 0; i < l.size(); i++) { A[i] = skip[i] ? 255 : a[i]; B[i] = skip[i] ? 0 : a[i]; }
    par(H, [&](int y) { run(&A[(size_t)y * W], W, 1, rx, &l[(size_t)y * W], false); run(&B[(size_t)y * W], W, 1, rx, &g[(size_t)y * W], true); });
    par(W, [&](int x) { run(&l[x], H, W, ry, &lo[x], false); run(&g[x], H, W, ry, &hi[x], true); }); }
static void grow(Im& m, int r) { Im z(m.size(), 0), lo, hi; boxMM(m, z, r, r, lo, hi); m.swap(hi); }
int main(int c, char** v) {
    if (c < 8) return 2; W = atoi(v[5]); H = atoi(v[6]); const double out = atof(v[7]); std::map<std::string, std::string> o; for (int i = 8; i < c; i++) { const char* e = strchr(v[i], '='); if (e) o[std::string(v[i], (size_t)(e - v[i]))] = e + 1; } auto num = [&](const char* n, double d) { auto it = o.find(n); return it == o.end() ? d : atof(it->second.c_str()); };
    Vid S(v[1]), O(v[3]); std::vector<double> ts, to; { FILE* f = fopen(v[2], "r"); double x; while (f && fscanf(f, "%lf", &x) == 1) ts.push_back(x); f = fopen(v[4], "r"); int i; while (f && fscanf(f, "%d %lf", &i, &x) == 2) to.push_back(x); } const double t0 = ts.empty() ? 0 : ts[0]; for (auto& t : ts) t -= t0; if ((int)ts.size() > S.n) ts.resize(S.n);
    const int N = std::min<int>(O.n, (int)to.size()); auto near = [&](double t) { int b = (int)(std::lower_bound(ts.begin(), ts.end(), t) - ts.begin()); if (b > 0 && (b == (int)ts.size() || t - ts[b - 1] <= ts[b] - t)) b--; return b; };
    const size_t n = (size_t)W * H; struct Fr { int k; double db; long wrong, stray, sharp, off, held; double worst() const { return (double)wrong + stray + sharp + off; } }; std::vector<Fr> fr; std::vector<int> lately(n, -1000); double se = 0, sn = 0; const double step = std::max(1 / out, 1 / 61.0);
    const bool all = num("all", 0) > 0; const int from = (int)num("from", 0);
    for (int k = 0; k < N; k++) { const double tc = to[k] + num("shift", 0); if (tc > ts.back() - 2.2 * step) break;
        int j[5]; for (int i = 0; i < 5; i++) j[i] = near(tc + (i - 2) * step); if (tc < 2 * step) for (int i = 0; i < 2; i++) j[i] = j[2];
        auto f1 = flow(S, j[1], j[2]), f2 = flow(S, j[2], j[3]), f0 = flow(S, j[0], j[1]), f3 = flow(S, j[3], j[4]);
        // held: the same in all five, and no part of a moving picture
        Im held(n, 0); { const Im* a[5]; for (int i = 0; i < 5; i++) a[i] = &S.at(j[i]); const Im &m = *a[2];
            par(H, [&](int y) { if (y < 3 || y >= H - 3) return; for (int x = 3; x < W - 3; x++) { const size_t p = (size_t)y * W + x; int lo = 255, hi = 0; for (int i = 0; i < 5; i++) { const int q = (*a[i])[p]; lo = std::min(lo, q); hi = std::max(hi, q); } if (hi - lo > 6) continue;
                int l5 = 255, h5 = 0; for (int q = 0; q < 9; q++) { const int z = m[p + (q % 3 - 1) * 2 + (ptrdiff_t)(q / 3 - 1) * 2 * W]; l5 = std::min(l5, z); h5 = std::max(h5, z); } if (h5 - l5 < 24) continue;
                const int t = std::min(TH - 1, y * TH / H) * TW + std::min(TW - 1, x * TW / W); int no = 0; const std::vector<V2>* f[4] = {&f0, &f1, &f2, &f3}; for (int i = 0; i < 4; i++) { const V2& u = (*f[i])[t]; if (std::fabs(u.x) + std::fabs(u.y) < 4) continue; int e = 0; for (int q = 0; q < 9; q++) { const int X = std::min(W - 1, std::max(0, x + (q % 3 - 1) - (int)u.x)), Y = std::min(H - 1, std::max(0, y + (q / 3 - 1) - (int)u.y)); e += std::abs((*a[i])[(size_t)Y * W + X] - (*a[i + 1])[p + q % 3 - 1 + (ptrdiff_t)(q / 3 - 1) * W]); } no += e > 9 * 12; } if (no >= 2) held[p] = 1; } });
            Im h2 = held; par(H - 2, [&](int y) { y++; for (int x = 1; x < W - 1; x++) { const size_t p = (size_t)y * W + x; if (!h2[p]) continue; int c = 0; for (int q = 0; q < 9; q++) c += h2[p + q % 3 - 1 + (ptrdiff_t)(q / 3 - 1) * W]; if (c < 4) held[p] = 0; } }); }
        long nh = 0; for (size_t p = 0; p < n; p++) if (held[p]) { nh++; lately[p] = k; }
        if (k < from) continue;
        Im zone(n, 0); for (size_t p = 0; p < n; p++) zone[p] = k - lately[p] <= out * .5; if (all) std::fill(zone.begin(), zone.end(), 1); else grow(zone, 40);
        // (what was held a moment ago or will be soon counts as HUD too when it comes to what's near it: a row sliding)
        Im hz = held; grow(hz, 4); Im hud(n, 0); for (size_t p = 0; p < n; p++) hud[p] = k - lately[p] <= 2; grow(hud, 5);
        const Im& R = O.at(k); const Im& M = S.at(j[2]); Fr q = {k, 99, 0, 0, 0, 0, nh}; double e = 0;
        // held pixels: as recorded, whichever of the frames in the exposure
        std::vector<int> ex; for (int i = near(tc - .5 / out); i <= near(tc + .5 / out); i++) ex.push_back(i); if (ex.size() > 7) { std::vector<int> z; for (int i = 0; i < 7; i++) z.push_back(ex[i * (ex.size() - 1) / 6]); ex = z; }
        Im bad(n, 0); for (size_t p = 0; p < n; p++) if (held[p]) { const int d = std::abs(R[p] - M[p]); e += d * d; if (d > 14) { q.wrong++; bad[p] = 1; } } if (nh) { q.db = 10 * std::log10(65025. * nh / std::max(1e-6, e)); se += e; sn += nh; }
        // reach: how far anything goes during the exposure; the range of what the recording had there
        float mx = 0, my = 0; std::vector<V2> L(TW * TH); for (int t = 0; t < TW * TH; t++) { const float g = (float)std::max(1., 1 / (out * step)); L[t].x = .5f * (f1[t].x + f2[t].x) * g; L[t].y = .5f * (f1[t].y + f2[t].y) * g; L[t].e = std::max(f1[t].e, f2[t].e); mx = std::max({mx, std::fabs(f1[t].x), std::fabs(f2[t].x)}); my = std::max({my, std::fabs(f1[t].y), std::fabs(f2[t].y)}); }
        Im lo(n, 255), hi(n, 0), a, b; const int rx = std::min(200, 4 + (int)(1.2f * mx)), ry = std::min(120, 4 + (int)(1.2f * my + .1f * mx)); ex.push_back(j[1]); ex.push_back(j[3]);
        for (int i : ex) { boxMM(S.at(i), hud, rx, ry, a, b); for (size_t p = 0; p < n; p++) { lo[p] = std::min(lo[p], a[p]); hi[p] = std::max(hi[p], b[p]); } }
        for (int y = 2; y < H - 2; y++) for (int x = 2; x < W - 2; x++) { const size_t p = (size_t)y * W + x; if (!zone[p] || hud[p]) continue;
            // (see-through panels are neither held nor plain picture: what the recording has at that very spot is always allowed)
            int l0 = lo[p], h0 = hi[p]; for (int i : ex) { const Im& s = S.at(i); for (int z = 0; z < 9; z++) { const int g = s[p + z % 3 - 1 + (ptrdiff_t)(z / 3 - 1) * W]; l0 = std::min(l0, g); h0 = std::max(h0, g); } }
            if (R[p] > h0 + 10 || R[p] < l0 - 10) { q.stray++; bad[p] = 2; continue; }
            const V2& u = L[std::min(TH - 1, y * TH / H) * TW + std::min(TW - 1, x * TW / W)]; const float len = std::hypot(u.x, u.y); if (len < 20 || u.e > 12) continue;
            const float dx = u.x / len, dy = u.y / len; const int X = (int)std::lround(x + 2 * dx), Y = (int)std::lround(y + 2 * dy); if (X < 0 || Y < 0 || X >= W || Y >= H) continue; const size_t p2 = (size_t)Y * W + X; if (hud[p2]) continue;
            // (and nothing in the recording that stays there explains the step: a panel's border)
            const int d = std::abs(R[p] - R[p2]); if (d <= 12 + 2 * 2.5f * std::max(40, h0 - l0) / len) continue; bool own = false; for (size_t i = 0; i + 1 < ex.size() && !own; i++) { const Im &s = S.at(ex[i]), &s2 = S.at(ex[i + 1]); const int g1 = R[p] - R[p2], g2 = s[p] - s[p2], g3 = s2[p] - s2[p2]; own = g1 * g2 > 0 && g1 * g3 > 0 && std::abs(g2) * 2 > d && std::abs(g3) * 2 > d; } if (own) continue; q.sharp++; bad[p] = 3; }
        // along the motion (bilinear between the tiles; a tile that found nothing takes its neighbours')
        // the whole picture's way: a smooth field (x, y, xx, xy, yy) through the tiles that found theirs, those off it left out. (A tile whose
        // picture came in from outside has nothing to find; the turn is the same for it)
        struct Way { double c[2][6]; bool ok; };
        auto even = [&](const std::vector<V2>& f) { Way w{}; std::vector<char> in(TW * TH); int n = 0; for (int t = 0; t < TW * TH; t++) { in[t] = f[t].e <= 9 && (f[t].x != 0 || f[t].y != 0); n += in[t]; } if (n < 10) return w;
            { std::vector<float> X, Y; for (int t = 0; t < TW * TH; t++) if (in[t]) { X.push_back(f[t].x); Y.push_back(f[t].y); } std::nth_element(X.begin(), X.begin() + X.size() / 2, X.end()); std::nth_element(Y.begin(), Y.begin() + Y.size() / 2, Y.end()); const float mx = X[X.size() / 2], my = Y[Y.size() / 2]; for (int t = 0; t < TW * TH; t++) if (std::hypot(f[t].x - mx, f[t].y - my) > 60 + .6 * std::hypot(mx, my)) in[t] = 0; }
            for (int it = 0; it < 5; it++) { n = 0; double M[6][8] = {}; for (int t = 0; t < TW * TH; t++) if (in[t]) { n++; const double x = (t % TW + .5) / TW - .5, y = (t / TW + .5) / TH - .5, p[6] = {1, x, y, x * x, x * y, y * y}; for (int i = 0; i < 6; i++) { for (int j = 0; j < 6; j++) M[i][j] += p[i] * p[j]; M[i][6] += p[i] * f[t].x; M[i][7] += p[i] * f[t].y; } } if (n < 9) return w;
                for (int i = 0; i < 6; i++) M[i][i] += 1e-3; for (int i = 0; i < 6; i++) for (int j = 0; j < 6; j++) if (j != i) { const double m = M[j][i] / M[i][i]; for (int k = i; k < 8; k++) M[j][k] -= m * M[i][k]; } for (int i = 0; i < 6; i++) { w.c[0][i] = M[i][6] / M[i][i]; w.c[1][i] = M[i][7] / M[i][i]; }
                bool ch = false; for (int t = 0; t < TW * TH; t++) { const double x = (t % TW + .5) / TW - .5, y = (t / TW + .5) / TH - .5, p[6] = {1, x, y, x * x, x * y, y * y}; double u = 0, v = 0; for (int i = 0; i < 6; i++) { u += w.c[0][i] * p[i]; v += w.c[1][i] * p[i]; } const char q = f[t].e <= 9 && (f[t].x != 0 || f[t].y != 0) && std::hypot(u - f[t].x, v - f[t].y) <= 10; ch = ch || q != in[t]; in[t] = q; } if (!ch) break; }
            w.ok = n >= 9; return w; };
        const auto g1 = even(f1), g2 = even(f2); auto mv = [](const Way& g, float X, float Y) { const double x = X / W - .5, y = Y / H - .5, p[6] = {1, x, y, x * x, x * y, y * y}; V2 r = {0, 0, g.ok ? 0.f : 99.f}; for (int i = 0; i < 6; i++) { r.x += (float)(g.c[0][i] * p[i]); r.y += (float)(g.c[1][i] * p[i]); } return r; };
        { const float g = (float)std::max(1., 1 / (out * step)) * .5f; const Im &S1 = S.at(j[1]), &S2 = S.at(j[2]), &S3 = S.at(j[3]), &C1 = S.uv(j[1]), &C2 = S.uv(j[2]), &C3 = S.uv(j[3]), &OC = O.uv(k); std::vector<long> cnt(H, 0);
          par(H - 2, [&](int y) { y++; for (int x = 1; x < W - 1; x++) { const size_t p = (size_t)y * W + x; if (!zone[p] || hud[p] || bad[p]) continue; const V2 a = mv(g1, x, y), b = mv(g2, x, y); if (a.e > 0 || b.e > 0) continue; const float len = std::hypot(a.x + b.x, a.y + b.y) * g; if (len < 12) continue;
            // (what moves otherwise - the weapon, somebody - isn't asked: the spot in the recording has to have come and gone with the picture)
            { int e1 = 0, e2 = 0, m = 0; for (int i = 0; i < 25; i++) { const int X = std::min(W - 1, std::max(0, x + 2 * (i % 5 - 2))), Y = std::min(H - 1, std::max(0, y + 2 * (i / 5 - 2))); const int Xa = X - (int)std::lround(a.x), Ya = Y - (int)std::lround(a.y), Xb = X + (int)std::lround(b.x), Yb = Y + (int)std::lround(b.y); if (std::min({Xa, Ya, Xb, Yb}) < 0 || std::max(Xa, Xb) >= W || std::max(Ya, Yb) >= H) continue; const int q = S2[(size_t)Y * W + X]; e1 += std::abs(q - S1[(size_t)Ya * W + Xa]); e2 += std::abs(q - S3[(size_t)Yb * W + Xb]); m++; } if (m < 13 || std::min(e1, e2) > 7 * m) continue; }
            float A[3] = {}, B[3] = {}, na = 0, nb = 0; const int K = 24; for (int i = 0; i < K; i++) { const double tm = tc + ((i + .5) / K - .5) / out - ts[j[2]]; const float s = (float)(tm < 0 ? tm / std::max(1e-3, ts[j[2]] - ts[j[1]]) : tm / std::max(1e-3, ts[j[3]] - ts[j[2]])); const V2& u = s < 0 ? a : b; auto get = [&](const Im& Y, const Im& C, float t, float* o, float& w) { const int X = (int)std::lround(x - t * u.x), Z = (int)std::lround(y - t * u.y); if (X < 0 || Z < 0 || X >= W || Z >= H || hud[(size_t)Z * W + X]) return; o[0] += Y[(size_t)Z * W + X]; const size_t c = (size_t)(Z / 2) * W + (X & ~1); o[1] += C[c]; o[2] += C[c + 1]; w++; };
                get(S2, C2, s, A, na); if (s < 0) get(S1, C1, s + 1, B, nb); else get(S3, C3, s - 1, B, nb); }
            if (na < .7f * K) continue; const bool two = nb >= .7f * K;   // (at the side the picture comes in from, the frames beside it haven't got it)
            const size_t c = (size_t)(y / 2) * W + (x & ~1); const int r[3] = {R[p], OC[c], OC[c + 1]}; bool sure = true, off = false; for (int i = 0; i < 3; i++) { A[i] /= na; if (two) B[i] /= nb; else B[i] = A[i]; const float d = std::fabs(A[i] - B[i]), e = std::fabs(r[i] - .5f * (A[i] + B[i])); sure = sure && d <= (i ? 6 : 12); off = off || e > (i ? 8 : 13) + d; }
            if (sure && off) { bad[p] = 4; cnt[y]++; } } }); for (long x : cnt) q.off += x; }
        fr.push_back(q); if (num("v", 0) > 0) printf("%4d t=%.3f held %6ld %6.2f dB wrong %5ld stray %5ld sharp %5ld off %6ld  reach %d,%d\n", k, tc, nh, q.db, q.wrong, q.stray, q.sharp, q.off, rx, ry);
        if (o.count("map") && q.worst() > 0) { FILE* f = fopen((o["map"] + std::to_string(k) + ".ppm").c_str(), "wb"); fprintf(f, "P6 %d %d 255\n", W, H); std::vector<uint8_t> z(3 * n); for (size_t p = 0; p < n; p++) { z[3 * p] = z[3 * p + 1] = z[3 * p + 2] = (uint8_t)(zone[p] ? R[p] * 3 / 4 : R[p] / 3); if (held[p]) z[3 * p + 1] = 255; if (bad[p]) { z[3 * p] = bad[p] == 4 ? 0 : 255; z[3 * p + 1] = bad[p] == 2 || bad[p] == 4 ? 255 : 0; z[3 * p + 2] = bad[p] >= 3 ? 255 : 0; } } fwrite(z.data(), 1, z.size(), f); fclose(f); }
    }
    long w = 0, st = 0, sh = 0, of = 0; for (auto& q : fr) { w += q.wrong; st += q.stray; sh += q.sharp; of += q.off; } std::vector<Fr> z = fr; std::sort(z.begin(), z.end(), [](const Fr& a, const Fr& b) { return a.worst() > b.worst(); }); double w5 = 0; const int m = std::max<int>(1, std::min<int>(5, (int)z.size())); for (int i = 0; i < m && i < (int)z.size(); i++) w5 += z[i].worst() / m;
    printf("HUD of %zu frames: held %.2f dB | per frame: wrong %.1f stray %.1f sharp %.1f off %.1f | five worst frames %.0f px:", fr.size(), sn ? 10 * std::log10(65025. * sn / std::max(1e-6, se)) : 99., (double)w / fr.size(), (double)st / fr.size(), (double)sh / fr.size(), (double)of / fr.size(), w5); for (int i = 0; i < m && i < (int)z.size(); i++) printf(" %d(%ld+%ld+%ld+%ld)", z[i].k, z[i].wrong, z[i].stray, z[i].sharp, z[i].off); printf("\n"); return 0;
}
