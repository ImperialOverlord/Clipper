// The mouse pointer in recordings, beyond writing down where it was (CursorData: blend.h includes this right after it).
//
// Frame blending takes the pointer out of every frame and draws it again on its real path. For that the data has to say exactly what is
// painted into the picture: a pointer the data doesn't know about, or puts elsewhere, is blurred with the scene.
//  - PtrSeen   whether a pointer is drawn into a frame at all: never one that Windows isn't showing at that moment
//  - PtrClip   one clip's data although what's captured changed on the way (the screen, a game's window, a game's own frames): each has its
//              own size and its own place in the recorded picture
//  - ptrWhole  a clip's or recording's data put together from the pieces it's written down in while capturing (so what's found after a crash has it too)
//  - ptrCut    the data of a part of a clip
//  - PtrJoin   the data of clips joined, or brought to another frame rate, by FFmpeg (which leaves it out), and ptrAttach to put it in the file
//  - ptrStuck  recordings made by Game Capture's hook up to Clipper 1.5: a pointer painted where it last was, though the game had hidden it
#pragma once
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <string>
#include <vector>

// CursorData::Sample::vis: 0 no pointer; 1 there (seen in the picture: an old recording, or found in it); 3 painted by Clipper, exactly there
#define PTR_PAINTED 3

struct PtrSeen {
    bool on = false;                                                   // the source's word
    bool asks = false;                                                 // it has none (Graphics Capture without its pointer, a game's own frames): what Windows says at each frame counts, nothing else
    int hid = 0;                                                       // looks in a row at which Windows showed none
    void source(bool a) { asks = a; on = false; hid = 0; }             // something else is captured from here on: nothing is known of the last one's pointer
    bool shows() const { return on && hid < 2; }
    bool say(bool v) { const bool was = shows(); on = v; if (v && asks) hid = 0; return was != shows(); }   // the source's word (or, where it asks, Windows'). True: it changed
    // now and then, whatever the source: a pointer Windows doesn't show isn't drawn, however sure the source was the last time it said something
    bool look(bool shown) { const bool was = shows(); hid = shown ? 0 : std::min(hid + 1, 1000); return was != shows(); }
};

// where the captured picture lies in the recorded one
struct PtrGeo {
    int sw = 0, sh = 0, dx = 0, dy = 0, dw = 0, dh = 0;
    bool ok() const { return sw > 0 && sh > 0 && dw > 0 && dh > 0; }
    bool operator==(const PtrGeo& o) const { return sw == o.sw && sh == o.sh && dx == o.dx && dy == o.dy && dw == o.dw && dh == o.dh; }
    double kx() const { return (double)dw / sw; }
    double ky() const { return (double)dh / sh; }
    // a point of this picture as a point of b's: the same place in the recorded one
    void to(const PtrGeo& b, double x, double y, double& X, double& Y) const { X = (dx + x * kx() - b.dx) / b.kx(); Y = (dy + y * ky() - b.dy) / b.ky(); }
    void to(const PtrGeo& b, int& x, int& y) const { if (*this == b || x == INT32_MIN || !ok() || !b.ok()) return; double X, Y; to(b, x, y, X, Y); x = (int)std::lround(X); y = (int)std::lround(Y); }
};
static inline PtrGeo ptrGeo(const CursorData& c) { return {c.srcW, c.srcH, c.dstX, c.dstY, c.dstW, c.dstH}; }

