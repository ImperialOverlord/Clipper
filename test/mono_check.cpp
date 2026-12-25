#include "../src/interp_engine.h"
#include "../src/export.h"
int main() {
    std::wstring err; std::string info;
    bool ok = losslessTrim(L"src_left.mkv", L"mono.mkv", -1, -1, {}, {2}, {}, err, info);
    printf("trim %d %s\n", ok, info.c_str());
}
