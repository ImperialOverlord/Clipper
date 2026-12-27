// Which frames an export shows (FramePick), for clips from anywhere: every frame of a clip at 60 fps or less exactly once, faster ones evenly thinned,
// whatever way their times were rounded to milliseconds. "literal" is the rule before 1.7 ("on screen at that moment"), for comparison.
//   g++ -O2 -std=c++17 -w -Isrc -Isrc/ffnvcodec test/export_pick.cpp -o export_pick -lpthread && ./export_pick [clip.mp4 ...]
#include "interp_engine.h"
#include "export.h"
static int bad = 0;
static void one(const char* name, std::vector<int64_t> t, double header, double real, double tA, double tB, double maxFps) {
    FramePick p; p.init(t, header, tA, tB, maxFps); std::sort(t.begin(), t.end()); int twice = 0, gone = 0, first = -1, last = -1; for (size_t i = 0; i < t.size(); i++) if (p.times[i]) { if (first < 0) first = (int)i; last = (int)i; }
    int mn = 99, mx = 0; int prev = -1; for (int i = first; i <= last; i++) { twice += p.times[i] > 1; gone += !p.times[i]; if (p.times[i]) { if (prev >= 0) { mn = std::min(mn, i - prev); mx = std::max(mx, i - prev); } prev = i; } }
    int lt = 0, lg = 0; { int64_t n = 0; const double src = header > 0 ? header : (t.size() - 1) * 1000. / (t.back() - t[0]), o = std::min(maxFps, std::round(src)); for (size_t i = 0; i < t.size(); i++) { const double fe = t[i] + 1000 / src; if (t[i] < tA - 1000 / src || t[i] >= tB) continue; int k = 0; while (tA + n * 1000. / o < fe - 1e-6 && tA + n * 1000. / o < tB) { n++; k++; } if (tA + 0 < fe) { lt += k > 1; lg += k == 0; } } }
    const bool ok = p.ft.vfr ? twice + gone <= (int)t.size() / 200 : real <= maxFps + .01 ? !twice && !gone : !twice && mx - mn <= 1; bad += !ok; printf("%-34s %7.3f fps%s -> %7.3f: shown twice %d, never %d, step %d..%d, %lld frames (literal: %d, %d)%s\n", name, p.ft.fps, p.ft.vfr ? " (own times)" : "", p.out, twice, real <= maxFps + .01 ? gone : 0, mn == 99 ? 0 : mn, mx, (long long)p.total, lt, lg, ok ? "" : "   <-- BAD"); }
int main(int c, char** v) {
    for (double f : {16., 23.976023976, 24., 25., 29.97002997, 30., 48., 50., 59.94005994, 60., 72., 90., 119.88011988, 120., 144., 165., 240., 360.}) for (int r = 0; r < 3; r++) for (int hd = 0; hd < 2; hd++) {
        std::vector<int64_t> t; for (int i = 0; i < 700; i++) { const double x = i * 1000 / f + (hd ? 0 : 23.4); t.push_back((int64_t)(r == 0 ? std::floor(x) : r == 1 ? std::floor(x + .5) : std::ceil(x))); }
        char n[64]; snprintf(n, sizeof n, "%.3f %s%s", f, r == 0 ? "down" : r == 1 ? "nearest" : "up", hd ? "" : ", no rate, from 23 ms"); one(n, t, hd ? f : 0, f, (double)t[0], 1e18, 60);
        snprintf(n, sizeof n, "%.3f %s, 1.23 to 4.56 s", f, r == 0 ? "down" : r == 1 ? "nearest" : "up"); if (hd) one(n, t, f, f, t[0] + 1230., t[0] + 4560., 60); }
    for (int i = 1; i < c; i++) { MkvReader rd; std::string s = v[i]; if (!rd.open(std::wstring(s.begin(), s.end()).c_str())) continue; for (auto& tr : rd.tracks) if (tr.type == 1) { std::vector<int64_t> t; for (auto& b : rd.blocks) if (b.track == tr.num) t.push_back(b.t); const double span = (*std::max_element(t.begin(), t.end()) - *std::min_element(t.begin(), t.end())) / 1000.; one(s.substr(s.find_last_of('/') + 1).c_str(), t, mkvRate(tr.defDur), (t.size() - 1) / span, (double)*std::min_element(t.begin(), t.end()), 1e18, 60); break; } }
    printf(bad ? "%d BAD\n" : "all good\n", bad); return bad != 0;
}
