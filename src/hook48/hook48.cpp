// hook48.dll: Clipper's Game Capture. Loaded into a game the user opted in, it hands the frames a recording needs to Clipper's engine through
// shared GPU textures. Hooks: IDXGISwapChain::Present/Present1 (vtable) and SwapBuffers/wglSwapBuffers (import tables). Everything is undone
// and the DLL unloads itself when the engine says quit or its process ends.
//
// What it costs the game:
//  - a frame the recording doesn't need: a few memory reads and one look at the clock (wantFrame), nothing of the graphics API
//  - a frame it needs: one copy on the graphics card, queued behind the game's own work. The game's thread never waits for the card (no
//    flush-and-wait, no lock shared with Direct3D): a fence says when the picture is finished, and Clipper looks at that on its own time. Where
//    a driver makes sharing a picture a matter of waiting (OpenGL on Intel), a thread of the hook's own does the waiting.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_4.h>
#include <d3d12.h>
#include <atomic>
#include <tlhelp32.h>
#include <type_traits>
#include <new>
#include <stdio.h>
#include <string.h>
#include "../hook48.h"
#include "../capsrc.h"

static HMODULE g_self;
static Hook48Hdr* g_hdr;
static HANDLE g_hdrMap;
static std::atomic<long> g_inHook{0};
static std::atomic<bool> g_removing{false};
static int64_t g_freq;
static SlotPick g_pick; static int64_t g_slot, g_slotT;               // which recorded frame the frame at hand is for
static long g_api;                                    // the API that last delivered a frame: 11, 12, HK_GL_API
enum { HK_GL_API = 2 };
static std::atomic<int64_t> g_glAt{0};                // when OpenGL last showed a frame
static thread_local int t_depth;

static int64_t qpc() { LARGE_INTEGER l; QueryPerformanceCounter(&l); return l.QuadPart; }
static void setStatus(long st, const char* m) {
    if (!g_hdr) return;
    if (m) { strncpy(g_hdr->msg, m, sizeof g_hdr->msg - 1); g_hdr->msg[sizeof g_hdr->msg - 1] = 0; }
    InterlockedExchange(&g_hdr->status, st);
}
static bool wanted() { return g_hdr && g_hdr->active && !g_removing.load(std::memory_order_relaxed); }
// a frame now? One for each frame of the recording, by the recording's own clock. (Asked at every frame the game shows: the clock and a
// little arithmetic. takeFrame: it's really taken.)
static bool wantFrame(int64_t now) { return (g_slot = g_pick.need(now, g_hdr->t0, g_hdr->maxFps ? g_hdr->maxFps : 60, g_freq)) >= 0; }
static void takeFrame(int64_t now) { g_pick.last = g_slot; g_pick.lastT = g_slotT = now; }
// the window in front is the one that's recorded: another window of the game (a launcher, a tool window) isn't
static bool rightWindow(HWND w) {
    const uint32_t want = g_hdr->wnd; if (!want || !w) return true;
    const HWND f = (HWND)(uintptr_t)want; return w == f || IsChild(f, w) || GetAncestor(w, GA_ROOT) == f;
}
// how many textures: enough for the frames on their way, without filling the card's memory at 4K
static int ringFor(UINT w, UINT h) { const uint64_t px = (uint64_t)w * h; return px <= 2560ull * 1600 ? HK_RING : px <= 3840ull * 2160 ? 6 : 4; }
static int g_last;                                                     // the texture used last
// the next texture that nobody reads and whose last picture is finished (done: the fence's value now); -1: none. Its old picture is taken back
// before the look at busy counts: Clipper says busy first and then looks whether the picture is still there, so one of the two always notices the other
static int pickTex(uint64_t done) {
    const int n = g_hdr->ring ? (int)g_hdr->ring : HK_RING;
    const int64_t at = g_hdr->at;
    for (int pass = 0; pass < 2; pass++) for (int k = 1; k <= n; k++) {
        const int i = (g_last + k) % n; Hook48Frame& f = g_hdr->f[i];
        if (f.busy || f.fence > done || (!pass && f.slot >= at)) continue;
        InterlockedExchange64(&f.slot, -1); if (f.busy) continue;
        return i;
    }
    InterlockedIncrement(&g_hdr->missed); return -1;
}
// new textures: their handles, before anything in them is announced
static void announce(const HANDLE* h, int n, UINT w, UINT hgt, DXGI_FORMAT f, bool nt, HANDLE fence, bool flip) {
    for (int k = 0; k < HK_RING; k++) { g_hdr->handle[k] = k < n ? (uint64_t)(uintptr_t)h[k] : 0; g_hdr->f[k].fence = 0; g_hdr->f[k].slot = -1; g_hdr->f[k].busy = 0; }
    g_hdr->ring = n; g_hdr->w = w; g_hdr->h = hgt; g_hdr->fmt = f; g_hdr->nt = nt; g_hdr->flip = flip; g_hdr->fenceHandle = (uint64_t)(uintptr_t)fence; g_hdr->kind = HK_D3D11; g_last = n - 1;
    InterlockedIncrement(&g_hdr->gen);
}
// the picture for recorded frame slot, shown at shownAt, is in texture i (or on its way there: finished when the fence says fence)
static void handOver(int i, uint64_t fence, int64_t slot, int64_t shownAt, HWND win, UINT w, UINT h, const char* how) {
    RECT c{}; if (win && GetClientRect(win, &c)) { g_hdr->winW = c.right; g_hdr->winH = c.bottom; } else { g_hdr->winW = w; g_hdr->winH = h; }
    Hook48Frame& f = g_hdr->f[i]; f.qpc = shownAt; f.fence = fence; MemoryBarrier(); f.slot = slot;
    g_hdr->cur = i; g_hdr->qpc = shownAt; g_last = i;
    if (g_hdr->status != HK_OK || strcmp(g_hdr->msg, how)) setStatus(HK_OK, how);
    InterlockedIncrement(&g_hdr->taken); InterlockedIncrement(&g_hdr->seq);
}
static void spent(int64_t since) { g_hdr->spent += (qpc() - since) * 10000000 / g_freq; }   // (what a taken frame cost the game's thread)
// a fence of Direct3D 11's that Clipper can look at (Windows 10 1703 and newer)
struct Fence11 {
    ID3D11Fence* f = nullptr; ID3D11DeviceContext4* c = nullptr; HANDLE h = nullptr; uint64_t v = 0;
    void make(ID3D11Device* d, ID3D11DeviceContext* x) {
        drop(); ID3D11Device5* d5 = nullptr;
        if (SUCCEEDED(d->QueryInterface(__uuidof(ID3D11Device5), (void**)&d5)) && SUCCEEDED(x->QueryInterface(__uuidof(ID3D11DeviceContext4), (void**)&c)) &&
            SUCCEEDED(d5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, __uuidof(ID3D11Fence), (void**)&f)) && FAILED(f->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &h))) h = nullptr;
        if (d5) d5->Release();
        if (!h) drop();
    }
    uint64_t done() const { return f ? f->GetCompletedValue() : 0; }
    uint64_t mark() { if (!f) return 0; ++v; if (FAILED(c->Signal(f, v))) { drop(); return 0; } return v; }
    void drop() { if (h) CloseHandle(h); if (c) c->Release(); if (f) f->Release(); h = nullptr; c = nullptr; f = nullptr; v = 0; }
};

