// hevc_parse.h - the parts of an HEVC (H.265) decoder that a GPU's DXVA decoder needs from the application: parameter sets,
// slice headers, picture order count, reference picture sets and the decoded picture buffer (which surface holds which picture,
// which ones are still referenced). The GPU does the actual decoding (d3dva_hevc.h). Portable: tested on Linux against x265 streams.
// Section numbers: ITU-T H.265.
#pragma once
#include <cstdint>
#include <cstring>
#include <vector>
#include <algorithm>

namespace hevc {

// ---------------------------------------------------------------- bits (emulation prevention bytes removed first)
struct Bits {
    std::vector<uint8_t> d; size_t pos = 0; bool bad = false;
    void load(const uint8_t* p, size_t n) {                          // NAL payload -> RBSP (drops 0x03 after 00 00)
        d.clear(); d.reserve(n); int z = 0;
        for (size_t i = 0; i < n; i++) { if (z >= 2 && p[i] == 3) { z = 0; continue; } d.push_back(p[i]); z = p[i] == 0 ? z + 1 : 0; }
        pos = 0; bad = false;
    }
    uint32_t u(int n) { uint32_t v = 0; for (int i = 0; i < n; i++) { if (pos >= d.size() * 8) { bad = true; return v; } v = (v << 1) | ((d[pos >> 3] >> (7 - (pos & 7))) & 1); pos++; } return v; }
    uint32_t ue() { int lz = 0; while (!u(1)) { if (bad || ++lz > 31) { bad = true; return 0; } } return lz ? ((1u << lz) - 1 + u(lz)) : 0; }
    int32_t se() { uint32_t k = ue(); return (k & 1) ? (int32_t)((k + 1) / 2) : -(int32_t)(k / 2); }
    void skip(int n) { pos += n; if (pos > d.size() * 8) bad = true; }
};
static inline int ceilLog2(uint32_t v) { int n = 0; while ((1u << n) < v) n++; return n; }

// ---------------------------------------------------------------- scaling lists (kept in coded / up-right diagonal order, as DXVA takes them)
static const uint8_t kDefault8x8Intra[64] = {16,16,16,16,16,16,16,16,16,16,17,16,17,16,17,18,17,18,18,17,18,21,19,20,21,20,19,21,24,22,22,24,
                                            24,22,22,24,25,25,27,30,27,25,25,29,31,35,35,31,29,36,41,44,41,36,47,54,54,47,65,70,65,88,88,115};
static const uint8_t kDefault8x8Inter[64] = {16,16,16,16,16,16,16,16,16,16,17,17,17,17,17,18,18,18,18,18,18,20,20,20,20,20,20,20,24,24,24,24,
                                            24,24,24,24,25,25,25,25,25,25,25,28,28,28,28,28,28,33,33,33,33,33,41,41,41,41,54,54,54,71,71,91};
struct ScalingList {
    uint8_t sl[4][6][64]; uint8_t dc[4][6];                         // [sizeId][matrixId][coef], DC for sizeId 2 / 3
    void setDefault() {
        for (int m = 0; m < 6; m++) { for (int i = 0; i < 16; i++) sl[0][m][i] = 16; dc[0][m] = 16; }
        for (int s = 1; s < 4; s++) for (int m = 0; m < 6; m++) { memcpy(sl[s][m], m < 3 ? kDefault8x8Intra : kDefault8x8Inter, 64); dc[s][m] = 16; }
    }
    bool parse(Bits& b) {                                            // 7.3.4
        setDefault();
        for (int s = 0; s < 4; s++) for (int m = 0; m < 6; m += (s == 3 ? 3 : 1)) {
            const int n = std::min(64, 1 << (4 + (s << 1)));
            if (!b.u(1)) {                                           // predicted
                const uint32_t delta = b.ue();
                if (delta) {
                    const int ref = m - (int)delta * (s == 3 ? 3 : 1); if (ref < 0) return false;
                    memcpy(sl[s][m], sl[s][ref], n); dc[s][m] = dc[s][ref];
                } else { if (s == 0) { for (int i = 0; i < 16; i++) sl[0][m][i] = 16; } else memcpy(sl[s][m], m < 3 ? kDefault8x8Intra : kDefault8x8Inter, 64); dc[s][m] = 16; }
            } else {
                int next = 8;
                if (s > 1) { int d = b.se() + 8; if (d < 1 || d > 255) return false; dc[s][m] = (uint8_t)d; next = d; }
                for (int i = 0; i < n; i++) { int d = b.se(); if (d < -128 || d > 127) return false; next = (next + d + 256) % 256; sl[s][m][i] = (uint8_t)next; }
                if (s <= 1) dc[s][m] = 16;
            }
        }
        return !b.bad;
    }
};

// ---------------------------------------------------------------- short-term reference picture set (7.3.7 / 7.4.8)
struct StRps {
    int numNeg = 0, numPos = 0; int32_t dS0[16] = {}, dS1[16] = {}; uint8_t uS0[16] = {}, uS1[16] = {};
    int numDelta() const { return numNeg + numPos; }
};
// idx: this set's index; sets: the SPS's sets (0..idx-1 are known); numSets: num_short_term_ref_pic_sets. refNumDelta: NumDeltaPocs of
// the set it was predicted from (0 if not predicted)
static inline bool parseStRps(Bits& b, int idx, const std::vector<StRps>& sets, int numSets, StRps& r, int* refNumDelta) {
    r = StRps(); if (refNumDelta) *refNumDelta = 0;
    bool inter = idx != 0 ? b.u(1) != 0 : false;
    if (inter) {
        int deltaIdx = 1; if (idx == numSets) deltaIdx = (int)b.ue() + 1;
        const int refIdx = idx - deltaIdx; if (refIdx < 0 || refIdx >= (int)sets.size()) return false;
        const StRps& R = sets[(size_t)refIdx];
        const int sign = (int)b.u(1); const int absd = (int)b.ue() + 1; const int deltaRps = (1 - 2 * sign) * absd;
        const int nd = R.numDelta(); if (refNumDelta) *refNumDelta = nd;
        uint8_t used[33] = {}, useDelta[33] = {};
        for (int j = 0; j <= nd; j++) { used[j] = (uint8_t)b.u(1); useDelta[j] = used[j] ? 1 : (uint8_t)b.u(1); }
        int i = 0;
        for (int j = R.numPos - 1; j >= 0; j--) { int d = R.dS1[j] + deltaRps; if (d < 0 && useDelta[R.numNeg + j]) { if (i >= 16) return false; r.dS0[i] = d; r.uS0[i++] = used[R.numNeg + j]; } }
        if (deltaRps < 0 && useDelta[nd]) { if (i >= 16) return false; r.dS0[i] = deltaRps; r.uS0[i++] = used[nd]; }
        for (int j = 0; j < R.numNeg; j++) { int d = R.dS0[j] + deltaRps; if (d < 0 && useDelta[j]) { if (i >= 16) return false; r.dS0[i] = d; r.uS0[i++] = used[j]; } }
        r.numNeg = i; i = 0;
        for (int j = R.numNeg - 1; j >= 0; j--) { int d = R.dS0[j] + deltaRps; if (d > 0 && useDelta[j]) { if (i >= 16) return false; r.dS1[i] = d; r.uS1[i++] = used[j]; } }
        if (deltaRps > 0 && useDelta[nd]) { if (i >= 16) return false; r.dS1[i] = deltaRps; r.uS1[i++] = used[nd]; }
        for (int j = 0; j < R.numPos; j++) { int d = R.dS1[j] + deltaRps; if (d > 0 && useDelta[R.numNeg + j]) { if (i >= 16) return false; r.dS1[i] = d; r.uS1[i++] = used[R.numNeg + j]; } }
        r.numPos = i;
    } else {
        r.numNeg = (int)b.ue(); r.numPos = (int)b.ue(); if (r.numNeg > 16 || r.numPos > 16) return false;
        for (int i = 0; i < r.numNeg; i++) { r.dS0[i] = (i ? r.dS0[i - 1] : 0) - ((int)b.ue() + 1); r.uS0[i] = (uint8_t)b.u(1); }
        for (int i = 0; i < r.numPos; i++) { r.dS1[i] = (i ? r.dS1[i - 1] : 0) + ((int)b.ue() + 1); r.uS1[i] = (uint8_t)b.u(1); }
    }
    return !b.bad;
}

// ---------------------------------------------------------------- parameter sets
static inline void skipPtl(Bits& b, int maxSub) {                     // profile_tier_level(1, maxSub) (7.3.3)
    b.skip(88); b.skip(8);                                           // general profile (88 bits) + general_level_idc
    uint8_t pp[8] = {}, lp[8] = {};
    for (int i = 0; i < maxSub; i++) { pp[i] = (uint8_t)b.u(1); lp[i] = (uint8_t)b.u(1); }
    if (maxSub > 0) for (int i = maxSub; i < 8; i++) b.skip(2);
    for (int i = 0; i < maxSub; i++) { if (pp[i]) b.skip(88); if (lp[i]) b.skip(8); }
}
struct Sps {
    bool valid = false; int id = 0, chroma = 1, sepColour = 0, w = 0, h = 0, bitDepthY = 8, bitDepthC = 8, log2MaxPocLsb = 4, maxSub = 0;
    int maxDecPicBufMinus1 = 0, maxNumReorder = 0;                   // for the highest sub-layer
    int log2MinCb = 3, log2DiffMaxMinCb = 0, log2MinTb = 2, log2DiffMaxMinTb = 0, maxThDepthInter = 0, maxThDepthIntra = 0;
    int scalingEnabled = 0, scalingPresent = 0; ScalingList sl;
    int amp = 0, sao = 0, pcm = 0, pcmBitY = 0, pcmBitC = 0, log2MinPcm = 0, log2DiffPcm = 0, pcmLoopFilterDisabled = 0;
    std::vector<StRps> rps; int ltPresent = 0, numLtSps = 0; uint32_t ltPocLsb[33] = {}; uint8_t ltUsed[33] = {};
    int tmvp = 0, strongIntra = 0;
    int ctbLog2() const { return log2MinCb + log2DiffMaxMinCb; }
    int picSizeInCtbs() const { const int c = 1 << ctbLog2(); return ((w + c - 1) / c) * ((h + c - 1) / c); }
};
static inline bool parseSps(Bits& b, Sps& s) {                        // 7.3.2.2
    s = Sps();
    b.skip(4); s.maxSub = (int)b.u(3); b.skip(1);
    skipPtl(b, s.maxSub);
    s.id = (int)b.ue(); if (s.id > 15) return false;
    s.chroma = (int)b.ue(); if (s.chroma == 3) s.sepColour = (int)b.u(1);
    s.w = (int)b.ue(); s.h = (int)b.ue();
    if (b.u(1)) { b.ue(); b.ue(); b.ue(); b.ue(); }                 // conformance window (the container size is used)
    s.bitDepthY = (int)b.ue() + 8; s.bitDepthC = (int)b.ue() + 8; s.log2MaxPocLsb = (int)b.ue() + 4; if (s.log2MaxPocLsb > 16) return false;
    const int ordPresent = (int)b.u(1);
    for (int i = ordPresent ? 0 : s.maxSub; i <= s.maxSub; i++) { s.maxDecPicBufMinus1 = (int)b.ue(); s.maxNumReorder = (int)b.ue(); b.ue(); }
    s.log2MinCb = (int)b.ue() + 3; s.log2DiffMaxMinCb = (int)b.ue(); s.log2MinTb = (int)b.ue() + 2; s.log2DiffMaxMinTb = (int)b.ue();
    s.maxThDepthInter = (int)b.ue(); s.maxThDepthIntra = (int)b.ue();
    s.scalingEnabled = (int)b.u(1);
    if (s.scalingEnabled) { s.scalingPresent = (int)b.u(1); if (s.scalingPresent) { if (!s.sl.parse(b)) return false; } else s.sl.setDefault(); }
    s.amp = (int)b.u(1); s.sao = (int)b.u(1); s.pcm = (int)b.u(1);
    if (s.pcm) { s.pcmBitY = (int)b.u(4) + 1; s.pcmBitC = (int)b.u(4) + 1; s.log2MinPcm = (int)b.ue() + 3; s.log2DiffPcm = (int)b.ue(); s.pcmLoopFilterDisabled = (int)b.u(1); }
    const int n = (int)b.ue(); if (n > 64) return false;
    s.rps.resize((size_t)n);
    for (int i = 0; i < n; i++) if (!parseStRps(b, i, s.rps, n, s.rps[(size_t)i], nullptr)) return false;
    s.ltPresent = (int)b.u(1);
    if (s.ltPresent) { s.numLtSps = (int)b.ue(); if (s.numLtSps > 32) return false; for (int i = 0; i < s.numLtSps; i++) { s.ltPocLsb[i] = b.u(s.log2MaxPocLsb); s.ltUsed[i] = (uint8_t)b.u(1); } }
    s.tmvp = (int)b.u(1); s.strongIntra = (int)b.u(1);
    s.valid = !b.bad && s.w > 0 && s.h > 0;
    return s.valid;
}
struct Pps {
    bool valid = false; int id = 0, spsId = 0, depSlices = 0, outputFlagPresent = 0, extraBits = 0, signHiding = 0, cabacInit = 0;
    int numRefL0 = 0, numRefL1 = 0, initQp = 0, constrIntra = 0, tsEnabled = 0, cuQpDelta = 0, diffCuQpDepth = 0, cbOff = 0, crOff = 0, sliceChromaQp = 0;
    int wp = 0, wbp = 0, tqBypass = 0, tiles = 0, wpp = 0, tileCols = 0, tileRows = 0, uniform = 1; uint16_t colW[20] = {}, rowH[22] = {}; int lfTiles = 0;
    int lfSlices = 0, dbOverride = 0, dbDisabled = 0, beta = 0, tc = 0, scalingPresent = 0; ScalingList sl;
    int listsMod = 0, log2PmlMinus2 = 0, sliceExt = 0;
};
static inline bool parsePps(Bits& b, Pps& p) {                        // 7.3.2.3
    p = Pps();
    p.id = (int)b.ue(); p.spsId = (int)b.ue(); if (p.id > 63 || p.spsId > 15) return false;
    p.depSlices = (int)b.u(1); p.outputFlagPresent = (int)b.u(1); p.extraBits = (int)b.u(3); p.signHiding = (int)b.u(1); p.cabacInit = (int)b.u(1);
    p.numRefL0 = (int)b.ue(); p.numRefL1 = (int)b.ue(); p.initQp = b.se(); p.constrIntra = (int)b.u(1); p.tsEnabled = (int)b.u(1);
    p.cuQpDelta = (int)b.u(1); if (p.cuQpDelta) p.diffCuQpDepth = (int)b.ue();
    p.cbOff = b.se(); p.crOff = b.se(); p.sliceChromaQp = (int)b.u(1); p.wp = (int)b.u(1); p.wbp = (int)b.u(1); p.tqBypass = (int)b.u(1);
    p.tiles = (int)b.u(1); p.wpp = (int)b.u(1);
    if (p.tiles) {
        p.tileCols = (int)b.ue(); p.tileRows = (int)b.ue(); if (p.tileCols > 18 || p.tileRows > 20) return false;
        p.uniform = (int)b.u(1);
        if (!p.uniform) { for (int i = 0; i < p.tileCols; i++) p.colW[i] = (uint16_t)b.ue(); for (int i = 0; i < p.tileRows; i++) p.rowH[i] = (uint16_t)b.ue(); }
        p.lfTiles = (int)b.u(1);
    }
    p.lfSlices = (int)b.u(1);
    if (b.u(1)) { p.dbOverride = (int)b.u(1); p.dbDisabled = (int)b.u(1); if (!p.dbDisabled) { p.beta = b.se(); p.tc = b.se(); } }
    p.scalingPresent = (int)b.u(1); if (p.scalingPresent && !p.sl.parse(b)) return false;
    p.listsMod = (int)b.u(1); p.log2PmlMinus2 = (int)b.ue(); p.sliceExt = (int)b.u(1);
    p.valid = !b.bad;
    return p.valid;
}

// ---------------------------------------------------------------- slice header (the start, as far as reference handling needs it)
enum { NAL_TRAIL_N = 0, NAL_RASL_N = 8, NAL_RASL_R = 9, NAL_BLA_W_LP = 16, NAL_IDR_W_RADL = 19, NAL_IDR_N_LP = 20, NAL_CRA = 21, NAL_VPS = 32, NAL_SPS = 33, NAL_PPS = 34 };
static inline bool isIrap(int t) { return t >= 16 && t <= 23; }
static inline bool isIdr(int t) { return t == NAL_IDR_W_RADL || t == NAL_IDR_N_LP; }
static inline bool isRasl(int t) { return t == NAL_RASL_N || t == NAL_RASL_R; }
struct Slice {
    int first = 0, noOutputPrior = 0, ppsId = 0, dependent = 0, type = 0, picOutput = 1, pocLsb = 0;
    int stSpsFlag = 0, stIdx = 0, stBits = 0, refNumDelta = 0; StRps st;   // the picture's short-term set (from the SPS or in the slice)
    int numLt = 0; uint32_t ltPoc[33] = {}; uint8_t ltUsed[33] = {}, ltMsbPresent[33] = {}; int32_t ltMsbCycle[33] = {};
};
static inline bool parseSlice(Bits& b, int nalType, const Sps* spss, const Pps* ppss, Slice& s) {   // 7.3.6.1
    s = Slice();
    s.first = (int)b.u(1);
    if (isIrap(nalType)) s.noOutputPrior = (int)b.u(1);
    s.ppsId = (int)b.ue(); if (s.ppsId > 63 || !ppss[s.ppsId].valid) return false;
    const Pps& p = ppss[s.ppsId]; if (!spss[p.spsId].valid) return false;
    const Sps& sp = spss[p.spsId];
    if (!s.first) { if (p.depSlices) s.dependent = (int)b.u(1); b.skip(ceilLog2((uint32_t)sp.picSizeInCtbs())); }
    if (s.dependent) return !b.bad;
    b.skip(p.extraBits);
    s.type = (int)b.ue();
    if (p.outputFlagPresent) s.picOutput = (int)b.u(1);
    if (sp.sepColour) b.skip(2);
    if (!isIdr(nalType)) {
        s.pocLsb = (int)b.u(sp.log2MaxPocLsb);
        s.stSpsFlag = (int)b.u(1);
        const int ns = (int)sp.rps.size();
        if (!s.stSpsFlag) { const size_t p0 = b.pos; if (!parseStRps(b, ns, sp.rps, ns, s.st, &s.refNumDelta)) return false; s.stBits = (int)(b.pos - p0); }
        else { if (ns > 1) s.stIdx = (int)b.u(ceilLog2((uint32_t)ns)); if (s.stIdx >= ns) return false; s.st = sp.rps[(size_t)s.stIdx]; }
        if (sp.ltPresent) {
            int nSps = 0; if (sp.numLtSps > 0) nSps = (int)b.ue();
            const int nPics = (int)b.ue(); s.numLt = nSps + nPics; if (s.numLt > 32 || nSps > sp.numLtSps) return false;
            for (int i = 0; i < s.numLt; i++) {
                if (i < nSps) { int li = 0; if (sp.numLtSps > 1) li = (int)b.u(ceilLog2((uint32_t)sp.numLtSps)); s.ltPoc[i] = sp.ltPocLsb[li]; s.ltUsed[i] = sp.ltUsed[li]; }
                else { s.ltPoc[i] = b.u(sp.log2MaxPocLsb); s.ltUsed[i] = (uint8_t)b.u(1); }
                s.ltMsbPresent[i] = (uint8_t)b.u(1);
                int32_t c = s.ltMsbPresent[i] ? (int32_t)b.ue() : 0;
                s.ltMsbCycle[i] = (i == 0 || i == nSps) ? c : c + s.ltMsbCycle[i - 1];   // (7-52)
            }
        }
    }
    return !b.bad;
}

// ---------------------------------------------------------------- picture order count + reference sets + the decoded picture buffer
// One picture to decode: the surface it goes to and the references (by surface), everything DXVA's picture parameters need.
struct PicRefs {
    int surface = -1; int poc = 0;
    struct Ref { int surface; int poc; bool lt; };
    std::vector<Ref> refs;                                             // every picture still referenced (RefPicList / PicOrderCntValList)
    int8_t stBefore[8], stAfter[8], ltCurr[8];                        // indices into refs (-1: none)
    bool irap = false, idr = false, intra = false, output = true, missingRef = false;
};
struct Dpb {
    struct Pic { int surface = -1; int poc = 0; bool ref = false, lt = false; };
    std::vector<Pic> pics; int surfaces = 0; std::vector<char> busy;   // busy: surface holds a referenced picture
    int prevTid0Poc = 0; bool havePrev = false, noRaslNext = true;    // noRaslNext: the next IRAP starts fresh (start / after a jump)
    bool skippingRasl = false;
    void reset(int nSurf) { pics.clear(); surfaces = nSurf; busy.assign((size_t)nSurf, 0); havePrev = false; noRaslNext = true; skippingRasl = false; }
    void jump() { pics.clear(); std::fill(busy.begin(), busy.end(), 0); havePrev = false; noRaslNext = true; skippingRasl = false; }
    // the first slice of a picture -> its references and a free surface. false: skip this picture (RASL after a fresh start,
    // or no surface free)
    bool begin(int nalType, int temporalId, const Sps& sp, const Slice& sh, PicRefs& out) {
        out = PicRefs(); for (int i = 0; i < 8; i++) { out.stBefore[i] = out.stAfter[i] = out.ltCurr[i] = -1; }
        const bool irap = isIrap(nalType);
        const bool noRasl = irap && (isIdr(nalType) || (nalType >= 16 && nalType <= 18) || noRaslNext);
        if (irap) { noRaslNext = false; skippingRasl = noRasl && nalType == NAL_CRA; }
        else if (nalType <= 5) skippingRasl = false;                  // a trailing picture: that CRA's leading pictures are over
        if (isRasl(nalType) && skippingRasl) return false;            // leading pictures of a CRA we started at: their references aren't here
        if (!irap && !havePrev && pics.empty()) return false;         // no IRAP seen yet
        // POC (8.3.1)
        const int maxLsb = 1 << sp.log2MaxPocLsb; int msb = 0;
        const int lsb = isIdr(nalType) ? 0 : sh.pocLsb;
        if (!(irap && noRasl) && havePrev) {
            const int pl = prevTid0Poc & (maxLsb - 1), pm = prevTid0Poc - pl;
            if (lsb < pl && pl - lsb >= maxLsb / 2) msb = pm + maxLsb; else if (lsb > pl && lsb - pl > maxLsb / 2) msb = pm - maxLsb; else msb = pm;
        }
        const int poc = msb + lsb;
        const bool slnr = nalType <= 14 && (nalType % 2) == 0;          // sub-layer non-reference
        if (temporalId == 0 && !(nalType >= 6 && nalType <= 9) && !slnr) { prevTid0Poc = poc; havePrev = true; }
        if (irap && noRasl) { pics.clear(); std::fill(busy.begin(), busy.end(), 0); }
        // reference picture set (8.3.2)
        int stB[16], stA[16], stF[32], nB = 0, nA = 0, nF = 0; int ltC[33], ltF[33], nLC = 0, nLF = 0; bool ltCMsb[33], ltFMsb[33];
        if (!isIdr(nalType)) {
            for (int i = 0; i < sh.st.numNeg; i++) { if (sh.st.uS0[i]) stB[nB++] = poc + sh.st.dS0[i]; else stF[nF++] = poc + sh.st.dS0[i]; }
            for (int i = 0; i < sh.st.numPos; i++) { if (sh.st.uS1[i]) stA[nA++] = poc + sh.st.dS1[i]; else stF[nF++] = poc + sh.st.dS1[i]; }
            for (int i = 0; i < sh.numLt; i++) {
                int pl = (int)sh.ltPoc[i];
                if (sh.ltMsbPresent[i]) pl += poc - sh.ltMsbCycle[i] * maxLsb - (poc & (maxLsb - 1));
                if (sh.ltUsed[i]) { ltC[nLC] = pl; ltCMsb[nLC++] = sh.ltMsbPresent[i] != 0; } else { ltF[nLF] = pl; ltFMsb[nLF++] = sh.ltMsbPresent[i] != 0; }
            }
        }
        // mark: long-term first (by full POC or by LSBs), then short-term; everything else is no longer referenced
        for (auto& p : pics) p.ref = false;
        auto findLt = [&](int v, bool msbP) -> Pic* { for (auto& p : pics) if ((msbP ? p.poc : (p.poc & (maxLsb - 1))) == v) return &p; return nullptr; };
        std::vector<Pic*> lc(nLC, nullptr);
        for (int i = 0; i < nLC; i++) if (Pic* p = findLt(ltC[i], ltCMsb[i])) { p->ref = true; p->lt = true; lc[i] = p; } else out.missingRef = true;
        for (int i = 0; i < nLF; i++) if (Pic* p = findLt(ltF[i], ltFMsb[i])) { p->ref = true; p->lt = true; }
        auto findSt = [&](int v) -> Pic* { for (auto& p : pics) if (!p.lt && p.poc == v) return &p; return nullptr; };
        std::vector<Pic*> sb(nB, nullptr), sa(nA, nullptr);
        for (int i = 0; i < nB; i++) if (Pic* p = findSt(stB[i])) { p->ref = true; sb[i] = p; } else out.missingRef = true;
        for (int i = 0; i < nA; i++) if (Pic* p = findSt(stA[i])) { p->ref = true; sa[i] = p; } else out.missingRef = true;
        for (int i = 0; i < nF; i++) if (Pic* p = findSt(stF[i])) p->ref = true;
        // drop the unreferenced ones, free their surfaces
        std::vector<Pic> keep; keep.reserve(pics.size());
        for (auto& p : pics) { if (p.ref) keep.push_back(p); else if (p.surface >= 0 && p.surface < surfaces) busy[(size_t)p.surface] = 0; }
        // (pointers into pics go stale here: rebuild the index lists by POC / surface)
        auto idxOf = [&](Pic* q) -> int { if (!q) return -1; for (size_t k = 0; k < keep.size(); k++) if (keep[k].surface == q->surface) return (int)k; return -1; };
        for (int i = 0; i < nB && i < 8; i++) out.stBefore[i] = (int8_t)idxOf(sb[i]);
        for (int i = 0; i < nA && i < 8; i++) out.stAfter[i] = (int8_t)idxOf(sa[i]);
        for (int i = 0; i < nLC && i < 8; i++) out.ltCurr[i] = (int8_t)idxOf(lc[i]);
        pics.swap(keep);
        if (pics.size() > 15) return false;                           // more than DXVA's 15 references: corrupt stream
        for (auto& p : pics) out.refs.push_back({p.surface, p.poc, p.lt});
        // a free surface for this picture
        int sfc = -1; for (int k = 0; k < surfaces; k++) if (!busy[(size_t)k]) { sfc = k; break; }
        if (sfc < 0) return false;
        out.surface = sfc; out.poc = poc; out.irap = irap; out.idr = isIdr(nalType); out.output = sh.picOutput != 0;
        out.intra = sh.type == 2;
        return true;
    }
    // after decoding: the picture becomes a (short-term) reference for the ones that follow
    void end(const PicRefs& r) { if (r.surface < 0) return; Pic p; p.surface = r.surface; p.poc = r.poc; p.ref = true; p.lt = false; pics.push_back(p); busy[(size_t)r.surface] = 1; }
};

// NAL units of one access unit (Annex B)
struct Nal { const uint8_t* p; size_t n; int type, tid; };
static inline void splitNals(const uint8_t* d, size_t n, std::vector<Nal>& out) {
    out.clear(); size_t i = 0, start = (size_t)-1;
    auto add = [&](size_t a, size_t b) { while (b > a && d[b - 1] == 0) b--; if (b - a >= 2) out.push_back({d + a, b - a, (d[a] >> 1) & 63, (d[a + 1] & 7) - 1}); };
    while (i + 2 < n) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) { if (start != (size_t)-1) add(start, i); i += 3; start = i; }
        else i++;
    }
    if (start != (size_t)-1) add(start, n);
}

}  // namespace hevc
