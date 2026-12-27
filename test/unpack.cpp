// unpack.h: files packed by gen_ptx.py's pack() come back byte for byte; cut, changed and random input is refused, never read past.
// unpack <packed> <original> ... ; without arguments: random damage only
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include "../src/unpack.h"
static std::vector<uint8_t> file(const char* p) { std::vector<uint8_t> b; if (FILE* f = fopen(p, "rb")) { fseek(f, 0, SEEK_END); b.resize((size_t)ftell(f)); rewind(f); if (fread(b.data(), 1, b.size(), f) != b.size()) b.clear(); fclose(f); } return b; }
int main(int n, char** a) {
    int bad = 0; srand(1);
    for (int i = 1; i + 1 < n; i += 2) {
        auto z = file(a[i]), o = file(a[i + 1]); auto t = std::chrono::steady_clock::now(); auto u = unpack(z.data(), z.size());
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
        const bool ok = u.size() == o.size() + 1 && !memcmp(u.data(), o.data(), o.size()) && !u.back(); if (!ok) bad++;
        printf("%s %s: %zu -> %zu, %.0f ms\n", ok ? "ok " : "BAD", a[i], z.size(), o.size(), ms);
        for (int k = 0; k < 60; k++) {                                  // damaged: never the wrong bytes without a word
            auto q = z; if (k % 3 == 0) q.resize((size_t)rand() % q.size()); else q[8 + (size_t)rand() % (q.size() - 8)] ^= (uint8_t)(1 + rand() % 255);
            std::vector<uint8_t> tight(q.begin(), q.end()); auto r = unpack(tight.data(), tight.size()); if (!r.empty() && memcmp(r.data(), o.data(), o.size())) { bad++; puts("BAD: damage not noticed"); }
        }
    }
    for (int k = 0; k < 200000; k++) { std::vector<uint8_t> q(9 + (size_t)rand() % 200); for (auto& c : q) c = (uint8_t)rand(); q[2] = q[3] = 0; unpack(q.data(), q.size()); }
    printf(bad ? "FAILED: %d\n" : "OK\n", bad); return bad != 0;
}
