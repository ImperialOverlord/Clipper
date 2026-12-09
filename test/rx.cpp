#include "../src/blend.h"
int main(int c, char** v) {
    auto W = [](const char* s) { std::wstring w; while (*s) w += (wchar_t)*s++; return w; };
    FILE* f = fopen(v[3], "wb"); std::string err; double dur = 0;
    bool ok = mkv_remux_av(W(v[1]).c_str(), W(v[2]).c_str(), f, err, &dur); fclose(f);
    printf("remux %s %s (duration %.0f ms)\n", ok ? "ok" : "FAILED", err.c_str(), dur);
}