// a pointer's image at another size (what's captured is drawn larger or smaller into the recorded picture than the rest of the clip)
static inline CursorData::Shape ptrShape(const CursorData::Shape& s, double kx, double ky) {
    CursorData::Shape o; o.w = std::min(1024, std::max(1, (int)std::ceil(s.w * kx - 1e-6))); o.h = std::min(1024, std::max(1, (int)std::ceil(s.h * ky - 1e-6)));
    o.bgra.assign((size_t)o.w * o.h * 4, 0); o.inv.assign((size_t)o.w * o.h, 0);
    for (int y = 0; y < o.h; y++) for (int x = 0; x < o.w; x++) {
        const double u = (x + 0.5) / kx - 0.5, v = (y + 0.5) / ky - 0.5; const int x0 = (int)std::floor(u), y0 = (int)std::floor(v); double c[4] = {}, i = 0;
        for (int k = 0; k < 4; k++) {
            const int X = x0 + (k & 1), Y = y0 + (k >> 1); if (X < 0 || Y < 0 || X >= s.w || Y >= s.h) continue;
            const double w = ((k & 1) ? u - x0 : 1 - (u - x0)) * ((k >> 1) ? v - y0 : 1 - (v - y0)); const uint8_t* q = &s.bgra[4 * ((size_t)Y * s.w + X)];
            for (int e = 0; e < 3; e++) c[e] += w * q[e] * q[3] / 255; c[3] += w * q[3]; i += w * s.inv[(size_t)Y * s.w + X];
        }
        uint8_t* d = &o.bgra[4 * ((size_t)y * o.w + x)]; for (int e = 0; e < 3; e++) d[e] = c[3] > 0 ? (uint8_t)std::min(255., std::floor(c[e] * 255 / c[3] + 0.5)) : 0;
        d[3] = (uint8_t)std::min(255., std::floor(c[3] + 0.5)); o.inv[(size_t)y * o.w + x] = (uint8_t)std::min(255., std::floor(i + 0.5));
    }
    return o;
}
// an image with nothing on it: what some games (older Minecraft among them) show instead of hiding the pointer
static inline bool ptrBlank(const CursorData::Shape& s) { for (size_t i = 3; i < s.bgra.size(); i += 4) if (s.bgra[i]) return false; for (uint8_t v : s.inv) if (v) return false; return true; }

struct PtrClip {
    CursorData cd; PtrGeo at; std::map<std::array<int, 3>, int> ids;   // {part, its image, its place} -> the image here
    void begin(const PtrGeo& g, int encW, int encH) {
        cd = CursorData(); ids.clear(); at = g; cd.srcW = g.sw; cd.srcH = g.sh; cd.dstX = g.dx; cd.dstY = g.dy; cd.dstW = g.dw; cd.dstH = g.dh; cd.encW = encW; cd.encH = encH;
    }
    // s: as it was in a picture lying at g. place: g's number. image(id): the pointer's image (asked for once each)
    template <class F> void add(int64_t frame, CursorData::Sample s, const PtrGeo& g, int part, int place, F image) {
        s.frame = frame; g.to(at, s.x, s.y); g.to(at, s.lx, s.ly);
        if (s.vis) {
            const std::array<int, 3> key{part, s.shape, g == at ? -1 : place}; auto it = ids.find(key);
            if (it == ids.end()) {
                int id = 0; const CursorData::Shape* q = cd.shapes.size() < 4000 ? image(s.shape) : nullptr;
                if (q && !ptrBlank(*q)) {
                    CursorData::Shape n = g == at ? *q : ptrShape(*q, g.kx() / at.kx(), g.ky() / at.ky()); for (auto& o : cd.shapes) if (o.w == n.w && o.h == n.h && o.bgra == n.bgra && o.inv == n.inv) { id = o.id; break; }
                    if (!id) { n.id = id = (int)cd.shapes.size() + 1; cd.shapes.push_back(std::move(n)); }
                }
                it = ids.emplace(key, id).first;
            }
            s.shape = it->second; if (!s.shape) s.vis = 0;
        }
        cd.samples.push_back(s);
    }
};

