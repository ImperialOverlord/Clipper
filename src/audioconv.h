// audioconv.h - device audio -> track format (s16 interleaved). Channel mapping + high-quality windowed-sinc resampling.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static inline int16_t ac_s16(float x) { x *= 32767.f; return (int16_t)(x > 32767.f ? 32767 : x < -32768.f ? -32768 : (int)lrintf(x)); }

// Channel mapping (WAVEFORMATEXTENSIBLE order: FL FR FC LFE BL BR SL SR).
static inline void ac_map(const float* s, int sc, float* d, int dc, size_t frames) {
    for (size_t f = 0; f < frames; f++, s += sc, d += dc) {
        if (sc == dc) { for (int c = 0; c < dc; c++) d[c] = s[c]; continue; }
        if (dc == 2) {
            if (sc == 1) { d[0] = d[1] = s[0]; continue; }
            float L = s[0], R = s[1];
            if (sc >= 3) { L += 0.7071f * s[2]; R += 0.7071f * s[2]; }
            if (sc >= 6) { L += 0.7071f * s[4]; R += 0.7071f * s[5]; }
            if (sc >= 8) { L += 0.7071f * s[6]; R += 0.7071f * s[7]; }
            d[0] = L; d[1] = R;
        } else if (dc == 1) {
            d[0] = sc >= 2 ? 0.5f * (s[0] + s[1]) : s[0];
        } else {
            for (int c = 0; c < dc; c++) d[c] = c < sc ? s[c] : (sc == 1 ? s[0] : 0.f);
        }
    }
}

// Windowed-sinc resampler (32 taps, 512 phases, Blackman window). Transparent for audio; ~3 MFLOP/s for 48 kHz stereo.
struct SincResampler {
    static const int TAPS = 32, HALF = TAPS / 2, PH = 512;
    int ch = 2; double step = 1, pos = HALF; std::vector<float> table, buf;
    void init(int inRate, int outRate, int channels) {
        ch = channels; step = (double)inRate / outRate; pos = HALF;
        buf.assign((size_t)HALF * ch, 0.f);                  // zero history
        double cutoff = std::min(1.0, (double)outRate / inRate) * 0.96;
        table.assign((size_t)(PH + 1) * TAPS, 0.f);
        for (int p = 0; p <= PH; p++) {
            double frac = (double)p / PH, sum = 0;
            float* row = &table[(size_t)p * TAPS];
            for (int k = 0; k < TAPS; k++) {
                double d = (k - HALF + 1) - frac;                    // distance of tap from the output position
                double x = M_PI * cutoff * d;
                double sinc = std::fabs(x) < 1e-9 ? 1.0 : std::sin(x) / x;
                double w = (d + HALF) / TAPS;                        // 0..1 across the window
                double win = (w <= 0 || w >= 1) ? 0 : 0.42 - 0.5 * std::cos(2 * M_PI * w) + 0.08 * std::cos(4 * M_PI * w);
                row[k] = (float)(cutoff * sinc * win); sum += row[k];
            }
            for (int k = 0; k < TAPS; k++) row[k] = (float)(row[k] / sum); // unity gain
        }
    }
    // in: frames x ch floats. Appends resampled frames to out (floats).
    void process(const float* in, size_t frames, std::vector<float>& out) {
        buf.insert(buf.end(), in, in + frames * ch);
        const int64_t avail = (int64_t)(buf.size() / ch);
        while ((int64_t)pos + HALF < avail) {
            int64_t i0 = (int64_t)pos; double frac = pos - (double)i0;
            // between two of the table's phases, both are used: the nearest one alone is up to 1/1024 of a sample off, which
            // sounds as noise about 60 dB under a high tone (now over 100)
            const double at = frac * PH; const int ph = std::min(PH - 1, (int)at); const float m = (float)(at - ph);
            const float* row = &table[(size_t)ph * TAPS]; const float* nxt = row + TAPS; float kn[TAPS];
            for (int k = 0; k < TAPS; k++) kn[k] = row[k] + (nxt[k] - row[k]) * m;
            const float* src = &buf[(size_t)(i0 - HALF + 1) * ch];
            for (int c = 0; c < ch; c++) {
                float acc = 0;
                for (int k = 0; k < TAPS; k++) acc += kn[k] * src[(size_t)k * ch + c];
                out.push_back(acc);
            }
            pos += step;
        }
        int64_t drop = (int64_t)pos - HALF + 1;               // keep HALF frames of history
        if (drop > 0) { drop = std::min<int64_t>(drop, avail); buf.erase(buf.begin(), buf.begin() + (size_t)drop * ch); pos -= (double)drop; }
    }
};

