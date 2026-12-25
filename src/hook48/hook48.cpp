// hook48.dll (1.48): Clipper's Game Capture. Loaded into a game the user opted in, it hands each presented frame to
// Clipper's engine: Direct3D 11 through two shared GPU textures (no copy to the CPU), OpenGL through shared memory
// (read back a frame late, so the game never waits). Hooks: IDXGISwapChain::Present/Present1 (vtable) and
// SwapBuffers/wglSwapBuffers (patched entry, restored around each call). Everything is undone and the DLL unloads itself
// when the engine says quit or its process ends.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <d3d12.h>
#include <d3d11on12.h>
#include <atomic>
#include <tlhelp32.h>
#include <stdio.h>
#include <string.h>
#include "../hook48.h"

static HMODULE g_self;
static Hook48Hdr* g_hdr;
static HANDLE g_hdrMap;
static std::atomic<long> g_inHook{0};
static std::atomic<bool> g_removing{false};
static int64_t g_freq, g_due;
static long g_api;                                    // the API that last delivered a frame
static thread_local int t_depth;

static int64_t qpc() { LARGE_INTEGER l; QueryPerformanceCounter(&l); return l.QuadPart; }
static void setStatus(long st, const char* m) {
    if (!g_hdr) return;
    if (m) { strncpy(g_hdr->msg, m, sizeof g_hdr->msg - 1); g_hdr->msg[sizeof g_hdr->msg - 1] = 0; }
    InterlockedExchange(&g_hdr->status, st);
}
// a frame now? (wanted, and not more often than the recording's rate)
static bool wantFrame() {
    if (!g_hdr || g_removing || !g_hdr->active) return false;
    // Never above the recording's rate, but at it: each frame taken moves the next one's due time on by one step from when it was
    // due, not from when it came. Counted from when it came, a 300 fps game recorded at 240 gave every second frame - 150.
    const int64_t now = qpc(), step = g_freq / (g_hdr->maxFps ? g_hdr->maxFps : 60);
    if (now < g_due - step / 8) return false;
    g_due = g_due + step < now - step ? now + step : g_due + step;    // (after a pause it starts again from now)
    return true;
}

// ---------------------------------------------------------------- Direct3D 11
typedef HRESULT(STDMETHODCALLTYPE* Present_t)(IDXGISwapChain*, UINT, UINT);
typedef HRESULT(STDMETHODCALLTYPE* Present1_t)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
static ID3D11Device* g_dev; static ID3D11Texture2D* g_sh[HK_RING]; static UINT g_shW, g_shH; static DXGI_FORMAT g_shF; static int g_shI;
static ID3D11Texture2D* g_msaa;

