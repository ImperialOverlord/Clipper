// Static crosshair over a fast turn: a textured game scene pans (accelerates to TOP px/s and back), a small crosshair dot
// (4x4 white, dark outline) and a HUD panel stay put. Input has light compression-like noise. 240 fps -> 1920 -> 60 vs
// ideal: the scene's continuous motion blur with the crosshair and HUD drawn sharp on top.
// Reports: whole frame, around the crosshair (48x48), and the crosshair dot itself.
#include "../src/interp_engine.h"

#include <cstdio>
#include <cmath>
#include <vector>
#include <chrono>
#include <cstdlib>
static const int W = 640, H = 360, TW = 8192;
static std::vector<float> tex;
static unsigned hsh(int a, int b) { unsigned n = a * 374761393u + b * 668265263u; n = (n ^ (n >> 13)) * 1274126177u; return n ^ (n >> 16); }
static double TOP = 3000;
static double cam(double t) {                     // smooth turn: 0 -> TOP px/s -> 0 over 0.5 s, then back the other way
    double T = 0.5, a = fmod(t, 2 * T), sgn = a < T ? 1 : -1; a = fmod(a, T);
    double base = floor(t / (2 * T)) * 0;          // net zero per cycle
    // position = integral of TOP * sin^2(pi a / T)
    double p = TOP * (a / 2 - T / (4 * M_PI) * sin(2 * M_PI * a / T));
    double full = TOP * T / 2;
    return base + (sgn > 0 ? p : full - p) + 200;
}
static int SW = 0, HIT = 0, CNT = 0, SHD = 0; static double TSW = 0.5;
static int OVL = 1, XH = 0, SKY = 0, HUDV = 0, NOISE = 2; static double DARK = 1.0;
static void render(double t, std::vector<uint8_t>& f, int noiseSeed) {
    f.assign(W * H * 3 / 2, 128);
    double c = cam(t); int ci = (int)floor(c); float fr = (float)(c - ci);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        int u = ((x + ci) % TW + TW) % TW, u1 = (u + 1) % TW;
        float v = tex[y * TW + u] * (1 - fr) + tex[y * TW + u1] * fr;
        if (SKY && y < H / 2 + 24) v = 170.f + 30.f * (float)y / (float)H + 6.f * sinf((float)(x + 0.3 * c) * 0.004f);   // flat bright sky, very soft clouds
        v = 16.f + (v - 16.f) * (float)DARK;
        if (noiseSeed >= 0 && NOISE > 0) v += (float)((int)(hsh(x * 7 + noiseSeed, y) % (2 * NOISE + 1)) - NOISE);
        f[y * W + x] = (uint8_t)std::min(255.f, std::max(0.f, v + 0.5f));
    }
    // HUD panel bottom-left with "text"
    for (int y = H - 40; y < H - 10; y++) for (int x = 10; x < 160; x++) {
        bool tx = (y - H + 34) % 10 < 5 && x % 6 < 4 && hsh(x / 6, y / 10) % 3; int v = tx ? 230 : 40;
        if (HUDV == 1) { float b = f[y * W + x]; v = (int)(tx ? 0.15f * b + 0.85f * 230.f : 0.45f * b + 0.55f * 30.f); }
        f[y * W + x] = (uint8_t)v; }
    // crosshair styles (XH env): dot = 4x4 white dot with dark outline; inv = Minecraft "+" (2 px thick, 14 long) that
    // inverts what's behind it; trans = see-through green "+" (50%); thin = 1 px white "+" with gap, no outline
    int cx = W / 2, cy = H / 2;
    bool third = (SW == 1 && t >= TSW) || (SW == 2 && t < TSW) || (SW == 3 && t >= TSW && t < TSW + 0.25);
    if (third) {                                     // 3rd person: no crosshair, a still player body in the middle (flat colours, crisp edges)
        for (int y = -22; y < 30; y++) for (int x = -12; x < 12; x++) {
            int v = y < -10 ? (abs(x) < 7 ? 70 : -1) : (y < 12 ? (abs(x) < 10 ? (x > 2 && y > -4 && y < 6 ? 150 : 95) : -1) : (abs(x) < 8 ? 55 : -1));
            if (v >= 0) f[(cy + y) * W + cx + x] = (uint8_t)v; }
        return; }
    if (SHD) {                                       // HUD number like Overwatch's: white anti-aliased digits with a soft translucent dark shadow
        static float glyph[14][26]; static bool init = false;
        if (!init) { init = true; for (int yy = 0; yy < 14; yy++) for (int xx = 0; xx < 26; xx++) {
            float v = 0; int d = xx / 9, gx = xx % 9; if (gx < 7) { bool on = (gx == 0 || gx == 6 || yy == 0 || yy == 13 || (yy == 6 && d == 1)) && !(d == 0 && gx > 0 && yy > 0 && yy < 13 && gx < 6);
                if (d == 0) on = gx == 3; v = on ? 1.f : 0.f; } glyph[yy][xx] = v; } }
        int ox = cx - 13, oy = cy + 24;
        for (int yy = -3; yy < 17; yy++) for (int xx = -3; xx < 29; xx++) {
            float sh = 0, gl = 0;
            for (int dy = -2; dy <= 2; dy++) for (int dx = -2; dx <= 2; dx++) { int Y = yy + dy, X = xx + dx; if (Y >= 0 && Y < 14 && X >= 0 && X < 26) sh = std::max(sh, glyph[Y][X] * (1.f - 0.15f * (abs(dx) + abs(dy)))); }
            if (yy >= 0 && yy < 14 && xx >= 0 && xx < 26) gl = glyph[yy][xx];
            uint8_t& q = f[(oy + yy) * W + ox + xx]; float v = q * (1.f - 0.55f * sh); v = v * (1.f - gl) + 245.f * gl; q = (uint8_t)std::min(255.f, v + 0.5f);
        } }
    if (CNT) {                                       // a HUD counter ticking up (3 digits, new value every 2 frames) below the crosshair
        int val = (int)(t * 120.0) % 1000;
        for (int d = 0; d < 3; d++) { int dig = (val / (d == 0 ? 100 : d == 1 ? 10 : 1)) % 10;
            for (int yy = 0; yy < 10; yy++) for (int xx = 0; xx < 6; xx++) {
                bool on = (xx == 0 || xx == 5 || yy == 0 || yy == 9 || yy == 4) && (hsh(dig * 7 + xx, yy) % 4 != 0);
                if (on) f[(cy + 20 + yy) * W + cx - 12 + d * 8 + xx] = 240; } } }
    if (HIT && fmod(t, 0.2) >= 0.05 && fmod(t, 0.2) < 0.12)       // hit marker: an "X" around the crosshair, pops in and out (70 ms)
        for (int k = 4; k < 11; k++) for (int s = 0; s < 4; s++) { int sx = (s & 1) ? 1 : -1, sy = (s & 2) ? 1 : -1;
            for (int d = 0; d < 2; d++) { int x = cx + sx * k + d, y = cy + sy * k; f[y * W + x] = HIT == 2 ? 200 : 245; } }
    if (XH == 0) { for (int y = -3; y < 3; y++) for (int x = -3; x < 3; x++) f[(cy + y) * W + cx + x] = (x < -2 || y < -2 || x > 1 || y > 1) ? 20 : 240; }
    else for (int y = -7; y < 7; y++) for (int x = -7; x < 7; x++) {
        uint8_t& q = f[(cy + y) * W + cx + x];
        if (XH == 1) { if ((y == -1 || y == 0) || (x == -1 || x == 0)) q = (uint8_t)(255 - q); }
        else if (XH == 2) { if ((y == -1 || y == 0) || (x == -1 || x == 0)) q = (uint8_t)((q + 150) / 2); }
        else if (XH == 3) { if ((y == 0 && abs(x) > 2) || (x == 0 && abs(y) > 2)) q = 250; }
    }
}
static bool inXH(int x, int y) { int dx = x - W / 2, dy = y - H / 2;
    if (XH == 0) return dx >= -3 && dx < 3 && dy >= -3 && dy < 3;
    if (dx < -7 || dx >= 7 || dy < -7 || dy >= 7) return false;
    if (XH == 3) return (dy == 0 && abs(dx) > 2) || (dx == 0 && abs(dy) > 2);
    return dy == -1 || dy == 0 || dx == -1 || dx == 0; }