// frames [v0, v1) of what a capture wrote down in pieces (its own frame numbers; an image's number is the same in all of them, its picture in at
// least one). A stretch nothing is known about - what was captured in the last moment before a crash - has no pointer
static inline std::vector<uint8_t> ptrWhole(std::vector<CursorData> ps, int64_t v0, int64_t v1, int fps) {
    std::vector<std::pair<PtrGeo, size_t>> geo; std::vector<int> of; std::map<int, const CursorData::Shape*> img; size_t best = 0; int encW = 0, encH = 0; bool raw = false, live = true;
    for (auto& p : ps) {
        const PtrGeo g = ptrGeo(p); size_t k = 0; while (k < geo.size() && !(geo[k].first == g)) k++; if (k == geo.size()) geo.push_back({g, 0}); of.push_back((int)k);
        for (auto& s : p.samples) geo[k].second += s.frame >= v0 && s.frame < v1; for (auto& s : p.shapes) img.emplace(s.id, &s); encW = p.encW; encH = p.encH; raw = raw || p.hasRaw; live = live && p.hasLive;
    }
    for (size_t k = 1; k < geo.size(); k++) if (geo[k].second > geo[best].second) best = k;
    if (geo.empty() || !geo[best].second || !geo[best].first.ok()) return {};
    PtrClip c; c.begin(geo[best].first, encW, encH); c.cd.hasRaw = raw; c.cd.hasLive = live; int64_t last = v0 - 1; const int64_t lost = std::max(8, fps / 4);
    auto gone = [&](int64_t next, int64_t most) { if (!c.cd.samples.empty() && c.cd.samples.back().vis && next - last > most) { auto s = c.cd.samples.back(); s.frame = last + 1 - v0; s.vis = 0; c.cd.samples.push_back(s); } };
    for (size_t i = 0; i < ps.size(); i++) {
        for (auto& s : ps[i].samples) {
            if (s.frame < v0 || s.frame >= v1 || s.frame <= last) continue; gone(s.frame, lost); last = s.frame;
            c.add(s.frame - v0, s, ptrGeo(ps[i]), 0, of[i], [&](int id) -> const CursorData::Shape* { auto it = img.find(id); return it == img.end() ? nullptr : it->second; });
        }
        std::vector<CursorData::Sample>().swap(ps[i].samples);        // (hours of them: held once)
    }
    gone(v1, 1);
    for (size_t i = 0; i < ps.size(); i++) { const PtrGeo g = ptrGeo(ps[i]); for (auto& q : ps[i].path) if (q.pos >= (v0 - 1) * 1000000 && q.pos < v1 * 1000000) { int x = q.x, y = q.y; g.to(c.at, x, y); c.cd.path.push_back({q.pos - v0 * 1000000, x, y}); } }
    return c.cd.serialize();
}
// frames [from, to) of a clip's data, counted from 0 again
static inline std::vector<uint8_t> ptrCut(const std::vector<uint8_t>& blob, int64_t from, int64_t to) {
    CursorData c; if (from <= 0 && to == INT64_MAX) return blob; if (blob.empty() || !c.parse(blob)) return {};
    CursorData o = c; o.samples.clear(); o.path.clear(); const CursorData::Sample* last = nullptr;   // (a frame without its own: the pointer hadn't changed)
    for (auto& s : c.samples) { if (s.frame >= to) break; if (s.frame < from) { last = &s; continue; } if (o.samples.empty() && s.frame > from && last) { o.samples.push_back(*last); o.samples.back().frame = 0; } o.samples.push_back(s); o.samples.back().frame -= from; }
    if (o.samples.empty() && last) { o.samples.push_back(*last); o.samples.back().frame = 0; }
    for (auto& p : c.path) if (p.pos >= (from - 1) * 1000000 && (to == INT64_MAX || p.pos < to * 1000000)) o.path.push_back({p.pos - from * 1000000, p.x, p.y});
    std::map<int, bool> used; for (auto& s : o.samples) if (s.vis) used[s.shape] = true;
    o.shapes.erase(std::remove_if(o.shapes.begin(), o.shapes.end(), [&](const CursorData::Shape& s) { return !used.count(s.id); }), o.shapes.end());
    return o.samples.empty() ? std::vector<uint8_t>() : o.serialize();
}

// a header's frame rate: it's kept in whole nanoseconds a frame, which made a 360 fps recording 360.0001 - one frame off after an hour and a half
static inline double mkvRate(uint64_t defDur) { if (!defDur) return 0; const double f = 1e9 / (double)defDur, r = std::round(f); return std::fabs(f - r) <= f * f * 1.01e-9 ? r : f; }
// a file's frames, numbered as the blending numbers them (Session::slotOf)
static inline std::vector<int64_t> ptrSlots(const std::vector<int64_t>& ms, double fps) {
    std::vector<int64_t> o; o.reserve(ms.size()); int64_t last = -1;
    for (int64_t t : ms) { int64_t i = std::llround((double)(t - ms.front()) * fps / 1000.0); if (i <= last) i = last + 1; o.push_back(last = i); }
    return o;
}