static DXGI_FORMAT plain(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8X8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}
static void free11() {
    for (auto& t : g_sh) if (t) { t->Release(); t = nullptr; }
    if (g_msaa) { g_msaa->Release(); g_msaa = nullptr; }
    if (g_dev) { g_dev->Release(); g_dev = nullptr; }
    g_shW = g_shH = 0;
}
// ---------------------------------------------------------------- Direct3D 12 (1.48)
// Through Direct3D 11 on 12 on the game's own queue: each back buffer is wrapped once, copied GPU to GPU into the same two
// shared textures as Direct3D 11 (Clipper's side is unchanged). The queue is the one the game submits to (seen in
// ExecuteCommandLists); back buffers are let go before the game resizes them (ResizeBuffers).
static ID3D12CommandQueue* volatile g_q12; static ID3D12Device* g_d12; static ID3D11Device* g_d11; static ID3D11DeviceContext* g_c11; static ID3D11On12Device* g_on12;
static ID3D11Texture2D* g_sh12[HK_RING]; static UINT g_sh12W, g_sh12H; static DXGI_FORMAT g_sh12F; static int g_sh12I;
struct Wrap12 { ID3D12Resource* res; ID3D11Resource* w; };
static Wrap12 g_wrap[8]; static int g_nWrap;
static CRITICAL_SECTION g_cs12;
static void freeWraps12() { for (int i = 0; i < g_nWrap; i++) { if (g_wrap[i].w) g_wrap[i].w->Release(); } g_nWrap = 0; if (g_c11) { g_c11->ClearState(); g_c11->Flush(); } }
static void free12() {
    freeWraps12();
    for (auto& t : g_sh12) if (t) { t->Release(); t = nullptr; }
    if (g_on12) { g_on12->Release(); g_on12 = nullptr; } if (g_c11) { g_c11->Release(); g_c11 = nullptr; } if (g_d11) { g_d11->Release(); g_d11 = nullptr; }
    if (g_d12) { g_d12->Release(); g_d12 = nullptr; }
    g_sh12W = g_sh12H = 0;
}
static bool capture12(IDXGISwapChain* sc) {
    ID3D12Device* d12 = nullptr;
    if (FAILED(sc->GetDevice(__uuidof(ID3D12Device), (void**)&d12)) || !d12) return false;
    IDXGISwapChain3* sc3 = nullptr;
    EnterCriticalSection(&g_cs12);
    bool ok = false;
    ID3D12CommandQueue* q = g_q12;
    if (q && d12 != g_d12) {                                           // (the game made its device again: the queue seen before belongs to the old one)
        ID3D12Device* qd = nullptr;
        if (FAILED(q->GetDevice(__uuidof(ID3D12Device), (void**)&qd)) || qd != d12) { free12(); g_q12 = nullptr; q->Release(); q = nullptr; }
        if (qd) qd->Release();
    }
    if (!q) { setStatus(HK_WAIT, "waiting for the game's Direct3D 12 queue"); goto done; }
    if (d12 != g_d12) {                                                // (a new device: everything made afresh on it)
        free12();
        typedef HRESULT(WINAPI * On12_t)(IUnknown*, UINT, const D3D_FEATURE_LEVEL*, UINT, IUnknown* const*, UINT, UINT, ID3D11Device**, ID3D11DeviceContext**, D3D_FEATURE_LEVEL*);
        On12_t on12 = (On12_t)(void*)GetProcAddress(LoadLibraryW(L"d3d11.dll"), "D3D11On12CreateDevice");
        IUnknown* qs[1] = {q};
        if (!on12 || FAILED(on12(d12, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, qs, 1, 0, &g_d11, &g_c11, nullptr)) ||
            FAILED(g_d11->QueryInterface(__uuidof(ID3D11On12Device), (void**)&g_on12))) { free12(); setStatus(HK_ERROR, "Direct3D 11 on 12 isn't available"); goto done; }
        g_d12 = d12; g_d12->AddRef();
    }
    if (FAILED(sc->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&sc3))) goto done;
    {
        ID3D12Resource* bb = nullptr;
        if (FAILED(sc3->GetBuffer(sc3->GetCurrentBackBufferIndex(), __uuidof(ID3D12Resource), (void**)&bb)) || !bb) goto done;
        ID3D11Resource* w = nullptr;
        for (int i = 0; i < g_nWrap; i++) if (g_wrap[i].res == bb) w = g_wrap[i].w;
        if (!w) {
            if (g_nWrap >= 8) freeWraps12();
            D3D11_RESOURCE_FLAGS fl{};
            if (FAILED(g_on12->CreateWrappedResource(bb, &fl, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_PRESENT, __uuidof(ID3D11Resource), (void**)&w)) || !w) { bb->Release(); goto done; }
            g_wrap[g_nWrap++] = {bb, w};                               // (a pointer only to recognise it: no reference kept on the buffer itself)
        }
        bb->Release();
        ID3D11Texture2D* t = nullptr; D3D11_TEXTURE2D_DESC d{};
        if (SUCCEEDED(w->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t))) { t->GetDesc(&d); t->Release(); }
        const DXGI_FORMAT f = plain(d.Format);
        if (f == DXGI_FORMAT_UNKNOWN || d.SampleDesc.Count > 1) { setStatus(HK_UNSUPPORTED, "the game's picture format isn't supported (HDR?)"); goto done; }
        if (d.Width != g_sh12W || d.Height != g_sh12H || f != g_sh12F) {
            for (auto& s : g_sh12) if (s) { s->Release(); s = nullptr; }
            D3D11_TEXTURE2D_DESC td{}; td.Width = d.Width; td.Height = d.Height; td.MipLevels = 1; td.ArraySize = 1; td.Format = f; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET; td.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
            HANDLE h[HK_RING]{}; bool good = true;
            for (int i = 0; i < HK_RING && good; i++) {
                IDXGIResource* r = nullptr;
                good = SUCCEEDED(g_d11->CreateTexture2D(&td, nullptr, &g_sh12[i])) && SUCCEEDED(g_sh12[i]->QueryInterface(__uuidof(IDXGIResource), (void**)&r)) && SUCCEEDED(r->GetSharedHandle(&h[i]));
                if (r) r->Release();
            }
            if (!good) { for (auto& s : g_sh12) if (s) { s->Release(); s = nullptr; } setStatus(HK_ERROR, "couldn't make the shared picture"); goto done; }
            g_sh12W = d.Width; g_sh12H = d.Height; g_sh12F = f;
            for (int k = 0; k < HK_RING; k++) g_hdr->handle[k] = (uint64_t)(uintptr_t)h[k];
        }
        const int i = (g_sh12I + 1) % HK_RING;
        InterlockedIncrement(&g_hdr->writes);
        g_on12->AcquireWrappedResources(&w, 1);
        g_c11->CopyResource(g_sh12[i], w);
        g_on12->ReleaseWrappedResources(&w, 1);
        g_c11->Flush();                                                // (submitted to the game's queue before its Present)
        g_sh12I = i; g_api = 12;
        DXGI_SWAP_CHAIN_DESC sd{}; if (SUCCEEDED(sc->GetDesc(&sd)) && sd.OutputWindow) { RECT cr{}; if (GetClientRect(sd.OutputWindow, &cr)) { g_hdr->winW = cr.right; g_hdr->winH = cr.bottom; } }
        g_hdr->kind = HK_D3D11; g_hdr->w = g_sh12W; g_hdr->h = g_sh12H; g_hdr->fmt = g_sh12F; g_hdr->cur = i; g_hdr->qpc = qpc();
        if (g_hdr->status != HK_OK) setStatus(HK_OK, "Direct3D 12");
        InterlockedIncrement(&g_hdr->seq);
        ok = true;
    }