// ---------------------------------------------------------------- Direct3D 11
typedef HRESULT(STDMETHODCALLTYPE* Present_t)(IDXGISwapChain*, UINT, UINT);
typedef HRESULT(STDMETHODCALLTYPE* Present1_t)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
static ID3D11Device* g_dev; static ID3D11Texture2D* g_sh[HK_RING]; static UINT g_shW, g_shH; static DXGI_FORMAT g_shF; static int g_shN;
static ID3D11Texture2D* g_msaa; static Fence11 g_f11;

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
    g_f11.drop();
    if (g_dev) { g_dev->Release(); g_dev = nullptr; }
    g_shW = g_shH = 0;
}
// ---------------------------------------------------------------- Direct3D 12
// The game's own back buffer is copied by a short command list of our own on the game's queue, right before its Present: two barriers and a
// copy. The queue is the one the game's swap chain presents on, seen in ExecuteCommandLists: Present itself submits to it, so what's seen
// during a Present is certain; until then, the last direct queue the game used.
static bool g_qSure;
// (structs come back through a pointer that this compiler would pass in the wrong place: called by hand)
static void descOf(ID3D12Resource* r, D3D12_RESOURCE_DESC& d) { ((D3D12_RESOURCE_DESC*(STDMETHODCALLTYPE*)(ID3D12Resource*, D3D12_RESOURCE_DESC*))(*(void***)r)[10])(r, &d); }
static void descOf(ID3D12CommandQueue* q, D3D12_COMMAND_QUEUE_DESC& d) { ((D3D12_COMMAND_QUEUE_DESC*(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, D3D12_COMMAND_QUEUE_DESC*))(*(void***)q)[18])(q, &d); }
struct Native12 {
    ID3D12Device* dev = nullptr; ID3D12Resource* tex[HK_RING]{}; ID3D12CommandAllocator* al[HK_RING]{}; ID3D12GraphicsCommandList* cl = nullptr; ID3D12Fence* fence = nullptr;
    HANDLE th[HK_RING]{}, fh = nullptr; uint64_t v = 0; UINT w = 0, h = 0, badW = 0, badH = 0; DXGI_FORMAT f = DXGI_FORMAT_UNKNOWN;
    void drop() {
        if (fence && fence->GetCompletedValue() < v) {                 // (still on their way: only when the hook leaves, on its own thread)
            if (HANDLE e = CreateEventW(nullptr, FALSE, FALSE, nullptr)) { if (SUCCEEDED(fence->SetEventOnCompletion(v, e))) WaitForSingleObject(e, 500); CloseHandle(e); }
        }
        for (int i = 0; i < HK_RING; i++) { if (th[i]) CloseHandle(th[i]); if (tex[i]) tex[i]->Release(); if (al[i]) al[i]->Release(); th[i] = nullptr; tex[i] = nullptr; al[i] = nullptr; }
        if (fh) CloseHandle(fh); if (cl) cl->Release(); if (fence) fence->Release(); if (dev) dev->Release();
        fh = nullptr; cl = nullptr; fence = nullptr; dev = nullptr; v = 0; w = h = 0;
    }
    bool make(ID3D12Device* d, UINT W, UINT H, DXGI_FORMAT F) {
        drop(); dev = d; dev->AddRef(); const int n = ringFor(W, H);
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{}; rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; rd.Width = W; rd.Height = H; rd.DepthOrArraySize = 1; rd.MipLevels = 1; rd.Format = F; rd.SampleDesc.Count = 1;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;   // (what Direct3D 11 asks of a texture it opens)
        bool ok = SUCCEEDED(dev->CreateFence(0, D3D12_FENCE_FLAG_SHARED, __uuidof(ID3D12Fence), (void**)&fence)) && SUCCEEDED(dev->CreateSharedHandle(fence, nullptr, GENERIC_ALL, nullptr, &fh));
        for (int i = 0; ok && i < n; i++)
            ok = SUCCEEDED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_SHARED, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, __uuidof(ID3D12Resource), (void**)&tex[i])) &&
                 SUCCEEDED(dev->CreateSharedHandle(tex[i], nullptr, GENERIC_ALL, nullptr, &th[i])) &&
                 SUCCEEDED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&al[i]));
        ok = ok && SUCCEEDED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, al[0], nullptr, __uuidof(ID3D12GraphicsCommandList), (void**)&cl)) && SUCCEEDED(cl->Close());
        if (!ok) { drop(); return false; }
        w = W; h = H; f = F; announce(th, n, W, H, F, true, fh, false); return true;
    }
};
static Native12 n12, old12[3];
// The set in use makes way for another (a new size, a new device) without a wait: the game's graphics card may still be copying into it, so it's let go of once it has finished.
// false: three are waiting for that already (tried again at the next frame)
static void sweep12() { for (auto& o : old12) if (o.dev && (!o.fence || o.fence->GetCompletedValue() >= o.v)) o.drop(); }
static bool retire12() {
    sweep12(); if (!n12.dev || !n12.fence || n12.fence->GetCompletedValue() >= n12.v) { n12.drop(); return true; }
    for (auto& o : old12) if (!o.dev) { o = n12; n12 = Native12{}; return true; }
    return false;
}
static ID3D12CommandQueue* volatile g_q12;
static CRITICAL_SECTION g_cs12;
typedef void(STDMETHODCALLTYPE* Exec_t)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*); static Exec_t g_oExec;
static bool capture12(IDXGISwapChain* sc, HWND win, int64_t now) {  // (false: this isn't Direct3D 12)
    ID3D12Device* d12 = nullptr; IDXGISwapChain3* sc3 = nullptr; ID3D12Resource* bb = nullptr;
    if (FAILED(sc->GetDevice(__uuidof(ID3D12Device), (void**)&d12)) || !d12) return false;
    EnterCriticalSection(&g_cs12); sweep12();
    ID3D12CommandQueue* q = g_q12;
    if (q && d12 != n12.dev) {                                         // (the game made its device again: the queue seen before belongs to the old one)
        ID3D12Device* qd = nullptr;
        if (FAILED(q->GetDevice(__uuidof(ID3D12Device), (void**)&qd)) || qd != d12) {
            if (!retire12()) { if (qd) qd->Release(); LeaveCriticalSection(&g_cs12); d12->Release(); return true; }
            g_q12 = nullptr; g_qSure = false; q->Release(); q = nullptr;
        }
        if (qd) qd->Release();
    }
    if (!q || !g_oExec) { if (g_hdr->status != HK_OK) setStatus(HK_WAIT, "waiting for the game's Direct3D 12 queue"); }
    else if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&sc3)) && SUCCEEDED(sc3->GetBuffer(sc3->GetCurrentBackBufferIndex(), __uuidof(ID3D12Resource), (void**)&bb)) && bb) {
        D3D12_RESOURCE_DESC d{}; descOf(bb, d); const DXGI_FORMAT f = plain(d.Format); const UINT W = (UINT)d.Width, H = d.Height; bool ready = false;
        if (f == DXGI_FORMAT_UNKNOWN || d.SampleDesc.Count > 1) setStatus(HK_UNSUPPORTED, "the game's picture format isn't supported");
        else if (n12.dev == d12 && n12.w == W && n12.h == H && n12.f == f) ready = true;
        else if (n12.badW == W && n12.badH == H) {}                     // (not tried again and again)
        else if (!retire12()) {}
        else if (!(ready = n12.make(d12, W, H, f))) { n12.badW = W; n12.badH = H; setStatus(HK_ERROR, "couldn't make the shared picture (Direct3D 12)"); }
        else n12.badW = n12.badH = 0;
        const int i = ready ? pickTex(n12.fence->GetCompletedValue()) : -1;
        if (i >= 0 && SUCCEEDED(n12.al[i]->Reset()) && SUCCEEDED(n12.cl->Reset(n12.al[i], nullptr))) {
            D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition.pResource = bb; b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT; b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE; n12.cl->ResourceBarrier(1, &b);
            D3D12_TEXTURE_COPY_LOCATION to{}, from{}; to.pResource = n12.tex[i]; from.pResource = bb;   // (both: subresource 0)
            n12.cl->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE; b.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT; n12.cl->ResourceBarrier(1, &b);
            if (SUCCEEDED(n12.cl->Close())) {
                InterlockedIncrement(&g_hdr->writes);
                ID3D12CommandList* l = n12.cl; g_oExec(q, 1, &l);
                if (SUCCEEDED(q->Signal(n12.fence, ++n12.v))) { g_api = 12; handOver(i, n12.v, g_slot, now, win, W, H, "Direct3D 12"); spent(now); }
            }
        }
    }
    if (bb) bb->Release(); if (sc3) sc3->Release();
    LeaveCriticalSection(&g_cs12);
    d12->Release();
    return true;
}
static void capture11(IDXGISwapChain* sc) {
    if (!wanted()) return;
    // (an OpenGL game whose driver shows its frames through a swap chain of its own: they're taken at SwapBuffers - taken here too, the two
    //  ways handed over turn about, each with textures of its own, and the picture stood still)
    const int64_t now = qpc(), gl = g_glAt.load(std::memory_order_relaxed); if ((gl && now - gl < 2 * g_freq) || !wantFrame(now)) return;
    DXGI_SWAP_CHAIN_DESC sd{}; if (FAILED(sc->GetDesc(&sd))) sd.OutputWindow = nullptr;
    if (!rightWindow(sd.OutputWindow)) return;
    takeFrame(now);
    ID3D11Device* dev = nullptr;
    if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), (void**)&dev)) || !dev) {
        if (capture12(sc, sd.OutputWindow, now)) return;               // Direct3D 12 (Minecraft Bedrock and most new games)
        if (g_api != HK_GL_API && g_api != 12) setStatus(HK_UNSUPPORTED, "this game draws with Direct3D 10 or Vulkan - Game Capture handles Direct3D 11 and 12 and OpenGL");
        return;
    }
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb)) || !bb) { dev->Release(); return; }
    D3D11_TEXTURE2D_DESC d; bb->GetDesc(&d);
    const DXGI_FORMAT f = plain(d.Format);
    if (f == DXGI_FORMAT_UNKNOWN) { setStatus(HK_UNSUPPORTED, "the game's picture format isn't supported"); bb->Release(); dev->Release(); return; }
    ID3D11DeviceContext* ctx = nullptr; dev->GetImmediateContext(&ctx);
    if (dev != g_dev || d.Width != g_shW || d.Height != g_shH || f != g_shF || (d.SampleDesc.Count > 1) != (g_msaa != nullptr)) {
        free11(); g_dev = dev; g_dev->AddRef(); g_f11.make(dev, ctx);
        g_shN = ringFor(d.Width, d.Height);
        D3D11_TEXTURE2D_DESC t{}; t.Width = d.Width; t.Height = d.Height; t.MipLevels = 1; t.ArraySize = 1; t.Format = f; t.SampleDesc.Count = 1;
        t.Usage = D3D11_USAGE_DEFAULT; t.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET; t.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
        bool ok = g_f11.f != nullptr;
        for (int i = 0; i < g_shN; i++) ok = ok && SUCCEEDED(dev->CreateTexture2D(&t, nullptr, &g_sh[i]));
        if (ok && d.SampleDesc.Count > 1) { t.MiscFlags = 0; t.Format = d.Format; t.BindFlags = 0; ok = SUCCEEDED(dev->CreateTexture2D(&t, nullptr, &g_msaa)); }
        HANDLE h[HK_RING]{};
        for (int i = 0; ok && i < g_shN; i++) {
            IDXGIResource* r = nullptr;
            ok = SUCCEEDED(g_sh[i]->QueryInterface(__uuidof(IDXGIResource), (void**)&r)) && SUCCEEDED(r->GetSharedHandle(&h[i]));
            if (r) r->Release();
        }
        if (!ok) { free11(); setStatus(HK_ERROR, "couldn't make the shared picture (Direct3D 11; it takes Windows 10 1703 or newer)"); ctx->Release(); bb->Release(); dev->Release(); return; }
        g_shW = d.Width; g_shH = d.Height; g_shF = f;
        announce(h, g_shN, g_shW, g_shH, f, false, g_f11.h, false);
    }
    const int i = pickTex(g_f11.done());
    if (i >= 0) {
        InterlockedIncrement(&g_hdr->writes);
        if (g_msaa) { ctx->ResolveSubresource(g_msaa, 0, bb, 0, f); ctx->CopyResource(g_sh[i], g_msaa); }
        else ctx->CopyResource(g_sh[i], bb);
        if (const uint64_t v = g_f11.mark()) { g_api = 11; handOver(i, v, g_slot, now, sd.OutputWindow, g_shW, g_shH, "Direct3D 11"); spent(now); }   // (no Flush: the game's Present right after submits both)
        else free11();                                                 // (its device is going: everything is made again with the next one)
    }
    ctx->Release(); bb->Release(); dev->Release();
}
// the swap chain classes' tables (Direct3D 11's and Direct3D 12's may differ): each entry's original, by table
struct VT { void** vt; Present_t p; Present1_t p1; };
static VT g_vts[2]; static int g_nvt;
static void** g_qvt;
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
// the queue the game presents on (see Native12): a queue is looked at once, then only recognised
static void STDMETHODCALLTYPE hkExec(ID3D12CommandQueue* q, UINT n, ID3D12CommandList* const* l) {
    g_inHook++;
    if (wanted() && (t_depth ? q != g_q12 || !g_qSure : !g_qSure && q != g_q12)) {
        D3D12_COMMAND_QUEUE_DESC d{}; descOf(q, d);
        if (d.Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            EnterCriticalSection(&g_cs12);                             // (never while a frame is being taken with the queue seen before)
            if (q != g_q12) { q->AddRef(); if (g_q12) g_q12->Release(); g_q12 = q; }
            if (t_depth) g_qSure = true;
            LeaveCriticalSection(&g_cs12);
        }
    }
    g_oExec(q, n, l);
    g_inHook--;
}
static bool patchPtr(void** at, void* v) {
    DWORD old; if (!VirtualProtect(at, sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return false;
    *at = v; VirtualProtect(at, sizeof(void*), old, &old); return true;
}
static LRESULT CALLBACK dummyProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }
static void hookTable(IDXGISwapChain* sc) {                          // Present and Present1 of this class
    void** v = *(void***)sc;
    for (int i = 0; i < g_nvt; i++) if (g_vts[i].vt == v) return;
    if (g_nvt >= 2) return;
    VT t{}; t.vt = v; t.p = (Present_t)v[8];
    IDXGISwapChain1* s1 = nullptr;
    if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain1), (void**)&s1))) { t.p1 = (Present1_t)v[22]; s1->Release(); }
    g_vts[g_nvt++] = t;
    patchPtr(&v[8], (void*)hkPresent);
    if (t.p1) patchPtr(&v[22], (void*)hkPresent1);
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
        if (t.p1 && t.vt[22] == (void*)hkPresent1) patchPtr(&t.vt[22], (void*)t.p1);
    }
    if (g_qvt && g_qvt[10] == (void*)hkExec) patchPtr(&g_qvt[10], (void*)g_oExec);
}

