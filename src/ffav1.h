// AV1 where the GPU can't decode it (NVIDIA before the RTX 30 series, AMD and Intel) or not in this form (10-bit, 4:4:4): the FFmpeg
// that comes with Clipper decodes it on the CPU. Frames go in as IVF and come out as 8-bit NV12, one for one and in order.
#pragma once
#include <windows.h>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace gmf {
// where FFmpeg is: the app says so (engine_ipc.h); in the environment, so the blur's own process knows too
static const wchar_t* const kFfmpegEnv = L"CLIPPER_FFMPEG";
static inline std::wstring ffmpegPath() {
    wchar_t b[1024]; const DWORD n = GetEnvironmentVariableW(kFfmpegEnv, b, 1024);
    return n > 0 && n < 1024 && GetFileAttributesW(b) != INVALID_FILE_ATTRIBUTES ? std::wstring(b, n) : std::wstring();
}

struct FfAv1 {
    using FrameFn = std::function<bool(const uint8_t*, const uint8_t*, int, int64_t)>;   // (as MfVideoDecoder's)
    std::wstring err; bool stopped = false; int W = 0, H = 0;
    ~FfAv1() { kill(); }
    bool init(int w, int h) {
        W = w & ~1; H = h & ~1;
        if (W < 16 || H < 16) { err = L"Bad video size."; return false; }
        if (ffmpegPath().empty()) { err = L"This GPU can't read AV1 video, and Clipper's FFmpeg isn't there yet. Try again in a moment."; return false; }
        return true;
    }
    bool push(const uint8_t* au, size_t n, int64_t tms, const FrameFn& onFrame) {
        if (!proc && !start()) return false;
        std::vector<uint8_t> p(12 + n); const uint32_t z = (uint32_t)n; memcpy(p.data(), &z, 4); memcpy(p.data() + 4, &sent, 8); memcpy(p.data() + 12, au, n); sent++;
        { std::lock_guard<std::mutex> l(m); in.push_back(std::move(p)); } cv.notify_all();
        times.push_back(tms);
        return take(48, onFrame);
    }
    bool drain(const FrameFn& onFrame) {                               // the end: everything still in there
        if (!proc) return true;
        { std::lock_guard<std::mutex> l(m); inEnd = true; } cv.notify_all();
        const bool ok = take(0, onFrame); kill(); return ok;
    }
    void discard() { kill(); }

private:
    HANDLE proc = nullptr, wr = nullptr, rd = nullptr; std::thread tw, tr;
    std::mutex m; std::condition_variable cv; std::deque<std::vector<uint8_t>> in, out; bool inEnd = false, outEnd = false, quit = false;
    std::deque<int64_t> times; int64_t sent = 0; bool any = false;