done:
    if (sc3) sc3->Release();
    LeaveCriticalSection(&g_cs12);
    d12->Release();
    return true;                                                       // (Direct3D 12 either way: not reported as unsupported)
    (void)ok;
}
static void capture11(IDXGISwapChain* sc) {
    if (!wantFrame()) return;
    ID3D11Device* dev = nullptr;
    if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), (void**)&dev)) || !dev) {
        if (capture12(sc)) return;                                     // Direct3D 12 (Minecraft Bedrock and most new games)
        if (g_api != HK_GL && g_api != 12) setStatus(HK_UNSUPPORTED, "this game draws with Direct3D 10 or Vulkan - Game Capture handles Direct3D 11 and 12 and OpenGL");
        return;
    }
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb)) || !bb) { dev->Release(); return; }
    D3D11_TEXTURE2D_DESC d; bb->GetDesc(&d);
    const DXGI_FORMAT f = plain(d.Format);
    if (f == DXGI_FORMAT_UNKNOWN) { setStatus(HK_UNSUPPORTED, "the game's picture format isn't supported (HDR?)"); bb->Release(); dev->Release(); return; }
    if (dev != g_dev || d.Width != g_shW || d.Height != g_shH || f != g_shF) {
        free11(); g_dev = dev; g_dev->AddRef();
        D3D11_TEXTURE2D_DESC t{}; t.Width = d.Width; t.Height = d.Height; t.MipLevels = 1; t.ArraySize = 1; t.Format = f; t.SampleDesc.Count = 1;
        t.Usage = D3D11_USAGE_DEFAULT; t.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET; t.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
        bool ok = true;
        for (auto& s : g_sh) ok = ok && SUCCEEDED(dev->CreateTexture2D(&t, nullptr, &s));
        if (ok && d.SampleDesc.Count > 1) { t.MiscFlags = 0; t.Format = d.Format; t.BindFlags = 0; ok = SUCCEEDED(dev->CreateTexture2D(&t, nullptr, &g_msaa)); }
        HANDLE h[HK_RING]{};
        for (int i = 0; ok && i < HK_RING; i++) {
            IDXGIResource* r = nullptr;
            ok = SUCCEEDED(g_sh[i]->QueryInterface(__uuidof(IDXGIResource), (void**)&r)) && SUCCEEDED(r->GetSharedHandle(&h[i]));
            if (r) r->Release();
        }
        if (!ok) { free11(); setStatus(HK_ERROR, "couldn't make the shared picture"); bb->Release(); dev->Release(); return; }
        g_shW = d.Width; g_shH = d.Height; g_shF = f;
        for (int k = 0; k < HK_RING; k++) g_hdr->handle[k] = (uint64_t)(uintptr_t)h[k];
    }
    ID3D11DeviceContext* ctx = nullptr; dev->GetImmediateContext(&ctx);
    const int i = (g_shI + 1) % HK_RING;
    InterlockedIncrement(&g_hdr->writes);
    if (g_msaa) { ctx->ResolveSubresource(g_msaa, 0, bb, 0, f); ctx->CopyResource(g_sh[i], g_msaa); }
    else ctx->CopyResource(g_sh[i], bb);
    ctx->Release(); bb->Release(); dev->Release();   // (no Flush: the game's Present right after submits it - a Flush here cost the game CPU time every frame)
    g_shI = i; g_api = HK_D3D11;
    HWND w = nullptr; DXGI_SWAP_CHAIN_DESC sd{}; if (SUCCEEDED(sc->GetDesc(&sd))) w = sd.OutputWindow;
    RECT cr{}; if (w && GetClientRect(w, &cr)) { g_hdr->winW = cr.right; g_hdr->winH = cr.bottom; }
    g_hdr->kind = HK_D3D11; g_hdr->w = g_shW; g_hdr->h = g_shH; g_hdr->fmt = g_shF; g_hdr->cur = i; g_hdr->qpc = qpc();
    if (g_hdr->status != HK_OK) setStatus(HK_OK, "Direct3D 11");
    InterlockedIncrement(&g_hdr->seq);
}
// the swap chain classes' tables (Direct3D 11's and Direct3D 12's may differ): each entry's original, by table
typedef HRESULT(STDMETHODCALLTYPE* Resize_t)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
typedef HRESULT(STDMETHODCALLTYPE* Resize1_t)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT, const UINT*, IUnknown* const*);
typedef void(STDMETHODCALLTYPE* Exec_t)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
struct VT { void** vt; Present_t p; Present1_t p1; Resize_t r; Resize1_t r1; bool has3; };
static VT g_vts[2]; static int g_nvt;
static void** g_qvt; static Exec_t g_oExec;
static const VT* vtOf(void* obj) { void** v = *(void***)obj; for (int i = 0; i < g_nvt; i++) if (g_vts[i].vt == v) return &g_vts[i]; return g_nvt ? &g_vts[0] : nullptr; }
static HRESULT STDMETHODCALLTYPE hkPresent(IDXGISwapChain* sc, UINT sync, UINT fl) {
    g_inHook++;
    if (!(fl & DXGI_PRESENT_TEST) && t_depth++ == 0) capture11(sc);
    HRESULT r = vtOf(sc)->p(sc, sync, fl);
    if (!(fl & DXGI_PRESENT_TEST)) t_depth--;
    g_inHook--;
    return r;
}
static HRESULT STDMETHODCALLTYPE hkPresent1(IDXGISwapChain1* sc, UINT sync, UINT fl, const DXGI_PRESENT_PARAMETERS* p) {
    g_inHook++;
    if (!(fl & DXGI_PRESENT_TEST) && t_depth++ == 0) capture11(sc);
    HRESULT r = vtOf(sc)->p1(sc, sync, fl, p);
    if (!(fl & DXGI_PRESENT_TEST)) t_depth--;
    g_inHook--;
    return r;
}
// the game resizes its back buffers: Direct3D 12's wrapped ones let go first (a buffer still referenced fails the resize)
static HRESULT STDMETHODCALLTYPE hkResize(IDXGISwapChain* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl) {
    g_inHook++;
    EnterCriticalSection(&g_cs12); freeWraps12(); LeaveCriticalSection(&g_cs12);
    HRESULT r = vtOf(sc)->r(sc, n, w, h, f, fl);
    g_inHook--;
    return r;
}
static HRESULT STDMETHODCALLTYPE hkResize1(IDXGISwapChain3* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl, const UINT* m, IUnknown* const* q) {
    g_inHook++;
    EnterCriticalSection(&g_cs12); freeWraps12(); LeaveCriticalSection(&g_cs12);
    HRESULT r = vtOf(sc)->r1(sc, n, w, h, f, fl, m, q);
    g_inHook--;
    return r;
}
// the game's direct queue (the one it draws and presents on), for Direct3D 11 on 12
static void STDMETHODCALLTYPE hkExec(ID3D12CommandQueue* q, UINT n, ID3D12CommandList* const* l) {
    g_inHook++;
    if (!g_q12 && g_hdr && g_hdr->active) {                            // (only once frames are wanted: the queue in use now)
        D3D12_COMMAND_QUEUE_DESC d{};
        ((void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, D3D12_COMMAND_QUEUE_DESC*))(*(void***)q)[18])(q, &d);   // GetDesc (its struct comes back through a pointer)
        if (d.Type == D3D12_COMMAND_LIST_TYPE_DIRECT) { q->AddRef(); if (InterlockedCompareExchangePointer((void**)&g_q12, q, nullptr)) q->Release(); }
    }
    g_oExec(q, n, l);
    g_inHook--;
}
static bool patchPtr(void** at, void* v) {
    DWORD old; if (!VirtualProtect(at, sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return false;
    *at = v; VirtualProtect(at, sizeof(void*), old, &old); return true;
}
static LRESULT CALLBACK dummyProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }
static void hookTable(IDXGISwapChain* sc) {                          // Present, Present1, ResizeBuffers (and ResizeBuffers1) of this class
    void** v = *(void***)sc;
    for (int i = 0; i < g_nvt; i++) if (g_vts[i].vt == v) return;
    if (g_nvt >= 2) return;
    VT t{}; t.vt = v; t.p = (Present_t)v[8]; t.r = (Resize_t)v[13];
    IDXGISwapChain1* s1 = nullptr; IDXGISwapChain3* s3 = nullptr;
    if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain1), (void**)&s1))) { t.p1 = (Present1_t)v[22]; s1->Release(); }
    if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&s3))) { t.r1 = (Resize1_t)v[39]; t.has3 = true; s3->Release(); }
    g_vts[g_nvt++] = t;
    patchPtr(&v[8], (void*)hkPresent); patchPtr(&v[13], (void*)hkResize);
    if (t.p1) patchPtr(&v[22], (void*)hkPresent1);
    if (t.has3) patchPtr(&v[39], (void*)hkResize1);
}
static void hook11() {
    if (!GetModuleHandleW(L"dxgi.dll")) return;                     // (not a DXGI game)
    WNDCLASSW wc{}; wc.lpfnWndProc = dummyProc; wc.hInstance = g_self; wc.lpszClassName = L"Clipper48HookDummy"; RegisterClassW(&wc);
    HWND w = CreateWindowW(wc.lpszClassName, L"", WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, g_self, nullptr);
    if (!w) return;
    typedef HRESULT(WINAPI * Create_t)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT, const DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
    HMODULE d3d = LoadLibraryW(L"d3d11.dll");
    Create_t create = d3d ? (Create_t)(void*)GetProcAddress(d3d, "D3D11CreateDeviceAndSwapChain") : nullptr;
    DXGI_SWAP_CHAIN_DESC sd{}; sd.BufferCount = 1; sd.BufferDesc.Width = 8; sd.BufferDesc.Height = 8; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.OutputWindow = w; sd.SampleDesc.Count = 1; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain* sc = nullptr; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
    if (create && SUCCEEDED(create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx))) hookTable(sc);
    if (ctx) ctx->Release(); if (sc) sc->Release(); if (dev) dev->Release();
    // Direct3D 12: a flip swap chain on a direct queue (its table may be another), and the queue's ExecuteCommandLists
    if (HMODULE d12m = GetModuleHandleW(L"d3d12.dll")) {
        typedef HRESULT(WINAPI * Dev12_t)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
        typedef HRESULT(WINAPI * Fac_t)(REFIID, void**);
        Dev12_t mk12 = (Dev12_t)(void*)GetProcAddress(d12m, "D3D12CreateDevice");
        Fac_t mkf = (Fac_t)(void*)GetProcAddress(GetModuleHandleW(L"dxgi.dll"), "CreateDXGIFactory1");
        ID3D12Device* d12 = nullptr; ID3D12CommandQueue* q = nullptr; IDXGIFactory2* fac = nullptr; IDXGISwapChain1* s12 = nullptr;
        D3D12_COMMAND_QUEUE_DESC qd{}; qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (mk12 && mkf && SUCCEEDED(mk12(nullptr, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), (void**)&d12)) && SUCCEEDED(d12->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void**)&q))) {
            g_qvt = *(void***)q; g_oExec = (Exec_t)g_qvt[10];
            if (!patchPtr(&g_qvt[10], (void*)hkExec)) g_qvt = nullptr;
            DXGI_SWAP_CHAIN_DESC1 d1{}; d1.Width = 8; d1.Height = 8; d1.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d1.SampleDesc.Count = 1; d1.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            d1.BufferCount = 2; d1.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            if (SUCCEEDED(mkf(__uuidof(IDXGIFactory2), (void**)&fac)) && SUCCEEDED(fac->CreateSwapChainForHwnd(q, w, &d1, nullptr, nullptr, &s12))) hookTable(s12);
        }
        if (s12) s12->Release(); if (fac) fac->Release(); if (q) q->Release(); if (d12) d12->Release();
    }
    DestroyWindow(w); UnregisterClassW(wc.lpszClassName, g_self);
}
static void unhook11() {
    for (int i = 0; i < g_nvt; i++) {
        VT& t = g_vts[i];
        if (t.vt[8] == (void*)hkPresent) patchPtr(&t.vt[8], (void*)t.p);
        if (t.vt[13] == (void*)hkResize) patchPtr(&t.vt[13], (void*)t.r);
        if (t.p1 && t.vt[22] == (void*)hkPresent1) patchPtr(&t.vt[22], (void*)t.p1);
        if (t.has3 && t.vt[39] == (void*)hkResize1) patchPtr(&t.vt[39], (void*)t.r1);
    }
    if (g_qvt && g_qvt[10] == (void*)hkExec) patchPtr(&g_qvt[10], (void*)g_oExec);
}