// ---------------------------------------------------------------- OpenGL
// Two routes to the same end - the game's thread queues one copy and goes on -, chosen by what the driver can do and tried out before they're used:
//  1. Direct. The shared textures are Direct3D 11's, opened once in the game's OpenGL (EXT_memory_object_win32), and a fence both know
//     (EXT_semaphore_win32) says when a copy is finished. A frame taken: one copy, one signal. (NVIDIA, AMD)
//  2. Helped. Intel's OpenGL for Windows can't open Direct3D's textures that way, only through WGL_NV_DX_interop2 - whose lock and unlock let
//     the calling thread stand until the card has caught up, at every frame: a game at 2500 a second fell to 1000. So the game's thread copies into a
//     plain texture of its own OpenGL and leaves a sync behind it; a thread of the hook's, with an OpenGL context that shares those textures, waits for that
//     sync, takes the picture over to Direct3D and hands it on. Lock, unlock and every wait happen there.
// Nothing of the game's state is left changed. Neither route: Game Capture says so and Clipper captures the game's window instead.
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
// OpenGL's functions, as this context's driver has them
typedef void* GlSync;
struct Glf {
    HGLRC(WINAPI* cur)(); PROC(WINAPI* getProc)(const char*); BOOL(WINAPI* make)(HDC, HGLRC); BOOL(WINAPI* drop)(HGLRC);
    void(WINAPI* genTex)(int, unsigned*); void(WINAPI* delTex)(int, const unsigned*); void(WINAPI* bindTex)(unsigned, unsigned); void(WINAPI* texImg)(unsigned, int, int, int, int, int, unsigned, unsigned, const void*); void(WINAPI* texPar)(unsigned, unsigned, int);
    void(WINAPI* getI)(unsigned, int*); unsigned char(WINAPI* isEn)(unsigned); void(WINAPI* en)(unsigned); void(WINAPI* dis)(unsigned); unsigned(WINAPI* err)(); void(WINAPI* finish)(); void(WINAPI* readBuf)(unsigned);
    void(WINAPI* clearCol)(float, float, float, float); void(WINAPI* clear)(unsigned); const unsigned char*(WINAPI* getStr)(unsigned);
    void(WINAPI* genFb)(int, unsigned*); void(WINAPI* delFb)(int, const unsigned*); void(WINAPI* bindFb)(unsigned, unsigned); void(WINAPI* fbTex)(unsigned, unsigned, unsigned, unsigned, int); unsigned(WINAPI* fbState)(unsigned);
    void(WINAPI* blit)(int, int, int, int, int, int, int, int, unsigned, unsigned); void(WINAPI* attI)(unsigned, unsigned, unsigned, int*); void(WINAPI* copyTex)(unsigned, int, int, int, int, int, int, int);
    GlSync(WINAPI* sync)(unsigned, unsigned); unsigned(WINAPI* wait)(GlSync, unsigned, uint64_t); void(WINAPI* delSync)(GlSync); HGLRC(WINAPI* create)(HDC, HGLRC, const int*);
    // the direct route's
    void(WINAPI* mkTex)(unsigned, int, unsigned*); void(WINAPI* genMem)(int, unsigned*); void(WINAPI* delMem)(int, const unsigned*); void(WINAPI* memI)(unsigned, unsigned, const int*); void(WINAPI* impMem)(unsigned, uint64_t, unsigned, void*);
    void(WINAPI* store)(unsigned, int, unsigned, int, int, unsigned, uint64_t); void(WINAPI* genSem)(int, unsigned*); void(WINAPI* delSem)(int, const unsigned*); void(WINAPI* impSem)(unsigned, unsigned, void*); void(WINAPI* semVal)(unsigned, unsigned, const uint64_t*);
    void(WINAPI* signal)(unsigned, unsigned, const unsigned*, unsigned, const unsigned*, const unsigned*); void(WINAPI* clearTex)(unsigned, int, unsigned, unsigned, const void*); void(WINAPI* getUb)(unsigned, unsigned char*);
    // the helped one's
    HANDLE(WINAPI* open)(void*); BOOL(WINAPI* close)(HANDLE); HANDLE(WINAPI* reg)(HANDLE, void*, unsigned, unsigned, unsigned); BOOL(WINAPI* unreg)(HANDLE, HANDLE); BOOL(WINAPI* lock)(HANDLE, int, HANDLE*); BOOL(WINAPI* unlock)(HANDLE, int, HANDLE*);
    bool base(HMODULE m) {                                            // what opengl32.dll itself exports
        bool all = true; auto of = [&](auto& f, const char* n) { f = (std::remove_reference_t<decltype(f)>)(void*)GetProcAddress(m, n); all = all && f; };
        of(cur, "wglGetCurrentContext"); of(getProc, "wglGetProcAddress"); of(make, "wglMakeCurrent"); of(drop, "wglDeleteContext"); of(genTex, "glGenTextures"); of(delTex, "glDeleteTextures"); of(bindTex, "glBindTexture"); of(texImg, "glTexImage2D"); of(texPar, "glTexParameteri");
        of(getI, "glGetIntegerv"); of(isEn, "glIsEnabled"); of(en, "glEnable"); of(dis, "glDisable"); of(err, "glGetError"); of(finish, "glFinish"); of(readBuf, "glReadBuffer"); of(clearCol, "glClearColor"); of(clear, "glClear"); of(getStr, "glGetString");
        return all;
    }
    void more() {                                                     // what the driver of the current context has beyond that
        auto of = [&](auto& f, const char* n) { f = (std::remove_reference_t<decltype(f)>)(void*)getProc(n); if ((uintptr_t)f < 4 || (intptr_t)f == -1) f = nullptr; };   // (1, 2, 3 and -1: some drivers' way to say no)
        of(genFb, "glGenFramebuffers"); of(delFb, "glDeleteFramebuffers"); of(bindFb, "glBindFramebuffer"); of(fbTex, "glFramebufferTexture2D"); of(fbState, "glCheckFramebufferStatus"); of(blit, "glBlitFramebuffer"); of(attI, "glGetFramebufferAttachmentParameteriv");
        of(copyTex, "glCopyTextureSubImage2D"); of(sync, "glFenceSync"); of(wait, "glClientWaitSync"); of(delSync, "glDeleteSync"); of(create, "wglCreateContextAttribsARB");
        of(mkTex, "glCreateTextures"); of(genMem, "glCreateMemoryObjectsEXT"); of(delMem, "glDeleteMemoryObjectsEXT"); of(memI, "glMemoryObjectParameterivEXT"); of(impMem, "glImportMemoryWin32HandleEXT"); of(store, "glTextureStorageMem2DEXT");
        of(genSem, "glGenSemaphoresEXT"); of(delSem, "glDeleteSemaphoresEXT"); of(impSem, "glImportSemaphoreWin32HandleEXT"); of(semVal, "glSemaphoreParameterui64vEXT"); of(signal, "glSignalSemaphoreEXT"); of(clearTex, "glClearTexImage"); of(getUb, "glGetUnsignedBytevEXT");
        of(open, "wglDXOpenDeviceNV"); of(close, "wglDXCloseDeviceNV"); of(reg, "wglDXRegisterObjectNV"); of(unreg, "wglDXUnregisterObjectNV"); of(lock, "wglDXLockObjectsNV"); of(unlock, "wglDXUnlockObjectsNV");
    }
    bool canBlit() const { return bindFb && genFb && delFb && fbTex && blit; }
    bool canGrab() const { return bindFb && (copyTex || canBlit()); }
    bool canDirect() const { return mkTex && genMem && delMem && impMem && store && genSem && delSem && impSem && semVal && signal && clearTex && copyTex; }
    bool canHelp() const { return create && sync && wait && delSync && canBlit() && fbState && open && close && reg && unreg && lock && unlock; }
    void clearErr() const { for (int i = 0; i < 16 && err(); i++) {} }
};
// a Direct3D 11 device on the graphics card this OpenGL runs on (a laptop has two): by the card's own number where the driver tells it, else by its maker
static bool deviceFor(const Glf& f, ID3D11Device** dev, ID3D11DeviceContext** ctx) {
    IDXGIAdapter1* ad = nullptr; unsigned char id[8]{}; UINT maker = 0;
    if (f.getUb) { f.getUb(0x9599 /*DEVICE_LUID*/, id); if (f.err()) { memset(id, 0, 8); f.clearErr(); } }
    LUID none{}; const bool luid = memcmp(id, &none, 8) != 0;
    if (const char* v = luid ? nullptr : (const char*)f.getStr(0x1F00 /*VENDOR*/)) maker = strstr(v, "Intel") ? 0x8086 : strstr(v, "NVIDIA") ? 0x10DE : strstr(v, "ATI") || strstr(v, "AMD") ? 0x1002 : 0;
    typedef HRESULT(WINAPI * Fac_t)(REFIID, void**); HMODULE dx = LoadLibraryW(L"dxgi.dll"); Fac_t mk = dx ? (Fac_t)(void*)GetProcAddress(dx, "CreateDXGIFactory1") : nullptr; IDXGIFactory1* fac = nullptr;
    if ((luid || maker) && mk && SUCCEEDED(mk(__uuidof(IDXGIFactory1), (void**)&fac))) {
        for (UINT i = 0; fac->EnumAdapters1(i, &ad) == S_OK; i++) { DXGI_ADAPTER_DESC1 d{}; if (SUCCEEDED(ad->GetDesc1(&d)) && (luid ? !memcmp(&d.AdapterLuid, id, 8) : d.VendorId == maker)) break; ad->Release(); ad = nullptr; }
        fac->Release();
    }
    typedef HRESULT(WINAPI * Dev_t)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
    HMODULE d = LoadLibraryW(L"d3d11.dll"); Dev_t md = d ? (Dev_t)(void*)GetProcAddress(d, "D3D11CreateDevice") : nullptr;
    const bool ok = md && SUCCEEDED(md(ad, ad ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, dev, nullptr, ctx));
    if (ad) ad->Release();
    return ok;
}
static bool sharedTextures(ID3D11Device* dev, int n, int W, int H, DXGI_FORMAT f, ID3D11Texture2D** tex, HANDLE* sh) {
    D3D11_TEXTURE2D_DESC t{}; t.Width = W; t.Height = H; t.MipLevels = 1; t.ArraySize = 1; t.Format = f; t.SampleDesc.Count = 1;
    t.Usage = D3D11_USAGE_DEFAULT; t.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET; t.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
    for (int i = 0; i < n; i++) {
        IDXGIResource* r = nullptr;
        const bool ok = SUCCEEDED(dev->CreateTexture2D(&t, nullptr, &tex[i])) && SUCCEEDED(tex[i]->QueryInterface(__uuidof(IDXGIResource), (void**)&r)) && SUCCEEDED(r->GetSharedHandle(&sh[i]));
        if (r) r->Release();
        if (!ok) return false;
    }
    return true;
}
// does Direct3D see this colour (four bytes, as they lie in the texture) at both ends of the picture? st: a 2 x 1 texture to read from, made on the way
static bool seenBy(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D** st, ID3D11Texture2D* tex, int W, int H, DXGI_FORMAT f, const uint8_t* c) {
    D3D11_TEXTURE2D_DESC t{}; t.Width = 2; t.Height = 1; t.MipLevels = 1; t.ArraySize = 1; t.Format = f; t.SampleDesc.Count = 1; t.Usage = D3D11_USAGE_STAGING; t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (!*st && FAILED(dev->CreateTexture2D(&t, nullptr, st))) return false;
    const D3D11_BOX a{0, 0, 0, 1, 1, 1}, z{(UINT)W - 1, (UINT)H - 1, 0, (UINT)W, (UINT)H, 1};
    ctx->CopySubresourceRegion(*st, 0, 0, 0, 0, tex, 0, &a); ctx->CopySubresourceRegion(*st, 0, 1, 0, 0, tex, 0, &z);
    D3D11_MAPPED_SUBRESOURCE m{}; if (FAILED(ctx->Map(*st, 0, D3D11_MAP_READ, 0, &m))) return false;
    bool ok = true; for (int k = 0; k < 8; k++) { const int d = ((const uint8_t*)m.pData)[k] - c[k & 3]; if (d > 1 || d < -1) ok = false; }
    ctx->Unmap(*st, 0); return ok;
}

