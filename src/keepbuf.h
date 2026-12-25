// keepbuf.h - the replay buffer outlives the engine.
// What's buffered was in the engine's own memory: a driver that crashed it, a hang that had to be ended or Task Manager took the last
// minutes along. Now every 2 MB piece of the buffer is a section of shared memory whose handle the app holds too (put into its table by the
// engine: the app has nothing to do for it), and a journal of the same kind lists what is where. When the engine is gone, however it went,
// the next one finds the journal, takes the pieces over and has the buffer back: the next clip reaches back across the crash.
//   Root     a small named section made by the app (its name in CLIPPER_KEEP): up to 64 journals
//   Journal  one per buffer: the video's and tracks' formats, which piece holds what, and a ring of packets {where, when, how big, whose}
// Only plain memory writes on the capture path (one 32-byte entry per packet). Without the app (or with an older one) nothing is shared and
// the buffer is as it was.
#pragma once
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <string>

namespace keep {
static const uint32_t kMagic = 0x5042544Bu, kVer = 2, kRootSlots = 64, kTracks = 32, kPieces = 8192, kPointer = 0xFFFFFFF0u;   // kPointer: an entry that's a piece of the pointer's data (pointer.h)
struct Slot { volatile LONG64 blk; volatile LONG64 h; };              // h: the piece's section, a handle in the app's table (0: free); blk: which 2 MB of the buffer it holds, -1: none
struct Track { uint32_t rate, ch, flac, r; char name[240]; };
struct Entry { uint64_t off; int64_t pts; uint32_t size; uint32_t kind; volatile LONG64 seq; };   // kind: 0 inter, 1 key, 2+ track; seq: its number + 1, written last
struct Head {
    uint32_t magic, ver; volatile LONG tries;                         // times it was taken over (a buffer that brings the engine down isn't tried forever)
    uint32_t pid, w, h, fps, avc, mbps, cq, tracks, cfgLen, file;
    uint64_t bytes, entries, cap; volatile LONG64 fileH, wpos; int64_t t0; volatile LONG64 n;
    volatile LONG saving; int32_t saveSec;                            // a clip was being saved (its length): asked for again after a crash
    wchar_t dir[600], game[200], saveDir[600], saveGame[200], saveBase[260]; Track track[kTracks]; uint8_t cfg[16384]; Slot piece[kPieces];
};
static_assert(sizeof(Entry) == 32, "journal entry");
struct Note { volatile LONG64 seq; uint32_t len, pad; uint8_t d[(512u << 10) - 16]; };
struct Root { uint32_t magic, ver; volatile LONG64 j[kRootSlots];
    volatile LONG64 beat, packets;                                    // beat: goes up with every "ping" the engine's own thread answers; packets: with every frame that reaches the buffer
    uint8_t pad[4096 - 8 - 8 * kRootSlots - 16]; Note note[2]; };     // note: what the engine wants to find again (session.h), the newer of two
static_assert(sizeof(Root) == 4096 + (1u << 20), "shared with the app");

struct Env { HANDLE app = nullptr; Root* root = nullptr; };
static Env& env() {
    static Env e = [] { Env v; wchar_t name[128] = L"", pid[32] = L"";
        if (!GetEnvironmentVariableW(L"CLIPPER_KEEP", name, 128) || !GetEnvironmentVariableW(L"CLIPPER_KEEP_PID", pid, 32)) return v;
        HANDLE m = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name); if (!m) return v;
        Root* r = (Root*)MapViewOfFile(m, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(Root)); CloseHandle(m); if (!r) return v;
        HANDLE a = OpenProcess(PROCESS_DUP_HANDLE | SYNCHRONIZE, FALSE, (DWORD)_wtoi(pid)); if (!a) { UnmapViewOfFile(r); return v; }
        if (!r->magic) { r->ver = kVer; r->magic = kMagic; }
        if (r->magic != kMagic || r->ver != kVer) { UnmapViewOfFile(r); CloseHandle(a); return v; }
        v.app = a; v.root = r; return v; }();
    return e;
}
static bool on() { return env().root != nullptr; }
static void beat() { if (on()) InterlockedIncrement64(&env().root->beat); }
static void frameIn() { if (on()) InterlockedIncrement64(&env().root->packets); }
static void note(const std::string& s) {
    if (!on() || s.size() > sizeof(Note::d)) return; Root& r = *env().root; const int o = r.note[0].seq <= r.note[1].seq ? 0 : 1; Note& n = r.note[o]; const LONG64 next = r.note[1 - o].seq + 1;
    InterlockedExchange64(&n.seq, 0); memcpy(n.d, s.data(), s.size()); n.len = (uint32_t)s.size(); InterlockedExchange64(&n.seq, next);
}
static bool noteBack(std::string& s) { if (!on()) return false; Root& r = *env().root; const Note& n = r.note[r.note[1].seq > r.note[0].seq]; if (!n.seq || n.len > sizeof n.d) return false; s.assign((const char*)n.d, n.len); return true; }
static LONG64 give(HANDLE h) { HANDLE r = nullptr; return h && on() && DuplicateHandle(GetCurrentProcess(), h, env().app, &r, 0, FALSE, DUPLICATE_SAME_ACCESS) ? (LONG64)(intptr_t)r : 0; }
static void drop(LONG64 r) { if (r && on()) { HANDLE h = nullptr; if (DuplicateHandle(env().app, (HANDLE)(intptr_t)r, GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_CLOSE_SOURCE | DUPLICATE_SAME_ACCESS)) CloseHandle(h); } }
static HANDLE borrow(LONG64 r) { HANDLE h = nullptr; return r && on() && DuplicateHandle(env().app, (HANDLE)(intptr_t)r, GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS) ? h : nullptr; }