struct PtrJoin {
    struct Part { CursorData cd; bool has = false; std::vector<int64_t> ms, slot; double fps = 0, dur = 0; int w = 0, h = 0; };
    std::vector<Part> parts; bool any = false;
    static bool frames(const wchar_t* path, Part& p, bool data) {
        MkvReader rd; if (!rd.open(path)) return false; const MkvTrackInfo* v = nullptr; for (auto& t : rd.tracks) if (t.type == 1) { v = &t; break; } if (!v) return false;
        p.w = (int)v->w; p.h = (int)v->h; p.fps = mkvRate(v->defDur); p.dur = rd.duration * (double)rd.timescale / 1e6;
        for (auto& b : rd.blocks) if (b.track == v->num) p.ms.push_back(b.t); std::sort(p.ms.begin(), p.ms.end()); if (p.ms.empty() || p.fps <= 0) return false;
        p.slot = ptrSlots(p.ms, p.fps); std::vector<uint8_t> b; if (data) p.has = rd.readAtt("clipper-cursor.bin", b) && p.cd.parse(b) && !p.cd.samples.empty() && ptrGeo(p.cd).ok(); return true;
    }
    // the parts, in order, before FFmpeg gets them
    bool read(const std::vector<std::wstring>& files) { parts.clear(); any = false; for (auto& f : files) { parts.emplace_back(); if (!frames(f.c_str(), parts.back(), true)) return parts.clear(), any = false; any = any || parts.back().has; } return any; }
    // which frame of which part each frame of the result shows. Copied: one by one
    struct From { int part; int64_t slot; };
    bool copied(size_t n, std::vector<From>& o) const { o.clear(); for (size_t p = 0; p < parts.size(); p++) for (int64_t s : parts[p].slot) o.push_back({(int)p, s}); return o.size() == n; }
    // ... or put through "-ss skip -vf fps=N" behind the concat demuxer: every frame's time rounded to the new rate, the last one at or before a
    // frame's number shown there; a part starts where the one before it ends by its header
    bool resampled(size_t n, double fps, double skip, std::vector<From>& o) const {
        struct In { int64_t k; int part; int64_t slot; }; std::vector<In> in; int64_t at = 0; auto whole = [](double v) { return (int64_t)std::llround(v); };
        for (size_t p = 0; p < parts.size(); p++) { const int64_t d = whole((double)at / 1000); for (size_t j = 0; j < parts[p].ms.size(); j++) in.push_back({whole((double)(parts[p].ms[j] + d) * fps / 1000), (int)p, parts[p].slot[j]}); at += (int64_t)(parts[p].dur * 1000); }   // (in microseconds, as FFmpeg counts)
        o.clear(); if (in.empty()) return false; const int64_t k0 = std::max(in.front().k, skip > 0.05 ? whole(std::floor(skip * 1000 + 0.5) / 1000 * fps) : in.front().k); size_t j = 0;
        for (size_t i = 0; i < n; i++) { while (j + 1 < in.size() && in[j + 1].k <= k0 + (int64_t)i) j++; o.push_back({in[j].part, in[j].slot}); }
        return std::llabs(k0 + (int64_t)n - 1 - in.back().k) <= 2;       // (as long as it should be: else something else was made of it, and no data is better than wrong)
    }
    // the result's data. out: the finished file
    std::vector<uint8_t> make(const wchar_t* out, double skip, bool copy) const {
        Part r; std::vector<From> from; return any && frames(out, r, false) && (copy ? copied(r.ms.size(), from) : resampled(r.ms.size(), r.fps, skip, from)) ? make(r, from) : std::vector<uint8_t>(); }
    std::vector<uint8_t> make(const wchar_t* out, const std::vector<From>& from) const { Part r; return any && frames(out, r, false) && r.ms.size() == from.size() ? make(r, from) : std::vector<uint8_t>(); }
    From at(int part, int64_t ms) const { const Part& p = parts[(size_t)part]; const size_t i = (size_t)(std::upper_bound(p.ms.begin(), p.ms.end(), ms) - p.ms.begin()); return {part, p.slot.empty() ? 0 : p.slot[i ? i - 1 : 0]}; }   // (the frame shown at ms)
    std::vector<uint8_t> make(const Part& r, const std::vector<From>& from) const {
        // the geometry most of it has, in the result's size
        auto geo = [&](const Part& p) { PtrGeo g = ptrGeo(p.cd); const double a = (double)r.w / p.cd.encW, b = (double)r.h / p.cd.encH; if (p.cd.encW != r.w || p.cd.encH != r.h) { g.dx = (int)std::lround(g.dx * a); g.dw = (int)std::lround(g.dw * a); g.dy = (int)std::lround(g.dy * b); g.dh = (int)std::lround(g.dh * b); } return g; };
        size_t best = parts.size(); std::vector<size_t> cnt(parts.size(), 0); for (auto& f : from) cnt[(size_t)f.part]++;
        for (size_t p = 0; p < parts.size(); p++) if (parts[p].has && geo(parts[p]).ok() && (best == parts.size() || cnt[p] > cnt[best])) best = p; if (best == parts.size()) return {};
        PtrClip c; c.begin(geo(parts[best]), r.w, r.h); c.cd.hasRaw = c.cd.hasLive = true; for (size_t p = 0; p < parts.size(); p++) if (cnt[p]) { c.cd.hasRaw = c.cd.hasRaw && parts[p].has && parts[p].cd.hasRaw; c.cd.hasLive = c.cd.hasLive && (!parts[p].has || parts[p].cd.hasLive); }
        std::vector<size_t> at(parts.size(), 0);                         // each part's sample in force
        for (size_t i = 0; i < from.size(); i++) {
            const Part& p = parts[(size_t)from[i].part]; CursorData::Sample s{0, 0, 0, 0, 0}; size_t& k = at[(size_t)from[i].part];
            if (p.has) { while (k + 1 < p.cd.samples.size() && p.cd.samples[k + 1].frame <= from[i].slot) k++; if (p.cd.samples[k].frame <= from[i].slot) s = p.cd.samples[k]; }
            c.add(r.slot[i], s, p.has ? geo(p) : c.at, from[i].part, from[i].part, [&](int id) -> const CursorData::Shape* { for (auto& q : p.cd.shapes) if (q.id == id) return &q; return nullptr; });
        }
        // the path between frames: every report between the two frames of its part it lies between
        for (size_t p = 0; p < parts.size(); p++) if (parts[p].has && !parts[p].cd.path.empty()) {
            std::vector<std::pair<double, double>> m; for (size_t i = 0; i < from.size(); i++) if (from[i].part == (int)p && (m.empty() || (double)from[i].slot > m.back().first)) m.push_back({(double)from[i].slot, (double)r.slot[i]});
            size_t j = 0; const PtrGeo g = geo(parts[p]); for (auto& q : parts[p].cd.path) { const double v = (double)q.pos / 1e6; while (j + 1 < m.size() && m[j + 1].first < v) j++; if (j + 1 >= m.size() || v < m[j].first || v > m[j + 1].first) continue;
                double X, Y; g.to(c.at, q.x, q.y, X, Y); c.cd.path.push_back({(int64_t)std::llround((m[j].second + (v - m[j].first) / (m[j + 1].first - m[j].first) * (m[j + 1].second - m[j].second)) * 1e6), (int)std::lround(X), (int)std::lround(Y)}); }
        }
        if (!c.cd.hasLive) c.cd.path.clear();
        return c.cd.serialize();
    }
};
#ifdef _WIN32
static inline void MKV_CUT(FILE* f, int64_t n) { if (n >= 0) { fflush(f); _chsize_s(_fileno(f), n); } }
#else
static inline void MKV_CUT(FILE* f, int64_t n) { if (n >= 0) { fflush(f); if (ftruncate(fileno(f), n)) {} } }
#endif
// a finished Matroska file gets the data as an attachment: behind everything else, then the segment is made that much longer (a power cut
// between the two leaves a file that plays as before)
static inline bool ptrAttach(const wchar_t* path, const std::vector<uint8_t>& blob) {
    if (blob.empty()) return false;
#ifdef _WIN32
    FILE* f = _wfopen(path, L"r+b");
#else
    FILE* f = fopen(std::string(path, path + wcslen(path)).c_str(), "r+b");
#endif
    if (!f) return false;
    bool ok = false; int64_t was = -1; uint8_t h[12]; auto num = [&](int n) { uint64_t v = 0; for (int i = 0; i < n; i++) { const int c = fgetc(f); if (c < 0) return UINT64_MAX; v = (v << 8) | (uint64_t)c; } return v; };
    if (MKV_FSEEK(f, 0, SEEK_END) == 0) {
        const int64_t end = MKV_FTELL(f);
        if (MKV_FSEEK(f, 0, SEEK_SET) == 0 && num(4) == 0x1A45DFA3) {
            int c = fgetc(f), len = 1; while (len <= 8 && c >= 0 && !(c & (0x80 >> (len - 1)))) len++; uint64_t sz = len <= 8 && c >= 0 ? (uint64_t)(c & (0xFF >> len)) : 0; for (int i = 1; i < len && len <= 8; i++) sz = (sz << 8) | (uint64_t)(fgetc(f) & 255);
            const int64_t seg = 4 + len + (int64_t)sz;
            if (len <= 8 && MKV_FSEEK(f, seg, SEEK_SET) == 0 && num(4) == 0x18538067 && fread(h, 1, 8, f) == 8 && h[0] == 1) {   // (its size in eight bytes: what FFmpeg and Clipper write)
                uint64_t had = 0; for (int i = 1; i < 8; i++) had = (had << 8) | h[i]; const bool open = had == 0xFFFFFFFFFFFFFFull;
                if (open || seg + 12 + (int64_t)had == end) {
                    EB af, at, o; af.s(0x466E, "clipper-cursor.bin"); af.s(0x4660, "application/x-clipper-cursor"); af.bin(0x465C, blob); af.u(0x46AE, 0x436C6970ull); at.el(0x61A7, af); o.el(0x1941A469, at);
                    was = end; ok = MKV_FSEEK(f, end, SEEK_SET) == 0 && fwrite(o.b.data(), 1, o.b.size(), f) == o.b.size() && fflush(f) == 0;
                    if (ok && !open) { const uint64_t now = had + o.b.size(); for (int i = 1; i < 8; i++) h[i] = (uint8_t)(now >> (8 * (7 - i))); ok = MKV_FSEEK(f, seg + 4, SEEK_SET) == 0 && fwrite(h, 1, 8, f) == 8 && fflush(f) == 0; }
                }
            }
        }
    }
    if (!ok) MKV_CUT(f, was);
    return fclose(f) == 0 && ok;
}

