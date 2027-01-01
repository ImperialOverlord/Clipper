// Any input rate to any output rate, with the settings the app itself uses (blurSetup): how close the blur is to the true continuous one, how
// much processor time a source frame and an output frame take, and which of the engine's shortcuts ran. One drawn clip: a turning view, a thing moving on its
// own, a small fast one (a casing: moves many times its size between frames), a crosshair and a HUD, sensor noise.
//   fps_matrix <in> <out> [name=value ...]     w=480 secs=0.35 speed=1 auto=1 smart=1 quality=2 vfr=0 noise=2 psnr=1 mouse=0 turn=0 casing=1 lines=0 (1: thin bright lines all over the view) jit=0 game=0 (the game draws that many frames a second) dedup=0 interp=0 (without auto=1: the config's) split=0 (1: the block searches shared out, as on a GPU: same output) dump=file.y (every output frame's luma) show=file.y frame=4 (one: ours, the true one, the recorded one)
//   turn=2: the same past plain walls (hardly any detail). turn=1: the view turns like a camera's (perspective, 90 degrees wide) in flicks, instead of sliding. mouse: 1 its recorded mouse counts, 2 all zero, 3 garbage,
//   4 a frame and a half late, 5 the sensitivity halves in the middle, 6 the field of view changes in the middle (aiming), 7 every third report missing
// Build: g++ -O3 -march=native -std=c++17 -w -Isrc -Isrc/ffnvcodec test/fps_matrix.cpp -o fps_matrix -lpthread
#include <cstdlib>
static const float g_p[8] = {(float)atof(getenv("P0") ? getenv("P0") : "0"), (float)atof(getenv("P1") ? getenv("P1") : "0"), (float)atof(getenv("P2") ? getenv("P2") : "0"), (float)atof(getenv("P3") ? getenv("P3") : "0")};   // (to try values: -DSOME_CONSTANT=g_p[0] and P0=...)
#ifndef ROOT
#include "../src/interp_engine.h"
#include "../src/blend.h"
#else
#define STR_(x) #x
#define STR(x) STR_(x)
#include STR(ROOT/interp_engine.h)
#include STR(ROOT/blend.h)
#endif
#include <ctime>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
static double cpuNow() { return clock() / (double)CLOCKS_PER_SEC; }   // (processor time of all threads: other programs running don't count)
static int W = 480, H = 270; static double SPD = 1; static int TURN = 0, CASING = 1, MOUSE = 0, LINES = 0; static double SECS = .35;
static float hashf(int x, int y) { unsigned n = (unsigned)x * 374761393u + (unsigned)y * 668265263u; n = (n ^ (n >> 13)) * 1274126177u; return ((n ^ (n >> 16)) & 0xffffff) / 16777215.f; }
static const int TS = 2048; static std::vector<float> g_tex;
static void mkTex() {
    g_tex.assign((size_t)TS * TS, 0.f);
    for (int o = 0; o < 6; o++) { const int c = 128 >> o, n = TS / c; const float a = 0.55f / (1 << o) * (o > 3 ? 1.6f : 1.f);
        for (int y = 0; y < TS; y++) for (int x = 0; x < TS; x++) { const int x0 = x / c, y0 = y / c; float tx = (x % c) / (float)c, ty = (y % c) / (float)c; tx = tx * tx * (3 - 2 * tx); ty = ty * ty * (3 - 2 * ty);
            const float p = hashf(x0 % n + o * 999, y0 % n), q = hashf((x0 + 1) % n + o * 999, y0 % n), r = hashf(x0 % n + o * 999, (y0 + 1) % n), s = hashf((x0 + 1) % n + o * 999, (y0 + 1) % n);
            g_tex[(size_t)y * TS + x] += a * ((p + (q - p) * tx) * (1 - ty) + (r + (s - r) * tx) * ty); } }
    for (auto& v : g_tex) v = std::min(1.f, std::max(0.f, (v - 0.25f) * 1.5f));
}
static float tex(double x, double y) {
    const double fx = std::floor(x), fy = std::floor(y); const int x0 = (int)((long long)fx & (TS - 1)), y0 = (int)((long long)fy & (TS - 1)), x1 = (x0 + 1) & (TS - 1), y1 = (y0 + 1) & (TS - 1);
    const float a = (float)(x - fx), b = (float)(y - fy);
    return (g_tex[(size_t)y0 * TS + x0] * (1 - a) + g_tex[(size_t)y0 * TS + x1] * a) * (1 - b) + (g_tex[(size_t)y1 * TS + x0] * (1 - a) + g_tex[(size_t)y1 * TS + x1] * a) * b;
}
// the view. Sliding: a pan that speeds up and slows down. Turning: flicks (yaw in radians), each an eased turn of 35 degrees within 0.1 s, then a slow drift
static double camX(double t) { return SPD * (900 * t + 500 * std::sin(t * 5)); }
static double camY(double t) { return SPD * 160 * std::sin(t * 3.1); }
static double yawOf(double t) { double y = 0.25 * t; const double P = .16; const int n = (int)std::floor(t / P); auto ease = [](double u) { u = std::min(1., std::max(0., u)); return u * u * (3 - 2 * u); }; for (int i = 0; i <= n; i++) y += (i & 1 ? -.8 : 1.) * .61 * SPD * ease((t - i * P) / .1); return y; }
static double pitchOf(double t) { return .08 * SPD * std::sin(t * 9); }
static double focal(double t) { const double f = W * .5; return MOUSE == 6 && t > SECS * .5 ? f * 1.5 : f; }   // 90 degrees wide; aiming: 67
struct Fl { std::vector<float> y, uv; };
static void casingAt(double t, double& x, double& y) { const double P = .09, u = t - P * std::floor(t / P); const int n = (int)std::floor(t / P); x = W * (.52 + .04 * hashf(n, 5)) + W * 4.6 * u; y = H * .62 - H * 5. * u + H * 30. * u * u; }
// gun=1: a weapon held in the lower right that is put away (turns, drops out of the picture) and taken out again, in the middle of all the rest. gun=2: a thin blade that spins
// past, a knife being drawn. panel=1: a see-through panel with writing on it, top left
static int GUN = 0, PANEL = 0; static double LEAD = 0;   // (lead: seconds before the weapon moves - time to learn what's HUD)
static void gunAt(double t, double& px, double& py, double& a) { t -= LEAD;
    auto ease = [](double u) { u = std::min(1., std::max(0., u)); return u * u * (3 - 2 * u); };
    if (GUN == 2) { a = -2.6 + 26. * t - 20 * t * t; px = W * (.60 + .10 * std::sin(t * 13)); py = H * (.74 + .06 * std::cos(t * 17)); return; }
    const double k = ease((t - .03) / .13) - ease((t - .19) / .14); a = .04 * std::sin(t * 11) + 1.15 * k; px = W * (.86 + .010 * std::sin(t * 9) - .05 * k); py = H * (1.02 + .012 * std::cos(t * 13) + .62 * k); }
