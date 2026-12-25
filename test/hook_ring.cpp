// The game hook (src/hook48): loaded into this program, which draws numbered frames. The shared textures must be used in turn, all four,
// and the hook must leave when told to (also what a newer Clipper asks of an older version's hook). Usage: hook_ring.exe <hook48.dll>
#include <windows.h>
#include <d3d11.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <set>
#include "../src/hook48.h"
int wmain(int c, wchar_t** v) {
    if (c < 2) return 2;
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.lpszClassName = L"hr"; RegisterClassW(&wc);
    HWND w = CreateWindowW(L"hr", L"hr", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 640, 360, 0, 0, 0, 0);
    DXGI_SWAP_CHAIN_DESC sd{}; sd.BufferCount = 1; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.OutputWindow = w; sd.SampleDesc.Count = 1; sd.Windowed = TRUE;
    ID3D11Device* d; ID3D11DeviceContext* x; IDXGISwapChain* s;
    if (FAILED(D3D11CreateDeviceAndSwapChain(0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, 0, 0, D3D11_SDK_VERSION, &sd, &s, &d, 0, &x))) { printf("no device\n"); return 2; }
    ID3D11Texture2D* b; s->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&b); ID3D11RenderTargetView* r; d->CreateRenderTargetView(b, 0, &r); b->Release();
    wchar_t n[64]; swprintf(n, 64, L"Local\\Clipper48Hook_%lu", GetCurrentProcessId());
    HANDLE m = CreateFileMappingW(INVALID_HANDLE_VALUE, 0, PAGE_READWRITE, 0, sizeof(Hook48Hdr), n); auto* h = (Hook48Hdr*)MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Hook48Hdr));
    h->magic = HOOK48_MAGIC; h->ver = HOOK48_VER; h->enginePid = GetCurrentProcessId(); h->maxFps = 1000;
    if (!LoadLibraryW(v[1])) { printf("dll %lu\n", GetLastError()); return 2; }
    for (int i = 0; i < 100 && !h->dllAlive; i++) Sleep(50);
    h->active = 1; int bad = 0, got = 0; long last = h->seq; uint32_t prev = 99; std::set<uint64_t> hs;
    for (int i = 0; i < 200; i++) {
        const float col[4] = {i / 255.f, 0, 0, 1}; x->ClearRenderTargetView(r, col); s->Present(0, 0); Sleep(3);
        if (h->seq == last) continue; last = h->seq; got++;
        if (prev != 99 && h->cur != (prev + 1) % HK_RING) bad++; prev = h->cur; hs.insert(h->handle[h->cur]);
        ID3D11Texture2D* t = nullptr; if (FAILED(d->OpenSharedResource((HANDLE)(uintptr_t)h->handle[h->cur], __uuidof(ID3D11Texture2D), (void**)&t))) { if (i < 3) printf("(can't open the shared texture here)\n"); } else t->Release();
    }
    h->active = 0; h->quit = 1; for (int i = 0; i < 100 && h->dllAlive; i++) { s->Present(0, 0); Sleep(50); }
    printf("alive->left %d, status %ld '%s', frames %d, out of turn %d, textures %zu\n", !h->dllAlive, h->status, h->msg, got, bad, hs.size());
    if (!got && strstr(h->msg, "shared picture")) { printf("no shared textures on this system (Wine): only loading and leaving checked\n"); fflush(stdout); TerminateProcess(GetCurrentProcess(), h->dllAlive != 0); }
    const bool ok = !h->dllAlive && got > 100 && !bad && hs.size() == HK_RING; printf(ok ? "all ok\n" : "FAILED\n"); fflush(stdout); TerminateProcess(GetCurrentProcess(), !ok); return !ok;
}
