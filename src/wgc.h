// Windows Graphics Capture of a whole monitor - the second capture method (Recording page > Capture method).
//
// Desktop Duplication hands over only the newest desktop image: an update that comes while Clipper is busy with the previous one
// is replaced and lost. Windows Graphics Capture queues every update (here up to 8) with the time Windows made it, so Clipper
// can be late and still get each one, then file it under the frame of its own time. Same compositor, same images - none lost.
// The pointer comes painted into the image (like a software pointer), so the recorder finds it there (software-pointer mode).
#pragma once
// (this mingw-w64 windows.foundation.h defines IReference<boolean> and IReference<BYTE> - the same type here - twice; the boolean one isn't needed)
#define ____FIReference_1_boolean_INTERFACE_DEFINED__
#include <roapi.h>
#include <winstring.h>
#include <inspectable.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.h>
#include <windows.foundation.h>

namespace wgc {
namespace WGC = ABI::Windows::Graphics::Capture;
namespace WD3 = ABI::Windows::Graphics::DirectX::Direct3D11;
MIDL_INTERFACE("A9B3D012-3DF2-4EE3-B8D1-8695F457D3C1")
IDxgiAccess : public IUnknown { virtual HRESULT STDMETHODCALLTYPE GetInterface(REFIID iid, void** p) = 0; };
MIDL_INTERFACE("f2cdd966-22ae-5ea1-9596-3a289344c3be")
ISession3 : public IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_IsBorderRequired(boolean* v) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_IsBorderRequired(boolean v) = 0;
};
// Windows 11 24H2+: by default Windows hands a capture at most 60 updates a second; MinUpdateInterval lifts that (interface ID as
// in FFmpeg's gfxcapture filter)
MIDL_INTERFACE("67C0EA62-1F85-5061-925A-239BE0AC09CB")
ISession5 : public IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_MinUpdateInterval(ABI::Windows::Foundation::TimeSpan* v) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_MinUpdateInterval(ABI::Windows::Foundation::TimeSpan v) = 0;
};
} // namespace wgc
__CRT_UUID_DECL(wgc::ISession5, 0x67c0ea62, 0x1f85, 0x5061, 0x92, 0x5a, 0x23, 0x9b, 0xe0, 0xac, 0x09, 0xcb)
__CRT_UUID_DECL(wgc::IDxgiAccess, 0xa9b3d012, 0x3df2, 0x4ee3, 0xb8, 0xd1, 0x86, 0x95, 0xf4, 0x57, 0xd3, 0xc1)
__CRT_UUID_DECL(wgc::ISession3, 0xf2cdd966, 0x22ae, 0x5ea1, 0x95, 0x96, 0x3a, 0x28, 0x93, 0x44, 0xc3, 0xbe)

namespace wgc {
typedef WGC::IDirect3D11CaptureFrame Frame;

static void closeObj(IUnknown* o) {
    if (!o) return;
    CP<ABI::Windows::Foundation::IClosable> c;
    if (SUCCEEDED(o->QueryInterface(__uuidof(ABI::Windows::Foundation::IClosable), (void**)&c))) c->Close();
}

struct MonitorCapture {
    CP<WD3::IDirect3DDevice> wdev; CP<WGC::IGraphicsCaptureItem> item; CP<WGC::IDirect3D11CaptureFramePool> pool; CP<WGC::IGraphicsCaptureSession> session;
    ABI::Windows::Graphics::SizeInt32 sz{}; int buffers = 8; int64_t every = 10000;   // the shortest time between two updates (100 ns units): Windows copies the screen for each one it hands over, while composing the desktop
    bool borderOff = false, rateLifted = false, cursorOff = false; std::wstring err;

