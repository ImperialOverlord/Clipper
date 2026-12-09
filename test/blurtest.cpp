#include "/home/claude/clipper/src/blend.h"
#include <cstdio>
int main(int argc, char** argv) {
    // parse the user's config
    FILE* cf = fopen("blur-config.cfg", "rb"); std::string txt; char b[4096]; size_t r;
    while (cf && (r = fread(b, 1, sizeof b, cf)) > 0) txt.append(b, r); if (cf) fclose(cf);
    BlurSettings u = parseBlurConfig(txt);
    printf("your config -> blur %d amount %.2f out %d weighting %s std %.1f bound [%g,%g] | cbr %d %d Mbps (max %d) preset P%d | not supported:",
           u.blur, u.amount, u.outFps, u.weighting.c_str(), u.gStd, u.gB0, u.gB1, u.cbr, u.bitrateMbps, u.maxrateMbps, u.preset);
    for (auto& n : u.notes) printf(" [%s]", n.c_str()); printf("\n");
    // blender vs reference: dump outputs for synthetic frames
    double F = atof(argv[1]); BlurSettings s = u; s.weighting = argv[2]; s.amount = atof(argv[3]); s.outFps = 60;
    int W = 64, H = 36, N = atoi(argv[4]); size_t n = W * H * 3 / 2;
    BlurBlender bl; std::string err; if (!bl.init(W, H, F, s, err)) { printf("init: %s\n", err.c_str()); return 1; }
    FILE* o = fopen("bb_out.raw", "wb"); int outs = 0;
    bl.emit = [&](const uint8_t* f, int64_t k) { fwrite(f, 1, n, o); outs++; return true; };
    std::vector<uint8_t> fr(n);
    for (int i = 0; i < N; i++) { for (size_t p = 0; p < n; p++) fr[p] = (uint8_t)((i * 29 + p * 7 + (i * p) % 13) & 255); bl.add(fr.data(), i); }
    bl.finish(); fclose(o);
    printf("blended %d source frames at %.0f fps -> %d outputs\n", N, F, outs);
}