// ---------------------------------------------------------------- OpenGL
// 1.48: GPU to GPU. The frame is copied (and turned right way up) by the GPU straight into a Direct3D 11 texture shared with
// Clipper, through WGL_NV_DX_interop2 (NVIDIA, AMD and Intel drivers) - nothing comes back to the CPU and the game never waits.
// (The first version read every frame back to memory on the game's own thread: Minecraft fell from 1500 to 240 fps.)
// No interop: Game Capture says so and Clipper captures the game's window instead.
// SwapBuffers is caught in the import tables of the modules that call it (nothing in the game's code is changed); only if
// none imports it is the function's entry patched (restored around each call).
typedef BOOL(WINAPI* Swap_t)(HDC);
static Swap_t g_swap, g_wgl;                                         // the real functions
struct IatSlot { void** at; void* orig; };
static IatSlot g_iat[64]; static int g_nIat;
struct Patch { uint8_t* at = nullptr; uint8_t orig[14]{}; bool on = false; };
static Patch g_pSwap, g_pWgl;
static CRITICAL_SECTION g_cs;
static uint8_t* follow(uint8_t* p) {                                   // through import stubs to the real function
    for (int i = 0; p && i < 4; i++) {
        if (p[0] == 0xFF && p[1] == 0x25) p = *(uint8_t**)(p + 6 + *(int32_t*)(p + 2));
        else if (p[0] == 0x48 && p[1] == 0xFF && p[2] == 0x25) p = *(uint8_t**)(p + 7 + *(int32_t*)(p + 3));
        else if (p[0] == 0xE9) p = p + 5 + *(int32_t*)(p + 1);
        else break;
    }
    return p;
}
static void writeJmp(Patch& pt, void* to) {
    DWORD old; if (!VirtualProtect(pt.at, 14, PAGE_EXECUTE_READWRITE, &old)) return;
    uint8_t j[14] = {0xFF, 0x25, 0, 0, 0, 0}; memcpy(j + 6, &to, 8); memcpy(pt.at, j, 14);
    VirtualProtect(pt.at, 14, old, &old); FlushInstructionCache(GetCurrentProcess(), pt.at, 14); pt.on = true;
}
static void restore(Patch& pt) {
    if (!pt.at || !pt.on) return;
    DWORD old; if (!VirtualProtect(pt.at, 14, PAGE_EXECUTE_READWRITE, &old)) return;
    memcpy(pt.at, pt.orig, 14); VirtualProtect(pt.at, 14, old, &old); FlushInstructionCache(GetCurrentProcess(), pt.at, 14); pt.on = false;
}
typedef void(WINAPI* GenN_t)(int, unsigned*); typedef void(WINAPI* Bind2_t)(unsigned, unsigned); typedef void(WINAPI* FbTex_t)(unsigned, unsigned, unsigned, unsigned, int);
typedef void(WINAPI* Blit_t)(int, int, int, int, int, int, int, int, unsigned, unsigned); typedef void(WINAPI* GetI_t)(unsigned, int*); typedef void(WINAPI* GetB_t)(unsigned, unsigned char*);
typedef unsigned char(WINAPI* IsEn_t)(unsigned); typedef void(WINAPI* En_t)(unsigned); typedef void(WINAPI* Mask_t)(unsigned char, unsigned char, unsigned char, unsigned char);
typedef HGLRC(WINAPI* CurCtx_t)(); typedef PROC(WINAPI* GetProc_t)(const char*);
typedef HANDLE(WINAPI* DXOpen_t)(void*); typedef BOOL(WINAPI* DXClose_t)(HANDLE); typedef HANDLE(WINAPI* DXReg_t)(HANDLE, void*, unsigned, unsigned, unsigned);
typedef BOOL(WINAPI* DXUnreg_t)(HANDLE, HANDLE); typedef BOOL(WINAPI* DXLock_t)(HANDLE, int, HANDLE*);
static struct GLI {
    HGLRC rc = nullptr; bool bad = false;
    CurCtx_t cur = nullptr; GetProc_t getProc = nullptr; GenN_t genTex = nullptr, delTex = nullptr, genFb = nullptr; Bind2_t bindFb = nullptr; FbTex_t fbTex = nullptr; Blit_t blit = nullptr;
    GetI_t getI = nullptr; GetB_t getB = nullptr; IsEn_t isEn = nullptr; En_t en = nullptr, dis = nullptr; Mask_t mask = nullptr;
    DXOpen_t open = nullptr; DXClose_t close = nullptr; DXReg_t reg = nullptr; DXUnreg_t unreg = nullptr; DXLock_t lock = nullptr, unlock = nullptr;
    HANDLE hDev = nullptr; ID3D11Device* dev = nullptr; ID3D11Texture2D* tex[HK_RING]{}; HANDLE obj[HK_RING]{}; unsigned glTex[HK_RING]{}, fbo = 0; int w = 0, h = 0, idx = 0;
} gi;
static void glFree(bool withContext) {                                // withContext: the game's context is current (GL names can go)
    for (int i = 0; i < HK_RING; i++) {
        if (gi.obj[i] && gi.unreg && gi.hDev && withContext) gi.unreg(gi.hDev, gi.obj[i]);
        gi.obj[i] = nullptr;
        if (gi.glTex[i] && gi.delTex && withContext) gi.delTex(1, &gi.glTex[i]);
        gi.glTex[i] = 0;
        if (gi.tex[i]) { gi.tex[i]->Release(); gi.tex[i] = nullptr; }
    }
    gi.w = gi.h = 0;
}
static bool glSetup(int W, int H) {
    if (!gi.dev) {
        typedef HRESULT(WINAPI * Dev_t)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
        HMODULE d = LoadLibraryW(L"d3d11.dll");
        Dev_t mk = d ? (Dev_t)(void*)GetProcAddress(d, "D3D11CreateDevice") : nullptr;
        if (!mk || FAILED(mk(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &gi.dev, nullptr, nullptr))) return false;
    }
    if (!gi.hDev && !(gi.hDev = gi.open(gi.dev))) return false;
    glFree(true);
    D3D11_TEXTURE2D_DESC t{}; t.Width = W; t.Height = H; t.MipLevels = 1; t.ArraySize = 1; t.Format = DXGI_FORMAT_B8G8R8A8_UNORM; t.SampleDesc.Count = 1;
    t.Usage = D3D11_USAGE_DEFAULT; t.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET; t.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
    HANDLE sh[HK_RING]{};
    for (int i = 0; i < HK_RING; i++) {
        IDXGIResource* r = nullptr;
        if (FAILED(gi.dev->CreateTexture2D(&t, nullptr, &gi.tex[i])) || FAILED(gi.tex[i]->QueryInterface(__uuidof(IDXGIResource), (void**)&r)) || FAILED(r->GetSharedHandle(&sh[i]))) { if (r) r->Release(); glFree(true); return false; }
        r->Release();
        gi.genTex(1, &gi.glTex[i]);
        if (!(gi.obj[i] = gi.reg(gi.hDev, gi.tex[i], gi.glTex[i], 0x0DE1 /*TEXTURE_2D*/, 0x0002 /*WRITE_DISCARD*/))) { glFree(true); return false; }
    }
    if (!gi.fbo) gi.genFb(1, &gi.fbo);
    gi.w = W; gi.h = H;
    for (int k = 0; k < HK_RING; k++) g_hdr->handle[k] = (uint64_t)(uintptr_t)sh[k];
    return true;
}
static void captureGL(HDC dc) {
    if (!wantFrame() || gi.bad) return;
    HMODULE m = GetModuleHandleW(L"opengl32.dll"); if (!m) return;
    if (!gi.cur) {
        gi.cur = (CurCtx_t)(void*)GetProcAddress(m, "wglGetCurrentContext"); gi.getProc = (GetProc_t)(void*)GetProcAddress(m, "wglGetProcAddress");
        gi.genTex = (GenN_t)(void*)GetProcAddress(m, "glGenTextures"); gi.delTex = (GenN_t)(void*)GetProcAddress(m, "glDeleteTextures");
        gi.getI = (GetI_t)(void*)GetProcAddress(m, "glGetIntegerv"); gi.getB = (GetB_t)(void*)GetProcAddress(m, "glGetBooleanv");
        gi.isEn = (IsEn_t)(void*)GetProcAddress(m, "glIsEnabled"); gi.en = (En_t)(void*)GetProcAddress(m, "glEnable"); gi.dis = (En_t)(void*)GetProcAddress(m, "glDisable");
        gi.mask = (Mask_t)(void*)GetProcAddress(m, "glColorMask");
    }
    if (!gi.cur || !gi.getProc || !gi.genTex || !gi.delTex || !gi.getI || !gi.getB || !gi.isEn || !gi.en || !gi.dis || !gi.mask) return;
    HGLRC rc = gi.cur(); if (!rc) return;
    if (rc != gi.rc) {                                                 // (a new context: everything made afresh in it)
        glFree(false); gi.fbo = 0; gi.rc = rc;
        gi.genFb = (GenN_t)gi.getProc("glGenFramebuffers"); gi.bindFb = (Bind2_t)gi.getProc("glBindFramebuffer");
        gi.fbTex = (FbTex_t)gi.getProc("glFramebufferTexture2D"); gi.blit = (Blit_t)gi.getProc("glBlitFramebuffer");
        gi.open = (DXOpen_t)gi.getProc("wglDXOpenDeviceNV"); gi.close = (DXClose_t)gi.getProc("wglDXCloseDeviceNV"); gi.reg = (DXReg_t)gi.getProc("wglDXRegisterObjectNV");
        gi.unreg = (DXUnreg_t)gi.getProc("wglDXUnregisterObjectNV"); gi.lock = (DXLock_t)gi.getProc("wglDXLockObjectsNV"); gi.unlock = (DXLock_t)gi.getProc("wglDXUnlockObjectsNV");
        if (gi.hDev && gi.close) gi.close(gi.hDev);
        gi.hDev = nullptr;
        if (!gi.genFb || !gi.bindFb || !gi.fbTex || !gi.blit || !gi.open || !gi.close || !gi.reg || !gi.unreg || !gi.lock || !gi.unlock) {
            gi.bad = true; setStatus(HK_UNSUPPORTED, "this graphics driver can't share OpenGL frames (no WGL_NV_DX_interop)"); return;
        }
    }
    RECT cr{}; HWND w = WindowFromDC(dc); if (!w || !GetClientRect(w, &cr) || cr.right < 16 || cr.bottom < 16) return;
    const int W = cr.right, H = cr.bottom;
    if ((W != gi.w || H != gi.h) && !glSetup(W, H)) { gi.bad = true; setStatus(HK_UNSUPPORTED, "OpenGL / Direct3D sharing failed on this driver"); return; }
    const int i = (gi.idx + 1) % HK_RING;
    if (!gi.lock(gi.hDev, 1, &gi.obj[i])) return;
    int drawFb = 0, readFb = 0; unsigned char cm[4]{};
    gi.getI(0x8CA6, &drawFb); gi.getI(0x8CAA, &readFb); gi.getB(0x0C23, cm);
    const bool sc = gi.isEn(0x0C11), srgb = gi.isEn(0x8DB9);
    InterlockedIncrement(&g_hdr->writes);
    gi.bindFb(0x8CA8, 0); gi.bindFb(0x8CA9, gi.fbo);
    gi.fbTex(0x8CA9, 0x8CE0, 0x0DE1, gi.glTex[i], 0);
    if (sc) gi.dis(0x0C11); if (srgb) gi.dis(0x8DB9); gi.mask(1, 1, 1, 1);
    gi.blit(0, 0, W, H, 0, H, W, 0, 0x4000 /*COLOR*/, 0x2600 /*NEAREST*/);   // (rows turned over: OpenGL's run bottom-up)
    gi.fbTex(0x8CA9, 0x8CE0, 0x0DE1, 0, 0);
    gi.mask(cm[0], cm[1], cm[2], cm[3]); if (sc) gi.en(0x0C11); if (srgb) gi.en(0x8DB9);
    gi.bindFb(0x8CA8, (unsigned)readFb); gi.bindFb(0x8CA9, (unsigned)drawFb);
    gi.unlock(gi.hDev, 1, &gi.obj[i]);
    gi.idx = i; g_api = HK_GL;
    g_hdr->kind = HK_D3D11; g_hdr->w = W; g_hdr->h = H; g_hdr->fmt = DXGI_FORMAT_B8G8R8A8_UNORM; g_hdr->cur = i; g_hdr->qpc = qpc(); g_hdr->winW = W; g_hdr->winH = H;
    if (g_hdr->status != HK_OK) setStatus(HK_OK, "OpenGL");
    InterlockedIncrement(&g_hdr->seq);
}
// leaving: what was made in the game's OpenGL context goes on the game's own thread, at its next frame (the hooks are still
// in for that); a game that shows no frame for a second keeps them (a few MB, freed when it closes) - never released under
// a driver that still has them registered
static std::atomic<bool> g_glCleanup{false}, g_glCleaned{false};
static void glCleanupHere() {
    if (g_glCleaned) return;
    if (gi.rc && gi.cur && gi.cur() == gi.rc) {
        glFree(true);
        if (gi.hDev && gi.close) gi.close(gi.hDev);
        gi.hDev = nullptr;
        if (gi.dev) { gi.dev->Release(); gi.dev = nullptr; }
    } else if (gi.rc) return;                                         // (another context current: next frame)
    g_glCleaned = true;
}
static BOOL WINAPI hkSwap(HDC dc) {                                   // (import table: the real function is called as it is)
    g_inHook++;
    if (g_glCleanup) glCleanupHere();
    if (t_depth++ == 0) captureGL(dc);
    const BOOL r = g_swap(dc);
    t_depth--; g_inHook--;
    return r;
}
static BOOL WINAPI hkWgl(HDC dc) {
    g_inHook++;
    if (g_glCleanup) glCleanupHere();
    if (t_depth++ == 0) captureGL(dc);
    const BOOL r = g_wgl(dc);
    t_depth--; g_inHook--;
    return r;
}
static BOOL swapVia(Patch& pt, Swap_t f, void* self, HDC dc) {      // (patched entry: restored around the call)
    g_inHook++;
    if (g_glCleanup) glCleanupHere();
    if (t_depth++ == 0) captureGL(dc);
    EnterCriticalSection(&g_cs); restore(pt); LeaveCriticalSection(&g_cs);
    const BOOL r = f(dc);
    EnterCriticalSection(&g_cs); if (!g_removing) writeJmp(pt, self); LeaveCriticalSection(&g_cs);
    t_depth--; g_inHook--;
    return r;
}
static BOOL WINAPI hkSwapI(HDC dc) { return swapVia(g_pSwap, g_swap, (void*)hkSwapI, dc); }
static BOOL WINAPI hkWglI(HDC dc) { return swapVia(g_pWgl, g_wgl, (void*)hkWglI, dc); }
// every loaded module's import table entry for target -> hook
static int patchIat(void* target, void* hook) {
    int n = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return 0;
    MODULEENTRY32W me{}; me.dwSize = sizeof me;
    for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me)) {
        uint8_t* b = (uint8_t*)me.hModule;
        if (me.hModule == g_self || ((IMAGE_DOS_HEADER*)b)->e_magic != IMAGE_DOS_SIGNATURE) continue;
        IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(b + ((IMAGE_DOS_HEADER*)b)->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) continue;
        const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!dir.VirtualAddress || !dir.Size) continue;
        for (IMAGE_IMPORT_DESCRIPTOR* d = (IMAGE_IMPORT_DESCRIPTOR*)(b + dir.VirtualAddress); d->Name && d->FirstThunk; d++)
            for (IMAGE_THUNK_DATA* t = (IMAGE_THUNK_DATA*)(b + d->FirstThunk); t->u1.Function; t++)
                if ((void*)(uintptr_t)t->u1.Function == target && g_nIat < 64 && patchPtr((void**)&t->u1.Function, hook)) { g_iat[g_nIat++] = {(void**)&t->u1.Function, target}; n++; }
    }
    CloseHandle(snap);
    return n;
}
static void hookGL() {
    HMODULE ogl = GetModuleHandleW(L"opengl32.dll"); if (!ogl) return;   // (not an OpenGL game)
    HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    void* sw = gdi ? (void*)GetProcAddress(gdi, "SwapBuffers") : nullptr;
    void* wg = (void*)GetProcAddress(ogl, "wglSwapBuffers");
    g_swap = (Swap_t)sw; g_wgl = (Swap_t)wg;
    int n = 0;
    if (sw) n += patchIat(sw, (void*)hkSwap);
    if (wg) n += patchIat(wg, (void*)hkWgl);
    if (n) return;
    auto put = [](Patch& pt, Swap_t& f, void* fn, void* hook) {     // (no module imports them: called through GetProcAddress)
        uint8_t* p = follow((uint8_t*)fn); if (!p) return;
        pt.at = p; memcpy(pt.orig, p, 14); f = (Swap_t)(void*)p;
        EnterCriticalSection(&g_cs); writeJmp(pt, hook); LeaveCriticalSection(&g_cs);
    };
    if (wg) put(g_pWgl, g_wgl, wg, (void*)hkWglI);
    if (sw && follow((uint8_t*)sw) != g_pWgl.at) put(g_pSwap, g_swap, sw, (void*)hkSwapI);
}
static void unhookGL() {
    for (int i = 0; i < g_nIat; i++) if (*g_iat[i].at != g_iat[i].orig) patchPtr(g_iat[i].at, g_iat[i].orig);
    g_nIat = 0;
    EnterCriticalSection(&g_cs); restore(g_pSwap); restore(g_pWgl); LeaveCriticalSection(&g_cs);
}