// ---- a piece of the buffer: mapped here, known to the app
struct Piece { HANDLE h = nullptr; LONG64 remote = 0; int slot = -1; bool shared = false; };

class Journal {
public:
    Head* p = nullptr; Entry* e = nullptr;
    ~Journal() { close(); }
    bool create(uint64_t entries) {
        if (!on()) return false; entries = std::min<uint64_t>(std::max<uint64_t>(entries, 4096), 4u << 20);
        const uint64_t bytes = sizeof(Head) + entries * sizeof(Entry);
        h_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, (DWORD)(bytes >> 32), (DWORD)bytes, nullptr); if (!h_) return false;
        p = (Head*)MapViewOfFile(h_, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0); if (!p) { close(); return false; }
        for (auto& s : p->piece) s.blk = -1;
        p->ver = kVer; p->bytes = bytes; p->entries = entries; p->pid = GetCurrentProcessId(); e = (Entry*)(p + 1); p->magic = kMagic;
        remote_ = give(h_); if (!remote_) { close(); return false; }
        for (uint32_t i = 0; i < kRootSlots; i++) if (InterlockedCompareExchange64(&env().root->j[i], remote_, 0) == 0) { at_ = (int)i; return true; }
        close(); return false;
    }
    // another engine's, left behind: this one's from now on
    bool adopt(int slot, LONG64 r) {
        h_ = borrow(r); remote_ = r; at_ = slot; if (!h_) { InterlockedCompareExchange64(&env().root->j[slot], 0, r); at_ = -1; remote_ = 0; return false; }
        p = (Head*)MapViewOfFile(h_, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0); MEMORY_BASIC_INFORMATION mi{};
        const bool sound = p && VirtualQuery(p, &mi, sizeof mi) && mi.RegionSize >= sizeof(Head) && p->magic == kMagic && p->ver == kVer && p->entries && p->entries <= (4u << 20) && p->bytes == sizeof(Head) + p->entries * sizeof(Entry) && mi.RegionSize >= p->bytes;
        if (!sound) return false;                                     // (close() takes it out of the list)
        e = (Entry*)(p + 1); return true;
    }
    int add(LONG64 remote) { if (!p || !remote) return -1; for (uint32_t i = 0; i < kPieces; i++) if (InterlockedCompareExchange64(&p->piece[i].h, remote, 0) == 0) { p->piece[i].blk = -1; return (int)i; } return -1; }
    void holds(int slot, int64_t blk) { if (p && slot >= 0) InterlockedExchange64(&p->piece[slot].blk, blk); }
    void remove(int slot) { if (p && slot >= 0) { InterlockedExchange64(&p->piece[slot].blk, -1); InterlockedExchange64(&p->piece[slot].h, 0); } }
    void packet(uint32_t kind, int64_t pts, uint64_t off, uint32_t size) {
        if (!p) return; const LONG64 i = InterlockedIncrement64(&p->n) - 1; Entry& x = e[(uint64_t)i % p->entries];
        InterlockedExchange64(&x.seq, 0); x.off = off; x.pts = pts; x.size = size; x.kind = kind; InterlockedExchange64(&x.seq, i + 1);
    }
    static void text(wchar_t* d, size_t n, const std::wstring& s) { const size_t k = std::min(n - 1, s.size()); memcpy(d, s.data(), k * sizeof(wchar_t)); d[k] = 0; }
    void close() {
        if (at_ >= 0 && on()) InterlockedCompareExchange64(&env().root->j[at_], 0, remote_); at_ = -1;
        drop(remote_); remote_ = 0; if (p) UnmapViewOfFile(p); p = nullptr; e = nullptr; if (h_) CloseHandle(h_); h_ = nullptr;
    }
private:
    HANDLE h_ = nullptr; LONG64 remote_ = 0; int at_ = -1;
};
}
