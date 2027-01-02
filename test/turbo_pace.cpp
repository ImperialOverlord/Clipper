// Turbo's choice of how many stretches to make at once (src/turbo_pace.h), on PCs made up for it: how long a frame takes alone, how much of that the graphics card and the
// processor are really busy, from a third of a frame a second to hundreds, frames that take longer and shorter, a game started meanwhile. However it is, what comes out a second has to be close to
// the best there was. Build: g++ -O2 -std=c++17 test/turbo_pace.cpp -o /tmp/turbo_pace
#include "../src/turbo_pace.h"
#include <cmath>
#include <cstdio>
#include <random>
struct Pc { const char* name; double fps; double busy; double extra; int room; };   // fps: one alone; busy: the share of the time it keeps the card busy; extra: what each one more costs all of them
// frames a second all together, n at once: as if the card were the limit, and as if it weren't
static double total(const Pc& p, int n) { const double a = p.fps * n, b = p.fps / p.busy; return 1 / std::pow(std::pow(1 / a, 6) + std::pow(1 / b, 6), 1 / 6.) * std::pow(1 - p.extra, n - 1); }
int main() {
    int bad = 0, runs = 0; double worst = 1;
    for (const Pc& p : {Pc{"Perfect, low fps out", 1.6, .55, .02, 6}, Pc{"Perfect", 3.9, .6, .02, 6}, Pc{"very slow", .35, .6, .02, 4}, Pc{"Fast", 45, .5, .02, 6}, Pc{"Fast, quick card", 220, .35, .02, 6}, Pc{"card full", 5, .99, .06, 6},
                        Pc{"card full, fast", 90, .99, .05, 6}, Pc{"room for two", 12, .3, .01, 2}, Pc{"one only", 8, .5, 0, 1}, Pc{"weak processor", 20, .9, .15, 6}, Pc{"lots idle", 10, .2, .01, 6}})
        for (double noise : {0., .08, .25}) for (int seed = 0; seed < 20; seed++) {
            std::mt19937 g(seed); std::normal_distribution<double> N(0, 1); TurboPace pace; struct Part { double f = 0, lead = 0; int64_t at = 0; double cost = 1; }; std::vector<Part> q(1); q.reserve(16); q[0].lead = 0;
            double t = 0, made = 0, best = 0, drift = 0; for (int n = 1; n <= p.room; n++) best = std::max(best, total(p, n)); const double len = std::max(60., 240 / p.fps), dt = .02; int tick = 0, work = 1;
            while (t < len) { t += dt; int on = 0; for (size_t i = 0; i < q.size(); i++) on += (int)i < work; drift += .02 * N(g) * noise; drift *= .999; const double each = total(p, std::max(1, on)) / std::max(1, on) * dt;
                for (size_t i = 0; i < q.size() && (int)i < work; i++) { if (q[i].lead > 0) { q[i].lead -= dt; continue; } q[i].f += each / (q[i].cost * std::exp(drift)); made += each / (q[i].cost * std::exp(drift)); while (q[i].f >= 1) { q[i].f -= 1; q[i].at++; q[i].cost = std::exp(noise * N(g) - .5 * noise * noise); } }
                if (++tick % 5) continue; std::vector<TurboPace::Seen> s; for (size_t i = 0; i < q.size() && (int)i < work; i++) if (q[i].at > 0) s.push_back({&q[i], q[i].at});
                const int w = pace.tick(t, s, (int)q.size() >= pace.want, (int)q.size() > pace.want || (int)q.size() < p.room, p.room, 0); if ((int)q.size() < w && (int)q.size() < p.room) { Part n; n.lead = 1 + 3 / p.fps; q.push_back(n); } work = std::max(1, w); }
            const double share = made / len / best; runs++; worst = std::min(worst, share); if (seed == 0) printf("%-22s noise %.2f: %5.1f%% of the best, %d at once (%d looks, last %.2fx)\n", p.name, noise, 100 * share, pace.want, pace.done, pace.gain);
            if (share < (noise > .2 ? .75 : .85)) { if (bad++ < 12) printf("  FAIL %s noise %.2f seed %d: %.1f%%, %d at once\n", p.name, noise, seed, 100 * share, pace.want); } }
    printf("%s: %d runs, %d too slow, the worst %.1f%% of the best\n", bad ? "FAILED" : "passed", runs, bad, 100 * worst); return bad != 0;
}
