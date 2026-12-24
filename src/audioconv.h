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
            const float* row = &table[(size_t)std::lround(frac * PH) * TAPS];
            const float* src = &buf[(size_t)(i0 - HALF + 1) * ch];
            for (int c = 0; c < ch; c++) {
                float acc = 0;
                for (int k = 0; k < TAPS; k++) acc += row[k] * src[(size_t)k * ch + c];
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
    SincResampler rs; std::vector<float> fsrc, fmap, fres; std::vector<int16_t> out;
    void setup(int inR, int inC, int f, int outR, int outC) {
        inRate = inR; inCh = inC; fmt = f; outRate = outR; outCh = outC;
        resample = inRate != outRate;
        if (resample) rs.init(inRate, outRate, outCh);
    }
    // Converts one device packet; returns output frames (in `out`).
    int64_t process(const uint8_t* data, uint32_t frames, bool silent) {
        size_t cnt = (size_t)frames * inCh;
        if (!resample && inCh == outCh) {                      // fast path: same rate & layout
            out.resize(cnt);
            if (silent) memset(out.data(), 0, cnt * 2);
            else if (fmt == AC_F32) { const float* f = (const float*)data; for (size_t i = 0; i < cnt; i++) out[i] = ac_s16(f[i]); }
            else if (fmt == AC_S16) memcpy(out.data(), data, cnt * 2);
            else if (fmt == AC_S32) { const int32_t* q = (const int32_t*)data; for (size_t i = 0; i < cnt; i++) out[i] = (int16_t)(q[i] >> 16); }
            else { for (size_t i = 0; i < cnt; i++) out[i] = (int16_t)(data[i * 3 + 1] | (data[i * 3 + 2] << 8)); }
            return frames;
        }
        fsrc.resize(cnt);
        if (silent) std::fill(fsrc.begin(), fsrc.end(), 0.f);
        else if (fmt == AC_F32) memcpy(fsrc.data(), data, cnt * 4);
        else if (fmt == AC_S16) { const int16_t* q = (const int16_t*)data; for (size_t i = 0; i < cnt; i++) fsrc[i] = q[i] / 32768.f; }
        else if (fmt == AC_S32) { const int32_t* q = (const int32_t*)data; for (size_t i = 0; i < cnt; i++) fsrc[i] = (float)(q[i] / 2147483648.0); }
        else { for (size_t i = 0; i < cnt; i++) fsrc[i] = (int16_t)(data[i * 3 + 1] | (data[i * 3 + 2] << 8)) / 32768.f; }
        fmap.resize((size_t)frames * outCh);
        ac_map(fsrc.data(), inCh, fmap.data(), outCh, frames);
        const std::vector<float>* src = &fmap;
        if (resample) { fres.clear(); rs.process(fmap.data(), frames, fres); src = &fres; }
        out.resize(src->size());
        for (size_t i = 0; i < src->size(); i++) out[i] = ac_s16((*src)[i]);
        return (int64_t)(out.size() / outCh);
    }
};

// Snap a measured rate to the nearest standard one.
static inline int ac_standard_rate(double r) {
    static const int R[] = {8000, 11025, 16000, 22050, 24000, 32000, 44100, 48000, 88200, 96000, 176400, 192000};
    int best = 48000; double bd = 1e18;
    for (int x : R) { double d = std::fabs(std::log(r / x)); if (d < bd) { bd = d; best = x; } }
    return best;
}