enum { AC_F32 = 0, AC_S16 = 1, AC_S24 = 2, AC_S32 = 3 };
// The loudest sample of a device packet, 0..1 (for level meters)
static inline double meterPeak(const uint8_t* p, size_t n, int fmt) {
    double k = 0;
    for (size_t i = 0; i < n; i++) {
        double v = 0;
        if (fmt == AC_F32) { float f; memcpy(&f, p + i * 4, 4); v = std::isfinite(f) ? f : 0; }
        else if (fmt == AC_S16) { int16_t s; memcpy(&s, p + i * 2, 2); v = s / 32768.0; }
        else if (fmt == AC_S24) { v = (double)(int32_t)((uint32_t)p[i * 3] << 8 | (uint32_t)p[i * 3 + 1] << 16 | (uint32_t)p[i * 3 + 2] << 24) / 2147483648.0; }
        else { int32_t s; memcpy(&s, p + i * 4, 4); v = s / 2147483648.0; }
        k = std::max(k, std::fabs(v));
    }
    return k;
}
struct AudioConverter {
    int inRate = 48000, inCh = 2, fmt = AC_F32, outRate = 48000, outCh = 2;
    bool resample = false;
    static int32_t s24(const uint8_t* p) { return (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) >> 8; }
    SincResampler rs; std::vector<float> fsrc, fmap, fres; std::vector<int16_t> out;
    void setup(int inR, int inC, int f, int outR, int outC) {
        inRate = inR; inCh = inC; fmt = f; outRate = outR; outCh = outC;
        resample = inRate != outRate;
        if (resample) rs.init(inRate, outRate, outCh);
    }
    // Resampling from here on (to follow a clock that runs fast or slow): carries on from the sound just heard. (Starting from nothing
    // put 16 samples of silence before it - a click the moment the correction set in.)
    void follow(int inR, int outR) {
        rs.init(inR, outR, outCh); resample = true;
        const size_t need = rs.buf.size(), have = std::min(need, tail.size());
        std::copy(tail.end() - have, tail.end(), rs.buf.end() - have);
    }
    std::vector<float> tail;                                   // the last frames given out without resampling
    void keepTail() {
        const size_t need = (size_t)SincResampler::HALF * outCh, k = std::min(need, out.size());
        if (tail.size() != need) tail.assign(need, 0.f);
        if (k < need) memmove(tail.data(), tail.data() + k, (need - k) * sizeof(float));
        for (size_t i = 0; i < k; i++) tail[need - k + i] = out[out.size() - k + i] / 32767.f;
    }
    // Converts one device packet; returns output frames (in `out`).
    int64_t process(const uint8_t* data, uint32_t frames, bool silent) {
        size_t cnt = (size_t)frames * inCh;
        if (!resample && inCh == outCh) {                      // fast path: same rate & layout
            out.resize(cnt);
            if (silent) memset(out.data(), 0, cnt * 2);
            else if (fmt == AC_F32) { const float* f = (const float*)data; for (size_t i = 0; i < cnt; i++) out[i] = ac_s16(f[i]); }
            else if (fmt == AC_S16) memcpy(out.data(), data, cnt * 2);
            else if (fmt == AC_S32) { const int32_t* q = (const int32_t*)data; for (size_t i = 0; i < cnt; i++) out[i] = (int16_t)(std::min(q[i], INT32_MAX - 0x8000) + 0x8000 >> 16); }   // (to the nearest)
            else { for (size_t i = 0; i < cnt; i++) out[i] = (int16_t)((std::min(s24(data + i * 3), 0x7FFF7F) + 0x80) >> 8); }
            keepTail(); return frames;
        }
        fsrc.resize(cnt);
        if (silent) std::fill(fsrc.begin(), fsrc.end(), 0.f);
        else if (fmt == AC_F32) memcpy(fsrc.data(), data, cnt * 4);
        else if (fmt == AC_S16) { const int16_t* q = (const int16_t*)data; for (size_t i = 0; i < cnt; i++) fsrc[i] = q[i] / 32768.f; }
        else if (fmt == AC_S32) { const int32_t* q = (const int32_t*)data; for (size_t i = 0; i < cnt; i++) fsrc[i] = (float)(q[i] / 2147483648.0); }
        else { for (size_t i = 0; i < cnt; i++) fsrc[i] = s24(data + i * 3) / 8388608.f; }
        fmap.resize((size_t)frames * outCh);
        ac_map(fsrc.data(), inCh, fmap.data(), outCh, frames);
        const std::vector<float>* src = &fmap;
        if (resample) { fres.clear(); rs.process(fmap.data(), frames, fres); src = &fres; }
        out.resize(src->size());
        for (size_t i = 0; i < src->size(); i++) out[i] = ac_s16((*src)[i]);
        return (int64_t)(out.size() / outCh);
    }
};

