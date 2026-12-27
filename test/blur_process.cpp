// A blur in its own process (src/blurproc.h): the job arrives whole, a crash or a hang in there is survived - the half-made file is gone,
// the clip starts again and comes out right - Cancel works, and an interrupted blur is found at the next start.
//   blur_process.exe clip.mkv          (Windows; build like the engine, console, without -municode)
#include "main.cpp"
const int Recorder::NP;
static bool there(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
#define OK(c, ...) do { printf("%s %s", (c) ? "PASS" : "FAIL", ""); printf(__VA_ARGS__); puts(""); fflush(stdout); if (!(c)) bad++; } while (0)
// stands in for the blur (Wine has no video decoder): 60 pictures, 20 ms each, written to the file as they come
static bool work(BlendRun& r, const std::wstring&, const std::wstring& part, const BlendCfg& c, const std::function<void(double, double)>& pr) {
    FILE* f = _wfopen(part.c_str(), L"wb"); if (!f) { r.err = L"no file"; return false; } std::vector<uint8_t> y(320 * 180 * 3 / 2);
    for (int k = 0; k < 60; k++) { blendBeat(); if (r.cancel && *r.cancel) { fclose(f); r.err = L"cancelled"; return false; } if (g_blendStopEarly) break;
        memset(y.data(), k + 1, y.size()); fwrite(y.data(), 1, y.size(), f); if (g_liveTap.due()) g_liveTap.publish(y.data(), 320, 320, 180, k); pr(k / 60., 2); Sleep(20); }
    fclose(f); if (c.suffix == L"bad") { r.err = L"No video in this file."; return false; } if (c.suffix == L"nodec" && !c.safeDecode) { r.err = L"NVDEC couldn't create a decoder for this clip."; return false; }
    g_kernelRace[1].pick = c.careful ? 0 : 1; r.info = std::string(c.safeDecode ? "windows decoder" : "nvdec") + ", careful " + std::to_string(c.careful) + (c.turbo ? ", turbo" : ""); return true;
}
int main() {
    int argc = 0; LPWSTR* av = CommandLineToArgvW(GetCommandLineW(), &argc); int bad = 0;
    if (argc == 3 && !wcscmp(av[1], L"--blur-worker")) { bp::g_work = work; return bp::workerMain(av[2]); }
    BlendCfg c; c.blur.outFps = 30; c.blur.weighting = "gaussian"; c.blur.interpolatedFps = "480"; c.blur.notes = {"a", "b"}; c.mute = {3, 9}; c.levels[2] = 150; c.mono = {4}; c.suffix = L" (blür)"; c.tIn = .25; c.av1 = true;
    { bp::Ar a; bp::fields(a, c); BlendCfg d; bp::Ar z; z.out = false; z.b = a.b; bp::fields(z, d); bp::Ar a2; bp::fields(a2, d);
      OK(!z.bad && z.at == z.b.size() && a2.b == a.b && d.levels[2] == 150 && d.suffix == c.suffix && d.blur.notes.size() == 2, "job there and back (%d bytes)", (int)a.b.size());
      bool safe = true; for (size_t n = 0; n < a.b.size(); n++) { bp::Ar y; y.out = false; y.b = a.b.substr(0, n); BlendCfg e; bp::fields(y, e); safe &= y.bad; } OK(safe, "a cut-off job is refused"); }
    if (argc < 2) return bad;
    const std::wstring in = av[1]; std::atomic<bool> cancel{false}; int pics = 0; int64_t lastK = -1; std::wstring note; g_blendNote = [&](const std::wstring& m) { note = m; };
    c = BlendCfg(); c.blur.outFps = 30; c.blur.interpolate = false; c.autoConfig = c.autoBlur = false; c.customBase = in.substr(0, in.find_last_of(L'.')) + L"-out";
    g_liveTap.intervalMs = 0; g_liveTap.publish = [&](const uint8_t* y, int P, int W, int H, int64_t k) { pics += P >= W && H > 0 && y[0] == (uint8_t)(k + 1) && k > lastK; lastK = k; };
    const std::wstring out = c.customBase + L".mkv", part = out + L".part"; auto blur = [&](std::wstring& e, std::string& i) { DeleteFileW(out.c_str()); return blendClip(in, c, cancel, [](double, double) {}, e, &i); };
    auto size = [&] { WIN32_FILE_ATTRIBUTE_DATA a{}; GetFileAttributesExW(out.c_str(), GetFileExInfoStandard, &a); return (long long)a.nFileSizeLow; };
    std::wstring e, r; std::string i;
    const bool here = true; const long long want = 60LL * 320 * 180 * 3 / 2;
    g_blendExec = bp::run;
    pics = 0; lastK = -1; r = blur(e, i); OK(!r.empty() == here && !there(part) && (!here || (std::llabs(size() - want) < want / 50 && pics > 55 && lastK == 59)), "in its own: same result (%lld bytes, %d live pictures) %ls", size(), pics, e.c_str());
    OK(g_kernelRace[1].pick == 1, "which build of a kernel is faster: known to the next blur");
    c.suffix = L"nodec"; for (int k = 0; k < 3; k++) { r = blur(e, i); OK(!r.empty() && i.find("windows decoder, careful 0") != i.npos && i.find("with Windows' decoder") != i.npos && bp::g_known == 0, "a clip NVIDIA's decoder doesn't take: Windows' decoder, nothing else switched off (%s)", i.c_str()); }
    c.suffix = L"bad"; r = blur(e, i); OK(r.empty() && e == L"No video in this file." && !there(part), "an ordinary error comes back at once: %ls", e.c_str()); c.suffix = L"";
    for (int f : {1, 9}) for (int n : {1, 2}) { bp::g_known = bp::g_again = 0; bp::g_testFault = f; bp::g_testFaults = n; note.clear(); r = blur(e, i);
        OK(!r.empty() == here && !there(part) && note.find(L"again") != note.npos && i.find("done again") != i.npos && i.find("careful " + std::to_string(n)) != i.npos, "%d crash(es) after %d picture(s): finished anyway, each try another way (%s) %ls", n, f, i.c_str(), e.c_str()); }
    bp::g_known = bp::g_again = 0; c.turbo = true; bp::g_testFaults = 0; r = blur(e, i); OK(!r.empty() && i.find("careful 0, turbo") != i.npos, "Turbo (%s)", i.c_str());
    bp::g_testFault = 1; bp::g_testFaults = 1; note.clear(); r = blur(e, i); OK(!r.empty() && !there(part) && note.find(L"again") != note.npos && i.find("careful 1") != i.npos && i.find("turbo") == i.npos, "Turbo and the try after it crash: the third is another way (%s)", i.c_str());
    c.suffix = L"bad"; r = blur(e, i); OK(r.empty() && !there(part), "Turbo, and something wrong with the clip: %ls", e.c_str()); c.suffix = L""; c.turbo = false;
    bp::g_known = bp::g_again = 0; bp::g_testFaults = 99; { const ULONGLONG t0 = GetTickCount64(); r = blur(e, i); OK(r.empty() && !there(part) && !there(out) && e.find(L"stopped this blur 3 times") != e.npos && GetTickCount64() - t0 < 30000, "crashing every time: given up after three, nothing left behind: %ls", e.c_str()); }
    bp::g_testFaults = 1; r = blur(e, i); r = blur(e, i); OK(bp::g_known == 1, "two clips in a row needed it: the next starts that way"); bp::g_testFaults = 0; r = blur(e, i); OK(!r.empty() && i.find("careful 1") != i.npos && i.find("done again") == i.npos, "and it did (%s)", i.c_str());
    bp::g_known = bp::g_again = 0;
    bp::g_testFault = -5; bp::g_testFaults = 1; bp::g_hangMs = 1500; r = blur(e, i); OK(!r.empty() == here && !there(part), "a hang: stopped and started again %ls", e.c_str());
    bp::g_testFaults = 99; bp::g_hangMs = 60000; { std::thread t([&] { Sleep(1500); cancel = true; }); const ULONGLONG t0 = GetTickCount64(); r = blur(e, i); t.join(); OK(r.empty() && e == L"cancelled" && !there(part) && GetTickCount64() - t0 < 12000, "Cancel gets through a hang (%llu ms)", GetTickCount64() - t0); cancel = false; }
    bp::g_testFault = 0; g_ini = in.substr(0, in.find_last_of(L'\\') + 1) + L"clipper.ini";
    const std::wstring here2 = in.substr(0, in.find_last_of(L'\\') + 1), mid = here2 + L"bp.blend.mkv", out2 = here2 + L"bp.mp4.part", mine = here2 + L"bp-mine.mkv"; auto touch = [](const std::wstring& p) { FILE* f = _wfopen(p.c_str(), L"wb"); if (f) fclose(f); };
    { QItem q; q.path = in; q.fps = 60; q.customName = L"x"; q.levels[2] = 40; auto* j = new BlurJournal(q, {part, mid, out2, mine}); for (auto& p : {part, mid, out2, mine}) touch(p); (void)j;   // (the engine went away right here)
      QItem p; const bool a = blurRecover(p); OK(a && p.path == in && p.levels[2] == 40 && !there(part) && !there(mid) && !there(out2) && there(mine) && !there(blurNote()), "an interrupted blur: cleaned up and put back"); DeleteFileW(mine.c_str());
      { BlurJournal k(p, {part}); QItem z; CopyFileW(blurNote().c_str(), (blurNote() + L"2").c_str(), FALSE); } OK(!there(blurNote()), "a finished blur leaves no note");
      new BlurJournal(p, {part}); QItem z; const bool b2 = blurRecover(z); new BlurJournal(z, {part}); const bool b3 = blurRecover(z); OK(b2 && !b3, "at most twice"); }
    printf(bad ? "%d FAILED\n" : "all ok\n", bad); return bad;
}
