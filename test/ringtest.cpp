// Replay-buffer stress test. First extract the struct: python3 -c "s=open('../src/main.cpp').read(); i=s.index('struct DiskRing {'); j=s.index('// Default-device change notifications'); open('ring_body.h','w').write(s[i:j])"
// Linux stand-ins for the Windows calls DiskRing uses
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <mutex>
#include <map>
#include <deque>
#include <vector>
#include <memory>
#include <string>
#include <algorithm>
#include <random>
typedef void* HANDLE; typedef size_t SIZE_T; typedef unsigned long DWORD; typedef int BOOL;
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define MEM_RESERVE 1
#define MEM_COMMIT 2
#define MEM_RELEASE 4
#define PAGE_READWRITE 4
#define QUOTA_LIMITS_HARDWS_MIN_DISABLE 2
#define QUOTA_LIMITS_HARDWS_MAX_DISABLE 8
static long g_alloc = 0, g_locked = 0, g_maxAlloc = 0;
static void* VirtualAlloc(void*, SIZE_T n, int, int) { g_alloc += n; g_maxAlloc = std::max(g_maxAlloc, g_alloc); return malloc(n); }
static BOOL VirtualFree(void* p, SIZE_T, int) { g_alloc -= 2 << 20; free(p); return 1; }
static BOOL VirtualLock(void*, SIZE_T n) { g_locked += n; return 1; }
static BOOL VirtualUnlock(void*, SIZE_T n) { g_locked -= n; return 1; }
static HANDLE GetCurrentProcess() { return 0; }
static BOOL GetProcessWorkingSetSizeEx(HANDLE, SIZE_T* a, SIZE_T* b, DWORD*) { *a = 200 << 10; *b = 1400 << 10; return 1; }
static BOOL SetProcessWorkingSetSizeEx(HANDLE, SIZE_T, SIZE_T, DWORD) { return 1; }
static BOOL CloseHandle(HANDLE) { return 1; }
// file-mode stubs (unused here)
struct OVERLAPPED { DWORD Offset, OffsetHigh; };
typedef struct { uint64_t QuadPart; } ULARGE_INTEGER;
static DWORD GetTempPathW(DWORD, wchar_t* b) { b[0] = 0; return 0; }
static BOOL GetDiskFreeSpaceExW(const wchar_t*, ULARGE_INTEGER*, void*, void*) { return 0; }
static HANDLE CreateFileW(...) { return INVALID_HANDLE_VALUE; }
static HANDLE ReOpenFile(...) { return INVALID_HANDLE_VALUE; }
static BOOL WriteFile(...) { return 0; } static BOOL ReadFile(...) { return 0; }
#define GENERIC_READ 0
#define GENERIC_WRITE 0
#define FILE_SHARE_READ 0
#define FILE_SHARE_WRITE 0
#define FILE_SHARE_DELETE 0
#define CREATE_ALWAYS 0
#define FILE_ATTRIBUTE_TEMPORARY 0
#define FILE_FLAG_DELETE_ON_CLOSE 0
#define MAX_PATH 260
static unsigned GetCurrentProcessId() { return 1; }
static std::wstring fmt(const wchar_t*, ...) { return L""; }
#include "ring_body.h"