    bool start(ID3D11Device* dev, HMONITOR mon, int nbuf) { return startOn(dev, mon, nullptr, nbuf); }
    // 1.48 Game Capture (window): one window only - what's drawn in it, whatever covers it
    bool startWindow(ID3D11Device* dev, HWND w, int nbuf) { return startOn(dev, nullptr, w, nbuf); }
    bool startOn(ID3D11Device* dev, HMONITOR mon, HWND win, int nbuf) {
        stop(); err.clear(); buffers = nbuf;
        typedef HRESULT(WINAPI * CD)(IDXGIDevice*, IInspectable**);
        auto cd = (CD)(void*)GetProcAddress(GetModuleHandleW(L"d3d11.dll"), "CreateDirect3D11DeviceFromDXGIDevice");
        CP<IDXGIDevice> dx; CP<IInspectable> ins;
        if (!cd || FAILED(dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dx)) || FAILED(cd(dx, &ins)) ||
            FAILED(ins->QueryInterface(__uuidof(WD3::IDirect3DDevice), (void**)&wdev))) { err = L"no WinRT Direct3D device"; return false; }
        HSTRING_HEADER h1, h2; HSTRING s1 = nullptr, s2 = nullptr;
        static const wchar_t n1[] = L"Windows.Graphics.Capture.GraphicsCaptureItem", n2[] = L"Windows.Graphics.Capture.Direct3D11CaptureFramePool";
        if (FAILED(WindowsCreateStringReference(n1, (UINT32)wcslen(n1), &h1, &s1)) || FAILED(WindowsCreateStringReference(n2, (UINT32)wcslen(n2), &h2, &s2))) { err = L"WinRT strings"; return false; }
        CP<IGraphicsCaptureItemInterop> interop; CP<WGC::IDirect3D11CaptureFramePoolStatics2> st;
        if (FAILED(RoGetActivationFactory(s1, __uuidof(IGraphicsCaptureItemInterop), (void**)&interop))) { err = L"Windows Graphics Capture isn't available (Windows 10 1903 or newer)"; return false; }
        if (FAILED(win ? interop->CreateForWindow(win, __uuidof(WGC::IGraphicsCaptureItem), (void**)&item) : interop->CreateForMonitor(mon, __uuidof(WGC::IGraphicsCaptureItem), (void**)&item)) || !item) { item.reset(); err = win ? L"couldn't capture this window" : L"couldn't capture this monitor"; return false; }
        if (FAILED(item->get_Size(&sz)) || sz.Width <= 0 || sz.Height <= 0) { stop(); err = L"monitor size unknown"; return false; }
        if (FAILED(RoGetActivationFactory(s2, __uuidof(WGC::IDirect3D11CaptureFramePoolStatics2), (void**)&st)) ||
            FAILED(st->CreateFreeThreaded(wdev, ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized, buffers, sz, &pool)) ||
            FAILED(pool->CreateCaptureSession(item, &session))) { stop(); err = L"couldn't start the capture session"; return false; }
        // 1.48: without the pointer - Clipper draws it into the frames itself (as with Desktop Duplication). With the pointer
        // painted in by Windows, the desktop's composition drew it (no hardware pointer any more): with the screen view updating
        // on another monitor, the pointer on the captured one moved only as often as that composition ran - mouse lag.
        // (Windows 10 before 2004 can't leave it out: then it's in the image, found there like a software pointer.)
        cursorOff = false;
        { CP<WGC::IGraphicsCaptureSession2> s2i; if (SUCCEEDED(session->QueryInterface(__uuidof(WGC::IGraphicsCaptureSession2), (void**)&s2i))) cursorOff = SUCCEEDED(s2i->put_IsCursorCaptureEnabled(false)); }
        borderOff = false;
        { CP<ISession3> s3; if (SUCCEEDED(session->QueryInterface(__uuidof(ISession3), (void**)&s3))) borderOff = SUCCEEDED(s3->put_IsBorderRequired(false)); }   // Windows 11: no yellow frame
        rateLifted = false;                                             // (before StartCapture) every update, not 60 a second
        { CP<ISession5> s5; if (SUCCEEDED(session->QueryInterface(__uuidof(ISession5), (void**)&s5))) { ABI::Windows::Foundation::TimeSpan ts{}; ts.Duration = every; rateLifted = SUCCEEDED(s5->put_MinUpdateInterval(ts)); } }
        if (FAILED(session->StartCapture())) { stop(); err = L"couldn't start capturing"; return false; }
        return true;
    }
    // the next queued update (in the order Windows made them); false: none waiting. Close it with closeObj when done.
    bool next(CP<Frame>& f) {
        f.reset(); if (!pool) return false;
        Frame* p = nullptr;
        if (FAILED(pool->TryGetNextFrame(&p)) || !p) return false;
        f.p = p;
        ABI::Windows::Graphics::SizeInt32 cs{};
        if (SUCCEEDED(p->get_ContentSize(&cs)) && cs.Width > 0 && cs.Height > 0 && (cs.Width != sz.Width || cs.Height != sz.Height)) {
            sz = cs; pool->Recreate(wdev, ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized, buffers, sz);   // resolution changed
        }
        return true;
    }
    static int64_t qpcOf(Frame* f, int64_t freq) {                    // SystemRelativeTime: the QPC clock in 100 ns units
        ABI::Windows::Foundation::TimeSpan ts{}; if (FAILED(f->get_SystemRelativeTime(&ts))) return 0;
        return (int64_t)((double)ts.Duration * (double)freq / 1e7);
    }
    static bool texture(Frame* f, CP<ID3D11Texture2D>& t) {
        CP<WD3::IDirect3DSurface> surf; CP<IDxgiAccess> acc;
        return SUCCEEDED(f->get_Surface(&surf)) && surf && SUCCEEDED(surf->QueryInterface(__uuidof(IDxgiAccess), (void**)&acc)) &&
               SUCCEEDED(acc->GetInterface(__uuidof(ID3D11Texture2D), (void**)&t)) && t;
    }
    void stop() {
        closeObj(session); closeObj(pool);
        session.reset(); pool.reset(); item.reset(); wdev.reset();
    }
};
} // namespace wgc
