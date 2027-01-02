// Windows' decoder and encoder (src/gpu_mf.h) made up, for running the AMD / Intel / processor path of a blur end to end where there's neither: the pictures come
// from a file of them (FK_NV12, FK_FPS, as for test/fake_nvidia.cpp), what's "encoded" goes into one (FK_OUT, each in its place), behind parameter sets from FK_PS.
// Build test/blur_e2e.cpp with -DMF_STANDIN
#pragma once
#include <atomic>
#include <cmath>
#define MfVideoDecoder RealVideoDecoder
#define MemFrameEncoder RealFrameEncoder
#include "gpu_mf.h"
#undef MfVideoDecoder
#undef MemFrameEncoder
namespace gmf {
struct MfVideoDecoder {
    std::wstring err; bool hw = false, stopped = false; int W = 0, H = 0; FILE* f = nullptr; std::unique_ptr<FfAv1> ff; void discard() { due.clear(); stopped = false; } double fps = 60; std::deque<int64_t> due; std::vector<uint8_t> b; using FrameFn = std::function<bool(const uint8_t*, const uint8_t*, int, int64_t)>;
    ~MfVideoDecoder() { close(); } void close() { if (f) fclose(f); f = nullptr; }
    bool init(int, int w, int h, double, bool = true) { close(); W = w; H = h; stopped = false; due.clear(); if (getenv("FK_FPS")) fps = atof(getenv("FK_FPS")); f = fopen(getenv("FK_NV12"), "rb"); b.resize((size_t)w * h * 3 / 2); if (!f) err = L"no pictures"; return f != nullptr; }
    bool out(const FrameFn& fn, size_t keep) { while (due.size() > keep && !stopped) { const int64_t t = *std::min_element(due.begin(), due.end()); due.erase(std::find(due.begin(), due.end(), t)); _fseeki64(f, std::llround((double)t * fps / 1000) * (int64_t)b.size(), SEEK_SET); if (fread(b.data(), 1, b.size(), f) != b.size()) continue; if (!fn(b.data(), b.data() + (size_t)W * H, W, t)) stopped = true; } return true; }
    bool push(const uint8_t*, size_t, int64_t t, bool, const FrameFn& fn) { due.push_back(t); return out(fn, 4); }
    bool drain(const FrameFn& fn) { return out(fn, 0); }
};
struct MemFrameEncoder {
    std::wstring err; struct { std::vector<uint8_t> seqHeader; std::wstring name = L"a made-up encoder"; } enc; int w = 0, h = 0, gop = 120; int64_t n = 0; std::deque<EncPkt> held; static std::atomic<int>& open() { static std::atomic<int> n{0}; return n; } bool in = false;
    ~MemFrameEncoder() { if (in) open()--; }
    bool init(bool, int w_, int h_, int, int, double, double, int, int, int g) { if (open() >= (getenv("FK_SESSIONS") ? atoi(getenv("FK_SESSIONS")) : 8)) { err = L"no encoder left"; return false; } open()++; in = true; w = w_; h = h_; gop = g;
        if (FILE* p = fopen(getenv("FK_PS"), "rb")) { uint8_t b[4096]; const size_t k = fread(b, 1, sizeof b, p); fclose(p); size_t e = k; int sets = 0; for (size_t i = 0; i + 4 < k; i++) if (!b[i] && !b[i + 1] && b[i + 2] == 1) { const int t = b[i + 3] >> 1 & 63; if (t < 32) { e = i; break; } if (t <= 34) sets++; else if (sets >= 3) { e = i; break; } } enc.seqHeader.assign(b, b + e); } return true; }
    bool encode(const uint8_t* y, const uint8_t* uv, int pitch, int64_t idx, std::vector<EncPkt>& out) {
        static std::mutex m; { std::lock_guard<std::mutex> l(m); static FILE* f = fopen(getenv("FK_OUT"), "wb"); _fseeki64(f, idx * (int64_t)w * h * 3 / 2, SEEK_SET); for (int r = 0; r < h; r++) fwrite(y + (size_t)r * pitch, 1, w, f); for (int r = 0; r < h / 2; r++) fwrite(uv + (size_t)r * pitch, 1, w, f); fflush(f); }
        EncPkt p; p.idx = idx; p.key = n % gop == 0; p.data = {0, 0, 0, 1, (uint8_t)((p.key ? 19 : 1) << 1), 1, 0x80, (uint8_t)(idx | 1), 0x55}; held.push_back(p); n++; if (held.size() > 2) { out.push_back(held.front()); held.pop_front(); } return true; }
    bool finish(std::vector<EncPkt>& out) { for (auto& p : held) out.push_back(p); held.clear(); return true; }
};
}