struct Pk { int64_t t; uint64_t off; uint32_t n; uint8_t seed; };
static void fill(std::vector<uint8_t>& b, uint8_t seed) { for (size_t i = 0; i < b.size(); i++) b[i] = (uint8_t)(seed * 131 + i * 7); }
int main() {
    const int fps = 120, clipSec = 30, capMbps = 100; const int keepF = (clipSec + 1) * fps + 16;
    auto rg = std::make_shared<DiskRing>();
    uint64_t ceiling = (uint64_t)capMbps * 125000ull * (clipSec + 6);
    rg->openMem(ceiling); rg->setFloor(0, 0); rg->setFloor(1, 0); rg->setFloor(2, 0);
    std::deque<Pk> vq, aq[2]; std::mt19937 rnd(1); std::vector<uint8_t> buf;
    uint64_t maxRam = 0, sumWindow = 0; int saves = 0, bad = 0, savesFailed = 0; double maxRatio = 0;
    struct Save { std::shared_ptr<RingPin> pin; std::vector<Pk> pk; int64_t doneAt; };
    std::vector<Save> active;
    for (int64_t f = 0; f < 180LL * fps; f++) {
        // video: ~40 Mbps average (Quality mode under a 100 Mbps cap), big keyframe every 2 s
        double mbps = 25 + 30 * (0.5 + 0.5 * sin(f / 900.0)) ;
        uint32_t n = (uint32_t)(mbps * 125000 / fps * (f % (2 * fps) == 0 ? 6 : 0.95) * (0.7 + 0.6 * (rnd() % 1000) / 1000.0));
        buf.resize(n); uint8_t seed = (uint8_t)rnd(); fill(buf, seed);
        Pk p{f, 0, n, seed}; rg->append(buf.data(), n, p.off); vq.push_back(p);
        while (!vq.empty() && (vq.front().t < f - keepF || !rg->valid(vq.front().off))) vq.pop_front();
        if (!vq.empty()) rg->setFloor(0, vq.front().off);
        // audio: 2 tracks, s16 stereo 48 kHz in 50 ms blocks
        if (f % (fps / 20) == 0) for (int a = 0; a < 2; a++) {
            buf.resize(48000 / 20 * 4); uint8_t sd = (uint8_t)rnd(); fill(buf, sd);
            Pk q{f, 0, (uint32_t)buf.size(), sd}; rg->append(buf.data(), q.n, q.off); aq[a].push_back(q);
            while (!aq[a].empty() && (aq[a].front().t < f - (clipSec + 1) * fps - fps / 2 || !rg->valid(aq[a].front().off))) aq[a].pop_front();
            if (!aq[a].empty()) rg->setFloor(1 + a, aq[a].front().off);
        }
        // save a clip every 20 s; the save takes 3 s (slow drive) while recording continues
        if (f > clipSec * fps && f % (20 * fps) == 0) {
            Save sv; sv.pin = std::make_shared<RingPin>(rg);
            for (auto& v : vq) if (v.t >= f - clipSec * fps) sv.pk.push_back(v);
            for (int a = 0; a < 2; a++) for (auto& q : aq[a]) if (q.t >= f - clipSec * fps) sv.pk.push_back(q);
            sv.doneAt = f + 3 * fps; active.push_back(std::move(sv));
        }
        for (size_t i = 0; i < active.size();) {
            if (f < active[i].doneAt) { i++; continue; }
            bool ok = true; std::vector<uint8_t> r, e;
            for (auto& p : active[i].pk) { r.resize(p.n); e.resize(p.n); fill(e, p.seed); if (!rg->read(p.off, p.n, r.data()) || r != e) { ok = false; bad++; } }
            saves++; if (!ok) savesFailed++;
            active.erase(active.begin() + i);
        }
        uint64_t win = 0; for (auto& v : vq) win += v.n; for (int a = 0; a < 2; a++) for (auto& q : aq[a]) win += q.n;
        if (f > 40 * fps && active.empty()) { uint64_t ram = rg->ramBytes(); maxRam = std::max(maxRam, ram); maxRatio = std::max(maxRatio, (double)ram / win); }
    }
    printf("ceiling (old fixed buffer) %.0f MB | new buffer peak %.0f MB, at most %.2fx the data really needed | peak with saves running %.0f MB\n",
           ceiling / 1048576.0, maxRam / 1048576.0, maxRatio, g_maxAlloc / 1048576.0);
    printf("saves %d, failed %d, bad packets %d | locked now %ld MB, allocated %ld MB\n", saves, savesFailed, bad, g_locked >> 20, g_alloc >> 20);
    // runaway guard: a consumer that never advances must not grow memory past the ceiling
    { auto r2 = std::make_shared<DiskRing>(); r2->openMem(64ull << 20); r2->setFloor(0, 0); std::vector<uint8_t> b(1 << 20); uint64_t o;
      for (int i = 0; i < 500; i++) r2->append(b.data(), (uint32_t)b.size(), o);
      printf("stuck consumer: 500 MB appended, buffer holds %.0f MB (ceiling 64 MB)\n", r2->ramBytes() / 1048576.0); }
}
