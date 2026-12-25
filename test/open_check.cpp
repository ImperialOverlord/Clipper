// Opening a clip (MkvReader in src/blend.h): where every frame is, read several clusters at a time. Same list as one after the other;
// timed with the file out of memory when run as root.   g++ -O2 -std=c++17 -w -Isrc -Isrc/ffnvcodec test/open_check.cpp -o open_check -lpthread
#include "../src/blend.h"
#include <unistd.h>
int main(int c, char** v) {
    const std::string p = "/tmp/open_check.mkv"; const int fps = 360, secs = c > 1 ? atoi(v[1]) : 60;
    { MkvJob j; j.w = 64; j.h = 36; j.fps = fps; j.hvcc = {1}; auto d = std::vector<uint8_t>(20000, 7);
      for (int i = 0; i < fps * secs; i++) { auto k = std::make_shared<VPkt>(); k->idx = i; k->key = i % (2 * fps) == 0; k->d = d; k->d.resize(9000 + i * 7919 % 11000); j.video.push_back(k); }
      MkvAudioTrack t; t.flac = false; auto a = std::make_shared<APkt>(); a->start = 0; a->d.assign((size_t)48000 * secs * 2, 100); t.pk.push_back(a); j.audio.push_back(t);
      FILE* f = fopen(p.c_str(), "wb"); setvbuf(f, 0, _IOFBF, 1 << 20); if (!mkv_write(j, f)) { printf("write failed\n"); return 2; } fclose(f); }
    std::wstring w(p.begin(), p.end()); std::vector<MkvBlockRef> one, many; double ms[2];
    for (int k = 0; k < 2; k++) {
        sync(); if (FILE* q = fopen("/proc/sys/vm/drop_caches", "w")) { fputs("1", q); fclose(q); }
        auto t = std::chrono::steady_clock::now(); MkvReader r;
        if (k == 0) { r.f = fopen(p.c_str(), "rb"); fseeko(r.f, 0, SEEK_END); r.fsize = ftello(r.f); int64_t ct = 0; r.parse(0, r.fsize, 0, nullptr, ct); for (auto& q : r.clusters) { ct = 0; r.parse(q.first, q.second, 7, nullptr, ct); } one = r.blocks; }
        else { if (!r.open(w.c_str())) { printf("open failed\n"); return 2; } many = r.blocks; }
        ms[k] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
    }
    bool same = one.size() == many.size() && one.size() > (size_t)fps * secs; for (size_t i = 0; same && i < one.size(); i++) same = one[i].track == many[i].track && one[i].t == many[i].t && one[i].off == many[i].off && one[i].size == many[i].size && one[i].key == many[i].key;
    printf("%zu frames and sound blocks: one after the other %.0f ms, side by side %.0f ms, %s\n", one.size(), ms[0], ms[1], same ? "same list - all ok" : "FAILED: lists differ"); remove(p.c_str()); return !same;
}
