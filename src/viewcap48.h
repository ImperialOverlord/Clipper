// The screen view (Show screen) with the replay buffer off: Windows Graphics Capture alone, no encoder, at most the view's
// rate, shrunk on the GPU and read back a frame late so nothing waits. Desktop Duplication where Graphics Capture can't run.
// Runs only while the view is shown and the recorder isn't. The screen is never read with GDI (that makes the desktop's
// composition, and a pointer it draws, wait for every read).
#pragma once
static bool likelyGame(HWND w);
struct ViewCap48 {
    std::thread th; std::atomic<bool> run{false}, failed{false}; int mon = -1; ULONGLONG failedAt = 0;
    void stop() { run = false; if (th.joinable()) th.join(); }
    void start(int monitor) {
        stop(); failed = false; mon = monitor; run = true;
        th = std::thread([this, monitor] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); loop(monitor); if (run.exchange(false)) { failedAt = GetTickCount64(); failed = true; } });
    }
    void loop(int monitor) {                                          // (returns early when capture ends or can't start: tried again a second later)
        const int64_t began = qpc(); bool told = false;
        RoInitialize(RO_INIT_MULTITHREADED);
        struct Ro { ~Ro() { RoUninitialize(); } } ro;
        auto mons = listMonitors();
        CP<IDXGIFactory1> f; CP<IDXGIAdapter1> ad; CP<IDXGIOutput> out; HMONITOR hm = nullptr;
        if (!mons.empty() && SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f))) {
            const MonItem& m = mons[std::min<size_t>(std::max(0, monitor), mons.size() - 1)];
            if (f->EnumAdapters1(m.adapter, &ad) == S_OK && ad->EnumOutputs(m.output, &out) == S_OK) { DXGI_OUTPUT_DESC d{}; out->GetDesc(&d); hm = d.Monitor; }
        }
        CP<ID3D11Device> dev; CP<ID3D11DeviceContext> ctx;
        if (!hm || FAILED(D3D11CreateDevice(ad, ad ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) return;
        { CP<IDXGIDevice> xd; if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&xd))) xd->SetGPUThreadPriority(-7); }   // (the desktop's own drawing first)
        // two and a half times as many updates as are shown, to pick evenly spaced ones from (a 360 Hz screen's others aren't copied)
        auto every = [] { return std::clamp<int64_t>(4000000000ll / std::max(1000, g_pvMhz.load(std::memory_order_relaxed)), 11000, 400000); };
        // (no Graphics Capture while a fullscreen program is in front: it would take the pointer from the player's screen, see capsrc.h)
        ScreenOwner own; CapPolicy pol; pol.f = g_freq; HWND seenW = nullptr; bool seenGame = false;
        auto see = [&](int64_t t) {
            HWND w = GetForegroundWindow(); HMONITOR m = w ? MonitorFromWindow(w, MONITOR_DEFAULTTONULL) : nullptr; MONITORINFO mi{}; mi.cbSize = sizeof mi; RECT r{};
            const bool c = m && GetWindowRect(w, &r) && GetMonitorInfoW(m, &mi) && r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top && r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom;
            if (c && w != seenW) { seenW = w; seenGame = likelyGame(w); }
            pol.see(t, (c && seenGame) || g_gameFront.load(std::memory_order_relaxed), own.owned(m, t, g_freq));
            return pol.dup(t);
        };
        wgc::MonitorCapture wg; wg.every = every();
        CP<IDXGIOutputDuplication> dup; bool useWgc = !see(qpc()) && wg.start(dev, hm, 4);
        auto openDup = [&] {
            CP<IDXGIOutput1> o1; dup.reset();
            return out && SUCCEEDED(out->QueryInterface(__uuidof(IDXGIOutput1), (void**)&o1)) && SUCCEEDED(o1->DuplicateOutput(dev, &dup));
        };
        if (!useWgc && !openDup()) return;
        struct Timer { HANDLE h; ~Timer() { if (h) CloseHandle(h); } } tmr{CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)};
        if (!tmr.h) tmr.h = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        static const int SN = 5; PvGate gate;
        CP<ID3D11Texture2D> mip, st[SN]; CP<ID3D11ShaderResourceView> srv; UINT W = 0, H = 0, levels = 0, lvl = 0; int first = 0, out0 = 0; int64_t pendT[SN]{};   // (out0 copies on their way, the oldest at first)
        bool have = false; int sent = -1;                             // (a picture is in mip; the level it was last sent at)
        auto levelNow = [&] {                                         // the level the view needs: the smallest still at least as big as the view (the app does the last bit)
            const double z = std::min({1.0, (double)std::max(64, g_pvMaxW.load(std::memory_order_relaxed)) / W, (double)std::max(36, g_pvMaxH.load(std::memory_order_relaxed)) / H});
            UINT want = 0; while (want + 1 < levels && (double)(W >> (want + 1)) >= W * z) want++;
            return want;
        };
        auto drop = [&] { for (auto& t : st) t.reset(); first = out0 = 0; };
        auto send = [&](int64_t t) {                                  // mip's level lvl on its way out (read next time round)
            if (out0 == SN) return;
            const int idx = (first + out0) % SN;
            if (lvl > 0) ctx->GenerateMips(srv);
            if (!st[idx]) {
                D3D11_TEXTURE2D_DESC sd{}; sd.Width = std::max(1u, W >> lvl); sd.Height = std::max(1u, H >> lvl); sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                sd.SampleDesc.Count = 1; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (FAILED(dev->CreateTexture2D(&sd, nullptr, &st[idx]))) st[idx].reset();
            }
            if (st[idx]) { ctx->CopySubresourceRegion(st[idx], 0, 0, 0, 0, mip, lvl, nullptr); ctx->Flush(); pendT[idx] = t; out0++; }
        };
        auto take = [&](ID3D11Texture2D* t) {                         // a new picture of the screen
            D3D11_TEXTURE2D_DESC d; t->GetDesc(&d);
            if (d.Format != DXGI_FORMAT_B8G8R8A8_UNORM) return;
            if (d.Width != W || d.Height != H || !mip) {
                mip.reset(); srv.reset(); drop(); W = d.Width; H = d.Height; have = false;
                levels = 1; while ((W >> levels) >= 64 && (H >> levels) >= 36 && levels < 6) levels++;
                D3D11_TEXTURE2D_DESC md{}; md.Width = W; md.Height = H; md.MipLevels = levels; md.ArraySize = 1; md.Format = DXGI_FORMAT_B8G8R8A8_UNORM; md.SampleDesc.Count = 1;
                md.Usage = D3D11_USAGE_DEFAULT; md.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET; md.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
                if (FAILED(dev->CreateTexture2D(&md, nullptr, &mip)) || FAILED(dev->CreateShaderResourceView(mip, nullptr, &srv))) { mip.reset(); srv.reset(); return; }
                lvl = levelNow();
            }
            ctx->CopySubresourceRegion(mip, 0, 0, 0, 0, t, 0, nullptr);
            have = true;
        };
        int64_t next = qpc(), reopen = 0, late = 0; int tick = 0;
        while (run) {
            const int64_t period = pvPeriod(), step = std::clamp(period / 2, g_freq / 1000, g_freq / 100);   // (looked at twice as often as shown)
            next += step; const int64_t now0 = qpc();
            if (next < now0) next = now0;
            LARGE_INTEGER li; li.QuadPart = -(LONGLONG)((next - now0) * 10000000 / g_freq);
            if (tmr.h && li.QuadPart < 0 && SetWaitableTimer(tmr.h, &li, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(tmr.h, 100); else Sleep(1);
            if (useWgc && std::llabs(every() - wg.every) > wg.every / 8) {   // (another rate asked for)
                wg.stop(); wg.every = every(); if (!wg.start(dev, hm, 4)) { useWgc = false; openDup(); }
            }
            if (++tick % 60 == 0 && dev->GetDeviceRemovedReason() != S_OK) break;
            if (const bool d = see(now0); d && useWgc && (openDup() || pol.owned)) { wg.stop(); useWgc = false; }
            else if (!d && !useWgc) { if (wg.start(dev, hm, 4)) { useWgc = true; dup.reset(); } else pol.dupUntil = now0 + 5 * g_freq; }   // (not to be had: asked again later)
            // the last copies, read now (finished long ago: no waiting)
            while (out0 > 0) {
                D3D11_MAPPED_SUBRESOURCE m{};
                if (FAILED(ctx->Map(st[first], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) break;
                D3D11_TEXTURE2D_DESC d; st[first]->GetDesc(&d);
                if (g_capView.load(std::memory_order_relaxed)) {
                    engPublishView((const uint8_t*)m.pData, (int)m.RowPitch, (int)d.Width & ~1, (int)d.Height & ~1, pendT[first]);
                    if (!told) { told = true; fprintf(stderr, "screen view: first picture after %d ms (%s, %ux%u shown at %ux%u)\n", (int)((qpc() - began) * 1000 / g_freq), useWgc ? "Graphics Capture" : "Desktop Duplication", W, H, d.Width, d.Height); fflush(stderr); }
                }
                ctx->Unmap(st[first], 0); first = (first + 1) % SN; out0--;
            }
            const int64_t now = qpc();
            bool fresh = false;
            if (useWgc) {
                CP<wgc::Frame> fr;
                while (wg.next(fr)) {                                 // (each by its own time, as Windows drew it)
                    const int64_t t = wgc::MonitorCapture::qpcOf(fr, g_freq);
                    CP<ID3D11Texture2D> tex;
                    if (out0 < SN && gate.take(t, period) && wgc::MonitorCapture::texture(fr, tex)) { take(tex); if (have) { fresh = true; sent = (int)lvl; send(t); } }
                    else if (wgc::MonitorCapture::texture(fr, tex)) { take(tex); late = now; }   // (not its turn: shown if nothing follows it)
                    wgc::closeObj(fr);
                }
            } else if (dup) {
                DXGI_OUTDUPL_FRAME_INFO fi{}; CP<IDXGIResource> res; const HRESULT hr = dup->AcquireNextFrame(0, &fi, &res);
                if (hr == S_OK) {
                    CP<ID3D11Texture2D> t;
                    if (fi.LastPresentTime.QuadPart && SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t))) {
                        take(t); if (have && gate.take(fi.LastPresentTime.QuadPart, period)) { fresh = true; sent = (int)lvl; send(fi.LastPresentTime.QuadPart); } else late = now;
                    }
                    dup->ReleaseFrame();
                } else if (hr != DXGI_ERROR_WAIT_TIMEOUT) { dup.reset(); reopen = now; }
            } else if (now > reopen) { reopen = now + g_freq / 10; openDup(); }
            if (!have) continue;
            if (fresh) late = 0;
            const UINT want = levelNow();
            if (want != lvl) { drop(); lvl = want; }
            // (a still screen: sent again only when the view changed size or started over, or its last change wasn't shown yet)
            if ((int)want != sent || g_pvReset.exchange(false) || (late && now - late > period * 2)) { sent = (int)want; late = 0; send(now); }
        }
        wg.stop();
    }
};
static ViewCap48 g_view48;
// engTick, and the moment the view is asked for: running exactly while it's shown and the recorder isn't capturing (a recorder
// that's off, failed to start or is waiting to try again leaves the view its own capture)
static void viewTick48(bool want, int monitor) {
    const bool on = g_view48.run.load() || g_view48.th.joinable();
    if (want && !g_view48.run.load() && g_view48.failed.load() && GetTickCount64() - g_view48.failedAt < 1000) return;
    if (want && (!g_view48.run.load() || g_view48.mon != monitor)) g_view48.start(monitor);
    else if (!want) { if (on) g_view48.stop(); g_view48.failed = false; }
}
