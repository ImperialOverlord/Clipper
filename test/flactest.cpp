// Encode raw s16le -> .flac with flac.h. Usage: flactest in.raw rate ch out.flac
#include "../src/flac.h"
#include <cstdio>
int main(int argc, char** argv) {
    FILE* f = fopen(argv[1], "rb"); int rate = atoi(argv[2]), ch = atoi(argv[3]);
    std::vector<int16_t> pcm; int16_t b[4096]; size_t r;
    while ((r = fread(b, 2, 4096, f)) > 0) pcm.insert(pcm.end(), b, b + r);
    fclose(f);
    size_t frames = pcm.size() / ch;
    auto hdr = flac_header(rate, ch, frames);
    FILE* o = fopen(argv[4], "wb"); fwrite(hdr.data(), 1, hdr.size(), o);
    std::vector<uint8_t> fr; size_t total = hdr.size();
    for (size_t s = 0, k = 0; s < frames; s += 4096, k++) {
        int n = (int)std::min<size_t>(4096, frames - s);
        flac_frame(fr, &pcm[s * ch], n, ch, (uint32_t)k, rate);
        fwrite(fr.data(), 1, fr.size(), o); total += fr.size();
    }
    fclose(o);
    printf("pcm %zu bytes -> flac %zu bytes (%.1f%%)\n", pcm.size() * 2, total, 100.0 * total / (pcm.size() * 2));
}
