#define main main_unused
#include "interp_groundtruth.cpp"
#undef main
// arrow cursor sprite (premultiplied YUV + alpha + invert), 12x19
static std::vector<uint8_t> sprite; static int SW = 12, SH = 19;
static void makeSprite() {
    sprite.assign(SW * SH * 5, 0);
    for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) {
        bool in = x <= y * 0.62 && y < 17 && !(y > 12 && x > 4 && x < 8 && y < 13);
        bool edge = in && (x == 0 || x >= (int)(y * 0.62) || y == 16);
        if (!in) continue;
        uint8_t* q = &sprite[5 * (y * SW + x)]; int Y = edge ? 16 : 235;
        q[0] = (uint8_t)Y; q[1] = 128; q[2] = 128; q[3] = 255;              // opaque: premultiplied == plain
    }
}
static void curPos(double t, float& x, float& y) { x = (float)(20 + 3000 * t); y = (float)(80 + 50 * sin(t * 25)); }
static void drawCursor(std::vector<uint8_t>& f, float cx, float cy) {     // composite like the recorder does (nearest pixel)
    int x0 = (int)floorf(cx + 0.5f), y0 = (int)floorf(cy + 0.5f);
    for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) {
        const uint8_t* q = &sprite[5 * (y * SW + x)]; if (!q[3]) continue;
        int X = x0 + x, Y = y0 + y; if (X < 0 || Y < 0 || X >= W || Y >= H) continue;
        f[Y * W + X] = q[0];
        f[W * H + (Y / 2) * W + (X / 2) * 2] = 128; f[W * H + (Y / 2) * W + (X / 2) * 2 + 1] = 128;
    }
}
static std::vector<std::vector<uint8_t>> runC(double srcFps, double interpFps, int step, bool withData) {
    CpuBackend be; InterpEngine e; InterpSettings s; s.srcFps = srcFps; s.interpFps = interpFps; s.outFps = 60; s.weights = blurW(interpFps, "gaussian_sym");
    e.init(&be, W, H, W, s); e.hasCursor = withData;
    if (withData) {
        std::vector<ic_cursor> tr; std::vector<uint64_t> sp;
        for (int i = 0; i < 96 * 2; i += step) { float cx, cy; curPos(i / 1920.0, cx, cy); tr.push_back(ic_cursor{1, floorf(cx + 0.5f), floorf(cy + 0.5f), SW, SH}); sp.push_back((uint64_t)(uintptr_t)sprite.data()); }
        e.setCursorTrack(tr, sp);
    }
    std::vector<std::vector<uint8_t>> outs; std::vector<uint8_t> ob(W * H * 3 / 2), f;
    e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); };
    e.emit = [&](uint64_t, int64_t) { outs.push_back(ob); return true; };
    for (int i = 0, j = 0; i < 96 * 2; i += step, j++) {
        double t = i / 1920.0; render(t, f); float cx, cy; curPos(t, cx, cy); drawCursor(f, cx, cy);
        uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, f.data(), f.size());
        e.pushFrame(b, j);
    }
    e.finish(); return outs;
}
static double psnrRegion(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int k) {   // around the cursor's path for output k
    double t = k / 60.0; float cx, cy; curPos(t, cx, cy); double se = 0; int n = 0;
    for (int y = std::max(0, (int)cy - 20); y < std::min(H, (int)cy + 40); y++) for (int x = std::max(0, (int)cx - 60); x < std::min(W, (int)cx + 60); x++) { double d = (double)a[y * W + x] - b[y * W + x]; se += d * d; n++; }
    return n ? 10 * log10(255.0 * 255.0 / (se / n + 1e-9)) : 99;
}
int main() {
    makeSprite();
    auto gt = runC(1920, 1920, 1, false), with = runC(240, 1920, 8, true), without = runC(240, 1920, 8, false);
    double a = 0, b = 0; int c = 0;
    for (size_t k = 1; k + 1 < std::min(gt.size(), with.size()); k++) { a += psnrRegion(gt[k], with[k], (int)k); b += psnrRegion(gt[k], without[k], (int)k); c++; }
    printf("fast cursor (3000 px/s), region around it vs true 1920fps Blur: with cursor data %.2f dB, motion-search only %.2f dB\n", a / c, b / c);
    for (auto* pr : {&gt, &with, &without}) { static int i = 0; const char* nm[] = {"cgt.yuv", "cwith.yuv", "cwithout.yuv"}; FILE* fo = fopen(nm[i++], "wb"); fwrite((*pr)[3].data(), 1, (*pr)[3].size(), fo); fclose(fo); }
}