// Per sample: a pointer that's painted there, but stuck: it keeps its place to the pixel for half a second or more while the mouse is used and
// Windows has the real one elsewhere. It's taken out of the picture and not drawn again. (What Clipper paints now can't be: PTR_PAINTED.)
static inline std::vector<uint8_t> ptrStuck(const CursorData& c, double fps) {
    std::vector<uint8_t> o(c.samples.size(), 0); if (!c.hasLive) return o;
    for (size_t i = 0; i < c.samples.size();) {
        const auto& a = c.samples[i]; size_t j = i + 1; if (a.vis != 1) { i = j; continue; }
        while (j < c.samples.size() && c.samples[j].vis == 1 && c.samples[j].x == a.x && c.samples[j].y == a.y && c.samples[j].shape == a.shape) j++;
        if ((double)(c.samples[j - 1].frame - a.frame) >= 0.5 * fps) {
            size_t live = 0, apart = 0; double raw = 0, moved = 0; const CursorData::Sample* was = nullptr;
            for (size_t k = i; k < j; k++) {
                const auto& s = c.samples[k]; if (s.lx == INT32_MIN) continue; live++; apart += std::abs(s.x - s.lx) + std::abs(s.y - s.ly) > 24;
                if (was) { moved += std::abs(s.lx - was->lx) + std::abs(s.ly - was->ly); if (c.hasRaw) raw += (double)(std::llabs(s.rx - was->rx) + std::llabs(s.ry - was->ry)); } was = &s;
            }
            if (live * 2 >= j - i && apart * 20 >= live * 19 && (moved >= 16 || raw >= 100)) for (size_t k = i; k < j; k++) o[k] = 1;
        }
        i = j;
    }
    return o;
}