// A track that breaks off (a gap in the device's delivery, a loopback going quiet) and starts again: the last level fades to
// nothing over 2 ms and the first samples after it fade in. A hard step from a sample to silence is a click.
struct Declick {
    static const int N = 96; int16_t last[8] = {}; int in = 0; bool quiet = true;   // in: samples of the fade-in still to go
    void sound(int16_t* d, int64_t frames, int ch) {
        if (quiet) { in = N; quiet = false; }
        for (int64_t f = 0; f < frames && in > 0; f++, in--) for (int c = 0; c < ch; c++) d[f * ch + c] = (int16_t)(d[f * ch + c] * (N - in) / N);
        if (frames > 0) for (int c = 0; c < ch && c < 8; c++) last[c] = d[(frames - 1) * ch + c];
    }
    // the first frames of a silence (zeros already there); at: how far into it d starts
    void silence(int16_t* d, int64_t frames, int ch) {
        if (quiet) return;
        for (int64_t f = 0; f < std::min<int64_t>(frames, N); f++) for (int c = 0; c < ch && c < 8; c++) d[f * ch + c] = (int16_t)(last[c] * (N - 1 - f) / N);
        quiet = true;
    }
};

// Snap a measured rate to the nearest standard one.
static inline int ac_standard_rate(double r) {
    static const int R[] = {8000, 11025, 16000, 22050, 24000, 32000, 44100, 48000, 88200, 96000, 176400, 192000};
    int best = 48000; double bd = 1e18;
    for (int x : R) { double d = std::fabs(std::log(r / x)); if (d < bd) { bd = d; best = x; } }
    return best;
}
// Mixed sound that may go past full scale, held under it without bending the waveform: the level goes down over the 5 ms before a
// peak, just enough for it, and comes back over about 100 ms. Quieter than that: untouched, bit for bit.
// One frame in, one frame out, L-1 frames later: the smallest gain needed over the last L frames (a queue of candidates, each frame in
// and out of it once), eased back up, then the average of the last L of those - every one of them is low enough for the peak that is
// now coming out, so the average is too.
struct AcLimiter {
    size_t L = 0, Q = 0, i = 0, qh = 0, qt = 0; float top = 1, from = 1, env = 1, back = 0; double sum = 0;   // (a peak past from is brought down to top)
    std::vector<uint64_t> q; std::vector<float> g, last, l, r;
    void init(int rate, float t) { L = (size_t)std::max(1, rate / 200) + 1; Q = L + 1; top = from = t; back = 1.f / (0.1f * rate); sum = (double)L; q.assign(Q, 0); g.assign(Q, 1.f); last.assign(L, 1.f); l.assign(L, 0.f); r.assign(L, 0.f); i = qh = qt = 0; env = 1; }
    size_t delay() const { return L - 1; }
    void step(float a, float b, float& oa, float& ob) {                 // oa, ob: the frame put in L-1 calls ago
        const float p = std::max(std::fabs(a), std::fabs(b)), need = p > from ? top / p : 1.f;
        while (qh != qt && g[(size_t)(q[(qt + Q - 1) % Q] % Q)] >= need) qt = (qt + Q - 1) % Q;
        g[i % Q] = need; q[qt] = i; qt = (qt + 1) % Q;
        if (q[qh] + L <= i) qh = (qh + 1) % Q;
        const float m = g[(size_t)(q[qh] % Q)]; env = std::min(m, env + (1 - env) * back); if (env > 0.999999f && m == 1.f) env = 1;
        float& o = last[i % L]; sum += (double)env - o; o = env;
        l[i % L] = a; r[i % L] = b; i++;
        const float k = sum > (double)L - 1e-6 ? 1.f : (float)(sum / L); oa = l[i % L] * k; ob = r[i % L] * k;
    }
};
// a whole mix (interleaved stereo) at once, in place in time
static inline void ac_limit(std::vector<float>& x, int rate, float top = 0.98f) {
    const size_t n = x.size() / 2; float pk = 0; for (float v : x) pk = std::max(pk, std::fabs(v));
    if (pk <= 1.f || !n) return;
    AcLimiter a; a.init(rate, top); const size_t D = a.delay(); float u, v;
    for (size_t i = 0; i < n + D; i++) { a.step(i < n ? x[i * 2] : 0.f, i < n ? x[i * 2 + 1] : 0.f, u, v); if (i >= D) { x[(i - D) * 2] = u; x[(i - D) * 2 + 1] = v; } }
}
// a whole track (interleaved stereo) at another rate, in place in time (its first sample stays first)
static inline std::vector<float> ac_rate(const std::vector<float>& x, int from, int to) {
    if (from == to || from <= 0 || to <= 0) return x;
    std::vector<float> out; out.reserve((size_t)((double)x.size() * to / from) + 64); SincResampler r; r.init(from, to, 2);
    const size_t n = x.size() / 2; for (size_t i = 0; i < n; i += 4096) r.process(x.data() + i * 2, std::min<size_t>(4096, n - i), out);
    const std::vector<float> end((size_t)(SincResampler::HALF + 1) * 2, 0.f); r.process(end.data(), end.size() / 2, out);
    return out;
}
