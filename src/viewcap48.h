// 1.48.8: the screen view with the replay buffer off. The app used to read the screen itself with GDI (StretchBlt from the
// desktop, 30 a second): that makes the desktop's composition wait for each read - windows dragged around lagged and the
// view stuttered, only while the buffer was off (on, the recorder's own capture feeds the view). Now the same Windows
// Graphics Capture the recorder uses, alone: no encoder, never above the view's rate (<= 60), shrunk on the GPU
// (GenerateMips), read back a frame late so nothing waits. Runs only while the view is shown and the recorder isn't.
#pragma once
struct ViewCap48 {
    std::thread th; std::atomic<bool> run{false}, failed{false}; int mon = -1;
    void stop() { run = false; if (th.joinable()) th.join(); }
    void start(int monitor) {
        stop(); failed = false; mon = monitor; run = true;
        th = std::thread([this, monitor] { loop(monitor); });
    }
    void loop(int monitor) {
        RoInitialize(RO_INIT_MULTITHREADED);
        auto mons = listMonitors();
        CP<IDXGIFactory1> f; CP<IDXGIAdapter1> ad; CP<IDXGIOutput> out; HMONITOR hm = nullptr;
        if (!mons.empty() && SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f))) {
            const MonItem& m = mons[std::min<size_t>(std::max(0, monitor), mons.size() - 1)];
            if (f->EnumAdapters1(m.adapter, &ad) == S_OK && ad->EnumOutputs(m.output, &out) == S_OK) { DXGI_OUTPUT_DESC d{}; out->GetDesc(&d); hm = d.Monitor; }
        }
        CP<ID3D11Device> dev; CP<ID3D11DeviceContext> ctx;
        wgc::MonitorCapture wg;
        if (!hm || FAILED(D3D11CreateDevice(ad, ad ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx)) ||
            !wg.start(dev, hm, 2)) { failed = true; run = false; return; }
        HANDLE tmr = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!tmr) tmr = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        CP<ID3D11Texture2D> mip, st[2]; CP<ID3D11ShaderResourceView> srv; UINT W = 0, H = 0, levels = 0, lvl = 0; bool pend[2]{}; int idx = 0; int64_t pendT[2]{};
        int64_t next = qpc();
        while (run) {
            const int hz = std::clamp(g_pvHz.load(std::memory_order_relaxed), 1, 60);
            next += g_freq / hz; const int64_t now0 = qpc();
            if (next < now0) next = now0;
            LARGE_INTEGER li; li.QuadPart = -(LONGLONG)((next - now0) * 10000000 / g_freq);
            if (tmr && li.QuadPart < 0 && SetWaitableTimer(tmr, &li, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(tmr, 100); else Sleep(1);
            CP<wgc::Frame> fr, last;
            while (wg.next(fr)) { if (last) wgc::closeObj(last); last.p = fr.p; fr.p = nullptr; }   // (only the newest is shown)
            const int64_t now = qpc();
            // last frame's copy, read now (it finished long ago: no waiting)
            const int r = idx ^ 1;
            if (pend[r] && st[r]) {
                D3D11_MAPPED_SUBRESOURCE m{};
                if (SUCCEEDED(ctx->Map(st[r], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) {
                    D3D11_TEXTURE2D_DESC d; st[r]->GetDesc(&d);
                    if (g_capView.load(std::memory_order_relaxed)) engPublishBgra(2, (const uint8_t*)m.pData, (int)m.RowPitch, (int)d.Width & ~1, (int)d.Height & ~1, pendT[r]);
                    ctx->Unmap(st[r], 0); pend[r] = false;
                }
            }
            if (!last) continue;
            CP<ID3D11Texture2D> t;
            if (wgc::MonitorCapture::texture(last, t)) {
                D3D11_TEXTURE2D_DESC d; t->GetDesc(&d);
                if (d.Width != W || d.Height != H || !mip) {
                    mip.reset(); srv.reset(); st[0].reset(); st[1].reset(); pend[0] = pend[1] = false; W = d.Width; H = d.Height;
                    levels = 1; while ((W >> levels) >= 64 && (H >> levels) >= 36 && levels < 6) levels++;
                    D3D11_TEXTURE2D_DESC md{}; md.Width = W; md.Height = H; md.MipLevels = levels; md.ArraySize = 1; md.Format = DXGI_FORMAT_B8G8R8A8_UNORM; md.SampleDesc.Count = 1;
                    md.Usage = D3D11_USAGE_DEFAULT; md.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET; md.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
                    if (FAILED(dev->CreateTexture2D(&md, nullptr, &mip)) || FAILED(dev->CreateShaderResourceView(mip, nullptr, &srv))) { mip.reset(); srv.reset(); }
                }
                // the level the view needs: the smallest still at least as big as the view (the app does the last bit)
                const double z = std::min({1.0, (double)std::max(64, g_pvMaxW.load(std::memory_order_relaxed)) / W, (double)std::max(36, g_pvMaxH.load(std::memory_order_relaxed)) / H});
                UINT want = 0; while (want + 1 < levels && (double)(W >> (want + 1)) >= W * z) want++;
                if (mip && want != lvl) { st[0].reset(); st[1].reset(); pend[0] = pend[1] = false; lvl = want; }
                if (mip) {
                    ctx->CopySubresourceRegion(mip, 0, 0, 0, 0, t, 0, nullptr);
                    if (lvl > 0) ctx->GenerateMips(srv);
                    if (!st[idx]) {
                        D3D11_TEXTURE2D_DESC sd{}; sd.Width = std::max(1u, W >> lvl); sd.Height = std::max(1u, H >> lvl); sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                        sd.SampleDesc.Count = 1; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                        if (FAILED(dev->CreateTexture2D(&sd, nullptr, &st[idx]))) st[idx].reset();
                    }
                    if (st[idx]) { ctx->CopySubresourceRegion(st[idx], 0, 0, 0, 0, mip, lvl, nullptr); ctx->Flush(); pend[idx] = true; pendT[idx] = now; idx ^= 1; }
                }
            }
            wgc::closeObj(last);
        }
        wg.stop();
        if (tmr) CloseHandle(tmr);
        RoUninitialize();
    }
};
static ViewCap48 g_view48;
// engTick: running exactly while the view is shown and the recorder isn't capturing
static void viewTick48(bool want, int monitor) {
    const bool on = g_view48.run.load() || g_view48.th.joinable();
    if (want && (!g_view48.run.load() || g_view48.mon != monitor) && !g_view48.failed.load()) g_view48.start(monitor);
    else if (!want) { if (on) g_view48.stop(); g_view48.failed = false; }
}
