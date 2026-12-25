// The muxer's guards (src/mkv.h) and the audio edges (src/audioconv.h). Build: g++ -std=c++17 -O2 test/mux_check.cpp -o mux_check
#include "../src/mkv.h"
#include "../src/audioconv.h"
int main() {
    int fail = 0; auto ok = [&](const char* n, bool b) { printf("%-60s %s\n", n, b ? "ok" : "FAIL"); fail += !b; };
    MkvJob j; j.w = 64; j.h = 36; j.fps = 60; j.hvcc = {1}; auto add = [&](int64_t i, bool k) { auto v = std::make_shared<VPkt>(); v->idx = i; v->key = k; v->d = {0, 0, 0, 1, (uint8_t)i}; j.video.push_back(v); };
    add(100, true); add(98, false); add(99, false); add(103, false); add(101, false); add(102, false); add(102, false); add(104, false);   // an open group, and a time given twice
    MkvAudioTrack t; t.flac = false; auto a = std::make_shared<APkt>(); a->start = 0; a->d.assign(48000 * 4 * 2, 1000); t.pk.push_back(a); j.audio.push_back(t);
    FILE* f = tmpfile(); ok("written", mkv_write(j, f)); std::vector<uint8_t> b((size_t)ftell(f)); rewind(f); fread(b.data(), 1, b.size(), f); fclose(f);
    // simple blocks of track 1: A3, size, 81, relative time
    std::vector<int> times; std::vector<int> ids; for (size_t i = 0; i + 10 < b.size(); i++) if (b[i] == 0xA3 && b[i + 1] == 0x89 && b[i + 2] == 0x81) { times.push_back((int16_t)(b[i + 3] << 8 | b[i + 4])); ids.push_back(b[i + 10]); }
    ok("frames before the first keyframe are left out", std::find(ids.begin(), ids.end(), 98) == ids.end() && std::find(ids.begin(), ids.end(), 99) == ids.end());
    ok("every other frame is there, once", ids.size() == 5); auto s = times; std::sort(s.begin(), s.end()); ok("no time twice, none before the clip", std::adjacent_find(s.begin(), s.end()) == s.end() && s[0] == 0);
    // a tone that stops and starts: the largest step between two samples stays the tone's own
    Declick d; std::vector<int16_t> x(48000 * 2, 0); auto tone = [&](size_t i) { return (int16_t)(20000 * std::sin(2 * M_PI * 200 * i / 48000.0 + 1.2)); };
    for (size_t i = 0; i < 48000; i++) if (i < 10000 || i >= 20000) x[2 * i] = x[2 * i + 1] = tone(i);
    auto step = [&] { int m = 0; for (size_t i = 1; i < 48000; i++) m = std::max(m, std::abs(x[2 * i] - x[2 * i - 2])); return m; }; const int before = step();
    d.sound(&x[0], 10000, 2); d.silence(&x[20000], 480, 2); d.silence(&x[20960], 480, 2); d.sound(&x[40000], 28000, 2); const int after = step();
    printf("largest step %d -> %d\n", before, after); ok("no click where sound stops and starts", before > 15000 && after < 1200);
    ok("the tone itself is untouched", x[2 * 5000] == tone(5000) && x[2 * 30000] == tone(30000));
    printf(fail ? "FAILED\n" : "all ok\n"); return fail;
}
