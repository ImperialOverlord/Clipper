// The replay buffer outlives its engine (src/keepbuf.h): "engines" that fill a buffer and are killed, crash, or throw; the next one must
// have every packet back, byte for byte, with nothing left over once it's done. Windows / Wine:  keepbuf.exe
#include "main.cpp"
const int Recorder::NP;
#define CHECK(x) do { if (!(x)) { printf("  failed line %d: %s\n", __LINE__, #x); fflush(stdout); TerminateProcess(GetCurrentProcess(), 1); } } while (0)
static const int FPS = 120, SEC = 20;
static std::wstring tmpDir() { wchar_t t[MAX_PATH]; GetTempPathW(MAX_PATH, t); std::wstring d = std::wstring(t) + L"keepbuf-test"; CreateDirectoryW(d.c_str(), nullptr); return d; }
static void pattern(std::vector<uint8_t>& d, int64_t idx, int kind) { std::mt19937 r((unsigned)(idx * 7 + kind)); d.resize(kind ? 9600 : 4000 + r() % 90000); for (size_t i = 0; i + 4 <= d.size(); i += 4) { const uint32_t v = r(); memcpy(&d[i], &v, 4); } for (size_t i = d.size() & ~size_t(3); i < d.size(); i++) d[i] = (uint8_t)i; }
static void sound(int track, int64_t start) {     // (as a track's thread does it: AudioTrack's flushPend)
    std::vector<uint8_t> d; pattern(d, start, track); auto& rg = g_rec.ring; uint64_t off = 0; CHECK(rg->append(d.data(), (uint32_t)d.size(), off));
    keep::Track& k = rg->jr.p->track[track - 1]; if (!k.rate) { strcpy(k.name, track == 1 ? "Game" : "Mic \xC3\xA9"); k.ch = 2; k.flac = 1; k.rate = 48000; }
    rg->jr.packet(1 + track, start, off, (uint32_t)d.size());
}
static int fill(const std::wstring& how) {
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq = f.QuadPart; SetUnhandledExceptionFilter(engCrash); std::set_terminate(engAbort);
    CHECK(keep::on()); g_rec.ring = std::make_shared<DiskRing>(); auto& rg = g_rec.ring; const bool file = how.find(L"file") != std::wstring::npos;
    CHECK(rg->jr.create((FPS + 44) * (SEC + 10) * 13 / 10)); keep::Head& k = *rg->jr.p; k.w = 1920; k.h = 1080; k.fps = FPS; k.mbps = 50; k.cq = 20; k.tracks = 2;
    CHECK(file ? rg->open(160ull << 20) : rg->openMem(400ull << 20)); rg->setFloor(0, 0); rg->setFloor(1, 0); rg->setFloor(2, 0);
    g_rec.encW = 1920; g_rec.encH = 1080; g_rec.s.fps = FPS; g_rec.hvcc.assign(100, 7); k.t0 = g_rec.t0 = qpc() - (int64_t)(35 * g_freq);
    keep::Journal::text(k.dir, 600, tmpDir()); keep::Journal::text(k.game, 200, L"Some Game");
    // (the pointer: on every frame, its picture another size from second 28 on, as when a game's own frames take over)
    g_rec.curOn = true; g_rec.geos = {{1920, 1080, 0, 0, 1920, 1080}, {960, 540, 0, 0, 1920, 1080}}; { CursorData::Shape a; a.id = g_rec.shapeSeq = 1; a.w = a.h = 16; a.bgra.assign(1024, 255); a.inv.assign(256, 0); g_rec.curShapes[1] = a; }
    auto point = [](int64_t i) { std::lock_guard<std::mutex> l(g_rec.cm); const int x = (int)(i % 900); g_rec.curQ.push_back({i, x, 200, 1, PTR_PAINTED, i * 3, 0, x, 200, qpc(), 0, 0, i < FPS * 28 ? 0 : 1}); while (g_rec.curQ.front().n < i - SEC * FPS) g_rec.curQ.pop_front(); };
    // (threads as in a recording: one for video, one per track, about in step)
    std::atomic<int64_t> at{0};
    std::thread v([&] { std::vector<uint8_t> d; for (int64_t i = 0; i < FPS * 34; i++) { point(i); pattern(d, i, 0); g_rec.storePkt(d.data(), d.size(), i, i % FPS == 0, (int64_t)SEC * FPS); if (!file) rg->prepare(); at = i + 1; } });
    std::thread a1([&] { for (int64_t s = 0; s < 34ll * 48000; s += 2400) { while (at * 400 < s) Sleep(0); sound(1, s); rg->setFloor(1, UINT64_MAX - 1); } });
    std::thread a2([&] { for (int64_t s = 0; s < 34ll * 48000; s += 2400) { while (at * 400 < s) Sleep(0); sound(2, s); rg->setFloor(2, UINT64_MAX - 1); } });
    v.join(); a1.join(); a2.join();
    std::shared_ptr<SaveMark> mark; if (how.find(L"saving") != std::wstring::npos) mark = std::make_shared<SaveMark>(rg, 15, tmpDir(), L"Some Game", L"Some Game_2026-12-24_10-00-00");
    if (how == L"quit") { g_rec.vq.clear(); g_rec.ring.reset(); return 0; }
    printf("  filled, %lld packets\n", (long long)k.n); fflush(stdout);
    if (how.find(L"crash") != std::wstring::npos) *(volatile int*)(intptr_t)0x10 = 1;
    if (how.find(L"throw") != std::wstring::npos) std::thread([] { std::vector<int> x; x.at(3); }).join();
    HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Local\\KeepbufTestReady"); SetEvent(e); Sleep(INFINITE); return 0;
}
static int adopt(const std::wstring& how) {
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq = f.QuadPart; CHECK(keep::on()); g_set.clipSec = SEC; g_set.dir = tmpDir();
    adoptBuffers();
    if (how.find(L"gone") != std::wstring::npos) { CHECK(g_rescues.empty()); return 0; }
    CHECK(g_rescues.size() == 1); auto& r = g_rescues[0]; const MkvJob& j = *r.job; const double ago = (double)(qpc() - r.last) / g_freq;
    printf("  back: %zu frames, %zu + %zu sound blocks, %.1f s long, ended %.1f s ago, saving %d\n", j.video.size(), j.audio[0].pk.size(), j.audio[1].pk.size(), (double)(r.last - r.first) / g_freq, ago, g_clipWant ? 1 : 0); fflush(stdout);
    CHECK(j.w == 1920 && j.h == 1080 && j.fps == FPS && !j.avc && j.hvcc.size() == 100 && r.mbps == 50 && r.cq == 20 && r.game == L"Some Game" && r.folder == tmpDir());
    CHECK(j.video.size() >= (size_t)(SEC - 1) * FPS && j.video.front()->key && j.video.back()->idx == FPS * 34 - 1);
    CHECK(j.audio.size() == 2 && j.audio[0].name == "Game" && j.audio[1].name == "Mic \xC3\xA9" && j.audio[0].flac && j.audio[1].rate == 48000);
    std::vector<uint8_t> want, got;
    for (size_t i = 0; i < j.video.size(); i++) { auto& v = *j.video[i]; CHECK(i == 0 || v.idx == j.video[i - 1]->idx + 1); pattern(want, v.idx, 0); got.assign(want.size(), 0); CHECK(v.size == want.size() && r.rg->read(v.off, v.size, got.data()) && got == want); }
    for (int t = 0; t < 2; t++) for (size_t i = 0; i < j.audio[t].pk.size(); i++) { auto& c = *j.audio[t].pk[i]; CHECK(i == 0 || c.start == j.audio[t].pk[i - 1]->start + 2400); pattern(want, c.start, t + 1); got.assign(want.size(), 0); CHECK(c.bytes == want.size() && r.rg->read(c.off, c.bytes, got.data()) && got == want); }
    {   CursorData c; CHECK(c.parse(j.cursorBlob)); const int64_t from = j.video.front()->idx; size_t k = 0; int none = 0, off = 0;   // where the pointer was in every frame but the last quarter of a second's
        for (int64_t n = from; n < FPS * 34; n++) { while (k + 1 < c.samples.size() && c.samples[k + 1].frame <= n - from) k++; const auto& q = c.samples[k]; if (!q.vis) { none++; continue; } const int z = n < FPS * 28 ? 1 : 2; off += q.x != (int)(n % 900) * z || q.y != 200 * z || q.rx != n * 3; }
        printf("  the pointer: %zu images, unknown in the last %d frames, wrong in %d\n", c.shapes.size(), none, off); fflush(stdout); CHECK(!off && none <= FPS / 4 && c.shapes.size() == 2 && c.samples.back().frame < FPS * 34); }
    const int64_t v0 = j.video.front()->idx; CHECK(!j.audio[0].pk.empty() && j.audio[0].pk.front()->start <= v0 * 400 && j.audio[0].pk.front()->start > v0 * 400 - 2400 && j.audio[0].pk.back()->start == 34 * 48000 - 2400);
    CHECK((g_clipWant != 0) == (how.find(L"saving") != std::wstring::npos)); if (g_clipWant) CHECK(g_pendingSeconds == 15 && g_pendingGame == L"Some Game" && g_pendingDir == tmpDir() && g_redoBase == L"Some Game_2026-12-24_10-00-00");
    if (how.find(L"die") != std::wstring::npos) TerminateProcess(GetCurrentProcess(), 77);
    if (how.find(L"write") != std::wstring::npos) {     // the clip itself, through the real muxer
        MkvJob w = j; auto rg = r.rg; w.load = [rg](uint64_t off, uint32_t n, void* d) { return rg->read(off, n, d); }; const std::wstring p = tmpDir() + L"\\kept.mkv"; FILE* o = _wfopen(p.c_str(), L"wb"); CHECK(o && mkv_write(w, o)); fclose(o);
        WIN32_FILE_ATTRIBUTE_DATA fa{}; CHECK(GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 50u << 20); DeleteFileW(p.c_str()); printf("  written: %lu MB\n", fa.nFileSizeLow >> 20);
    }
    { std::unique_lock<std::mutex> l(r.pf->m); for (int i = 0; i < 300 && r.pf->raw.empty(); i++) { l.unlock(); Sleep(100); l.lock(); } CHECK(!r.pf->raw.empty()); }   // (prepared for the next clip in the background)
    g_rescues.clear(); Sleep(200); return 0;
}
// what a crash or power cut leaves in the clips folder: whole clips recovered, halves salvaged or cleared, nothing else touched
static bool leftovers() {
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq = f.QuadPart; const std::wstring d = tmpDir() + L"\\left"; CreateDirectoryW(d.c_str(), nullptr); bool ok = true;
    auto put = [&](const wchar_t* n, const void* p, size_t k) { FILE* o = _wfopen((d + L"\\" + n).c_str(), L"wb"); fwrite(p, 1, k, o); fclose(o); };
    auto has = [&](const wchar_t* n) { return fileThere(d + L"\\" + n); };
    auto say = [&](bool c, const char* what) { printf("%s  %s\n", c ? "ok" : "BAD", what); fflush(stdout); ok = ok && c; };
    // a real clip (made by the muxer), cut off at two thirds, as if the power had gone
    wchar_t given[MAX_PATH]; GetEnvironmentVariableW(L"KEEP_CLIP", given, MAX_PATH); const std::wstring src = d + L"\\ours.mkv"; std::wstring err; std::string info; std::atomic<bool> stop{false}; DeleteFileW(src.c_str());
    losslessTrim(given, src, 1, 11, {}, {}, {}, err, info, &stop, [](double) {}, nullptr); std::string clip = readFileA(src); if (clip.size() < 10000) { printf("no sample clip: KEEP_CLIP\n"); return false; }
    put(L"Clipper28_1_2_3~Game_A.mkv.part", clip.data(), clip.size() * 2 / 3); put(L"Clipper28_1_2_4~Game_B.mkv.part", clip.data(), 300); put(L"Clipper28_1_2_5~Again.mkv.part", clip.data(), 5000);
    put(L"Game_C.mkv.123_456_7.part", clip.data(), 4000); put(L"Game_D_1_2_3.cp28.recording.part", clip.data(), 4000); put(L"holiday.mkv.part", "mine", 4); put(L"notes.part", "mine", 4); put(L"a.1_2.part", "mine", 4);
    Sleep(1100); FILETIME now; GetSystemTimeAsFileTime(&now); put(L"Clipper28_9_9_9~New.mkv.part", clip.data(), 9000);   // (being written now)
    sweepHalves(d, now, L"Again");
    say(has(L"Game_A_recovered.mkv") && !has(L"Clipper28_1_2_3~Game_A.mkv.part"), "two thirds of a clip: kept as a clip");
    { double r0 = 0, s0 = 0, r1 = 0, s1 = 0; clipFpsLen(src, r0, s0); clipFpsLen(d + L"\\Game_A_recovered.mkv", r1, s1); printf("    %.2f s of %.2f s, %.2f fps\n", s1, s0, r1); say(s1 > s0 * .5 && s1 <= s0 && std::abs(r1 - r0) < .5, "and it plays"); }
    say(!has(L"Clipper28_1_2_4~Game_B.mkv.part") && !has(L"Game_B_recovered.mkv"), "nothing usable in it: cleared"); say(has(L"Clipper28_1_2_5~Again.mkv.part"), "the one that's saved again: left to that");
    say(!has(L"Game_C.mkv.123_456_7.part") && !has(L"Game_D_1_2_3.cp28.recording.part"), "half copies: cleared"); say(has(L"holiday.mkv.part") && has(L"notes.part") && has(L"a.1_2.part"), "other programs' files: left alone"); say(has(L"Clipper28_9_9_9~New.mkv.part"), "one being written: left alone");
    put(L"Clipper28_4_5_6~Again.mkv.ready", "x", 1); dropHalves(d, L"Again"); say(!has(L"Clipper28_1_2_5~Again.mkv.part") && !has(L"Clipper28_4_5_6~Again.mkv.ready"), "halves of a clip that's saved again: cleared");
    deleteTree(d); return ok;
}
// what storing a frame costs: 60 s of 360 fps at 80 Mbps into a 20 s buffer, kept by the app or not
static int speed(bool kept) {
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq = f.QuadPart; g_rec.ring = std::make_shared<DiskRing>(); auto& rg = g_rec.ring;
    if (kept) CHECK(keep::on() && rg->jr.create(404 * 30 * 13 / 10)); CHECK(rg->openMem(400ull << 20)); g_rec.hvcc.assign(100, 7);
    std::vector<uint8_t> d(80000000 / 8 / 360, 0x5A); std::vector<double> us; rg->setFloor(1, UINT64_MAX - 1);
    g_rec.curOn = true; g_rec.s.fps = 360; g_rec.encW = 1920; g_rec.encH = 1080; g_rec.geos = {{1920, 1080, 0, 0, 1920, 1080}}; { CursorData::Shape q; q.id = 1; q.w = q.h = 32; q.bgra.assign(4096, 255); q.inv.assign(1024, 0); g_rec.curShapes[1] = q; }   // (with a pointer that moves all the time, 1000 reports a second)
    for (int64_t i = 0; i < 360 * 60; i++) { rg->prepare(); const int64_t w = qpc(); const int x = (int)(i % 900); { std::lock_guard<std::mutex> l(g_ptrM); for (int k = 1; k < 4; k++) g_ptrLog.push_back({w - k, x - k, 200, x * 4 - k, 0}); while (g_ptrLog.size() > 200000) g_ptrLog.pop_front(); }
        { std::lock_guard<std::mutex> l(g_rec.cm); g_rec.curQ.push_back({i, x, 200, 1, PTR_PAINTED, i * 3, 0, x, 200, w, x, 200, 0}); while (g_rec.curQ.front().n < i - 20 * 360) g_rec.curQ.pop_front(); }
        const int64_t a = qpc(); g_rec.storePkt(d.data(), d.size(), i, i % 360 == 0, 20 * 360); us.push_back((qpc() - a) * 1e6 / g_freq); }
    std::sort(us.begin(), us.end()); double sum = 0; for (double v : us) sum += v; const size_t n = us.size();
    printf("  %-9s a frame of %zu KB: mean %.1f us, median %.1f, 99%% %.1f, most %.0f; %.3f %% of a core at 360 fps\n", kept ? "kept" : "not kept", d.size() / 1024, sum / n, us[n / 2], us[n * 99 / 100], us[n - 1], sum / 60 / 1e4); fflush(stdout);
    g_rec.vq.clear(); g_rec.ring.reset(); return 0;
}
int wmain(int argc, wchar_t** argv) {
    if (argc == 3 && !wcscmp(argv[1], L"speed")) return speed(!wcscmp(argv[2], L"kept"));
    if (argc == 2 && !wcscmp(argv[1], L"left")) return leftovers() ? 0 : 1;
    if (argc == 3) return !wcscmp(argv[1], L"fill") ? fill(argv[2]) : adopt(argv[2]);
    const std::wstring name = fmt(L"Local\\KeepbufTest-%lu", GetCurrentProcessId()); HANDLE m = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(keep::Root), name.c_str());
    keep::Root* root = (keep::Root*)MapViewOfFile(m, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(keep::Root)); HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, L"Local\\KeepbufTestReady");
    SetEnvironmentVariableW(L"CLIPPER_KEEP", name.c_str()); SetEnvironmentVariableW(L"CLIPPER_KEEP_PID", fmt(L"%lu", GetCurrentProcessId()).c_str());
    DWORD h0 = 0; int bad = 0; const DWORD t0 = GetTickCount();
    auto handles = [] { DWORD n = 0; for (uintptr_t h = 4; h < 65536; h += 4) { DWORD f; n += GetHandleInformation((HANDLE)h, &f) != 0; } return n; };
    auto run = [&](const wchar_t* what, const wchar_t* how, bool kill) { wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH); std::wstring c = L"\"" + std::wstring(exe) + L"\" " + what + L" " + how; STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe, &c[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return 99ul;
        if (kill) { HANDLE w[2] = {ready, pi.hProcess}; WaitForMultipleObjects(2, w, FALSE, 120000); TerminateProcess(pi.hProcess, 55); } WaitForSingleObject(pi.hProcess, 180000); DWORD code = 98; GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); return code; };
    auto left = [&] { int n = 0; for (auto& j : root->j) n += j != 0; return n; };
    if (argc == 2) { run(L"speed", L"plain", false); run(L"speed", L"kept", false); return 0; }
    run(L"fill", L"quit", false); h0 = handles(); if (left()) { printf("a clean end left a journal\n"); bad++; }
    struct { const wchar_t *fill, *adopt; bool kill; DWORD code; } cases[] = {{L"kill", L"write", true, 55}, {L"crash", L"check", false, 0xC0000005}, {L"throw", L"check", false, 0xE06D7363}, {L"killsaving", L"saving", true, 55}, {L"killfile", L"write", true, 55}, {L"crashfilesaving", L"saving", false, 0xC0000005}};
    for (auto& q : cases) { printf("%ls\n", q.fill); fflush(stdout); const DWORD a = run(L"fill", q.fill, q.kill), held = handles() - h0; const int l1 = left(); const DWORD b = run(L"adopt", q.adopt, false); const int l2 = left(); const DWORD over = handles() - h0;
        const bool ok = a == q.code && l1 == 1 && b == 0 && l2 == 0 && over <= 2; printf("%s  %ls: ended 0x%lX, %lu pieces held by the app; taken over %lu; left %d journals, %ld handles\n", ok ? "ok" : "BAD", q.fill, a, held, b, l2, (long)over); fflush(stdout); bad += !ok; }
    // a buffer that brings every engine down with it is given up after three
    { run(L"fill", L"kill", true); const DWORD a = run(L"adopt", L"die", false), b = run(L"adopt", L"die", false), c = run(L"adopt", L"die", false), d = run(L"adopt", L"gone", false); const long over = (long)(handles() - h0); const bool ok = a == 77 && b == 77 && c == 77 && !d && !left() && over <= 2; printf("%s  given up after three: %lu %lu %lu %lu, left %d, %ld handles\n", ok ? "ok" : "BAD", a, b, c, d, left(), over); bad += !ok; }
    // rubbish in the list: skipped and cleared
    { HANDLE s = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 1 << 20, nullptr); uint32_t* p = (uint32_t*)MapViewOfFile(s, FILE_MAP_WRITE, 0, 0, 0); p[0] = keep::kMagic; p[1] = keep::kVer; memset(p + 2, 0xEE, (1 << 20) - 8); UnmapViewOfFile(p); root->j[0] = (LONG64)(intptr_t)s; root->j[1] = 0x7FF1234; const DWORD a = run(L"adopt", L"gone", false); const bool ok = !a && !left(); printf("%s  rubbish: %lu, left %d\n", ok ? "ok" : "BAD", a, left()); bad += !ok; }
    printf("%s (%.0f s)\n", bad ? "FAILED" : "all ok", (GetTickCount() - t0) / 1000.0); return bad ? 1 : 0;
}