// ---- the helped route's thread
enum { HELP_N = 4 };                                                  // pictures on their way from the game's thread
static std::atomic<int> g_helpers{0};
struct Helper {
    Glf f{}; HGLRC rc = nullptr; int pf = 0; HANDLE ev = nullptr;
    // the game's thread asks for a picture size by a new number; only once ready says that number are the textures its to use. (A number, not the size: two
    // changes one after the other may end at the size it was)
    std::atomic<int> askW{0}, askH{0}, ask{0}, ready{0}; std::atomic<bool> quit{false}, failed{false};
    unsigned t[HELP_N]{}; std::atomic<int> full[HELP_N]{};            // 0: the game's thread may copy into it
    struct Job { GlSync s; int64_t slot, at; HWND win; int t, ask; } job[HELP_N]{};   // (never more than there are textures)
    std::atomic<unsigned> put{0}, got{0};
    // ---- the helper's own
    ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; ID3D11Texture2D *tex[HK_RING]{}, *st = nullptr; HANDLE hDev = nullptr, obj[HK_RING]{}; unsigned g[HK_RING]{}, fb[2]{}; Fence11 fence; int W = 0, H = 0, n = 0, bad = 0; int64_t badAt = 0;
    bool waitFor(GlSync s, DWORD ms, bool flush) {                    // (the thread's own waiting: as long as it takes, in pieces)
        bool ok = false; for (DWORD w = 0; !ok && w < ms && !quit; w += 50) { const unsigned r = f.wait(s, flush ? 1 : 0, 50000000ull); ok = r == 0x911A /*ALREADY_SIGNALED*/ || r == 0x911C /*CONDITION_SATISFIED*/; if (r == 0x911D /*WAIT_FAILED*/) break; }
        f.delSync(s); return ok;
    }
    void dropJobs() { while (got != put) { Job& j = job[got % HELP_N]; f.delSync(j.s); full[j.t] = 0; got++; } }
    void freeTextures() {
        for (int i = 0; i < HK_RING; i++) { if (obj[i]) f.unreg(hDev, obj[i]); if (g[i]) f.delTex(1, &g[i]); if (tex[i]) tex[i]->Release(); obj[i] = nullptr; g[i] = 0; tex[i] = nullptr; }
        for (auto& x : t) { if (x) f.delTex(1, &x); x = 0; }
        fence.drop(); W = H = 0;
    }
    // the picture in t (bottom row first) into the shared texture i, the right way up; on return it is finished
    bool over(unsigned from, int i) {
        if (!f.lock(hDev, 1, &obj[i])) return false;
        f.bindFb(0x8CA8, fb[0]); f.fbTex(0x8CA8, 0x8CE0, 0x0DE1, from, 0); f.bindFb(0x8CA9, fb[1]); f.fbTex(0x8CA9, 0x8CE0, 0x0DE1, g[i], 0);
        bool ok = f.fbState(0x8CA9) == 0x8CD5 /*COMPLETE*/ && f.fbState(0x8CA8) == 0x8CD5;
        if (ok) { f.blit(0, 0, W, H, 0, H, W, 0, 0x4000 /*COLOR*/, 0x2600 /*NEAREST*/); ok = waitFor(f.sync(0x9117 /*GPU_COMMANDS_COMPLETE*/, 0), 1000, true); }
        f.fbTex(0x8CA9, 0x8CE0, 0x0DE1, 0, 0); f.fbTex(0x8CA8, 0x8CE0, 0x0DE1, 0, 0);
        return f.unlock(hDev, 1, &obj[i]) && ok;
    }
    bool build(int w, int h) {
        freeTextures(); if (!dev && !deviceFor(f, &dev, &ctx)) return false;
        if (!hDev && !(hDev = f.open(dev))) return false;
        f.clearErr(); if (!fb[0]) f.genFb(2, fb); W = w; H = h; n = ringFor(w, h); HANDLE sh[HK_RING]{}; fence.make(dev, ctx);
        if (!fence.f || !sharedTextures(dev, n, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, tex, sh)) return false;
        for (int i = 0; i < n; i++) { f.genTex(1, &g[i]); if (!(obj[i] = f.reg(hDev, tex[i], g[i], 0x0DE1 /*TEXTURE_2D*/, 0x0002 /*WRITE_DISCARD*/))) return false; }
        f.genTex(HELP_N, t); for (unsigned x : t) { f.bindTex(0x0DE1, x); f.texImg(0x0DE1, 0, 0x8058 /*RGBA8*/, w, h, 0, 0x1908 /*RGBA*/, 0x1401 /*UNSIGNED_BYTE*/, nullptr); f.texPar(0x0DE1, 0x2801 /*MIN_FILTER*/, 0x2600); f.texPar(0x0DE1, 0x2800 /*MAG_FILTER*/, 0x2600); } f.bindTex(0x0DE1, 0);
        // tried out: another colour through each of the textures, all the way to Direct3D
        bool ok = !f.err();
        for (int i = 0; ok && i < n; i++) {
            const int r = 20 + 25 * i, gr = 200 - 20 * i, b = 90 + 11 * i; const uint8_t c[4] = {(uint8_t)b, (uint8_t)gr, (uint8_t)r, 255};
            f.bindFb(0x8CA9, fb[0]); f.fbTex(0x8CA9, 0x8CE0, 0x0DE1, t[i % HELP_N], 0); f.clearCol(r / 255.f, gr / 255.f, b / 255.f, 1.f); f.clear(0x4000); f.fbTex(0x8CA9, 0x8CE0, 0x0DE1, 0, 0);
            ok = over(t[i % HELP_N], i) && seenBy(dev, ctx, &st, tex[i], w, h, DXGI_FORMAT_B8G8R8A8_UNORM, c) && !f.err();
        }
        f.bindFb(0x8D40, 0); f.finish();                              // (what one context makes, another sees once it's finished)
        if (ok) announce(sh, n, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, false, fence.h, false);
        return ok;
    }
    void handOn(const Job& j) {
        if (!fence.f) { f.delSync(j.s); failed = true; return; }      // (its device is gone)
        if (!waitFor(j.s, 1000, false)) return;                       // (sent off with the game's own swap)
        const int i = pickTex(fence.done()); if (i < 0) return;
        InterlockedIncrement(&g_hdr->writes);
        const uint64_t v = over(t[j.t], i) ? fence.mark() : 0; if (!v) { if (!bad++) badAt = qpc(); if (bad > 5 && qpc() - badAt > g_freq / 2) failed = true; return; }   // (half a second of nothing but failures: it has stopped working)
        ctx->Flush(); bad = 0; handOver(i, v, j.slot, j.at, j.win, W, H, "OpenGL (helper thread)");
    }
    void rest() { MsgWaitForMultipleObjects(1, &ev, FALSE, INFINITE, QS_ALLINPUT); MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); } }   // (a window that doesn't answer holds up whoever writes to all of them)
    void run() {
        WNDCLASSW wc{}; wc.style = CS_OWNDC; wc.lpfnWndProc = dummyProc; wc.hInstance = g_self; wc.lpszClassName = L"Clipper48HookHelper"; RegisterClassW(&wc);
        HWND w = CreateWindowW(wc.lpszClassName, L"", WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, g_self, nullptr); HDC dc = w ? GetDC(w) : nullptr; PIXELFORMATDESCRIPTOR pd{}; pd.nSize = sizeof pd;
        const bool on = dc && DescribePixelFormat(dc, pf, sizeof pd, &pd) && SetPixelFormat(dc, pf, &pd) && f.make(dc, rc); int have = 0;
        if (!on) failed = true;
        while (on && !quit && !failed) {
            const int a = ask;
            if (a != have) { have = a; dropJobs(); if (!build(askW, askH)) { failed = true; break; } if (ask == a) ready = a; continue; }
            if (got != put) { const Job j = job[got % HELP_N]; if (j.ask == have) handOn(j); else f.delSync(j.s); full[j.t] = 0; got++; continue; }
            rest();
        }
        while (!quit) rest();                                          // (failed: the game's thread lets go of it first)
        if (on) { dropJobs(); freeTextures(); if (fb[0]) f.delFb(2, fb); if (hDev) f.close(hDev); f.make(nullptr, nullptr); }
        f.drop(rc); if (st) st->Release(); if (ctx) ctx->Release(); if (dev) dev->Release(); if (dc) ReleaseDC(w, dc); if (w) DestroyWindow(w); UnregisterClassW(wc.lpszClassName, g_self);
    }
    void stop() { HANDLE e = ev; quit = true; SetEvent(e); CloseHandle(e); }   // (from quit on it clears up after itself and is gone: not to be touched any more)
    static Helper* start(const Glf& f, HDC dc) {                       // on the game's thread, its context current
        const int pf = GetPixelFormat(dc); HMODULE self = nullptr; if (!f.canHelp() || !pf) return nullptr;
        int ma = 0, mi = 0, prof = 0, fl = 0, reset = 0; f.getI(0x821B, &ma); f.getI(0x821C, &mi); f.getI(0x9126 /*CONTEXT_PROFILE_MASK*/, &prof); f.getI(0x821E /*CONTEXT_FLAGS*/, &fl); f.getI(0x8256 /*RESET_NOTIFICATION_STRATEGY*/, &reset); f.clearErr();
        int a[16], n = 0; auto add = [&](int k, int v) { a[n++] = k; a[n++] = v; };   // (as the game's: contexts share only with their like)
        if (ma >= 3) { add(0x2091, ma); add(0x2092, mi); } if (prof) add(0x9126, prof); if (fl & 4) add(0x2094, 4 /*ROBUST_ACCESS*/); if (fl & 8) add(0x31B3 /*OPENGL_NO_ERROR*/, 1); if (reset == 0x8252) add(0x8256, 0x8252 /*LOSE_CONTEXT_ON_RESET*/); a[n] = 0;
        HGLRC c = f.create(dc, f.cur(), a); if (!c) { const int plain = 0; c = f.create(dc, f.cur(), &plain); } f.clearErr(); if (!c) return nullptr;
        Helper* h = (Helper*)HeapAlloc(GetProcessHeap(), 0, sizeof(Helper)); if (!h) { f.drop(c); return nullptr; } new (h) Helper(); h->f = f; h->rc = c; h->pf = pf; h->ev = CreateEventW(nullptr, FALSE, FALSE, nullptr); g_helpers++;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)(void*)&dummyProc, &self);   // (the DLL stays as long as its thread does)
        HANDLE t = h->ev && self ? CreateThread(nullptr, 0, [](void* p) -> DWORD { Helper* h = (Helper*)p; h->run(); HeapFree(GetProcessHeap(), 0, h); g_helpers--; FreeLibraryAndExitThread(g_self, 0); return 0; }, h, 0, nullptr) : nullptr;
        if (!t) { f.drop(c); if (h->ev) CloseHandle(h->ev); if (self) FreeLibrary(self); HeapFree(GetProcessHeap(), 0, h); g_helpers--; return nullptr; }
        SetThreadPriority(t, THREAD_PRIORITY_ABOVE_NORMAL); CloseHandle(t); return h;
    }
};

