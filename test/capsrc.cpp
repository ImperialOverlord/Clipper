// The capture decisions (src/capsrc.h), played through as simulated screens: no Windows, no game. g++ -std=c++17 test/capsrc.cpp && ./a.out
#include "../src/capsrc.h"
#include <cstdio>
static int bad = 0;
#define OK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
static const int64_t F = 10000000;                                      // 100 ns ticks
// one screen: what it does with each way of reading it
struct World { bool owned = false, full = false, modern2 = false; bool dupTaken = false; };
struct Run { int64_t blindMax = 0, noPtr = 0, blind = 0; int switches = 0; };
static Run play(World (*at)(double), double secs, bool wgcChosen) {
    CapPolicy p; p.f = F; p.wgc = wgcChosen; bool wg = wgcChosen, du = !wgcChosen; Run r; int64_t blind = 0; const int64_t dt = F / 240;
    FullFix fx; fx.f = F; bool grown = false; const CapBox mon{0, 0, 1920, 1080}, two{1920, 0, 3840, 1080}; bool pic = false;
    for (int64_t t = 0; t < (int64_t)(secs * F); t += dt) {
        World w = at((double)t / F); if (!w.full) grown = false; if (grown) w.owned = false;
        p.see(t, w.full, w.owned);
        const bool d = p.dup(t);
        if (d && !du && p.may(t)) { if (w.dupTaken) { p.failed(t); if (!w.owned) p.dupNotUntil = t + 5 * F; } else { du = true; p.opened(); wg = false; r.switches++; } }
        if (d && w.owned) wg = false;
        if (!d && !wg) { wg = true; du = false; r.switches++; }
        bool got = false;
        if (du) { if (w.owned && w.modern2) { du = false; p.loss(t); } else { got = true; p.picture(); } }
        if (wg && !w.owned) got = true;
        if (wg && w.owned) r.noPtr += dt;
        pic |= got;
        if (w.full) switch (fx.step(t, 7, grown ? CapBox{0, 0, 1920, 1081} : mon, mon, {mon, two}, p.stuck(t) && w.owned, pic)) { case FullFix::Grow: grown = true; pic = false; break; case FullFix::Restore: grown = false; break; default:; }
        if (got) blind = 0; else { blind += dt; r.blind += dt; } r.blindMax = std::max(r.blindMax, blind);
    }
    return r;
}
int main() {
    auto ms = [](int64_t t) { return (double)t * 1000 / F; };
    // in and out of exclusive fullscreen, one screen
    auto in1 = [](double t) { World w; w.full = w.owned = t > 2 && t < 8; return w; };
    for (bool wg : {true, false}) { Run r = play(in1, 12, wg); OK(ms(r.blindMax) < 20); OK(r.noPtr == 0); if (wg) OK(r.switches == 2); }
    // the same on 24H2 with two screens: a picture again within a second
    auto in2 = [](double t) { World w; w.full = w.owned = t > 2 && t < 20; w.modern2 = true; return w; };
    for (bool wg : {true, false}) { Run r = play(in2, 24, wg); OK(ms(r.blindMax) < 1000); OK(r.noPtr == 0); printf("24H2, two screens: blind %.0f ms\n", ms(r.blindMax)); }
    // tabbing in and out every half second: not a switch each time
    auto tab = [](double t) { World w; w.full = t > 1 && t < 9 && (int)(t * 2) % 2; return w; };
    { Run r = play(tab, 12, true); OK(r.switches == 2); OK(r.blind < F / 50); }
    // borderless: Desktop Duplication too (the pointer stays the graphics card's)
    auto bl = [](double t) { World w; w.full = t > 2; return w; };
    { Run r = play(bl, 6, true); OK(r.switches == 1); OK(r.blindMax < F / 50); }
    // another program holds Desktop Duplication: Graphics Capture carries on while it can
    auto taken = [](double t) { World w; w.full = t > 2; w.dupTaken = true; return w; };
    { Run r = play(taken, 30, true); OK(r.blind == 0); }
    // tries after a loss: at once, then spread out to ten a second
    { CapPolicy p; p.f = F; int64_t t = 0; int n = 0; p.loss(0); OK(p.may(0)); for (; t < F; t += F / 1000) if (p.may(t)) { n++; p.failed(t); } OK(n >= 10 && n <= 20); }
    // quiet: never without somebody at the controls; sooner in fullscreen; less and less often on a still desktop
    { QuietWatch q; q.start(F, 0); int n = 0; for (int64_t t = 0; t < 300 * F; t += F / 60) n += q.ask(t, 10 * F, false); OK(n == 0);
      q.start(F, 0); for (int64_t t = 0; t < 300 * F; t += F / 60) n += q.ask(t, 0, false); OK(n >= 5 && n <= 10);
      q.start(F, 0); bool a = false; for (int64_t t = 0; t < 2 * F; t += F / 60) a |= q.ask(t, 0, true); OK(a); }
    // growing: below; above when a screen is below; the side when both are taken; never onto another screen; only an exact fit
    { CapBox m{0, 0, 1920, 1080}, o; OK(capGrow(m, m, {m}, o) && o.b == 1081); OK(capGrow(m, m, {m, {0, 1080, 1920, 2160}}, o) && o.t == -1 && o.b == 1080);
      OK(capGrow(m, m, {m, {0, 1080, 1920, 2160}, {0, -1080, 1920, 0}}, o) && o.r == 1921); OK(!capGrow({0, 0, 1920, 1079}, m, {m}, o));
      OK(!capGrow(m, m, {m, {0, 1080, 1920, 2160}, {0, -1080, 1920, 0}, {1920, 0, 3840, 1080}, {-1920, 0, 0, 1080}}, o)); }
    // a game that puts itself back: three times, then never again; one it doesn't help: its size back after 3 s
    { FullFix x; x.f = F; const CapBox m{0, 0, 1920, 1080}; int g = 0; for (int64_t t = 0; t < 20 * F; t += F / 10) g += x.step(t, 5, m, m, {m}, true, false) == FullFix::Grow; OK(g == 3);
      FullFix y; y.f = F; CapBox b = m; int back = 0; for (int64_t t = 0; t < 20 * F; t += F / 10) { auto d = y.step(t, 5, b, m, {m}, true, false); if (d == FullFix::Grow) b = y.big; if (d == FullFix::Restore) { b = y.was; back++; } } OK(back == 1 && b == m); }
    // one game frame for each recorded frame, whatever the two rates; after a month too
    for (int64_t t0 : {(int64_t)0, (int64_t)26784000 * F}) for (int gf : {60, 144, 240, 300, 1000, 2500}) for (int rf : {24, 60, 240, 360, 1000}) {
        for (int jit : {0, 1, 2}) {                                        // (even; early and late by a tenth of a frame; the game a little faster than its number)
            SlotPick p; int64_t last = -1, n = 0, twice = 0, gap = 0; const double g = jit == 2 ? gf * 1.003 : gf;
            for (int64_t i = 0; i < gf * 2; i++) { const int64_t s = p.take(t0 + (int64_t)((i + (jit == 1 ? 0.1 * ((i * 7) % 3 - 1) : 0) + 0.1) * F / g), t0, rf, F); if (s < 0) continue; if (last >= 0 && s > last + 1) gap++; if (s <= last) twice++; last = s; n++; }
            const int64_t want = std::min<int64_t>(gf, rf) * 2; OK(twice == 0); OK(std::abs(n - want) <= 2 + want / 200); if (gf >= rf) OK(gap <= (jit ? 1 : 0)); } }
    printf(bad ? "%d failed\n" : "capture decisions ok\n", bad); return bad != 0;
}
