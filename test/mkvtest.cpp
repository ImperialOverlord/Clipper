// Linux test: feed x265 Annex B through the same code path Clipper uses.
#include "../src/mkv.h"
#include <cmath>
#include <map>
int main(int argc, char** argv) {
    FILE* f = fopen(argv[1], "rb"); std::vector<uint8_t> in; uint8_t buf[65536]; size_t r;
    while ((r = fread(buf, 1, sizeof buf, f)) > 0) in.insert(in.end(), buf, buf + r); fclose(f);
    // split into access units
    std::vector<std::vector<uint8_t>> aus; std::vector<uint8_t> cur; bool vcl = false;
    std::vector<uint8_t> params;
    mkv_each_nal(in.data(), in.size(), [&](const uint8_t* q, size_t l) {
        int t = (q[0] >> 1) & 0x3F; bool isv = t < 32; bool first = isv && (q[2] & 0x80);
        if ((t >= 32 && t <= 35 && vcl) || (first && vcl)) { aus.push_back(cur); cur.clear(); vcl = false; }
        if (t >= 32 && t <= 34 && aus.empty()) { params.insert(params.end(), {0, 0, 0, 1}); params.insert(params.end(), q, q + l); }
        cur.insert(cur.end(), {0, 0, 0, 1}); cur.insert(cur.end(), q, q + l);
        if (isv) vcl = true;
    });
    if (!cur.empty()) aus.push_back(cur);
    // x265 with B-frames: AUs come in decode order; read their PTS from ffprobe output (pts.txt)
    std::vector<int64_t> ptsOf; { FILE* pf = fopen(argv[3], "r"); long long v; while (fscanf(pf, "%lld", &v) == 1) ptsOf.push_back(v); fclose(pf); }
    MkvJob j; j.w = 640; j.h = 360; j.fps = 60; j.hvcc = mkv_build_hvcc(params.data(), params.size());
    int64_t off = 1000; // simulate buffer timeline offset
    for (size_t i = 120; i < aus.size(); i++) { // start at 2nd keyframe (decode index 120) like a real clip
        auto p = std::make_shared<VPkt>(); p->idx = off + ptsOf[i];
        int t = (aus[i][4] >> 1) & 0x3F; p->key = (t >= 16 && t <= 23) || t >= 32;
        mkv_annexb_to_len(aus[i].data(), aus[i].size(), p->d); j.video.push_back(p);
    }
    for (int a = 0; a < 3; a++) {
        MkvAudioTrack t; t.flac = a != 1; t.rate = a == 2 ? 44100 : 48000; t.ch = a == 1 ? 1 : 2; t.name = "Track " + std::to_string(a);
        int64_t total = (off + aus.size()) * t.rate / 60;
        for (int64_t s = 0; s < total; s += 2400) {
            auto p = std::make_shared<APkt>(); p->start = s;
            for (int k = 0; k < 2400; k++) for (int c = 0; c < t.ch; c++) p->d.push_back(int16_t(8000 * sin((s + k) * 2 * M_PI * (220 * (a + 1)) / t.rate)));
            t.pk.push_back(p);
        }
        j.audio.push_back(t);
    }
    FILE* o = fopen(argv[2], "wb"); bool ok = mkv_write(j, o); fclose(o);
    // second pass: same data, but served through j.load from a fake "disk" blob
    std::vector<uint8_t> disk;
    for (auto& v : j.video) { v->off = disk.size(); v->size = (uint32_t)v->d.size(); disk.insert(disk.end(), v->d.begin(), v->d.end()); v->d.clear(); }
    for (auto& a : j.audio) for (auto& c : a.pk) { c->off = disk.size(); c->bytes = (uint32_t)c->d.size() * 2; auto* b = (uint8_t*)c->d.data(); disk.insert(disk.end(), b, b + c->bytes); c->d.clear(); }
    j.load = [&](uint64_t off, uint32_t n, void* dst) { memcpy(dst, &disk[off], n); return true; };
    FILE* o2 = fopen((std::string(argv[2]) + ".disk.mkv").c_str(), "wb"); ok = mkv_write(j, o2) && ok; fclose(o2);
    printf("write %s, frames %zu, hvcC %zu bytes\n", ok ? "ok" : "FAILED", j.video.size(), j.hvcc.size());
    return !ok;
}