// ---- the game's thread
static struct GLI {
    Glf f{}; bool based = false; HGLRC rc = nullptr; bool bad = false, noDirect = false, proven = false, ms = false, srgbFb = false; int w = 0, h = 0, n = 0; unsigned fbo = 0;
    ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; ID3D11Texture2D* tex[HK_RING]{}; unsigned glTex[HK_RING]{}, mem[HK_RING]{}, sem = 0; Fence11 fence; Helper* help = nullptr;
    int trying = 0; int64_t tryAt = 0; ID3D11Texture2D* st = nullptr; HANDLE sh[HK_RING]{};   // (the direct route, while it's tried out: 1: its colours are on their way, 2: what Direct3D sees of them is)
} gi;
static void glFree(bool withContext) {                                // withContext: the game's context is current (GL names can go)
    for (int i = 0; i < HK_RING; i++) {
        if (gi.glTex[i] && withContext) gi.f.delTex(1, &gi.glTex[i]);
        if (gi.mem[i] && withContext && gi.f.delMem) gi.f.delMem(1, &gi.mem[i]);
        if (gi.tex[i]) gi.tex[i]->Release();
        gi.glTex[i] = gi.mem[i] = 0; gi.tex[i] = nullptr;
    }
    if (gi.sem && withContext && gi.f.delSem) gi.f.delSem(1, &gi.sem);
    if (gi.st) { gi.st->Release(); gi.st = nullptr; }
    gi.sem = 0; gi.fence.drop(); gi.w = gi.h = 0; gi.trying = 0;
}
static void glDropDevice() { if (gi.ctx) { gi.ctx->Release(); gi.ctx = nullptr; } if (gi.dev) { gi.dev->Release(); gi.dev = nullptr; } }
// the window's picture into a texture of this context's, as it is (bottom row first). A copy from the framebuffer goes by nothing but the framebuffer that's
// bound and the buffer it reads - no clipping, no colour masks -, so that's all there is to look at and to put back; the colours of an sRGB window would come
// out linear while the game has that switched on. A window with several samples a pixel takes a blit, which averages them, and minds the clipping too
static void glGrab(unsigned t, int W, int H) {
    const Glf& f = gi.f; int rd = 0, buf = 0; f.getI(0x8CAA /*READ_FRAMEBUFFER_BINDING*/, &rd); const bool srgb = gi.srgbFb && f.isEn(0x8DB9);
    if (rd) f.bindFb(0x8CA8, 0);
    f.getI(0x0C02 /*READ_BUFFER*/, &buf); const bool other = buf != 0x0405 /*BACK*/ && buf != 0x0402 /*BACK_LEFT*/; if (other) f.readBuf(0x0405);
    if (srgb) f.dis(0x8DB9);
    if (!gi.ms && f.copyTex) f.copyTex(t, 0, 0, 0, 0, 0, W, H);
    else {
        int dr = 0; f.getI(0x8CA6 /*DRAW_FRAMEBUFFER_BINDING*/, &dr); const bool sc = f.isEn(0x0C11 /*SCISSOR_TEST*/); if (!gi.fbo) f.genFb(1, &gi.fbo);
        f.bindFb(0x8CA9, gi.fbo); f.fbTex(0x8CA9, 0x8CE0, 0x0DE1, t, 0); if (sc) f.dis(0x0C11);
        f.blit(0, 0, W, H, 0, 0, W, H, 0x4000, 0x2600);
        if (sc) f.en(0x0C11); f.fbTex(0x8CA9, 0x8CE0, 0x0DE1, 0, 0); f.bindFb(0x8CA9, (unsigned)dr);
    }
    if (srgb) f.en(0x8DB9); if (other) f.readBuf((unsigned)buf); if (rd) f.bindFb(0x8CA8, (unsigned)rd);
}
// what the window's own framebuffer is like (several samples a pixel, sRGB)
static void glLook() {
    const Glf& f = gi.f; int rd = 0, dr = 0, ms = 0, enc = 0; f.getI(0x8CAA, &rd); f.getI(0x8CA6, &dr); if (rd) f.bindFb(0x8CA8, 0); if (dr) f.bindFb(0x8CA9, 0);
    f.getI(0x80A8 /*SAMPLE_BUFFERS*/, &ms); f.clearErr(); if (f.attI) { f.attI(0x8CA8, 0x0402 /*BACK_LEFT*/, 0x8210 /*COLOR_ENCODING*/, &enc); if (f.err()) enc = 0; }
    gi.ms = ms > 0; gi.srgbFb = enc == 0x8C40 /*SRGB*/; if (rd) f.bindFb(0x8CA8, (unsigned)rd); if (dr) f.bindFb(0x8CA9, (unsigned)dr);
}
// what a signal says about the texture it follows: any use from here on
static void glSignal(unsigned tex, uint64_t v) { const unsigned lay = 0x958D /*LAYOUT_GENERAL*/; gi.f.semVal(gi.sem, 0x9595 /*D3D12_FENCE_VALUE*/, &v); gi.f.signal(gi.sem, 0, nullptr, 1, &tex, &lay); }
static void glColour(int i, uint8_t* c) { c[0] = (uint8_t)(20 + 25 * i); c[1] = (uint8_t)(200 - 20 * i); c[2] = (uint8_t)(90 + 11 * i); c[3] = 255; }
static void glDirectReady() { gi.trying = 0; gi.proven = true; announce(gi.sh, gi.n, gi.w, gi.h, DXGI_FORMAT_R8G8B8A8_UNORM, false, gi.fence.h, true); for (int i = 0; i < gi.n; i++) g_hdr->f[i].fence = gi.fence.v; }
// the direct route, set up for a picture size, and tried out the first time: a colour in the first and the last texture - does Direct3D see it (glTried)? (Intel's driver isn't asked:
// Intel says it has none of this, and a game's context can be one without error checks, where asking for what isn't there may do anything)
static bool glDirect(int W, int H) {
    const Glf& f = gi.f; glFree(true);
    if (!f.canDirect()) return false; if (const char* v = (const char*)f.getStr(0x1F00 /*VENDOR*/)) if (strstr(v, "Intel")) return false;
    if (gi.noDirect || (!gi.dev && !deviceFor(f, &gi.dev, &gi.ctx))) return false;
    f.clearErr(); gi.fence.make(gi.dev, gi.ctx); gi.n = ringFor(W, H);
    bool ok = gi.fence.f && sharedTextures(gi.dev, gi.n, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, gi.tex, gi.sh);
    if (ok) { f.genSem(1, &gi.sem); f.impSem(gi.sem, 0x9594 /*HANDLE_TYPE_D3D12_FENCE*/, gi.fence.h); ok = !f.err(); }
    for (int i = 0; ok && i < gi.n; i++) {
        const int one = 1; f.genMem(1, &gi.mem[i]); if (f.memI) f.memI(gi.mem[i], 0x9581 /*DEDICATED_MEMORY_OBJECT*/, &one);
        f.impMem(gi.mem[i], (uint64_t)W * H * 4, 0x958C /*HANDLE_TYPE_D3D11_IMAGE_KMT*/, gi.sh[i]);
        f.mkTex(0x0DE1, 1, &gi.glTex[i]); f.store(gi.glTex[i], 1, 0x8058 /*RGBA8*/, W, H, gi.mem[i], 0); ok = !f.err();
    }
    if (ok) { glGrab(gi.glTex[0], W, H); ok = !f.err(); }               // (from the window itself)
    for (int i = 0; ok && !gi.proven && i < gi.n; i += gi.n - 1) { uint8_t c[4]; glColour(i, c); f.clearTex(gi.glTex[i], 0, 0x1908 /*RGBA*/, 0x1401 /*UNSIGNED_BYTE*/, c); glSignal(gi.glTex[i], ++gi.fence.v); ok = !f.err(); }
    if (!ok) { f.clearErr(); glFree(true); glDropDevice(); gi.noDirect = true; return false; }
    gi.w = W; gi.h = H; if (gi.proven) glDirectReady(); else { gi.trying = 1; gi.tryAt = qpc(); }
    return true;
}
// has Direct3D seen the colours? Looked at once a frame, never waited for. 1: yes, 0: not yet, -1: no (or not in two seconds)
static int glTried() {
    if (gi.trying == 1 && gi.fence.done() >= gi.fence.v) {             // (both ends of both textures, into one small one that can be read)
        D3D11_TEXTURE2D_DESC t{}; t.Width = 4; t.Height = 1; t.MipLevels = 1; t.ArraySize = 1; t.Format = DXGI_FORMAT_R8G8B8A8_UNORM; t.SampleDesc.Count = 1; t.Usage = D3D11_USAGE_STAGING; t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(gi.dev->CreateTexture2D(&t, nullptr, &gi.st))) return -1;
        const D3D11_BOX a{0, 0, 0, 1, 1, 1}, z{(UINT)gi.w - 1, (UINT)gi.h - 1, 0, (UINT)gi.w, (UINT)gi.h, 1};
        for (int k = 0; k < 2; k++) { ID3D11Texture2D* x = gi.tex[k ? gi.n - 1 : 0]; gi.ctx->CopySubresourceRegion(gi.st, 0, 2 * k, 0, 0, x, 0, &a); gi.ctx->CopySubresourceRegion(gi.st, 0, 2 * k + 1, 0, 0, x, 0, &z); }
        gi.ctx->Flush(); gi.trying = 2; return 0;
    }
    if (gi.trying == 2) {
        D3D11_MAPPED_SUBRESOURCE m{}; const HRESULT hr = gi.ctx->Map(gi.st, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (SUCCEEDED(hr)) {
            bool ok = true; for (int k = 0; k < 16; k++) { uint8_t c[4]; glColour(k < 8 ? 0 : gi.n - 1, c); const int d = ((const uint8_t*)m.pData)[k] - c[k & 3]; if (d > 1 || d < -1) ok = false; }
            gi.ctx->Unmap(gi.st, 0); gi.st->Release(); gi.st = nullptr; return ok ? 1 : -1;
        }
        if (hr != DXGI_ERROR_WAS_STILL_DRAWING) return -1;
    }
    return qpc() - gi.tryAt > 2 * g_freq ? -1 : 0;
}
static void captureGL(HDC dc) {
    if (!wanted()) return;
    const int64_t now = qpc(); g_glAt.store(now, std::memory_order_relaxed);
    if (!wantFrame(now)) return;
    const Glf& f = gi.f;
    if (!gi.based) { HMODULE m = GetModuleHandleW(L"opengl32.dll"); if (!m || !gi.f.base(m)) return; gi.based = true; }
    HGLRC rc = f.cur(); if (!rc || (gi.bad && rc == gi.rc)) return;
    RECT cr{}; HWND w = WindowFromDC(dc); if (!w || !GetClientRect(w, &cr) || cr.right < 16 || cr.bottom < 16 || !rightWindow(w)) return;   // (first: another window's context isn't the game's graphics starting afresh)
    if (rc != gi.rc) {                                                 // (a new context - the game started its graphics afresh, or its loading window made way: everything made again in it)
        if (gi.help) gi.help->stop();
        gi.help = nullptr; glFree(false); glDropDevice(); gi.fbo = 0; gi.rc = rc; gi.bad = gi.noDirect = gi.proven = false; gi.f.more();   // (this context can be on another graphics card)
    }
    const int W = cr.right, H = cr.bottom;
    if (gi.help && gi.help->failed) { gi.help->stop(); gi.help = nullptr; gi.bad = true; setStatus(HK_ERROR, "sharing OpenGL's picture with Direct3D stopped working on this driver"); return; }
    if (W != gi.w || H != gi.h) {                                      // (a new size: fullscreen switched on or off)
        if (!f.canGrab()) { gi.bad = true; setStatus(HK_UNSUPPORTED, "this graphics driver's OpenGL is too old"); return; }
        glLook(); if (gi.ms && !f.canBlit()) { gi.bad = true; setStatus(HK_UNSUPPORTED, "this graphics driver's OpenGL is too old"); return; }
        if (!gi.help && !glDirect(W, H) && !(gi.help = Helper::start(f, dc))) { gi.bad = true; setStatus(HK_UNSUPPORTED, "this graphics driver can't share OpenGL's picture"); return; }
        if (gi.help) { gi.w = W; gi.h = H; gi.help->askW = W; gi.help->askH = H; gi.help->ask++; SetEvent(gi.help->ev); }   // (made on its thread: the game goes on meanwhile)
    }
    if (gi.trying) {                                                   // (this frame is still wanted from the next one the game shows)
        const int r = glTried(); if (r > 0) glDirectReady(); else { if (r < 0) { f.clearErr(); glFree(true); glDropDevice(); gi.noDirect = true; } return; }   // (no: the helper's way, from the next frame)
    }
    if (Helper* h = gi.help) {
        if (h->ready != h->ask) return;                                // (not there yet: this frame is still wanted from the next one the game shows)
        takeFrame(now); const unsigned k = h->put; int t = -1; for (int i = 0; i < HELP_N; i++) if (!h->full[i]) { t = i; break; }
        if (t < 0 || k - h->got >= HELP_N) { InterlockedIncrement(&g_hdr->missed); return; }
        glGrab(h->t[t], W, H); GlSync s = f.sync(0x9117, 0); if (!s) return;   // (no flush: the game's swap right after sends both off)
        h->full[t] = 1; h->job[k % HELP_N] = {s, g_slot, now, w, t, h->ask}; h->put = k + 1; SetEvent(h->ev); g_api = HK_GL_API; spent(now); return;
    }
    const int64_t t0 = qpc(); takeFrame(now);                          // (setting up isn't what a frame costs)
    const int i = pickTex(gi.fence.done()); if (i < 0) return;
    InterlockedIncrement(&g_hdr->writes);
    glGrab(gi.glTex[i], W, H); glSignal(gi.glTex[i], ++gi.fence.v);    // (no flush: the game's swap right after submits both)
    g_api = HK_GL_API; handOver(i, gi.fence.v, g_slot, now, w, W, H, "OpenGL"); spent(t0);
}
// leaving: what was made in the game's OpenGL context goes on the game's own thread, at its next frame (the hooks are still
// in for that); a game that shows no frame for a second keeps them (a few MB, freed when it closes) - never released under
// a driver that still has them registered
static std::atomic<bool> g_glCleanup{false}, g_glCleaned{false};
static void glCleanupHere() {
    if (g_glCleaned) return;
    if (gi.help) { gi.help->stop(); gi.help = nullptr; }              // (it clears up by itself)
    if (gi.rc && gi.f.cur() == gi.rc) { glFree(true); if (gi.fbo) gi.f.delFb(1, &gi.fbo); gi.fbo = 0; glDropDevice(); }
    else if (gi.rc) return;                                         // (another context current: next frame)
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
    if (!g_inHook.load() && gi.help) { gi.help->stop(); gi.help = nullptr; }   // (a game that showed no frame meanwhile)
    for (int i = 0; i < 300 && g_helpers.load() > 0; i++) Sleep(10);
    Sleep(50);
    if (!g_inHook.load()) { free11(); n12.drop(); for (auto& o : old12) o.drop(); if (g_q12) { g_q12->Release(); g_q12 = nullptr; } }
    InterlockedExchange(&g_hdr->dllAlive, 0);
    if (g_inHook.load() > 0 || g_helpers.load() > 0) ExitThread(0);    // (a frame or the helper still inside: stays loaded, unhooked - nothing is pulled from under it)
    UnmapViewOfFile(g_hdr); CloseHandle(g_hdrMap);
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