// ---------------------------------------------------------------- life
static DWORD WINAPI run(void*) {
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq = f.QuadPart;
    wchar_t n[64]; swprintf(n, 64, L"Local\\Clipper48Hook_%lu", GetCurrentProcessId());
    g_hdrMap = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, n);
    g_hdr = g_hdrMap ? (Hook48Hdr*)MapViewOfFile(g_hdrMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Hook48Hdr)) : nullptr;
    if (!g_hdr || g_hdr->magic != HOOK48_MAGIC || g_hdr->ver != HOOK48_VER || InterlockedCompareExchange(&g_hdr->dllAlive, 1, 0) != 0) {
        if (g_hdr) UnmapViewOfFile(g_hdr); if (g_hdrMap) CloseHandle(g_hdrMap);
        FreeLibraryAndExitThread(g_self, 0);
    }
    InitializeCriticalSection(&g_cs); InitializeCriticalSection(&g_cs12);
    hook11(); hookGL();
    if (!g_nvt && !g_nIat && !g_pWgl.at && !g_pSwap.at) setStatus(HK_UNSUPPORTED, "no Direct3D 11 or OpenGL found in the game");
    HANDLE eng = OpenProcess(SYNCHRONIZE, FALSE, g_hdr->enginePid);
    while (!g_hdr->quit && (!eng || WaitForSingleObject(eng, 250) == WAIT_TIMEOUT)) if (!eng) Sleep(250);
    if (eng) CloseHandle(eng);
    // out again: OpenGL's things freed on the game's thread first, then the hooks, then wait for any frame still inside
    // them, then free and unload
    InterlockedExchange(&g_hdr->active, 0);
    if (gi.rc) { g_glCleanup = true; for (int i = 0; i < 100 && !g_glCleaned; i++) Sleep(10); }
    g_removing = true;
    unhook11(); unhookGL();
    Sleep(300);
    for (int i = 0; i < 200 && g_inHook.load() > 0; i++) Sleep(10);
    Sleep(50);
    free11(); EnterCriticalSection(&g_cs12); free12(); if (g_q12) { g_q12->Release(); g_q12 = nullptr; } LeaveCriticalSection(&g_cs12);
    InterlockedExchange(&g_hdr->dllAlive, 0);
    UnmapViewOfFile(g_hdr); CloseHandle(g_hdrMap);
    if (g_inHook.load() > 0) ExitThread(0);                          // (a frame still inside: stays loaded, unhooked - never pulled from under it)
    FreeLibraryAndExitThread(g_self, 0);
    return 0;
}
BOOL WINAPI DllMain(HINSTANCE h, DWORD why, void*) {
    if (why == DLL_PROCESS_ATTACH) {
        g_self = h; DisableThreadLibraryCalls(h);
        HANDLE t = CreateThread(nullptr, 0, run, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
