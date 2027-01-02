// turbo_pace.h - Turbo: how many stretches of the clip are worth making at once. Found out by trying, in frames that came out and not in seconds: at two
// frames a second a one-second look sees one or two, which says nothing. Two at once is taken as good until it's shown to be bad (one alone leaves a graphics
// card waiting between its kernels); a third and more have to earn their place. A try holds the newest for a few frames and lets it go again: how fast the others
// went with it, before and after, against without it. What gets slower or faster all along (the clip itself) falls out of that.
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

struct TurboPace {
    struct Seen { const void* id; int64_t at; };                       // a stretch at work: which, and the frames it has made
    enum Mode { FIRST, GROW, WITH, WITHOUT, AGAIN, REST };
    Mode mode = FIRST; int want = 1, tries = 0, done = 0; double next = 0, every = 20, since = 0, gain = 0;   // want: how many; done: looks that came to something; gain: what the last one found
    struct Win { const void* id; int64_t n0, n1, seen; double t0, t1; bool on; }; std::vector<Win> win; double began = 0; std::vector<double> r1, r0;
    static constexpr int kLook = 5;                                    // frames a look takes of each ...
    static constexpr double kMin = .7, kLong = 9;                      // ... and seconds, at least; after so long fewer will do

    void look(double t, const std::vector<Seen>& s, size_t n) { win.clear(); for (size_t i = 0; i < n && i < s.size(); i++) win.push_back({s[i].id, 0, 0, s[i].at, 0, 0, false}); began = t; }
    // from one frame's end to another's: nothing is lost to where a look happens to begin, and the frame it began in, half of it from before, isn't counted
    int looked(double t, const std::vector<Seen>& s, std::vector<double>& r) {   // 1: done, 0: not yet, -1: one of them has gone
        bool all = t - began >= kMin;
        for (auto& w : win) { const Seen* q = nullptr; for (auto& x : s) if (x.id == w.id) q = &x; if (!q) return -1;
            if (q->at != w.seen) { w.seen = w.n1 = q->at; w.t1 = t; if (!w.on) { w.on = true; w.n0 = q->at; w.t0 = t; } }
            if (w.n1 - w.n0 < (t - began > kLong ? 2 : kLook) || w.t1 - w.t0 < .5 * kMin) all = false; }
        if (!all) return 0; r.clear(); for (auto& w : win) r.push_back((double)(w.n1 - w.n0) / (w.t1 - w.t0)); return 1; }
    // how much more came out with the newest at work: what it did to the others, and that there's one more
    double share(const std::vector<double>& a, const std::vector<double>& b) const { double g = 0; int m = 0; for (size_t i = 0; i < r0.size() && i < a.size() && i < b.size(); i++) if (r0[i] > 0) { g += .5 * (a[i] + b[i]) / r0[i]; m++; } return m ? g / m * want / (want - 1) : 1; }
    void rest(double t, bool sure) { mode = REST; next = t + every; if (sure) every = std::min(160., every * 2); }

    // once in a while (ten times a second): s: those at work, in the clip's order; coming: all that are wanted are there, if not at work yet; more: there's room for another (memory, encoders, a stretch long enough); cap: no more than this.
    // How many are to be at work from now on
    int tick(double t, const std::vector<Seen>& s, bool coming, bool more, int cap, int known) {
        cap = std::max(1, cap); const int n = (int)s.size();
        if (want > cap) { want = cap; rest(t, false); }
        switch (mode) {
        case FIRST: if (n && s[0].at >= 2 && cap > 1) { want = std::min(cap, std::max(2, known)); mode = GROW; since = t; } break;
        case GROW: if (n >= want) { mode = WITH; look(t, s, (size_t)want - 1); } else if (coming || more) since = t; else if (t - since > 3) { want = std::max(1, n); rest(t, false); } break;   // (on its way: it looks at the frames before its first one)
        case WITH: if (n < want) { mode = GROW; since = t; break; }
            if (const int k = looked(t, s, r1); k < 0) look(t, s, (size_t)want - 1); else if (k) { mode = WITHOUT; look(t, s, (size_t)want - 1); } break;
        case WITHOUT: if (const int k = looked(t, s, r0); k < 0) { mode = GROW; since = t; } else if (k) {
                if (share(r1, r1) > 1.2 && more && want < cap && tries < 6) { done++; gain = share(r1, r1); want++; tries++; mode = GROW; since = t; break; }   // (plain to see)
                mode = AGAIN; std::vector<Seen> a(s.begin(), s.begin() + std::min(s.size(), (size_t)want - 1)); look(t, a, a.size()); } break;
        case AGAIN: { std::vector<double> r2; const int k = looked(t, s, r2); if (k < 0) { mode = GROW; since = t; break; } if (!k) break; done++;
            gain = share(r1, r2);
            if (gain < (want == 2 ? .99 : 1.03)) { want--; rest(t, true); }
            else if (gain > 1.05 && more && want < cap && tries < 6) { want++; tries++; mode = GROW; since = t; }
            else rest(t, true); } break;
        case REST: if (t < next || cap < 2) break; if (want < 2) want = 2; mode = GROW; since = t; break;   // (the clip may have changed, and what else the PC does)
        }
        return mode == WITHOUT ? want - 1 : want;
    }
};