static bool gunCol(double x, double y, double px, double py, double ca, double sa, float* c) {
    const double X = (x - px) * ca + (y - py) * sa, Y = -(x - px) * sa + (y - py) * ca, u = X / W, v = Y / W;
    if (GUN == 2) { if (u < -.30 || u > .06) return false; const double b = u < 0 ? .013 * std::min(1., (u + .30) / .10) : .017; if (std::fabs(v) > b) return false;
        const float t = tex(X * 2 + 300, Y * 6 + 900); c[0] = u < 0 ? 150 + 70 * t + (v < -b * .4 ? 25 : 0) : 45 + 50 * t; c[1] = 126; c[2] = 130; return true; }
    const bool barrel = u > -.40 && u < -.10 && v > -.262 && v < -.236, body = u > -.26 && u < .05 && v > -.250 && v < -.185, grip = u > -.10 && u < -.045 && v > -.19 && v < -.05, mag = u > -.19 && u < -.145 && v > -.19 && v < -.09, sight = u > -.13 && u < -.09 && v > -.275 && v < -.24, arm = u > -.085 && u < .20 && v > -.10 + .5 * std::fabs(u) * (u < 0) && v < .3;
    if (!(barrel || body || grip || mag || sight || arm)) return false; const float t = tex(X * 1.7 + 1200, Y * 1.7 + 1500); const bool edge = body && (v > -.189 || v < -.246 || std::fmod(u + 1, .06) < .004);
    c[0] = edge ? 190 : arm && !grip && !body ? 95 + 90 * t : barrel || sight ? 38 + 40 * t : 60 + 80 * t; c[1] = arm ? 112 : 126; c[2] = arm ? 150 : 129; return true; }
