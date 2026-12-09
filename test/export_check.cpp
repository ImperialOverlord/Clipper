#include "../src/interp_engine.h"
#include "../src/export.h"
int main() {
    std::wstring err; std::string info; std::vector<uint64_t> mute = {3};
    bool ok = losslessTrim(L"src.mkv", L"trim.mkv", 2.3, 4.1, mute, err, info);
    printf("trim %d %s\n", ok, info.c_str());
    MkvReader rd; rd.open(L"src.mkv"); int n = 0;
    for (auto& t : rd.tracks) if (t.type == 2) { std::vector<float> s; int r; bool d = decodeTrackStereo(rd, t, 1000, 2000, s, r); double e = 0; for (auto x : s) e += x * x;
        printf("track %d %s decode %d rate %d frames %zu rms %.4f\n", (int)t.num, t.codec.c_str(), d, r, s.size() / 2, sqrt(e / std::max<size_t>(1, s.size()))); n++; }
}