int main(int argc, char** argv) {
    if (getenv("TOP")) TOP = atof(getenv("TOP"));
    if (getenv("XH")) XH = atoi(getenv("XH")); if (getenv("SW")) SW = atoi(getenv("SW")); if (getenv("HIT")) HIT = atoi(getenv("HIT")); if (getenv("CNT")) CNT = atoi(getenv("CNT")); if (getenv("SHD")) SHD = atoi(getenv("SHD")); if (getenv("TSW")) TSW = atof(getenv("TSW"));
    if (getenv("SKY")) SKY = atoi(getenv("SKY")); if (getenv("HUDV")) HUDV = atoi(getenv("HUDV")); if (getenv("NOISE")) NOISE = atoi(getenv("NOISE")); if (getenv("DARK")) DARK = atof(getenv("DARK"));
    tex.resize((size_t)TW * H);
    for (int y = 0; y < H; y++) for (int u = 0; u < TW; u++) {
        float v = 90 + 35 * sinf(u * 0.031f) * cosf(y * 0.043f) + (float)(hsh(u / 16, y / 16) % 50) + ((u / 64 + y / 48) % 2) * 25;
        if (u % 97 < 3) v += 60;                     // thin bright posts (sharp edges)
        tex[(size_t)y * TW + u] = v;
    }
    double SFPS = getenv("SRCFPS") ? atof(getenv("SRCFPS")) : 240.0;
    CpuBackend be; InterpSettings s; s.srcFps = SFPS; s.interpFps = 1920; s.outFps = 60; s.weights.assign(33, 1.0 / 33);
    s.linear = false;                                // references average in gamma space
    if (getenv("AUTO30")) { s.hq=s.accurate=s.sharp=s.hudSharp=true; s.sampleStep=.5f; s.noBlocks=1; }
    if (getenv("NOOVL")) s.overlay = false;
    if (getenv("NORETIME")) s.retime = false;
    if (getenv("NOCONF")) s.confFallback = false;
    if (getenv("HUDBLEND")) s.hudSharp = false;
    if (getenv("HUDSHARP")) s.hudSharp = true;
    InterpEngine e; e.init(&be, W, H, W, s);
    const int NF = (int)SFPS;
    std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2), f;
    e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); }; std::vector<uint8_t> snapP, snapQ; std::vector<int8_t> snapA; std::vector<int16_t> snapB; int SNAP = getenv("SNAP") ? atoi(getenv("SNAP")) : -1;
    e.emit = [&](uint64_t, int64_t) { if ((int)outs.size() == SNAP && e.ovlC && getenv("FITROW")) { float* S = ic_ovl_S((ic_u8*)(uintptr_t)e.ovlC, W, H); size_t N = (size_t)W * H; int y = H / 2; for (int x = W / 2 - 8; x < W / 2 + 8; x++) { size_t o = (size_t)y * W + x; float al, be, f = ic_ovl_fit(S, N, o, &al, &be); float n = S[o], in = n > 0 ? 1 / n : 0, mp = S[N + o] * in, mo = S[2 * N + o] * in, vp = S[3 * N + o] * in - mp * mp, vo = S[4 * N + o] * in - mo * mo, cv = S[5 * N + o] * in - mp * mo; printf("x%+d n%.1f mp%.0f mo%.0f vp%.0f vo%.0f cv%.0f al%.2f be%.0f f%.2f C%d\n", x - W / 2, n, mp, mo, vp, vo, cv, al, be, f, ((uint8_t*)(uintptr_t)e.ovlC)[o]); } } if ((int)outs.size() == SNAP && e.ovlC) { const uint8_t* P = (const uint8_t*)(uintptr_t)e.ovlC + W * H; snapP.assign(P, P + W * H); snapQ.assign(P + W * H, P + 2 * W * H); const uint8_t* C = (const uint8_t*)(uintptr_t)e.ovlC; size_t N = (size_t)W * H; snapA.assign((const int8_t*)(C + 3 * N), (const int8_t*)(C + 3 * N) + N); snapB.assign((const int16_t*)(C + 4 * N), (const int16_t*)(C + 4 * N) + N); } outs.push_back(ob); return true; };
    auto t0 = std::chrono::steady_clock::now();
    for (int j = 0; j < NF; j++) { render(j / SFPS, f, j * 131); uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, f.data(), f.size()); e.pushFrame(b, j); }
    if (getenv("XHROW") && !snapP.empty()) { int y = H / 2 - 1; printf("snapshot row y=%d: x P alpha beta\n", y); for (int x = W / 2 - 9; x < W / 2 + 9; x++) printf("  x%d P%3d  a%+4d  b%7.1f\n", x, snapP[y * W + x], snapA[y * W + x], snapB[y * W + x] / 8.0); }
    if (getenv("XHPIX") && e.ovlC) { const uint8_t* C = (const uint8_t*)(uintptr_t)e.ovlC; size_t N = (size_t)W * H;
        int y = H / 2 - 5; printf("final state, column y=%d: x, P, AI, BI/8\n", y);
        for (int x = W / 2 - 3; x < W / 2 + 3; x++) printf("  x%d P%d AI%d BI%.1f\n", x, C[N + y * W + x], ((const signed char*)(C + 3 * N))[y * W + x], ((const short*)(C + 4 * N))[y * W + x] / 8.0); }
    if (getenv("XHMASK") && !snapP.empty()) { for (int y = H / 2 - 9; y < H / 2 + 9; y++) { for (int x = W / 2 - 11; x < W / 2 + 11; x++) printf("%4d", snapP[y * W + x]); printf("\n"); } }
    if (SNAP >= 0 && !getenv("XHMASK") && !snapP.empty()) for (int y = H - 40; y < H - 8; y++) { for (int x = 8; x < 168; x++) { int m = snapP[y * W + x]; printf("%c", m > 180 ? '#' : (m > 60 ? '+' : (snapQ[y * W + x] ? ',' : '.'))); } printf("\n"); }
    if (getenv("PANMASK") && e.ovlC) { const uint8_t* P = (const uint8_t*)(uintptr_t)e.ovlC + W * H; const uint8_t* Q = P + W * H;
        for (int y = H - 40; y < H - 8; y += 1) { for (int x = 6; x < 130; x += 1) { int m = P[y * W + x]; printf("%c", m > 180 ? '#' : (m > 60 ? '+' : (Q[y * W + x] ? ',' : '.'))); } printf("\n"); } }
    if (getenv("MASKDBG") && e.ovlC) { const uint8_t* P = (const uint8_t*)(uintptr_t)e.ovlC + W * H; int in = 0, inm = 0, out = 0;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { int m = P[y * W + x]; if (inXH(x, y)) { in++; inm += m > 128; } else out += m > 128; }
        printf("mask: crosshair %d/%d pixels, elsewhere %d\n", inm, in, out);
        float* S = ic_ovl_S((ic_u8*)(uintptr_t)e.ovlC, W, H); size_t N = (size_t)W * H;
        for (int y = H/2 - 3; y < H/2 + 3; y++) { for (int x = W/2 - 10; x < W/2 + 9; x++) { float al, be; ic_ovl_fit(S, N, (size_t)y*W+x, &al, &be);
            printf("%3d:%+.1f ", P[y*W+x], al); } printf("\n"); }
        int pts[][2] = {{W/2, H/2 - 5}, {W/2 - 5, H/2}, {W/2 - 1, H/2 + 4}, {W/2 + 6, H/2 - 1}};
        for (auto& q : pts) { size_t o = (size_t)q[1] * W + q[0]; float al, be; float f = ic_ovl_fit(S, N, o, &al, &be);
            float n = S[o], mp = S[N+o]/n, mo = S[2*N+o]/n; printf("  px %d,%d n %.1f mp %.1f mo %.1f alpha %.2f beta %.1f fit %.2f\n", q[0], q[1], n, mp, mo, al, be, f); } }
    e.finish(); double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    double tot = 0, near = 0, dot = 0, worstDot = 0, panel = 0, swc = 0; int n = 0, nsw = 0; long outl = 0, outlMax = 0; std::vector<double> acc(W * H);
    for (size_t k = 2; k + 2 < outs.size(); k++) {
        std::fill(acc.begin(), acc.end(), 0.0); const int per = 8;
        for (int i = 0; i < 33 * per; i++) { double t = (k * 32.0 - 16.5 + (i + 0.5) / per) / 1920.0; render(std::max(0.0, t), f, -1); for (int q = 0; q < W * H; q++) acc[q] += f[q]; }
        double se = 0, sn = 0, sd = 0, sp = 0; int nn = 0, nd = 0, np = 0;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            double d = outs[k][y * W + x] - acc[y * W + x] / (33 * per); se += d * d;
            if (abs(x - W / 2) < 24 && abs(y - H / 2) < 24) { sn += d * d; nn++; }
            if (inXH(x, y)) { sd += d * d; nd++; }
            if (x >= 2 && x < 168 && y >= H - 48 && y < H - 2) { sp += d * d; np++; }
        }
        if (getenv("PANMAP") && k >= 20) { static std::vector<double> pm(W * H); static int npm = 0; npm++;
            for (int q = 0; q < W * H; q++) pm[q] += fabs(outs[k][q] - acc[q] / (33 * per));
            if (k + 3 == outs.size()) for (int by = (H - 56) / 4; by < H / 4; by++) { for (int bx = 0; bx < 46; bx++) { double e = 0; for (int yy = 0; yy < 4; yy++) for (int xx = 0; xx < 4; xx++) e += pm[(by * 4 + yy) * W + bx * 4 + xx]; e /= 16.0 * npm; printf("%c", e < 0.6 ? '.' : e < 1.5 ? ':' : e < 3 ? 'o' : e < 6 ? 'O' : '#'); } printf("\n"); } }
        if (getenv("ERRDUMP") && k >= 6) { static std::vector<double> ed(W * H); static int nd2 = 0; nd2++;
            for (int q = 0; q < W * H; q++) ed[q] += fabs(outs[k][q] - acc[q] / (33 * per));
            FILE* g = fopen(getenv("ERRDUMP"), "wb"); for (int q = 0; q < W * H; q++) { float v = (float)(ed[q] / nd2); fwrite(&v, 4, 1, g); } fclose(g); }
        if (getenv("ERRMAP") && k >= 20) { static std::vector<double> em(W * H); static int ne = 0; ne++;
            for (int q = 0; q < W * H; q++) em[q] += fabs(outs[k][q] - acc[q] / (33 * per));
            if (k + 3 == outs.size()) for (int y = H/2 - 9; y < H/2 + 9; y++) { for (int x = W/2 - 11; x < W/2 + 10; x++) printf("%4.0f", em[y * W + x] / ne); printf("\n"); } }
        { long o = 0; for (int y = H / 2 - 30; y < H / 2 + 32; y++) for (int x = W / 2 - 24; x < W / 2 + 24; x++) o += fabs(outs[k][y * W + x] - acc[y * W + x] / (33 * per)) > 25;
          if (k > 6) { outl += o; outlMax = o > outlMax ? o : outlMax; }
          if (getenv("OUTF") && o) { printf("k%zu outliers %ld:", k, o); for (int y = H / 2 - 30; y < H / 2 + 32; y++) for (int x = W / 2 - 24; x < W / 2 + 24; x++) { double d = outs[k][y * W + x] - acc[y * W + x] / (33 * per); if (fabs(d) > 25) printf(" (%d,%d %+.0f)", x - W / 2, y - H / 2, d); } printf("\n"); }
          if (SW && k * 32.0 / 1920.0 >= (SW == 3 ? TSW + 0.27 : TSW + 0.02)) { double e2 = 0; int m = 0; for (int y = H / 2 - 30; y < H / 2 + 32; y++) for (int x = W / 2 - 24; x < W / 2 + 24; x++) { double d = outs[k][y * W + x] - acc[y * W + x] / (33 * per); e2 += d * d; m++; } swc += 10 * log10(65025 / (e2 / m + 1e-9)); nsw++; } }
        double pd = 10 * log10(65025 / (sd / nd + 1e-9));
        if (getenv("PANFRAMES")) printf("k%zu panel %.1f  cam speed %.0f px/s\n", k, 10 * log10(65025 / (sp / np + 1e-9)), (cam((k * 32.0 + 16) / 1920.0 + 0.002) - cam((k * 32.0 + 16) / 1920.0 - 0.002)) / 0.004);
        panel += 10 * log10(65025 / (sp / np + 1e-9)); tot += 10 * log10(65025 / (se / (W * H) + 1e-9)); near += 10 * log10(65025 / (sn / nn + 1e-9)); dot += pd; n++;
        if (getenv("PERF")) printf("k%zu dot %.1f near %.1f\n", k, pd, 10 * log10(65025 / (sn / nn + 1e-9)));
        if (k > 6 && (worstDot == 0 || pd < worstDot)) worstDot = pd;
        if (getenv("XHPIX") && (int)k == (getenv("XHK") ? atoi(getenv("XHK")) : 20)) { int y = H / 2 - 1; printf("frame 20 row y=%d: out / ideal\n", y); for (int x = W / 2 - 9; x < W / 2 + 9; x++) printf("  x%d %3d / %6.1f\n", x, outs[k][y * W + x], acc[y * W + x] / (33 * per)); }
        if (argc > 2 && (int)k == atoi(argv[2])) { FILE* fo = fopen("xh_dump.y", "wb"); fwrite(outs[k].data(), 1, W * H, fo);
            std::vector<uint8_t> r8(W * H); for (int q = 0; q < W * H; q++) r8[q] = (uint8_t)(acc[q] / (33 * per) + 0.5); fwrite(r8.data(), 1, W * H, fo); fclose(fo); }
    }
    if (SW) printf("after switch: centre %.2f dB | ", swc / nsw);
    printf("outliers >25 near centre: %.1f/frame (max %ld) | ", (double)outl / (n - 5), outlMax);
    printf("%-12s %5.0f px/s: whole %.2f | around crosshair %.2f | crosshair px %.2f (worst %.2f) | HUD panel %.2f dB  (%.1f s)\n",
           argc > 1 ? argv[1] : "", TOP, tot / n, near / n, dot / n, worstDot, panel / n, secs);
}