static void scene(double t, Fl& f) {
    f.y.resize(W * H); f.uv.resize(W * H / 2);
    const double cx = camX(t), cy = camY(t), mx = W * 0.5 + W * 0.3 * std::sin(t * 7), my = H * 0.45 + 30 * std::cos(t * 5), hw = W * 0.05, hh = H * 0.14;
    const double yw = yawOf(t), pt = pitchOf(t), F = focal(t), sy = std::sin(yw), cyw = std::cos(yw), sp = std::sin(pt), cp = std::cos(pt); double gx, gy; casingAt(t, gx, gy);
    auto world = [&](double x, double y, float* c) {
        double u, v;
        if (TURN) { const double X = (x - W * .5) / F, Y = (y - H * .5) / F; const double Y1 = Y * cp - sp, Z1 = Y * sp + cp, X2 = X * cyw + Z1 * sy, Z2 = -X * sy + Z1 * cyw; const double r = std::sqrt(X2 * X2 + Z2 * Z2); u = std::atan2(X2, Z2) * W * .5; v = Y1 / r * W * .5; }   // a round room
        else { u = x + cx; v = y + cy; }
        if (TURN == 2) c[0] = 60 + 90 * tex(u * .4 + 4000, v * .4 + 4000); else if (TURN) { const float a = tex(u + 4000, v + 4000), b = std::min(1.f, std::max(0.f, (tex(u + 9000, v + 4700) - .4f) * 9.f)); c[0] = 30 + 110 * a + 70 * b; } else c[0] = 25 + 200 * tex(u + 4000, v + 4000);
        if (LINES) { const double a = u - 70 * std::floor(u / 70), b = v - 70 * std::floor(v / 70); if (a < 1.2 || b < 1.2) c[0] = 235; } c[1] = 118 + 20 * tex(u * 0.3 + 4000, v * 0.3 + 4000); c[2] = 122 + 16 * tex(v * 0.3 + 4050, u * 0.3 + 4000); };
    auto col = [&](double x, double y, float* c) {
        const bool cross = (std::fabs(x - W / 2) < 1 && std::fabs(y - H / 2) < 6) || (std::fabs(y - H / 2) < 1 && std::fabs(x - W / 2) < 6);
        const bool hud = x > 12 && x < 92 && y > H - 28 && y < H - 12;
        if (cross) { c[0] = 235; c[1] = c[2] = 128; return; }
        if (hud) { const bool k = hashf((int)x / 2 + 5000, (int)y / 2 + 77) > 0.55f; c[0] = k ? 220 : 45; c[1] = 110; c[2] = 150; return; }
        if (CASING && std::fabs(x - gx) < 3.5 && std::fabs(y - gy) < 2) { c[0] = 228; c[1] = 60; c[2] = 160; return; }
        if (std::fabs(x - mx) < hw && std::fabs(y - my) < hh) { c[0] = 60 + 150 * tex((x - mx) * 1.3 + 700, (y - my) * 1.3 + 300); c[1] = 100; c[2] = 175; return; }
        world(x, y, c); };
    float c[3];
    double qx = 0, qy = 0, qa = 0; if (GUN) gunAt(t, qx, qy, qa); const double qc = std::cos(qa), qs = std::sin(qa);
    auto col2 = [&](double x, double y, float* c) { const bool in = PANEL && x > 14 && x < W * .26 && y > 14 && y < H * .24; if (!in && GUN) { const bool cross = std::fabs(x - W / 2) < 7 && std::fabs(y - H / 2) < 7, hud = x > 12 && x < 92 && y > H - 28 && y < H - 12; if (!cross && !hud && gunCol(x, y, qx, qy, qc, qs, c)) return; }
        col(x, y, c); if (in) { const int gx = ((int)x - 20) / 2, gy = ((int)y - 20) / 2; const bool k = gx >= 0 && gy >= 0 && gy % 7 < 5 && gx % 6 < 5 && gx < W * .11 && hashf(gx / 6 * 31 + gx % 6 / 2, gy / 7 * 17 + gy % 7 + 900) > .5f; c[0] = k ? 60 + .45f * c[0] + 110 : .55f * c[0] + .45f * 30; c[1] = .6f * c[1] + .4f * 128; c[2] = .6f * c[2] + .4f * 128; } };
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { (GUN || PANEL ? col2(x + 0.5, y + 0.5, c) : col(x + 0.5, y + 0.5, c)); f.y[y * W + x] = c[0]; }
    for (int y = 0; y < H / 2; y++) for (int x = 0; x < W / 2; x++) { (GUN || PANEL ? col2(2 * x + 1, 2 * y + 1, c) : col(2 * x + 1, 2 * y + 1, c)); f.uv[y * W + 2 * x] = c[1]; f.uv[y * W + 2 * x + 1] = c[2]; }
}
#ifdef IC_SHARE
// the block searches as the GPU does them (kernels.cu, k_small / k_obj): the blocks with something to look for on a list, their places shared out, the best by
// the smallest number. Threads in a scrambled order; has to give the very same fields as one block after the other
struct SplitBackend : CpuBackend {
    long long listed = 0, blocks = 0;
    bool refine(uint64_t A, uint64_t B, int p, int w, int h, uint64_t f, uint64_t out, uint64_t tiles, int sg, int bw, int bh, uint64_t ovl, int col) override {
        const ic_u8 *a = (const ic_u8*)A, *b = (const ic_u8*)B; const short* in = (const short*)f; short* o = (short*)out; std::vector<int> l; blocks += bw * bh;
        for (int i = bw * bh; i-- > 0;) if (ic_refine_block_t<true>(a, b, p, w, h, in, o, (const short*)tiles, sg, bw, bh, i % bw, i / bw, (const ic_u8*)ovl, col)) l.push_back(i);
        listed += l.size(); std::vector<unsigned> best(l.size() * 2, ~0u);
        for (int st = 0; st < 2; st++) for (size_t k = 0; k < l.size(); k++) for (int c = 0; c < IC_SHARE; c++) { const int i = l[k], q = (c * 37 + 11) % IC_SHARE; best[2 * k + st] = std::min(best[2 * k + st], ic_small_part(a, b, p, w, h, i % bw, i / bw, o[2 * i], o[2 * i + 1], in, bw, bh, st, q, best[2 * k])); }
        for (size_t k = 0; k < l.size(); k++) ic_small_end(a, b, p, w, h, l[k] % bw, l[k] / bw, in, bw, bh, &best[2 * k], o + 2 * l[k]);
        return true; }
    bool edgeFix(uint64_t A, uint64_t B, int p, int w, int h, uint64_t in, uint64_t out, int bw, int bh, int mode, const int* vp, uint64_t other) override {
        if (mode != 9 || !(vp[0] & 255)) return CpuBackend::edgeFix(A, B, p, w, h, in, out, bw, bh, mode, vp, other);
        const ic_u8 *a = (const ic_u8*)A, *b = (const ic_u8*)B; const short *f = (const short*)in, *r = (const short*)other; short* o = (short*)out; blocks += bw * bh;
        for (int i = 0; i < bw * bh; i++) { o[2 * i] = f[2 * i]; o[2 * i + 1] = f[2 * i + 1]; if (ic_obj_skip(vp[0], i % bw, i / bw)) continue; ic_smallq q; if (!ic_obj_px(a, b, p, w, h, f, r, bw, i % bw, i / bw, &q)) continue; listed++;
            std::vector<unsigned> rows(3 * IC_SHARE, 77u); unsigned best[6] = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u};
            for (int c = IC_OBJ_D + 1; c-- > 0;) ic_obj_part(a, b, p, w, h, f, r, bw, bh, i % bw, i / bw, c, rows.data(), vp[0]);
            for (int c = 21; c-- > 0;) best[c / 7] = std::min(best[c / 7], ic_obj_part2(a, b, p, w, h, f, r, bw, bh, i % bw, i / bw, rows.data(), c / 7, c % 7));
            for (int c = 27; c-- > 0;) best[3 + c / 9] = std::min(best[3 + c / 9], ic_obj_part3(a, b, p, w, h, f, r, bw, bh, i % bw, i / bw, rows.data(), best, c / 9, c % 9));
            ic_obj_end(a, b, p, w, h, f, r, o, bw, bh, i % bw, i / bw, rows.data(), best); }
        return true; }
};
// paths=1: which shortcuts a run took (what the clip's comment counts on a GPU)
struct PathBackend : SplitBackend {
    long long me0 = 0, meStill = 0, copies = 0, pairs = 0, calmN = 0, calmAll = 0, sums = 0, draws = 0;
    bool box(uint64_t a, uint64_t b, uint64_t d, int p, int w, int h, int n, int v) override { copies++; return CpuBackend::box(a, b, d, p, w, h, n, v); }
    bool me(uint64_t A, uint64_t B, int p, int w, int h, uint64_t par, int pbw, int pbh, uint64_t out, int bw, int bh, int R, int lambda, uint64_t tf, int tbw, int tbh, int ls, float ts, int still, uint64_t ovl, uint64_t turn, int back) override {
        if (!CpuBackend::me(A, B, p, w, h, par, pbw, pbh, out, bw, bh, R, lambda, tf, tbw, tbh, ls, ts, still, ovl, turn, back)) return false;
        if (!ls && still) { const short* f = (const short*)out; for (int i = 0; i < bw * bh; i++) { me0++; meStill += !f[2 * i] && !f[2 * i + 1]; } } return true; }
    bool calm(uint64_t a, uint64_t b, uint64_t cA, uint64_t cB, int bw, int bh, uint64_t o) override { if (!CpuBackend::calm(a, b, cA, cB, bw, bh, o)) return false; for (int i = 0; i < bw * bh; i++) { calmAll++; calmN += ((const uint8_t*)o)[i] != 0; } return true; }
    bool synth(uint64_t A, uint64_t B, int p, int w, int h, uint64_t fab, uint64_t fba, int bw, int bh, int cut, const ic_sublist& sl, uint64_t accY, uint64_t accUV, int hasCur, const ic_curpair& cp, uint64_t spA, uint64_t spB, uint64_t bg) override {
        draws++; sums += sl.sum != 0; return CpuBackend::synth(A, B, p, w, h, fab, fba, bw, bh, cut, sl, accY, accUV, hasCur, cp, spA, spB, bg); }
    void say() { long long t = 0; for (auto& v : lstat) t += v; auto pc = [](long long a, long long b) { return b ? 100. * a / b : 0.; };
        printf("paths: still %.0f%% shared %lld/%lld copies %lld lean %.0f%% calm %.0f%% draws %lld summed %lld\n", pc(meStill, me0), listed, blocks, copies, pc(lstat[1], t), pc(calmN, calmAll), draws, sums); }
};
#else
typedef CpuBackend SplitBackend; struct PathBackend : CpuBackend { void say() {} };
#endif
int main(int argc, char** argv) {
    for (int i = 3; i < argc; i++) if (!strcmp(argv[i], "paths=1")) { static char v[] = "LEANSTAT=1"; putenv(v); }
    if (argc < 3) { printf("fps_matrix <in> <out> [name=value ...]\n"); return 2; }
    const double src = atof(argv[1]), out = atof(argv[2]); std::map<std::string, std::string> o; for (int i = 3; i < argc; i++) { const char* e = strchr(argv[i], '='); if (e) o[std::string(argv[i], (size_t)(e - argv[i]))] = e + 1; }
    auto num = [&](const char* n, double d) { auto it = o.find(n); return it == o.end() ? d : atof(it->second.c_str()); };
    W = (int)num("w", 480); H = W * 9 / 16 / 2 * 2; SPD = num("speed", 1); SECS = num("secs", .35); TURN = (int)num("turn", 0); CASING = (int)num("casing", 1); GUN = (int)num("gun", 0); LEAD = num("lead", 0); SECS += LEAD; PANEL = (int)num("panel", 0); MOUSE = (int)num("mouse", 0); LINES = (int)num("lines", 0);
    const bool vfr = num("vfr", 0) > 0, ac = num("auto", 1) > 0, sb = num("smart", 1) > 0; const float NA = (float)num("noise", 2); mkTex();
    BlurSettings b; b.blur = true; b.amount = num("amount", 1); b.outFps = out; b.weighting = o.count("weighting") ? o["weighting"] : "equal"; b.retime = num("retime", 1) > 0; b.hudSharp = ac || sb; b.camModel = 1; b.interpolate = ac;
    { char t[32]; snprintf(t, sizeof t, "%.0f", ac ? gaplessFps(src, out) : num("interp", 0)); b.interpolatedFps = t; if (!ac && num("interp", 0) > src) b.interpolate = true; }
    BlendCfg c; c.autoConfig = ac; c.autoBlur = sb; c.dynamicBlur = num("dyn", 0) > 0; b.deduplicate = num("dedup", 0) > 0; c.noBlocks = sb ? 1 : 0;
#ifdef HAVE_QUALITY
    c.smartQuality = (int)num("quality", 2);
#endif
    InterpSettings s; double pre = 0; std::wstring er; const int bf = blurSetup(b, c, src, out, false, s, pre, er); if (!bf) { printf("setup failed\n"); return 1; }
    // chain=360,60: configs before this one, in a row (the last one's frames are what's looked at)
    std::vector<double> ch; if (o.count("chain")) { std::string t = o["chain"] + ","; for (size_t i = 0, j; (j = t.find(',', i)) != std::string::npos; i = j + 1) ch.push_back(atof(t.substr(i, j - i).c_str())); }
    std::vector<double> kern; const int KN = 192; double KH = 0;            // (the shutter all of them make: a mean of means)
#if defined(BLEND_HAS_CHAIN) && !defined(SEQ)
    std::vector<BlurStep> st; if (!ch.empty()) { for (double f : ch) { BlurStep q; q.b = b; q.b.outFps = q.out = f; st.push_back(q); } BlurStep q; q.b = b; q.out = out; st.push_back(q); st[0].b.interpolatedFps = std::to_string((int)gaplessFps(src, st[0].out)); if (!blurSetup(st[0].b, c, src, st[0].out, false, s, pre, er)) return 1; st[0].is = s; st[0].src = src; if (!chainSetup(st, c, false, s, pre, er)) { printf("chain setup failed\n"); return 1; } }
#endif
    if (!ch.empty()) { std::vector<double> l = ch; l.push_back(out); for (double f : l) KH += .5 * b.amount / f; kern.assign(KN, 0.); const int M = 24; std::vector<int> i(l.size(), 0); for (;;) { double t = 0; for (size_t j = 0; j < l.size(); j++) t += ((i[j] + .5) / M - .5) * b.amount / l[j]; kern[(size_t)std::min(KN - 1, std::max(0, (int)((t + KH) / (2 * KH) * KN)))] += 1; size_t j = 0; while (j < l.size() && ++i[j] == M) i[j++] = 0; if (j == l.size()) break; } double a = 0; for (double x : kern) a += x; for (double& x : kern) x /= a; }
    if (o.count("step")) s.sampleStep = (float)num("step", .5);
    if (o.count("overlay")) s.overlay = num("overlay", 1) > 0;
    CpuBackend one; SplitBackend many; PathBackend path; CpuBackend& cpu = num("paths", 0) > 0 ? path : num("split", 0) > 0 ? many : one; InterpPipeline e; if (!e.init(&cpu, W, H, W, s, pre, nullptr, nullptr)) { printf("init: %s\n", e.err.c_str()); return 1; }
#ifdef SEQ
    std::vector<std::unique_ptr<InterpPipeline>> more; InterpChain lk;       // (one after the other, really)
    if (!ch.empty()) { std::vector<double> l = ch; l.push_back(out); lk.s.push_back(&e); for (size_t i = 0; i < l.size(); i++) { InterpSettings q; BlurSettings z = b; const double f = i ? l[i - 1] : src; z.interpolatedFps = std::to_string((int)gaplessFps(f, l[i])); if (!blurSetup(z, c, f, l[i], false, q, pre, er)) return 1; q.handOn = i + 1 < l.size(); if (i) { q.overlay = false; more.emplace_back(new InterpPipeline()); if (!more.back()->init(&cpu, W, H, W, q, pre)) return 1; lk.s.push_back(more.back().get()); } else { e.~InterpPipeline(); new (&e) InterpPipeline(); if (!e.init(&cpu, W, H, W, q, pre)) return 1; } } lk.link(); }
    InterpPipeline& le = more.empty() ? e : *more.back();
#else
    InterpPipeline& le = e;
#endif
    std::vector<uint8_t> dst((size_t)W * H * 3 / 2); std::vector<std::vector<uint8_t>> got;
    le.post->outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)dst.data(); }; le.post->emit = [&](uint64_t, int64_t) { got.push_back(dst); if (getenv("OUTHASH")) { static unsigned long long oh = 1469598103934665603ull; for (auto b : dst) oh = (oh ^ b) * 1099511628211ull; static int nn = 0; FILE* f = fopen(getenv("OUTHASH"), "w"); fprintf(f, "%016llx %d\n", oh, ++nn); fclose(f); } return true; };
    const double jit = num("jit", 0);                                   // the pictures are this much of a frame early or late, and nothing says so
    const double game = num("game", 0);                                 // the game draws this many frames a second, each recorded frame shows its latest
    std::vector<double> ft; for (int i = 0; i / src <= SECS; i++) { if (vfr && i > 1 && hashf(i, 7) < .12f) continue; ft.push_back((i + (vfr ? .6 * hashf(i, 3) : jit * 2 * (hashf(i * 7919 + 13, i ^ 0x55) - .5))) / src);
    if (game > 0) for (auto& t : ft) t = std::floor(t * game + .37) / game; }
    if (MOUSE) {                                                     // counts so far, per source frame (a sensitivity of 0.0011 radians a count)
        const int64_t last = std::llround((ft.back() - ft[0]) * src) + 2; std::vector<int64_t> X, Y; double sens = 1 / .0011, xx = 0, yy = 0;
        for (int64_t i = 0; i < last; i++) { const double t = i / src + ft[0], tp = std::max(0., t - 1 / src), lag = MOUSE == 4 ? 1.5 / src : 0; auto yw = [&](double q) { return yawOf(std::max(0., q - lag)); };
            double dx = (yw(t) - yw(tp)) * sens, dy = -(pitchOf(std::max(0., t - lag)) - pitchOf(std::max(0., tp - lag))) * sens; if (MOUSE == 5 && t > SECS * .5) { dx *= 2; dy *= 2; } if (MOUSE == 6 && t > SECS * .5) { dx *= 1.5; dy *= 1.5; }
            if (MOUSE == 2) dx = dy = 0; if (MOUSE == 3) { dx = (hashf((int)i, 1) - .5) * 4000; dy = (hashf((int)i, 2) - .5) * 4000; } if (MOUSE == 7 && i % 3 == 2) dx = dy = 0;
            xx += dx; yy += dy; X.push_back(std::llround(xx)); Y.push_back(std::llround(yy)); }
        e.setMouse(X, Y); }
    std::vector<std::vector<uint8_t>> in(ft.size()); Fl f; int64_t last = -1; double el = 0;
    for (size_t j = 0; j < ft.size(); j++) { scene(ft[j], f); auto& v = in[j]; v.resize(dst.size()); for (int i = 0; i < W * H; i++) v[i] = (uint8_t)std::min(235.f, std::max(16.f, f.y[i] + NA * (hashf(i, (int)j * 7 + 3) - 0.5f) + 0.5f)); for (int i = 0; i < W * H / 2; i++) v[(size_t)W * H + i] = (uint8_t)(f.uv[i] + 0.5f); }
    for (size_t j = 0; j < ft.size(); j++) { const double p = (ft[j] - ft[0]) * src; int64_t pos = std::llround(p); if (pos <= last) pos = last + 1; last = pos; if (vfr) e.exactTau(pos, p);
        auto t0 = cpuNow(); uint64_t h = e.acquireFrame(); if (!h) { printf("no frame\n"); return 1; } memcpy((void*)(uintptr_t)h, in[j].data(), in[j].size()); if (!e.pushFrame(h, pos)) { printf("push: %s\n", e.err.c_str()); return 1; } el += cpuNow() - t0; }
    { auto t0 = cpuNow(); if (
#ifdef SEQ
            !more.empty() ? !lk.finish() :
#endif
            !e.finish()) { printf("finish: %s\n", e.err.c_str()); return 1; } el += cpuNow() - t0; }
    uint64_t hs = 1469598103934665603ull; for (auto& g : got) for (uint8_t q : g) { hs ^= q; hs *= 1099511628211ull; }
    // against the truth: the whole picture; the casing's way; the crosshair; the HUD; the outer and the inner part of the view
    double se[8] = {}, n[8] = {}, ph[8] = {}, phT = 0; double worst = 99; const int from = std::min<int>(2 + (int)(KH * out + .5) * !ch.empty(), (int)got.size() / 3), to = (int)got.size() - std::max(2, (int)std::ceil((2.5 + 2 * KH * src) * out / src));
    if (num("psnr", 1) > 0) for (int k = from; k < to; k += std::max(1, (to - from) / 12)) {
        const double tc = (jit > 0 || game > 0 ? 0 : ft[0]) + k / out, half = ch.empty() ? .5 * b.amount / out : KH; const int N = ch.empty() ? 64 : KN; std::vector<float> acc((size_t)W * H, 0.f); std::vector<uint8_t> cs((size_t)W * H, 0);
        // (the true picture is the same for every build: kept in the folder TRUTH names, if any)
        char tn[256] = ""; if (const char* td = getenv("TRUTH")) snprintf(tn, sizeof tn, "%s/%d_%g_%d_%d_%d_%.3f_%.6f_%.6f", td, W, SPD, TURN + 10 * LINES + 1000 * GUN + 100 * PANEL + 100000 * (int)(LEAD * 100), CASING, MOUSE == 6, MOUSE == 6 ? SECS : 0, tc, half);
        bool have = false; if (tn[0]) if (FILE* q = fopen(tn, "rb")) { have = fread(acc.data(), 4, acc.size(), q) == acc.size() && fread(cs.data(), 1, cs.size(), q) == cs.size(); fclose(q); }
        if (!have) { std::fill(acc.begin(), acc.end(), 0.f); std::fill(cs.begin(), cs.end(), 0); }
        for (int q = 0; q < N && !have; q++) { const double tq = tc - half + 2 * half * (q + .5) / N; scene(tq, f); for (int i = 0; i < W * H; i++) acc[i] += f.y[i] * (ch.empty() ? 1.f / N : (float)kern[(size_t)q]); double gx, gy; casingAt(tq, gx, gy); if (GUN) { double px, py, a; gunAt(tq, px, py, a); const double ca = std::cos(a), sa = std::sin(a); float cc[3]; for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) if (gunCol(x + .5, y + .5, px, py, ca, sa, cc)) cs[(size_t)y * W + x] = 2; }
            if (CASING) for (int y = std::max(0, (int)gy - 3); y <= std::min(H - 1, (int)gy + 3); y++) for (int x = std::max(0, (int)gx - 5); x <= std::min(W - 1, (int)gx + 5); x++) cs[(size_t)y * W + x] = 1; }
        if (!have && tn[0]) if (FILE* q = fopen(tn, "wb")) { fwrite(acc.data(), 4, acc.size(), q); fwrite(cs.data(), 1, cs.size(), q); fclose(q); }
        if (o.count("show") && k == from + (int)num("frame", 4) * std::max(1, (to - from) / 12)) if (FILE* q = fopen(o["show"].c_str(), "wb")) { std::vector<uint8_t> t8(W * H); for (int i = 0; i < W * H; i++) t8[i] = (uint8_t)std::min(255.f, acc[i] + .5f); size_t nj = 0; for (size_t j = 0; j < ft.size(); j++) if (std::fabs(ft[j] - tc) < std::fabs(ft[nj] - tc)) nj = j;
            fwrite(got[k].data(), 1, W * H, q); fwrite(t8.data(), 1, W * H, q); fwrite(in[nj].data(), 1, W * H, q); fclose(q); }
        double sf = 0; for (int i = 0; i < W * H; i++) { const double d = got[k][i] - acc[i], d2 = d * d; const int x = i % W, y = i / W; sf += d2; se[0] += d2; n[0]++;
            if (cs[i] == 2) { se[6] += d2; n[6]++; } if (PANEL && x > 14 && x < W * .26 && y > 14 && y < H * .24) { se[7] += d2; n[7]++; }
            const int r = x > 4 && x < 100 && y > H - 36 && y < H - 4 ? 3 : std::abs(x - W / 2) < 16 && std::abs(y - H / 2) < 16 ? 2 : cs[i] == 1 ? 1 : x < W / 6 || x >= W - W / 6 ? 4 : 5; se[r] += d2; n[r]++; }
        if (o.count("frames")) printf("[%d %.1f] ", k, 10 * std::log10(65025. * W * H / std::max(1e-9, sf)));
        // where the error jumps from one pixel to the next by more than 5 levels, and twice as much as on either side: specks, in how many of 1000 places;
        // squares: how many more of them at the edges of the 8x8 blocks than at the other even ones (which the pairs of pixels share)
        { auto e = [&](int x, int y) { return got[k][y * W + x] - acc[y * W + x]; }; auto hit = [&](int x, int y, int dx, int dy) { const double j = std::fabs(e(x, y) - e(x - dx, y - dy)); return j > 5 && j > 2 * std::max(std::fabs(e(x + dx, y + dy) - e(x, y)), std::fabs(e(x - dx, y - dy) - e(x - 2 * dx, y - 2 * dy))); };
          for (int y = 8; y < H / 8 * 8; y++) for (int x = 8; x < W / 8 * 8; x++) { if (hit(x, y, 1, 0)) ph[x & 7]++; if (hit(x, y, 0, 1)) ph[y & 7]++; phT += 2; } }
        worst = std::min(worst, 10 * std::log10(65025. * W * H / std::max(1e-9, sf))); }
    auto P_ = [&](int r) { return n[r] ? 10 * std::log10(65025. * n[r] / std::max(1e-9, se[r])) : 0.; };
    printf("%g>%g %s%s | %6.2f dB worst %5.2f mid %5.1f sides %5.1f casing %5.1f cross %5.1f hud %5.1f gun %5.1f panel %5.1f squares %.2f specks %.2f | %6.1f ms/in %6.1f ms/out %d>%d frames | %s", src, out, vfr ? "vfr " : "", argc > 3 ? [&] { static std::string a; for (int i = 3; i < argc; i++) a += std::string(argv[i]) + " "; return a.c_str(); }() : "", P_(0), worst, P_(5), P_(4), P_(1), P_(2), P_(3), P_(6), P_(7), phT ? 1000 * 8 * std::max(0., ph[0] - (ph[2] + ph[4] + ph[6]) / 3) / phT : 0., phT ? 1000 * (ph[0] + ph[1] + ph[2] + ph[3] + ph[4] + ph[5] + ph[6] + ph[7]) / phT : 0.,
           el * 1000 / ft.size(), el * 1000 / std::max<size_t>(1, got.size()), (int)ft.size(), (int)got.size(), "");
    if (o.count("share")) printf("error: casing %.0f%% cross %.0f%% hud %.0f%% sides %.0f%% rest %.0f%% | ", 100 * se[1] / se[0], 100 * se[2] / se[0], 100 * se[3] / se[0], 100 * se[4] / se[0], 100 * se[5] / se[0]);
    printf("bf %d interp %.0f plans %lld+%lld cam %lld/%lld mouse %lld %016llx\n", bf, s.interpFps, (long long)e.planned(), (long long)e.planReused(), (long long)e.camPairs(), (long long)e.camDrawn(), (long long)e.mousePairs(), (unsigned long long)hs);
    if (num("paths", 0) > 0) path.say();
    if (o.count("dump")) if (FILE* q = fopen(o["dump"].c_str(), "wb")) { for (auto& g : got) fwrite(g.data(), 1, (size_t)W * H, q); fclose(q); }
}
