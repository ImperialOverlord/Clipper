// The screen view while the recorder captures, on a thread and a GPU device of its own. All the recorder does is one GPU copy of
// its picture into a shared texture for each picture shown, submitted with its own work: scaling, reading back and handing over
// happen here, so whatever they take, no recorded frame waits for them.
//
// A texture goes round: free -> the recorder copies into it (key 0 -> 1) -> scaled and read back here (key 1 -> 0) -> free. It's
// free again only once the GPU has finished with it, so the recorder's copy never waits for this device either.
#pragma once
struct PvWork {
    static const int N = 6;
    struct Tex { CP<ID3D11Texture2D> tex; CP<IDXGIKeyedMutex> km; HANDLE h = nullptr; std::atomic<int> st{0}; int64_t t = 0, in = 0; } t[N];   // (the recorder's side)
    int w = 0, h = 0; DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN; CP<IDXGIAdapter1> ad; CP<ID3D11Device> rec;
    std::atomic<bool> quit{false}, bad{false}, ready{false}; HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ~PvWork() { if (ev) CloseHandle(ev); }
    // null: not for this kind of picture (the copied way then). Everything is made on the new thread, so opening the view doesn't
    // hold up the recorder either
    static std::shared_ptr<PvWork> make(ID3D11Device* dev, IDXGIAdapter1* ad, ID3D11Texture2D* like) {
        auto p = std::make_shared<PvWork>();
        D3D11_TEXTURE2D_DESC d; like->GetDesc(&d);
        if (d.Format != DXGI_FORMAT_B8G8R8A8_UNORM || !p->ev || !ad) return nullptr;
        p->w = (int)d.Width; p->h = (int)d.Height; p->fmt = d.Format; ad->AddRef(); p->ad.p = ad; dev->AddRef(); p->rec.p = dev;
        std::thread([p] { p->loop(); }).detach();                     // (it keeps what it uses alive, and nobody waits for it to end)
        return p;
    }
    bool share() {                                                    // the textures, on the recorder's device (making them is safe from any thread)
        D3D11_TEXTURE2D_DESC td{}; td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = fmt; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET; td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        for (auto& x : t) {
            CP<IDXGIResource> res;
            if (FAILED(rec->CreateTexture2D(&td, nullptr, &x.tex)) || FAILED(x.tex->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&x.km)) ||
                FAILED(x.tex->QueryInterface(__uuidof(IDXGIResource), (void**)&res)) || FAILED(res->GetSharedHandle(&x.h)) || !x.h) return false;
        }
        return true;
    }
    // on the recorder's thread: the picture, copied on the GPU. False: all of them are still in use (this one isn't shown)
    bool give(ID3D11DeviceContext* ctx, ID3D11Texture2D* from, int64_t at) {
        if (!ready.load(std::memory_order_acquire)) return false;
        for (auto& x : t) {
            if (x.st.load(std::memory_order_acquire) != 0) continue;
            if (x.km->AcquireSync(0, 0) != S_OK) continue;
            ctx->CopyResource(x.tex, from); x.km->ReleaseSync(1);
            x.t = at; x.in = qpc(); x.st.store(1, std::memory_order_release); SetEvent(ev);
            return true;
        }
        return false;
    }
    bool stuck() const {                                              // (given a picture five seconds ago, and it's still not out)
        if (bad.load()) return true;
        if (!ready.load(std::memory_order_acquire)) return false;
        for (auto& x : t) if (x.st.load(std::memory_order_acquire) != 0 && qpc() - x.in > g_freq * 5) return true;
        return false;
    }
    void loop() {
        DWORD task = 0; HANDLE mm = AvSetMmThreadCharacteristicsW(L"Capture", &task);
        if (!share() || !run()) bad = true;
        if (mm) AvRevertMmThreadCharacteristics(mm);
    }
    bool run() {
        CP<ID3D11Device> dev; CP<ID3D11DeviceContext> ctx;
        if (FAILED(D3D11CreateDevice(ad, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) return false;
        static const char hlsl[] =
            "struct O{float4 p:SV_Position;float2 t:TEXCOORD;};"
            "O vs(uint i:SV_VertexID){O o;float2 t=float2(i&1,i>>1);o.t=t;o.p=float4(t.x*2-1,1-t.y*2,0,1);return o;}"
            "Texture2D tx;SamplerState sm;cbuffer C:register(b0){float2 st;float2 pad;};"
            // (4x4 bilinear taps over each output pixel's footprint; enlarged or the same size, one is exact)
            "float4 pd(O i):SV_Target{float4 c=0;[unroll]for(int y=0;y<4;y++)[unroll]for(int x=0;x<4;x++)c+=tx.Sample(sm,i.t+st*(float2(x,y)-1.5));return float4(c.rgb/16,1);}"
            "float4 p1(O i):SV_Target{return float4(tx.Sample(sm,i.t).rgb,1);}";
        HMODULE dc = LoadLibraryW(L"d3dcompiler_47.dll"); auto compile = dc ? (pD3DCompile)(void*)GetProcAddress(dc, "D3DCompile") : nullptr;
        if (!compile) return false;
        CP<ID3DBlob> a, b, c; CP<ID3D11VertexShader> vs; CP<ID3D11PixelShader> down, one; CP<ID3D11SamplerState> smp; CP<ID3D11Buffer> cb; CP<ID3D11RasterizerState> rs;
        if (FAILED(compile(hlsl, sizeof hlsl - 1, nullptr, nullptr, nullptr, "vs", "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &a, nullptr)) ||
            FAILED(compile(hlsl, sizeof hlsl - 1, nullptr, nullptr, nullptr, "pd", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, nullptr)) ||
            FAILED(compile(hlsl, sizeof hlsl - 1, nullptr, nullptr, nullptr, "p1", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &c, nullptr)) ||
            FAILED(dev->CreateVertexShader(a->GetBufferPointer(), a->GetBufferSize(), nullptr, &vs)) || FAILED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &down)) ||
            FAILED(dev->CreatePixelShader(c->GetBufferPointer(), c->GetBufferSize(), nullptr, &one))) return false;
        D3D11_SAMPLER_DESC sd{}; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX; sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        D3D11_BUFFER_DESC bd{}; bd.ByteWidth = 16; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_RASTERIZER_DESC rd{}; rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
        if (FAILED(dev->CreateSamplerState(&sd, &smp)) || FAILED(dev->CreateBuffer(&bd, nullptr, &cb)) || FAILED(dev->CreateRasterizerState(&rd, &rs))) return false;
        struct Mine { CP<ID3D11Texture2D> tex; CP<IDXGIKeyedMutex> km; CP<ID3D11ShaderResourceView> srv; } m[N];
        for (int i = 0; i < N; i++)
            if (FAILED(dev->OpenSharedResource(t[i].h, __uuidof(ID3D11Texture2D), (void**)&m[i].tex)) || FAILED(m[i].tex->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)&m[i].km)) ||
                FAILED(dev->CreateShaderResourceView(m[i].tex, nullptr, &m[i].srv))) return false;
        // scaled, on its way back: two at a time, so a picture is already being made while the last one is read
        struct Out { CP<ID3D11Texture2D> rt, st; CP<ID3D11RenderTargetView> v; int from = -1; int64_t t = 0; } o[2]; int ow = 0, oh = 0, at = 0;
        auto finish = [&](Out& x) {                                   // waits for the GPU (only this thread does), and hands it over
            if (x.from < 0) return true;
            D3D11_MAPPED_SUBRESOURCE mp{};
            const HRESULT hr = ctx->Map(x.st, 0, D3D11_MAP_READ, 0, &mp);
            this->t[x.from].st.store(0, std::memory_order_release); x.from = -1;
            if (FAILED(hr)) return false;
            if (g_capView.load(std::memory_order_relaxed)) engPublishView((const uint8_t*)mp.pData, (int)mp.RowPitch, ow, oh, x.t);
            ctx->Unmap(x.st, 0);
            return true;
        };
        ready.store(true, std::memory_order_release);
        while (!quit) {
            int i = -1; for (int k = 0; k < N; k++) if (t[k].st.load(std::memory_order_acquire) == 1 && (i < 0 || t[k].t < t[i].t)) i = k;   // (the oldest)
            if (i < 0) {
                if (!finish(o[at]) || !finish(o[at ^ 1])) return false;   // (o[at] is the older one)
                bool more = false; for (auto& x : t) more = more || x.st.load() == 1;
                if (!more) WaitForSingleObject(ev, 200);
                continue;
            }
            Out& x = o[at]; if (!finish(x)) return false;
            const double k = std::min({2.0, (double)std::max(64, g_pvMaxW.load(std::memory_order_relaxed)) / w, (double)std::max(36, g_pvMaxH.load(std::memory_order_relaxed)) / h});
            const int pw = std::max(2, (int)(w * k) & ~1), ph = std::max(2, (int)(h * k) & ~1);
            if (pw != ow || ph != oh) {
                if (!finish(o[at ^ 1])) return false;
                D3D11_TEXTURE2D_DESC td{}; td.Width = pw; td.Height = ph; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
                for (auto& y : o) {
                    y.v.reset(); y.rt.reset(); y.st.reset();
                    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET; td.CPUAccessFlags = 0;
                    if (FAILED(dev->CreateTexture2D(&td, nullptr, &y.rt)) || FAILED(dev->CreateRenderTargetView(y.rt, nullptr, &y.v))) return false;
                    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                    if (FAILED(dev->CreateTexture2D(&td, nullptr, &y.st))) return false;
                }
                ow = pw; oh = ph;
                const float st[4] = {1.0f / (4.0f * pw), 1.0f / (4.0f * ph), 0, 0}; ctx->UpdateSubresource(cb, 0, nullptr, st, 0, 0);
            }
            const HRESULT hr = m[i].km->AcquireSync(1, 500);
            if (hr != S_OK) {                                         // (the recorder ended, or its device was lost)
                if (hr != (HRESULT)WAIT_TIMEOUT || quit) return quit.load();
                continue;
            }
            D3D11_VIEWPORT vp{0.f, 0.f, (float)pw, (float)ph, 0.f, 1.f};
            ID3D11RenderTargetView* rtv = x.v; ID3D11SamplerState* sp = smp; ID3D11ShaderResourceView* srv = m[i].srv; ID3D11Buffer* cbp = cb;
            ctx->IASetInputLayout(nullptr); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            ctx->VSSetShader(vs, nullptr, 0); ctx->PSSetShader(k < 1 ? down : one, nullptr, 0); ctx->PSSetSamplers(0, 1, &sp); ctx->PSSetConstantBuffers(0, 1, &cbp);
            ctx->RSSetState(rs); ctx->RSSetViewports(1, &vp); ctx->OMSetRenderTargets(1, &rtv, nullptr); ctx->PSSetShaderResources(0, 1, &srv);
            ctx->Draw(4, 0);
            ID3D11ShaderResourceView* none = nullptr; ctx->PSSetShaderResources(0, 1, &none);
            ID3D11RenderTargetView* noRtv = nullptr; ctx->OMSetRenderTargets(1, &noRtv, nullptr);
            m[i].km->ReleaseSync(0);
            ctx->CopyResource(x.st, x.rt); ctx->Flush();
            x.from = i; x.t = t[i].t; t[i].st.store(2, std::memory_order_release); at ^= 1;
        }
        return true;
    }
};
