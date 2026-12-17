#include "../src/blend.h"
int main() {
    std::vector<uint8_t> in; { FILE* f = fopen("in.hevc", "rb"); uint8_t b[65536]; size_t r; while ((r = fread(b, 1, sizeof b, f)) > 0) in.insert(in.end(), b, b + r); fclose(f); }
    std::vector<std::vector<uint8_t>> aus; std::vector<uint8_t> cur, params; bool vcl = false;
    mkv_each_nal(in.data(), in.size(), [&](const uint8_t* q, size_t l) { int t = (q[0] >> 1) & 0x3F; bool isv = t < 32; bool first = isv && (q[2] & 0x80);
        if ((t >= 32 && t <= 35 && vcl) || (first && vcl)) { aus.push_back(cur); cur.clear(); vcl = false; }
        if (t >= 32 && t <= 34 && aus.empty()) { params.insert(params.end(), {0, 0, 0, 1}); params.insert(params.end(), q, q + l); }
        cur.insert(cur.end(), {0, 0, 0, 1}); cur.insert(cur.end(), q, q + l); if (isv) vcl = true; });
    aus.push_back(cur);
    MkvJob j; j.w = 320; j.h = 180; j.fps = 60; j.hvcc = mkv_build_hvcc(params.data(), params.size());
    for (size_t i = 0; i < aus.size(); i++) { auto p = std::make_shared<VPkt>(); p->idx = i; int t = (aus[i][4] >> 1) & 0x3F; p->key = (t >= 16 && t <= 23) || t >= 32; mkv_annexb_to_len(aus[i].data(), aus[i].size(), p->d); j.video.push_back(p); }
    CursorData cd; cd.srcW = 2560; cd.srcH = 1440; cd.encW = 320; cd.encH = 180; cd.dstX = 0; cd.dstY = 0; cd.dstW = 320; cd.dstH = 180;
    CursorData::Shape sh; sh.id = 7; sh.w = 32; sh.h = 32; sh.bgra.assign(32 * 32 * 4, 0); sh.inv.assign(32 * 32, 0);
    for (int y = 0; y < 20; y++) for (int x = 0; x <= y / 2; x++) { uint8_t* q = &sh.bgra[4 * (y * 32 + x)]; q[0] = q[1] = q[2] = 255; q[3] = 255; }
    sh.inv[5 * 32 + 1] = 255; cd.shapes.push_back(sh);
    for (int i = 0; i < (int)aus.size(); i++) cd.samples.push_back({i, 100 + 20 * i, 300, 7, 1});
    j.cursorBlob = cd.serialize();
    FILE* o = fopen("cur.mkv", "wb"); bool ok = mkv_write(j, o); fclose(o);
    MkvReader r; std::wstring wn = L"cur.mkv"; r.open(wn.c_str()); std::vector<uint8_t> back; CursorData cd2;
    bool got = r.readAtt("clipper-cursor.bin", back) && cd2.parse(back);
    int sw, shh; auto spr = cd2.sprite(cd2.shapes[0], sw, shh);
    int opaque = 0; for (int q = 0; q < sw * shh; q++) opaque += spr[5 * q + 3] > 128;
    printf("write %s | attachment read back %s, identical %s | %zu samples, shape %dx%d -> sprite %dx%d at video scale (%d opaque px), white Y=%d\n",
           ok ? "ok" : "FAIL", got ? "ok" : "FAIL", back == j.cursorBlob ? "yes" : "NO", cd2.samples.size(), cd2.shapes[0].w, cd2.shapes[0].h, sw, shh, opaque, spr[3]);
}