    // frames that are out, handed over; waits while more than `behind` are still on their way
    bool take(size_t behind, const FrameFn& onFrame) {
        while (!stopped) {
            std::vector<uint8_t> f;
            { std::unique_lock<std::mutex> l(m);
              if (out.empty() && times.size() <= behind) return true;
              // (never for good: a few seconds without a picture and it gets more to go on, a minute at the end and it's given up)
              if (!cv.wait_for(l, std::chrono::seconds(behind ? 3 : 60), [&] { return !out.empty() || outEnd; })) { if (behind) return true; err = L"Decoding this AV1 video got stuck."; return false; }
              if (out.empty()) {                                       // it's gone
                  if (behind == 0 && any) return true;
                  err = L"This AV1 video couldn't be decoded."; return false;
              }
              f = std::move(out.front()); out.pop_front(); }
            cv.notify_all(); any = true;
            const int64_t t = times.empty() ? 0 : times.front(); if (!times.empty()) times.pop_front();
            if (!onFrame(f.data(), f.data() + (size_t)W * H, W, t)) stopped = true;
        }
        return true;
    }
    static bool pipe(HANDLE& mine, HANDLE& theirs, bool iWrite) {
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE}; HANDLE r = nullptr, w = nullptr;
        if (!CreatePipe(&r, &w, &sa, 4 << 20)) return false;
        mine = iWrite ? w : r; theirs = iWrite ? r : w; SetHandleInformation(mine, HANDLE_FLAG_INHERIT, 0); return true;
    }
    static bool writeAll(HANDLE h, const void* p, size_t n) {
        const uint8_t* b = (const uint8_t*)p; while (n) { DWORD k = 0; if (!WriteFile(h, b, (DWORD)std::min<size_t>(n, 1 << 20), &k, nullptr) || !k) return false; b += k; n -= k; } return true;
    }
    bool start() {
        HANDLE cin = nullptr, cout = nullptr, nul = INVALID_HANDLE_VALUE;
        const std::wstring exe = ffmpegPath(); if (exe.empty()) { err = L"Clipper's FFmpeg is missing."; return false; }
        if (!pipe(wr, cin, true) || !pipe(rd, cout, false)) { if (cin) CloseHandle(cin); kill(); err = L"Out of memory."; return false; }
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE}; nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
        const std::wstring w = std::to_wstring(W), h = std::to_wstring(H);   // (some encoders round the size up: the picture is the top left of that)
        std::wstring cmd = L"\"" + exe + L"\" -v error -nostdin -probesize 32 -analyzeduration 0 -f ivf -i pipe:0 -an -vf \"crop=min(iw\\," + w + L"):min(ih\\," + h + L"):0:0,pad=" + w + L":" + h +
                           L":0:0\" -fps_mode passthrough -pix_fmt nv12 -f rawvideo -flush_packets 1 pipe:1";
        // only these three handles are the child's (another process started meanwhile must not keep a pipe open)
        STARTUPINFOEXW si{}; si.StartupInfo.cb = sizeof si; si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = cin; si.StartupInfo.hStdOutput = cout; si.StartupInfo.hStdError = nul;
        HANDLE give[3] = {cin, cout, nul}; SIZE_T sz = 0; InitializeProcThreadAttributeList(nullptr, 1, 0, &sz);
        std::vector<uint8_t> al(sz); si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)al.data();
        PROCESS_INFORMATION pi{}; BOOL ok = FALSE;
        if (InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &sz)) {
            UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, give, (nul == INVALID_HANDLE_VALUE ? 2 : 3) * sizeof(HANDLE), nullptr, nullptr);
            ok = CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &si.StartupInfo, &pi);
            DeleteProcThreadAttributeList(si.lpAttributeList);
        }
        CloseHandle(cin); CloseHandle(cout); if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        if (!ok) { kill(); err = L"Clipper's FFmpeg didn't start."; return false; }
        CloseHandle(pi.hThread); proc = pi.hProcess; inEnd = outEnd = quit = any = false; sent = 0;
        tw = std::thread([this] {
            uint8_t hd[32] = {'D', 'K', 'I', 'F', 0, 0, 32, 0, 'A', 'V', '0', '1', (uint8_t)W, (uint8_t)(W >> 8), (uint8_t)H, (uint8_t)(H >> 8), 0xE8, 3, 0, 0, 1};
            bool good = writeAll(wr, hd, 32);
            for (;;) {
                std::vector<uint8_t> p;
                { std::unique_lock<std::mutex> l(m); cv.wait(l, [&] { return quit || inEnd || !in.empty(); }); if (quit || in.empty()) break; p = std::move(in.front()); in.pop_front(); }
                if (good) good = writeAll(wr, p.data(), p.size());
            }
            CloseHandle(wr); wr = nullptr;
        });
        tr = std::thread([this] {
            const size_t n = (size_t)W * H * 3 / 2;
            for (;;) {
                std::vector<uint8_t> f(n); size_t at = 0;
                while (at < n) { DWORD k = 0; if (!ReadFile(rd, f.data() + at, (DWORD)std::min<size_t>(n - at, 1 << 20), &k, nullptr) || !k) break; at += k; }
                std::unique_lock<std::mutex> l(m);
                if (at < n) { outEnd = true; cv.notify_all(); return; }
                cv.wait(l, [&] { return quit || out.size() < 6; });
                if (quit) { outEnd = true; cv.notify_all(); return; }
                out.push_back(std::move(f)); cv.notify_all();
            }
        });
        return true;
    }
    void kill() {
        { std::lock_guard<std::mutex> l(m); quit = true; } cv.notify_all();
        if (proc) TerminateProcess(proc, 0);                           // (its ends of the pipes close: both threads come back)
        if (tw.joinable()) tw.join(); if (tr.joinable()) tr.join();
        if (wr) { CloseHandle(wr); wr = nullptr; } if (rd) { CloseHandle(rd); rd = nullptr; } if (proc) { CloseHandle(proc); proc = nullptr; }
        in.clear(); out.clear(); times.clear(); quit = false;
    }
};
}  // namespace gmf
