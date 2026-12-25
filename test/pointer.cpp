// The mouse pointer in recordings (src/pointer.h): whether one is painted at all, its data put together from the pieces written while
// capturing, through other picture sizes, cuts, joined clips and another frame rate (against what FFmpeg really makes of the files, frame by
// frame: every picture carries its number), and a pointer that got stuck in a recording taken out of the blurred picture.
//   g++ -O2 -std=c++17 -w -Isrc -Isrc/ffnvcodec test/pointer.cpp -o pointer -lpthread && ./pointer /tmp/some-empty-folder     (needs ffmpeg)
#include "../src/interp_engine.h"
#include "../src/blend.h"
#include "../src/export.h"
#include "../src/record_log.h"
#include <cstdarg>
static int bad = 0;
static void ok(bool c, const char* f, ...) { char t[400]; va_list a; va_start(a, f); vsnprintf(t, sizeof t, f, a); va_end(a); printf("%s %s\n", c ? "ok  " : "FAIL", t); bad += !c; }
static std::string dir;
static int sh(const std::string& c) { return system((c + " < /dev/null").c_str()); }
static std::wstring W(const std::string& s) { return std::wstring(s.begin(), s.end()); }
static CursorData::Shape arrow(int id, int w = 12, int h = 19, bool blank = false) {
    CursorData::Shape s; s.id = id; s.w = w; s.h = h; s.bgra.assign((size_t)w * h * 4, 0); s.inv.assign((size_t)w * h, 0); if (blank) return s;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (x <= y * w / h) { uint8_t* q = &s.bgra[4 * ((size_t)y * w + x)]; const bool e = !x || x == y * w / h || y == h - 1; q[0] = q[1] = q[2] = e ? 0 : 255; q[3] = 255; }
    return s;
}
// ---- is one showing
static void seen() {
    PtrSeen p; p.source(false); ok(!p.shows(), "nothing known yet: none"); p.say(true); ok(p.shows(), "Desktop Duplication says there is one");
    p.source(true); ok(!p.shows(), "a game's own frames take over: the one from before is gone (it stayed, stuck, up to 1.5)");
    for (int i = 0; i < 500; i++) p.say(false); ok(!p.shows(), "the game hides it: none, however long");
    p.say(true); ok(p.shows(), "a menu opens: there"); p.say(false); ok(!p.shows(), "and gone at once with it");
    p.source(false); p.say(true); p.look(false); ok(p.shows(), "one look at which Windows shows none isn't enough"); p.look(false); ok(!p.shows(), "two are: never drawn for long when Windows shows none"); p.look(true); ok(p.shows(), "back when it is");
}
// ---- pieces -> a clip
static CursorData piece(PtrGeo g, int W, int H, int64_t a, int64_t b, int shape, int vis, std::function<void(int64_t, int&, int&)> at) {
    CursorData c; c.srcW = g.sw; c.srcH = g.sh; c.dstX = g.dx; c.dstY = g.dy; c.dstW = g.dw; c.dstH = g.dh; c.encW = W; c.encH = H; c.hasRaw = c.hasLive = true; c.shapes.push_back(arrow(shape));
    for (int64_t f = a; f < b; f++) { CursorData::Sample s{f, 0, 0, shape, vis, f * 3, -f, 0, 0}; at(f, s.x, s.y); s.lx = s.x; s.ly = s.y; c.samples.push_back(s); if (vis) for (int k = 0; k < 4; k++) c.path.push_back({f * 1000000 - 1000000 + 250000 * k, s.x, s.y}); }
    return c;
}
static void whole() {
    const PtrGeo scr{1920, 1080, 0, 0, 1920, 1080}, game{1280, 720, 0, 0, 1920, 1080}, tall{800, 800, 420, 0, 1080, 1080};
    auto line = [](int64_t f, int& x, int& y) { x = (int)f; y = 300; };
    std::vector<CursorData> ps = {piece(scr, 1920, 1080, 1000, 1100, 5, 3, line), piece(game, 1920, 1080, 1100, 1160, 5, 3, line), piece(tall, 1920, 1080, 1160, 1190, 7, 3, line), piece(scr, 1920, 1080, 1190, 1400, 5, 3, line)};
    for (auto& p : ps) { CursorData c; if (!c.parse(p.serialize())) ok(false, "a piece reads back"); }
    CursorData c; ok(c.parse(ptrWhole(ps, 1050, 1300, 240)), "whole: reads back"); ok(ptrGeo(c) == scr && c.encW == 1920, "whole: at the scale most of it has"); ok(c.samples.size() == 250 && c.samples[0].frame == 0, "whole: %zu frames from 0", c.samples.size());
    int off = 0, shp = 0;
    for (auto& s : c.samples) {
        const int64_t f = s.frame + 1050; const bool g = f >= 1100 && f < 1160, t = f >= 1160 && f < 1190; const double X = g ? f * 1.5 : t ? 420 + f * 1.35 : (double)f, Y = g ? 450 : t ? 405 : 300; off += std::fabs(s.x - X) > 0.51 || std::fabs(s.y - Y) > 0.51 || s.vis != 3;
        const CursorData::Shape* q = nullptr; for (auto& z : c.shapes) if (z.id == s.shape) q = &z; shp += !q || q->w != (g ? 18 : t ? 17 : 12);
    }
    ok(!off, "whole: a game's frames of another size put where they were (%d off)", off); ok(!shp && c.shapes.size() == 3, "whole: the pointer at the size it was painted there (%d wrong, %zu images)", shp, c.shapes.size());
    int pth = 0; for (auto& q : c.path) pth += q.pos < -1000000 || q.pos >= 250 * 1000000ll; ok(!pth && c.path.size() >= 996, "whole: %zu path points, all within the clip", c.path.size());
    // a stretch that's missing (what was captured in the last moment before a crash) has no pointer
    std::vector<CursorData> gap = {ps[0]}; c = CursorData(); ok(c.parse(ptrWhole(gap, 1000, 1200, 240)) && c.samples.back().frame == 100 && !c.samples.back().vis && c.samples[99].vis == 3, "whole: past the last known frame nothing is claimed");
    gap = {ps[0], piece(scr, 1920, 1080, 1360, 1370, 5, 3, line)}; c = CursorData(); ok(c.parse(ptrWhole(gap, 1000, 1370, 240)) && c.samples[100].frame == 100 && !c.samples[100].vis && c.samples[101].frame == 360, "whole: nor across a hole");
    // images with nothing on them (what LWJGL games show instead of hiding the pointer)
    auto b = piece(scr, 1920, 1080, 0, 20, 5, 3, line); b.shapes = {arrow(5, 32, 32, true)}; c = CursorData(); c.parse(ptrWhole({b}, 0, 20, 60)); int v = 0; for (auto& s : c.samples) v += s.vis; ok(!v && c.shapes.empty(), "a blank image is no pointer");
    // many images: each once
    std::vector<CursorData> many; for (int i = 0; i < 6000; i++) { auto p = piece(scr, 1920, 1080, i * 2, i * 2 + 2, 100 + i, 3, line); p.shapes = {arrow(100 + i, 12, 19 + i % 18)}; many.push_back(std::move(p)); }
    c = CursorData(); const bool whole = c.parse(ptrWhole(many, 0, 12000, 360)); ok(whole && c.shapes.size() == 18, "an animated pointer's images are kept once (%zu)", c.shapes.size());
    // cut
    const auto all = ptrWhole(ps, 1000, 1400, 240); CursorData x, y; ok(x.parse(ptrCut(all, 60, 200)) && x.samples.front().frame == 0 && x.samples.back().frame == 139, "cut: counted from its first frame");
    y.parse(all); int d = 0; for (auto& s : x.samples) d += s.x != y.samples[(size_t)s.frame + 60].x; ok(!d, "cut: every frame keeps its own");
    CursorData thin; thin.parse(all); thin.samples.erase(thin.samples.begin() + 40, thin.samples.begin() + 90); x = CursorData(); x.parse(ptrCut(thin.serialize(), 60, 200)); ok(x.samples[0].frame == 0 && x.samples[0].x == thin.samples[39].x, "cut: a frame without its own takes the one before's along");
}
// ---- files: numbered pictures through Clipper's muxer
static const int FW = 160, FH = 64;
static std::vector<uint8_t> pic(int id) { std::vector<uint8_t> f((size_t)FW * FH * 3 / 2, 128); for (int y = 0; y < FH; y++) for (int x = 0; x < FW; x++) f[(size_t)y * FW + x] = (id >> (x / 10)) & 1 ? 200 : 50; return f; }
static int number(const uint8_t* f) { int id = 0; for (int b = 0; b < 16; b++) { int s = 0; for (int y = 8; y < 56; y++) for (int x = 3; x < 7; x++) s += f[(size_t)y * FW + b * 10 + x]; if (s > 125 * 48 * 4) id |= 1 << b; } return id; }
// frames id0.. at the slots given (Clipper leaves out the ones it couldn't capture), with sound and pointer data whose raw count is the picture's number
static std::string part(const char* name, int id0, const std::vector<int64_t>& slots, int fps, int bf, PtrGeo g, int shape, bool data = true) {
    const std::string yuv = dir + "/" + name + ".yuv", raw = dir + "/" + name + ".raw.mkv", out = dir + "/" + name + ".mkv";
    { FILE* f = fopen(yuv.c_str(), "wb"); for (size_t i = 0; i < slots.size(); i++) { auto p = pic(id0 + (int)i); fwrite(p.data(), 1, p.size(), f); } fclose(f); }
    char c[900]; snprintf(c, sizeof c, "ffmpeg -v error -y -f rawvideo -pix_fmt yuv420p -s %dx%d -r %d -i %s -c:v libx264 -preset ultrafast -crf 12 -bf %d -g %d -flags +cgop %s", FW, FH, fps, yuv.c_str(), bf, fps, raw.c_str()); if (sh(c)) ok(false, "ffmpeg %s", name);
    MkvReader rd; rd.open(W(raw).c_str()); MkvJob j; j.w = FW; j.h = FH; j.fps = fps; j.avc = true; j.hvcc = rd.tracks[0].priv; std::vector<int64_t> ts; for (auto& b : rd.blocks) ts.push_back(b.t); std::sort(ts.begin(), ts.end());
    for (auto& b : rd.blocks) { auto v = std::make_shared<VPkt>(); v->idx = 7000 + slots[(size_t)(std::lower_bound(ts.begin(), ts.end(), b.t) - ts.begin())]; v->key = b.key; rd.read(b, v->d); j.video.push_back(v); }
    MkvAudioTrack a; a.rate = 48000; a.ch = 2; a.flac = false; a.name = "Desktop"; const int64_t s0 = 7000ll * 48000 / fps, s1 = (7000 + slots.back() + 1) * 48000 / fps;
    for (int64_t s = s0 - 300; s < s1 + 500; s += 1024) { auto p = std::make_shared<APkt>(); p->start = s; p->d.assign(2048, 0); a.pk.push_back(p); } j.audio.push_back(a);
    if (data) {
        CursorData d; d.srcW = g.sw; d.srcH = g.sh; d.dstX = g.dx; d.dstY = g.dy; d.dstW = g.dw; d.dstH = g.dh; d.encW = FW; d.encH = FH; d.hasRaw = d.hasLive = true; d.shapes = {arrow(shape)};
        for (size_t i = 0; i < slots.size(); i++) d.samples.push_back({7000 + slots[i], (id0 + (int)i) % 70, 9, shape, 3, id0 + (int)i, 0, 5, 9}); j.cursorBlob = ptrWhole({d}, 7000, 7000 + slots.back() + 1, fps);
    }
    FILE* f = fopen(out.c_str(), "wb"); if (!mkv_write(j, f)) ok(false, "muxer %s", name); fclose(f); return out;
}
static std::vector<int> pictures(const std::string& f) {
    const std::string y = f + ".gray"; sh("ffmpeg -v error -y -i " + f + " -map 0:v -fps_mode passthrough -pix_fmt gray -f rawvideo " + y); std::vector<int> o; FILE* g = fopen(y.c_str(), "rb"); std::vector<uint8_t> b((size_t)FW * FH);
    while (g && fread(b.data(), 1, b.size(), g) == b.size()) o.push_back(number(b.data())); if (g) fclose(g); return o;
}
// the data in the file against the pictures in it: every frame's number is its own
static void check(const char* what, const std::string& f, bool pointer = true, int without = 0) {
    MkvReader rd; const auto pics = pictures(f); std::vector<uint8_t> b; CursorData c; if (!rd.open(W(f).c_str()) || !rd.readAtt("clipper-cursor.bin", b) || !c.parse(b)) { ok(!pointer, "%s: %s", what, pointer ? "NO pointer data" : "no pointer data, as it has to be"); return; }
    std::vector<int64_t> ms; for (auto& q : rd.blocks) if (q.track == 1) ms.push_back(q.t); std::sort(ms.begin(), ms.end()); const auto sl = ptrSlots(ms, mkvRate(rd.tracks[0].defDur)); size_t k = 0; int off = 0, worst = 0, none = 0;
    for (size_t i = 0; i < pics.size() && i < sl.size(); i++) { while (k + 1 < c.samples.size() && c.samples[k + 1].frame <= sl[i]) k++; if (!c.samples[k].vis) { none++; continue; } const int d = std::abs((int)c.samples[k].rx - pics[i]); off += d != 0; worst = std::max(worst, d); }
    ok(pointer && pics.size() == sl.size() && !pics.empty() && !off && none == without, "%s: %zu frames, the pointer of another frame in %d (by up to %d), none in %d", what, pics.size(), off, worst, none);
}
static std::vector<int64_t> run(int n, std::vector<int> skip = {}) { std::vector<int64_t> o; for (int i = 0; i < n; i++) if (std::find(skip.begin(), skip.end(), i) == skip.end()) o.push_back(i); return o; }
static std::string listOf(const std::vector<std::string>& in) { const std::string l = dir + "/list.txt"; FILE* f = fopen(l.c_str(), "wb"); for (auto& p : in) fprintf(f, "file '%s'\n", p.c_str()); fclose(f); return l; }
static PtrJoin joinOf(const std::vector<std::string>& in) { PtrJoin p; std::vector<std::wstring> w; for (auto& f : in) w.push_back(W(f)); p.read(w); return p; }
static void joins() {
    const PtrGeo g1{160, 64, 0, 0, 160, 64}, g2{80, 32, 0, 0, 160, 64};
    std::vector<int> holes; for (int i = 40; i < 60; i++) holes.push_back(i); for (int i = 100; i < 300; i += 7) holes.push_back(i);
    const auto a = part("a", 0, run(505, holes), 240, 2, g1, 3), b = part("b", 1000, run(311, {50, 51, 90}), 240, 0, g2, 4), c = part("c", 2000, run(400), 240, 2, g1, 3), n = part("n", 4000, run(130), 240, 0, g1, 3, false);
    check("a clip", a); check("a clip without any", n, false);
    auto stitch = [&](std::vector<std::string> in, const char* name) {
        const std::string o = dir + "/" + name; const PtrJoin p = joinOf(in); sh("ffmpeg -hide_banner -loglevel error -nostdin -y -f concat -safe 0 -i " + listOf(in) + " -i " + in.back() + " -map 0:v -map 0:a? -map_metadata 1 -c copy -f matroska " + o); ptrAttach(W(o).c_str(), p.make(W(o).c_str(), 0, true)); return o; };
    check("joined as they are", stitch({a, b, c}, "st1.mkv")); check("joined, one without data", stitch({a, n, c}, "st2.mkv"), true, 130);
    ok(!sh("ffmpeg -v error -xerror -i " + dir + "/st1.mkv -f null -"), "a file with the data added plays"); ok(!sh("ffprobe -v error " + dir + "/st1.mkv > " + dir + "/pr.txt 2>&1 && test ! -s " + dir + "/pr.txt"), "... and nothing in it is out of place");
    auto encode = [&](std::vector<std::string> in, const char* name, int fps, double skip) {
        const std::string o = dir + "/" + name; const PtrJoin p = joinOf(in); char ss[40] = "", t[300]; if (skip > 0.05) snprintf(ss, sizeof ss, " -ss %.3f", skip);
        snprintf(t, sizeof t, " -map 0:v:0 -map 0:a? -map_metadata 1%s -vf fps=%d -c:v libx264 -preset ultrafast -crf 12 -pix_fmt yuv420p -g %d -c:a copy -f matroska ", ss, fps, fps * 2);
        sh("ffmpeg -hide_banner -loglevel error -nostdin -y -threads 4 -f concat -safe 0 -i " + listOf(in) + " -i " + in.back() + t + o); ptrAttach(W(o).c_str(), p.make(W(o).c_str(), skip, false)); return o; };
    const auto s60 = part("s60", 5000, run(140, {30, 31}), 60, 0, g1, 3), s360 = part("s360", 6000, run(900, holes), 360, 2, g2, 4), s165 = part("s165", 8000, run(420), 165, 0, g1, 3);
    struct T { std::vector<std::string> in; int fps; double skip; }; int k = 0;
    for (auto& t : std::vector<T>{{{a}, 60, 0}, {{a, b, c}, 60, 0}, {{a, b, c}, 60, 1.237}, {{a, b, c}, 120, 3.0}, {{b, c}, 144, 0.7}, {{s360, a}, 60, 0.333}, {{s60, a, s165}, 60, 0.5}, {{s165, s60}, 60, 0}, {{s360}, 240, 0}, {{s360, c, s60}, 100, 2.01}}) {
        char nm[40], wh[80]; snprintf(nm, sizeof nm, "en%d.mkv", k++); snprintf(wh, sizeof wh, "%zu brought to %d fps from %.3f s", t.in.size(), t.fps, t.skip); check(wh, encode(t.in, nm, t.fps, t.skip)); }
    // cut without encoding, and out of a joined one
    std::wstring e; std::string i; struct C { std::string f; double at; }; for (auto& t : std::vector<C>{{a, 1.3}, {dir + "/st1.mkv", 2.6}, {s360, 1.1}}) { const std::string o = dir + "/tr.mkv"; const bool cut = losslessTrim(W(t.f), W(o), t.at, t.at + 1.1, {}, {}, {}, e, i); ok(cut, "%s", i.c_str()); check("cut without encoding", o); }
}
// ---- a recording found after a crash
static void log() {
    const std::string p = dir + "/r.cp28.recording"; FILE* f = fopen(p.c_str(), "wb+"); MkvAudioTrack a; a.rate = 48000; a.ch = 2; std::vector<uint8_t> cfg(30, 1); rec_log::begin(f, 1920, 1080, 480, false, cfg, {a});
    std::vector<uint8_t> v(900, 7); const PtrGeo g{1920, 1080, 0, 0, 1920, 1080};
    for (int64_t n = 0; n < 960; n++) {
        rec_log::append(f, {5000 + n, 900, n % 240 ? 0u : 1u}, v.data());
        if (n % 120 == 119) { const auto b = piece(g, 1920, 1080, 5000 + n - 119, 5000 + n + 1, 3, 3, [](int64_t q, int& x, int& y) { x = (int)(q - 5000); y = 5; }).serialize(); rec_log::append(f, {5000 + n - 119, (uint32_t)b.size(), rec_log::kPointer}, b.data()); } }
    fwrite("torn", 1, 4, f); rewind(f); MkvJob j; bool torn = false; std::vector<std::vector<uint8_t>> ptr; const bool got = rec_log::recover(f, j, torn, &ptr);
    ok(got && torn && j.video.size() == 960 && ptr.size() == 8, "a 480 fps recording is found after a crash, with the pointer's data (%zu frames, %zu pieces)", j.video.size(), ptr.size()); fclose(f);
    std::vector<CursorData> ps; for (auto& b : ptr) { CursorData c; if (c.parse(b)) ps.push_back(c); } CursorData c; ok(c.parse(ptrWhole(ps, 5000, 5960, 480)) && c.samples.size() == 960 && c.samples[777].x == 777, "... frame by frame");
}
// ---- a pointer stuck in a recording made before, blurred
static void stuck() {
    const int w = 480, h = 272, N = 40; const CursorData::Shape s = arrow(1, 12, 19);
    auto tex = [](double x, double y) { return 120 + 45 * std::sin(x * 0.21 + std::sin(y * 0.09) * 2) + 40 * std::sin(y * 0.17 + x * 0.05); };
    auto scene = [&](int i, bool ptr) {
        std::vector<uint8_t> f((size_t)w * h * 3 / 2, 128); for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) f[(size_t)y * w + x] = (uint8_t)std::lround(tex(x + 1.0 * i, y));
        if (ptr) for (int y = 0; y < 19; y++) for (int x = 0; x < 12; x++) if (s.bgra[4 * (y * 12 + x) + 3]) f[(size_t)(190 + y) * w + 380 + x] = s.bgra[4 * (y * 12 + x)] ? 235 : 16; return f; };
    CursorData c; c.srcW = c.encW = c.dstW = w; c.srcH = c.encH = c.dstH = h; c.hasLive = c.hasRaw = true; c.shapes = {s};
    for (int i = 0; i < N; i++) c.samples.push_back({i, 380, 190, 1, 1, i * 11, 0, 240, 136});   // (the game holds the mouse in the middle; the counts go on)
    auto count = [](const std::vector<uint8_t>& v) { return (int)std::count(v.begin(), v.end(), 1); };
    ok(count(ptrStuck(c, 60)) == N, "stuck: told by the mouse being used elsewhere");
    auto t1 = c; for (auto& q : t1.samples) { q.lx = q.x; q.ly = q.y; } ok(!count(ptrStuck(t1, 60)), "stuck: not one that's where the mouse is");
    auto t2 = c; for (auto& q : t2.samples) q.rx = 0; ok(!count(ptrStuck(t2, 60)), "stuck: not while the mouse isn't used");
    auto t3 = c; for (auto& q : t3.samples) q.vis = PTR_PAINTED; ok(!count(ptrStuck(t3, 60)), "stuck: not what Clipper paints now (it can't be)");
    int sw = 0, shh = 0; std::vector<uint8_t> spr = c.sprite(s, sw, shh);
    std::vector<std::array<int, 2>> rows; for (int y = 0; y < shh; y++) { int a = 0, b = 0; for (int x = 0; x < sw; x++) if (spr[5 * (y * sw + x) + 3]) { if (b <= a) a = x; b = x + 1; } rows.push_back({a, b}); }
    struct Way { double ifps; bool cont, hud; int move; }; for (auto& q : std::vector<Way>{{480, true, true, 7}, {480, false, true, 7}, {60, true, true, 7}, {480, true, true, 0}, {480, true, false, 7}, {60, true, false, 7}}) {
        auto go = [&](bool ptr, int vis) {
            CpuBackend be; InterpEngine e; InterpSettings t; t.srcFps = 60; t.interpFps = q.ifps; t.outFps = 60; t.weights.assign(q.ifps == 60 ? 1 : 8, q.ifps == 60 ? 1.0 : 0.125); t.continuous = q.cont; t.overlay = q.hud; e.init(&be, w, h, w, t);
            if (vis) { e.hasCursor = true; e.setCursorTrack(std::vector<ic_cursor>((size_t)N, ic_cursor{vis, 380, 190, sw, shh}), std::vector<uint64_t>((size_t)N, (uint64_t)(uintptr_t)spr.data())); if (vis == 2) e.goneRows[(uint64_t)(uintptr_t)spr.data()] = rows; }
            std::vector<std::vector<uint8_t>> o; std::vector<uint8_t> ob((size_t)w * h * 3 / 2); e.outBuf = [&](int64_t) { return (uint64_t)(uintptr_t)ob.data(); }; e.emit = [&](uint64_t, int64_t) { o.push_back(ob); return true; };
            for (int i = 0; i < N; i++) { auto f = scene(i * q.move, ptr); uint64_t b = e.acquireFrame(); memcpy((void*)(uintptr_t)b, f.data(), f.size()); e.pushFrame(b, i); } e.finish(); return o; };
        const auto want = go(false, 0), was = go(true, 0), old = go(true, 1), fixed = go(true, 2);
        auto diff = [&](const std::vector<std::vector<uint8_t>>& o) { double d = 0; int n = 0; for (size_t k = 8; k + 8 < o.size(); k++) for (int y = 180; y < 220; y++) for (int x = 365; x < 405; x++) { d += std::abs(o[k][(size_t)y * w + x] - want[k][(size_t)y * w + x]); n++; } return d / std::max(1, n); };
        ok(diff(fixed) < (q.move ? 0.25 : 0.4) * diff(old), "stuck pointer out of the picture (%.0f steps a second%s%s%s): %.2f levels off round it; left alone %.2f, drawn again %.2f", q.ifps, q.cont ? ", no gaps" : "", q.hud ? "" : ", HUD protection off", q.move ? "" : ", still picture", diff(fixed), diff(was), diff(old));
        if (const char* d = getenv("SHOW")) for (auto* o : {&want, &old, &fixed}) { static int c = 0; FILE* f = fopen((std::string(d) + "/stuck" + std::to_string(c++) + ".y").c_str(), "wb"); fwrite((*o)[20].data(), 1, (size_t)w * h, f); fclose(f); }
    }
}
int main(int n, char** v) {
    setvbuf(stdout, nullptr, _IONBF, 0); dir = n > 1 ? v[1] : "/tmp"; const std::string only = n > 2 ? v[2] : ""; auto on = [&](const char* k) { return only.empty() || only == k; };
    if (on("seen")) seen(); if (on("whole")) whole(); if (on("log")) log(); if (on("joins")) joins(); if (on("stuck")) stuck();
    printf("%s\n", bad ? "FAILED" : "all ok"); return bad ? 1 : 0;
}
