// The finished frames come out of NVENC on a thread of their own. The capture thread only hands frames in: it used to collect
// them too, and an encode held up by a game filling the GPU held up capture with it, which lost screen updates. NVENC signals
// each frame's event when it's done; its slot is free for a new picture once it's been collected here.
#pragma once
struct NvOut {
    typedef std::function<void(const uint8_t*, size_t, int64_t, bool)> Got;   // one frame: data, its number, keyframe
    NV_ENCODE_API_FUNCTION_LIST* nv = nullptr; void* enc = nullptr; NV_ENC_OUTPUT_PTR* bs = nullptr; HANDLE* ev = nullptr; int pool = 1;
    Got got; std::function<void()> lost;                                // lost: a frame that couldn't be read back
    std::atomic<int64_t> ready{0}, out{0}; std::atomic<bool> ending{false};
    HANDLE work = nullptr, freed = nullptr; std::thread th;
    bool on() const { return th.joinable(); }
    void start(NV_ENCODE_API_FUNCTION_LIST* n, void* e, NV_ENC_OUTPUT_PTR* b, HANDLE* v, int p, Got g, std::function<void()> l) {
        nv = n; enc = e; bs = b; ev = v; pool = p; got = std::move(g); lost = std::move(l); ready = 0; out = 0; ending = false;
        work = CreateEventW(nullptr, FALSE, FALSE, nullptr); freed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        th = std::thread([this] { loop(); });
    }
    void push(int64_t upTo) { ready = upTo; SetEvent(work); }           // frames before upTo are on their way out
    // is there a slot for frame number `sent`? Waits up to ms for one.
    bool room(int64_t sent, int ms) {
        if (sent - out < pool) return true;
        const ULONGLONG end = GetTickCount64() + (ULONGLONG)ms;
        while (sent - out >= pool) { const ULONGLONG t = GetTickCount64(); if (t >= end) return false; WaitForSingleObject(freed, (DWORD)std::min<ULONGLONG>(end - t, 50)); }
        return true;
    }
    void finish() {                                                    // everything handed in is collected (an encoder that hangs: given up on)
        if (!th.joinable()) return;
        ending = true; SetEvent(work); th.join();
        CloseHandle(work); CloseHandle(freed); work = freed = nullptr;
    }
private:
    void loop() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        DWORD task = 0; HANDLE mm = AvSetMmThreadCharacteristicsW(L"Capture", &task);
        for (int late = 0;;) {
            const int64_t n = out;
            if (n >= ready) { if (ending && n >= ready) break; WaitForSingleObject(work, 500); continue; }
            const int k = (int)(n % pool);
            if (WaitForSingleObject(ev[k], 200) != WAIT_OBJECT_0) { if (ending && ++late > 10) break; continue; }
            late = 0;
            NV_ENC_LOCK_BITSTREAM lb{}; lb.version = NV_ENC_LOCK_BITSTREAM_VER; lb.outputBitstream = bs[k];
            if (nv->nvEncLockBitstream(enc, &lb) == NV_ENC_SUCCESS) {
                got((const uint8_t*)lb.bitstreamBufferPtr, lb.bitstreamSizeInBytes, (int64_t)lb.outputTimeStamp, lb.pictureType == NV_ENC_PIC_TYPE_IDR);
                nv->nvEncUnlockBitstream(enc, bs[k]);
            } else lost();
            out = n + 1; SetEvent(freed);
        }
        if (mm) AvRevertMmThreadCharacteristics(mm);
    }
};

// What the encoder is asked for. The first is as set; when it can't keep up with the frame rate the next one that's lighter is
// used, so every frame is kept (the quality target stays: the files get a little larger instead).
struct EncFit { int preset, maxB; bool lowLatency; };
static std::vector<EncFit> encFits(int preset, bool nvenc) {
    std::vector<EncFit> v{{preset, 2, false}};
    if (preset > 4) v.push_back({4, 2, false});
    if (preset > 1) v.push_back({1, 2, false});
    if (nvenc) { v.push_back({1, 0, false}); v.push_back({1, 0, true}); }
    return v;
}
// Is the encoder too slow for this? Fed once a frame with the time spent waiting for it: a fifth of the time, two seconds in a
// row, is too slow - a moment's hold-up is what the slots are for.
struct EncLag {
    int64_t freq = 1, from = 0, waited = 0; int bad = 0;
    bool frame(int64_t now, int64_t wait) {
        if (!from) from = now;
        waited += wait;
        if (now - from < freq) return false;
        bad = waited * 5 > now - from ? bad + 1 : 0; from = now; waited = 0;
        return bad >= 2;
    }
    void reset() { from = waited = 0; bad = 0; }
};
