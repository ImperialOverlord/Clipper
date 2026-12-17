// Checks hevc_parse.h (the reference handling a GPU decoder needs) on real HEVC clips: every picture's references must be in the
// picture buffer, the computed picture order must match the container's timestamps, surfaces must suffice, jumps must recover.
#include <fstream>
#include <sstream>
#include <string>
#include "../src/hevc_parse.h"
#include <cstdio>
#include <cstdlib>
#include <map>
using namespace hevc;
static void toAnnexB(const std::vector<uint8_t>& pk, const std::vector<uint8_t>* ps, std::vector<uint8_t>& ab) {
    ab.clear(); if (ps) ab = *ps;
    for (size_t q = 0; q + 4 <= pk.size();) { size_t l = ((size_t)pk[q] << 24) | (pk[q + 1] << 16) | (pk[q + 2] << 8) | pk[q + 3]; q += 4; if (q + l > pk.size()) break;
        ab.insert(ab.end(), {0, 0, 0, 1}); ab.insert(ab.end(), pk.begin() + q, pk.begin() + q + l); q += l; }
}
static std::vector<uint8_t> paramSets(const std::vector<uint8_t>& c) {          // hvcC -> Annex B VPS/SPS/PPS
    std::vector<uint8_t> o; if (c.size() < 23) return o; size_t q = 23; int na = c[22];
    for (int a = 0; a < na && q + 3 <= c.size(); a++) { q++; int nn = (c[q] << 8) | c[q + 1]; q += 2;
        for (int k = 0; k < nn && q + 2 <= c.size(); k++) { int l = (c[q] << 8) | c[q + 1]; q += 2; o.insert(o.end(), {0, 0, 0, 1}); o.insert(o.end(), c.begin() + q, c.begin() + q + l); q += l; } }
    return o;
}
int main(int argc, char** argv) {            // argv[1]: Annex B .hevc (one AUD per access unit), argv[2]: pts per frame, decode order
    if (argc < 3) return 2;
    std::ifstream f(argv[1], std::ios::binary); std::vector<uint8_t> all((std::istreambuf_iterator<char>(f)), {});
    std::vector<int64_t> pts; { std::ifstream g(argv[2]); std::string l; while (std::getline(g, l)) if (!l.empty()) pts.push_back((int64_t)(std::stod(l) * 1000000)); }
    std::vector<Nal> nl; splitNals(all.data(), all.size(), nl);
    struct Au { std::vector<uint8_t> d; bool key = false; int64_t t = 0; };
    std::vector<Au> aus;                                             // split at access unit delimiters (type 35)
    for (auto& n : nl) { if (n.type == 35 || aus.empty()) aus.push_back({}); Au& a = aus.back(); a.d.insert(a.d.end(), {0, 0, 0, 1}); a.d.insert(a.d.end(), n.p, n.p + n.n); if (isIrap(n.type)) a.key = true; }
    if (aus.size() != pts.size()) { printf("%zu access units but %zu timestamps\n", aus.size(), pts.size()); return 2; }
    for (size_t i = 0; i < aus.size(); i++) aus[i].t = pts[i];
    std::vector<uint8_t> ps;                                          // (parameter sets are in-band here)
    static Sps sps[16]; static Pps pps[64]; Dpb dpb; int surfaces = 0;
    int fails = 0, decoded = 0, skipped = 0, maxRefs = 0;
    // run from `start` (a keyframe index) to the end, like a decoder after a jump
    auto runFrom = [&](size_t start, bool verbose) {
        dpb.jump(); std::vector<std::pair<int, int64_t>> epoch;           // (poc, pts) since the last fresh IRAP
        auto checkEpoch = [&] { for (size_t i = 0; i < epoch.size(); i++) for (size_t j = i + 1; j < epoch.size(); j++)
            if ((epoch[i].first < epoch[j].first) != (epoch[i].second < epoch[j].second)) { if (fails++ < 5) printf("  ORDER: poc %d/%d vs pts %lld/%lld\n", epoch[i].first, epoch[j].first, (long long)epoch[i].second, (long long)epoch[j].second); } epoch.clear(); };
        for (size_t i = start; i < aus.size(); i++) {
            std::vector<Nal> nals; splitNals(aus[i].d.data(), aus[i].d.size(), nals);
            bool picDone = false;
            for (auto& n : nals) {
                Bits b; b.load(n.p + 2, n.n - 2);
                if (n.type == NAL_SPS) { Sps s; if (parseSps(b, s)) { sps[s.id] = s; if (!surfaces) { surfaces = s.maxDecPicBufMinus1 + 2; dpb.reset(surfaces); } } else { printf("  SPS parse failed\n"); fails++; } }
                else if (n.type == NAL_PPS) { Pps p; if (parsePps(b, p)) pps[p.id] = p; else { printf("  PPS parse failed\n"); fails++; } }
                else if (n.type < 32 && !picDone) {
                    Slice sh; if (!parseSlice(b, n.type, sps, pps, sh)) { printf("  slice parse failed (au %zu)\n", i); fails++; break; }
                    if (!sh.first) continue;
                    if (getenv("BITS") && start == 0) { if (!isIdr(n.type)) printf("B %d %d\n", sh.stSpsFlag ? -1 : sh.stBits, sh.refNumDelta); }
                    picDone = true;
                    PicRefs r; const Sps& sp = sps[pps[sh.ppsId].spsId];
                    const bool fresh = isIrap(n.type) && (isIdr(n.type) || dpb.noRaslNext);
                    if (!dpb.begin(n.type, n.tid, sp, sh, r)) { skipped++; if (verbose) printf("  skip au %zu (type %d)\n", i, n.type); break; }
                    if (fresh) checkEpoch();
                    if (r.missingRef) { if (fails++ < 5) printf("  MISSING REF: au %zu type %d poc %d\n", i, n.type, r.poc); }
                    maxRefs = std::max(maxRefs, (int)r.refs.size());
                    epoch.push_back({r.poc, aus[i].t}); decoded++;
                    dpb.end(r);
                }
            }
        }
        checkEpoch();
    };
    runFrom(0, false);
    const int full = decoded;
    std::vector<size_t> keys; for (size_t i = 1; i < aus.size(); i++) if (aus[i].key) keys.push_back(i);
    for (size_t k = 0; k < keys.size() && k < 6; k++) runFrom(keys[k], false);    // jumps (editor scan, trimmed blur)
    printf("%s: %zu frames, %d decoded from the start, %d skipped over %zu jumps, max refs %d, surfaces %d, problems %d -> %s\n",
           argv[1], aus.size(), full, skipped, std::min<size_t>(keys.size(), 6), maxRefs, surfaces, fails, fails ? "FAIL" : "ok");
    return fails ? 1 : 0;
}
