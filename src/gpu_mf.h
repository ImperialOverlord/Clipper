// Vendor-neutral GPU video through Windows Media Foundation, for PCs without an NVIDIA GPU (AMD, Intel; NVIDIA keeps NVENC /
// NVDEC / CUDA). Media Foundation is loaded at run time (mfplat.dll), so Clipper still starts on Windows N without it.
//  - detectHardware(): the GPUs (vendor, name, memory) and the CPU, for the startup check and the status line
//  - MfVideoEncoder: the GPU maker's hardware HEVC / H.264 encoder (AMD, Intel or NVIDIA's own MFT), fed D3D11 NV12 textures
//  - MfVideoDecoder: Windows' HEVC / H.264 decoder (DXVA hardware decoding when it can), frames to memory as NV12
//  - nv12Scale(): NV12 resizing on the CPU (area average down, bilinear up)
// GUIDs are local copies of the SDK's values (no extra import libraries), interfaces use the SDK's __uuidof declarations.
#pragma once
#ifdef _WIN32
#include <windows.h>
#include <d3d11.h>
#include <d3d10.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <strmif.h>
#include <codecapi.h>
#include <deque>
#include <thread>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <functional>
#include <algorithm>
#include <cstring>

namespace gmf {

static const IID kIID_ICodecAPI = {0x901db4c7, 0x31ce, 0x41a2, {0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda}};   // icodecapi.h
static const GUID kCAPI_AVEncCommonRateControlMode = {0x1c0608e9, 0x370c, 0x4710, {0x8a, 0x58, 0xcb, 0x61, 0x81, 0xc4, 0x24, 0x23}};
static const GUID kCAPI_AVEncCommonQuality = {0xfcbf57a3, 0x7ea5, 0x4b0c, {0x96, 0x44, 0x69, 0xb4, 0x0c, 0x39, 0xc3, 0x91}};
static const GUID kCAPI_AVEncCommonMeanBitRate = {0xf7222374, 0x2144, 0x4815, {0xb5, 0x50, 0xa3, 0x7f, 0x8e, 0x12, 0xee, 0x52}};
static const GUID kCAPI_AVEncCommonMaxBitRate = {0x9651eae4, 0x39b9, 0x4ebf, {0x85, 0xef, 0xd7, 0xf4, 0x44, 0xec, 0x74, 0x65}};
static const GUID kCAPI_AVEncMPVGOPSize = {0x95f31b26, 0x95a4, 0x41aa, {0x93, 0x03, 0x24, 0x6a, 0x7f, 0xc6, 0xee, 0xf1}};
static const GUID kCAPI_AVEncMPVDefaultBPictureCount = {0x8d390aac, 0xdc5c, 0x4200, {0xb5, 0x7f, 0x81, 0x4d, 0x04, 0xba, 0xba, 0xb2}};
static const GUID kCAPI_AVLowLatencyMode = {0x9c27891a, 0xed7a, 0x40e1, {0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee}};
static const GUID kCAPI_AVEncCommonQualityVsSpeed = {0x98332df8, 0x03cd, 0x476b, {0x89, 0xfa, 0x3f, 0x9e, 0x44, 0x2d, 0xec, 0x9f}};
static const GUID kCAPI_AVEncVideoForceKeyFrame = {0x398c1b98, 0x8353, 0x475a, {0x9e, 0xf2, 0x8f, 0x26, 0x5d, 0x26, 0x3, 0x45}};
static const GUID kCAPI_AVEncCommonBufferSize = {0x0db96574, 0xb6a4, 0x4c8b, {0x81, 0x06, 0x37, 0x73, 0xde, 0x03, 0x10, 0xcd}};
static const GUID kMF_TRANSFORM_ASYNC = {0xf81a699a, 0x649a, 0x497d, {0x8c, 0x73, 0x29, 0xf8, 0xfe, 0xd6, 0xad, 0x7a}};
static const GUID kMF_TRANSFORM_ASYNC_UNLOCK = {0xe5666d6b, 0x3422, 0x4eb6, {0xa4, 0x21, 0xda, 0x7d, 0xb1, 0xf8, 0xe2, 0x07}};
static const GUID kMFT_ENUM_HARDWARE_VENDOR_ID_Attribute = {0x3aecb0cc, 0x035b, 0x4bcc, {0x81, 0x85, 0x2b, 0x8d, 0x55, 0x1e, 0xf3, 0xaf}};
static const GUID kMFT_FRIENDLY_NAME_Attribute = {0x314ffbae, 0x5b41, 0x4c95, {0x9c, 0x19, 0x4e, 0x7d, 0x58, 0x6f, 0xac, 0xe3}};
static const GUID kMF_SA_D3D11_AWARE = {0x206b4fc8, 0xfcf9, 0x4c51, {0xaf, 0xe3, 0x97, 0x64, 0x36, 0x9e, 0x33, 0xa0}};
static const GUID kMFSampleExtension_CleanPoint = {0x9cdf01d8, 0xa0f0, 0x43ba, {0xb0, 0x77, 0xea, 0xa0, 0x6c, 0xbd, 0x72, 0x8a}};
static const GUID kMFT_CATEGORY_VIDEO_ENCODER = {0xf79eac7d, 0xe545, 0x4387, {0xbd, 0xee, 0xd6, 0x47, 0xd7, 0xbd, 0xe4, 0x2a}};
static const GUID kMFT_CATEGORY_VIDEO_DECODER = {0xd6c02d4b, 0x6833, 0x45b4, {0x97, 0x1a, 0x05, 0xa4, 0xb0, 0x4b, 0xab, 0x91}};
static const GUID kMF_MT_MAJOR_TYPE = {0x48eba18e, 0xf8c9, 0x4687, {0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f}};
static const GUID kMF_MT_SUBTYPE = {0xf7e34c9a, 0x42e8, 0x4714, {0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5}};
static const GUID kMF_MT_FRAME_SIZE = {0x1652c33d, 0xd6b2, 0x4012, {0xb8, 0x34, 0x72, 0x03, 0x08, 0x49, 0xa3, 0x7d}};
static const GUID kMF_MT_FRAME_RATE = {0xc459a2e8, 0x3d2c, 0x4e44, {0xb1, 0x32, 0xfe, 0xe5, 0x15, 0x6c, 0x7b, 0xb0}};
static const GUID kMF_MT_PIXEL_ASPECT_RATIO = {0xc6376a1e, 0x8d0a, 0x4027, {0xbe, 0x45, 0x6d, 0x9a, 0x0a, 0xd3, 0x9b, 0xb6}};
static const GUID kMF_MT_INTERLACE_MODE = {0xe2724bb8, 0xe676, 0x4806, {0xb4, 0xb2, 0xa8, 0xd6, 0xef, 0xb4, 0x4c, 0xcd}};
static const GUID kMF_MT_AVG_BITRATE = {0x20332624, 0xfb0d, 0x4d9e, {0xbd, 0x0d, 0xcb, 0xf6, 0x78, 0x6c, 0x10, 0x2e}};
static const GUID kMF_MT_MPEG2_PROFILE = {0xad76a80b, 0x2d5c, 0x4e0b, {0xb3, 0x75, 0x64, 0xe5, 0x20, 0x13, 0x70, 0x36}};
static const GUID kMF_MT_DEFAULT_STRIDE = {0x644b4e48, 0x1e02, 0x4516, {0xb0, 0xeb, 0xc0, 0x1c, 0xa9, 0xd4, 0x9a, 0xc6}};
static const GUID kMF_MT_MPEG_SEQUENCE_HEADER = {0x3c036de7, 0x3ad0, 0x4c9e, {0x92, 0x16, 0xee, 0x6d, 0x6a, 0xc2, 0x1c, 0xb3}};
static const GUID kMFMediaType_Video = {0x73646976, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID kMF_LOW_LATENCY = {0x9c27891a, 0xed7a, 0x40e1, {0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee}};
// subtypes: FourCC + the media-type base
static const GUID kNV12 = {0x3231564E, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID kHEVC = {0x43564548, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID kH264 = {0x34363248, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

template <class T> struct P {                                         // minimal COM pointer
    T* p = nullptr;
    P() {} ~P() { reset(); }
    P(const P&) = delete; P& operator=(const P&) = delete;
    void reset() { if (p) { p->Release(); p = nullptr; } }
    T** operator&() { reset(); return &p; }
    T* operator->() const { return p; }
    operator T*() const { return p; }
};

// ---------------------------------------------------------------- Media Foundation, loaded once
struct Lib {
    HMODULE dll = nullptr; bool ok = false;
    HRESULT(WINAPI* Startup)(ULONG, DWORD) = nullptr;
    HRESULT(WINAPI* CreateMediaType)(IMFMediaType**) = nullptr;
    HRESULT(WINAPI* CreateSample)(IMFSample**) = nullptr;
    HRESULT(WINAPI* CreateMemoryBuffer)(DWORD, IMFMediaBuffer**) = nullptr;
    HRESULT(WINAPI* TEnumEx)(GUID, UINT32, const MFT_REGISTER_TYPE_INFO*, const MFT_REGISTER_TYPE_INFO*, IMFActivate***, UINT32*) = nullptr;
    HRESULT(WINAPI* CreateDXGIDeviceManager)(UINT*, IMFDXGIDeviceManager**) = nullptr;
    HRESULT(WINAPI* CreateDXGISurfaceBuffer)(REFIID, IUnknown*, UINT, BOOL, IMFMediaBuffer**) = nullptr;
    static Lib& get() {
        static Lib L; static std::once_flag once;
        std::call_once(once, [] {
            L.dll = LoadLibraryW(L"mfplat.dll"); if (!L.dll) return;
            auto f = [](const char* n) { return (void*)GetProcAddress(L.dll, n); };
            L.Startup = (decltype(L.Startup))f("MFStartup"); L.CreateMediaType = (decltype(L.CreateMediaType))f("MFCreateMediaType");
            L.CreateSample = (decltype(L.CreateSample))f("MFCreateSample"); L.CreateMemoryBuffer = (decltype(L.CreateMemoryBuffer))f("MFCreateMemoryBuffer");
            L.TEnumEx = (decltype(L.TEnumEx))f("MFTEnumEx"); L.CreateDXGIDeviceManager = (decltype(L.CreateDXGIDeviceManager))f("MFCreateDXGIDeviceManager");
            L.CreateDXGISurfaceBuffer = (decltype(L.CreateDXGISurfaceBuffer))f("MFCreateDXGISurfaceBuffer");
            L.ok = L.Startup && L.CreateMediaType && L.CreateSample && L.CreateMemoryBuffer && L.TEnumEx && L.CreateDXGIDeviceManager && L.CreateDXGISurfaceBuffer
                   && SUCCEEDED(L.Startup(MF_VERSION, MFSTARTUP_FULL));   // kept started for the life of the process
        });
        return L;
    }
};
static inline const wchar_t* noMfText() { return L"Windows Media Foundation isn't available (Windows N edition: install the Media Feature Pack from Settings > Apps > Optional features)."; }
static inline void comInit() { HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED); (void)hr; }   // per thread; RPC_E_CHANGED_MODE is fine too

// ---------------------------------------------------------------- the PC's parts
enum Vendor { V_OTHER = 0, V_NVIDIA, V_AMD, V_INTEL, V_SOFTWARE };
static inline Vendor vendorOf(UINT id) { return id == 0x10DE ? V_NVIDIA : (id == 0x1002 || id == 0x1022) ? V_AMD : id == 0x8086 ? V_INTEL : id == 0x1414 ? V_SOFTWARE : V_OTHER; }
static inline const wchar_t* vendorName(Vendor v) { return v == V_NVIDIA ? L"NVIDIA" : v == V_AMD ? L"AMD" : v == V_INTEL ? L"Intel" : v == V_SOFTWARE ? L"Microsoft (software)" : L"other"; }
struct Gpu { UINT vendorId = 0; Vendor vendor = V_OTHER; std::wstring name; uint64_t vram = 0; LUID luid{}; bool hasOutput = false; };
struct Hardware { std::vector<Gpu> gpus; std::wstring cpu; int threads = 0; bool cudaUsable = false; };
static inline Hardware detectHardware() {
    Hardware h;
    IDXGIFactory1* f = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f)) && f) {
        for (UINT a = 0;; a++) {
            IDXGIAdapter1* ad = nullptr; if (f->EnumAdapters1(a, &ad) != S_OK) break;
            DXGI_ADAPTER_DESC1 d{}; ad->GetDesc1(&d);
            if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                Gpu g; g.vendorId = d.VendorId; g.vendor = vendorOf(d.VendorId); g.name = d.Description; g.vram = d.DedicatedVideoMemory; g.luid = d.AdapterLuid;
                IDXGIOutput* o = nullptr; if (ad->EnumOutputs(0, &o) == S_OK && o) { g.hasOutput = true; o->Release(); }
                h.gpus.push_back(g);
            }
            ad->Release();
        }
        f->Release();
    }
    HKEY k; if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ, &k) == ERROR_SUCCESS) {
        wchar_t b[256] = {}; DWORD sz = sizeof b - sizeof(wchar_t), ty = 0;
        if (RegQueryValueExW(k, L"ProcessorNameString", nullptr, &ty, (BYTE*)b, &sz) == ERROR_SUCCESS && ty == REG_SZ) { h.cpu = b; while (!h.cpu.empty() && h.cpu.back() == L' ') h.cpu.pop_back(); while (!h.cpu.empty() && h.cpu.front() == L' ') h.cpu.erase(h.cpu.begin()); }
        RegCloseKey(k);
    }
    SYSTEM_INFO si{}; GetNativeSystemInfo(&si); h.threads = (int)si.dwNumberOfProcessors;
    return h;
}

// D3D11 device on a given adapter (or the default one), safe to share with Media Foundation's threads
static inline bool makeDevice(IDXGIAdapter* ad, ID3D11Device** dev, ID3D11DeviceContext** ctx) {
    D3D_FEATURE_LEVEL fl[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    const UINT fl2 = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = D3D11CreateDevice(ad, ad ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, fl2, fl, 2, D3D11_SDK_VERSION, dev, nullptr, ctx);
    if (hr == E_INVALIDARG) hr = D3D11CreateDevice(ad, ad ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, fl2, fl + 1, 1, D3D11_SDK_VERSION, dev, nullptr, ctx);
    if (FAILED(hr)) return false;
    ID3D10Multithread* mt = nullptr;
    if (SUCCEEDED((*dev)->QueryInterface(__uuidof(ID3D10Multithread), (void**)&mt)) && mt) { mt->SetMultithreadProtected(TRUE); mt->Release(); }
    return true;
}

}  // namespace gmf
#include "d3dva_hevc.h"                                               // HEVC on the GPU's own decoder (no Store extension needed)
#include "ffav1.h"
namespace gmf {

// ---------------------------------------------------------------- async MFT events (hardware encoders are asynchronous)
struct EventSink final : IMFAsyncCallback {
    LONG rc = 1; IMFMediaEventGenerator* gen = nullptr; HANDLE ev = nullptr;
    std::mutex m; std::deque<MediaEventType> q; HRESULT err = S_OK; bool stop = false;
    EventSink(IMFMediaEventGenerator* g) : gen(g) { ev = CreateEventW(nullptr, FALSE, FALSE, nullptr); gen->AddRef(); }
    ~EventSink() { if (gen) gen->Release(); if (ev) CloseHandle(ev); }
    STDMETHODIMP QueryInterface(REFIID iid, void** pp) override {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMFAsyncCallback)) { *pp = static_cast<IMFAsyncCallback*>(this); AddRef(); return S_OK; }
        *pp = nullptr; return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement(&rc); }
    STDMETHODIMP_(ULONG) Release() override { LONG r = InterlockedDecrement(&rc); if (!r) delete this; return (ULONG)r; }
    STDMETHODIMP GetParameters(DWORD*, DWORD*) override { return E_NOTIMPL; }
    STDMETHODIMP Invoke(IMFAsyncResult* r) override {
        IMFMediaEvent* e = nullptr; HRESULT hr = gen->EndGetEvent(r, &e);
        bool again = false;
        {   std::lock_guard<std::mutex> l(m);
            if (SUCCEEDED(hr) && e) { MediaEventType t = MEUnknown; e->GetType(&t); HRESULT st = S_OK; e->GetStatus(&st); if (FAILED(st)) err = st; else q.push_back(t); again = !stop; }
            else if (hr != MF_E_SHUTDOWN) err = hr;
        }
        if (e) e->Release();
        SetEvent(ev);
        if (again && FAILED(gen->BeginGetEvent(this, nullptr))) { std::lock_guard<std::mutex> l(m); if (!stop) err = E_FAIL; SetEvent(ev); }
        return S_OK;
    }
    bool start() { return SUCCEEDED(gen->BeginGetEvent(this, nullptr)); }
    bool pop(MediaEventType& t) { std::lock_guard<std::mutex> l(m); if (q.empty()) return false; t = q.front(); q.pop_front(); return true; }
    HRESULT error() { std::lock_guard<std::mutex> l(m); return err; }
};

// ---------------------------------------------------------------- hardware encoder
struct EncPkt { std::vector<uint8_t> data; int64_t idx = 0; bool key = false; };   // Annex B access unit; idx = the frame number it was given
struct MfVideoEncoder {
    std::wstring err, name; bool hevc = true; int w = 0, h = 0, fps = 60, gop = 120;
    std::vector<uint8_t> firstKey;                                    // the first keyframe, with the stream header in front (CodecPrivate is built from it)
    std::vector<uint8_t> seqHeader;                                   // VPS / SPS / PPS from the output type, if the encoder puts them there (Annex B)
    int64_t nIn = 0, nOut = 0;
    ~MfVideoEncoder() { close(); }
    void close() {
        if (sink) { { std::lock_guard<std::mutex> l(sink->m); sink->stop = true; } }
        if (t) { IMFShutdown* sd = nullptr; if (async && SUCCEEDED(t->QueryInterface(__uuidof(IMFShutdown), (void**)&sd)) && sd) { sd->Shutdown(); sd->Release(); } }
        if (sink) { sink->Release(); sink = nullptr; }
        if (api) { api->Release(); api = nullptr; }
        if (t) { t->Release(); t = nullptr; }
        if (mgr) { mgr->Release(); mgr = nullptr; }
        if (dev) { dev->Release(); dev = nullptr; }
    }
    // dev: the D3D11 device whose NV12 textures will be encoded (the encoder must be on the same GPU). vendorId: that GPU's
    // maker (its encoder is picked). rcMode: 0 quality (cq 1-51, lower is better, capped at maxMbps), 1 CBR at maxMbps,
    // 2 average avgMbps capped at maxMbps. speed 1 (fastest) .. 7 (best). gopFrames: keyframe interval.
    bool init(ID3D11Device* d3d, UINT vendorId, bool hevc_, int w_, int h_, int fps_, int rcMode, double maxMbps, double avgMbps, int cq, int speed, int gopFrames) {
        comInit();
        Lib& L = Lib::get(); if (!L.ok) { err = noMfText(); return false; }
        hevc = hevc_; w = w_; h = h_; fps = std::max(1, fps_); gop = std::max(1, gopFrames);
        dev = d3d; dev->AddRef();
        MFT_REGISTER_TYPE_INFO in{kMFMediaType_Video, kNV12}, out{kMFMediaType_Video, hevc ? kHEVC : kH264};
        IMFActivate** acts = nullptr; UINT32 n = 0;
        HRESULT hr = L.TEnumEx(kMFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &in, &out, &acts, &n);
        if (FAILED(hr) || !n) { if (acts) CoTaskMemFree(acts); acts = nullptr; n = 0; hr = L.TEnumEx(kMFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, nullptr, &out, &acts, &n); }
        if (FAILED(hr) || !n) { if (acts) CoTaskMemFree(acts); err = hevc ? L"This GPU has no hardware HEVC encoder that Windows can use (update the graphics driver)." : L"This GPU has no hardware H.264 encoder that Windows can use (update the graphics driver)."; return false; }
        wchar_t want[16]; swprintf(want, 16, L"VEN_%04X", vendorId);
        std::vector<UINT32> order;                                     // this GPU's maker first, then the rest
        for (UINT32 i = 0; i < n; i++) { wchar_t* v = nullptr; UINT32 l = 0; bool mine = false;
            if (SUCCEEDED(acts[i]->GetAllocatedString(kMFT_ENUM_HARDWARE_VENDOR_ID_Attribute, &v, &l)) && v) { mine = _wcsnicmp(v, want, 8) == 0; CoTaskMemFree(v); }
            if (mine) order.insert(order.begin(), i); else order.push_back(i); }
        std::wstring lastErr;
        for (UINT32 i : order) {
            if (t) { closeTransform(); }
            wchar_t* fn = nullptr; UINT32 fl = 0; name.clear();
            if (SUCCEEDED(acts[i]->GetAllocatedString(kMFT_FRIENDLY_NAME_Attribute, &fn, &fl)) && fn) { name = fn; CoTaskMemFree(fn); }
            if (FAILED(acts[i]->ActivateObject(__uuidof(IMFTransform), (void**)&t)) || !t) { t = nullptr; lastErr = L"couldn't start " + name; continue; }
            if (setup(rcMode, maxMbps, avgMbps, cq, speed)) break;
            lastErr = err; closeTransform();
        }
        for (UINT32 i = 0; i < n; i++) acts[i]->Release();
        CoTaskMemFree(acts);
        if (!t) { err = L"The GPU's hardware encoder refused the settings (" + lastErr + L"). Try a lower resolution, frame rate or bitrate."; return false; }
        err.clear(); return true;
    }
    // one frame: tex (NV12, w x h, on dev) is read by the encoder later - don't change it until done(that frame) is true
    bool encode(ID3D11Texture2D* tex, int64_t idx) {
        Lib& L = Lib::get();
        IMFMediaBuffer* b = nullptr; IMFSample* s = nullptr;
        if (FAILED(L.CreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), tex, 0, FALSE, &b)) || !b) { err = L"Couldn't hand the frame to the encoder."; return false; }
        { IMF2DBuffer* b2 = nullptr; DWORD len = 0; if (SUCCEEDED(b->QueryInterface(__uuidof(IMF2DBuffer), (void**)&b2)) && b2) { if (SUCCEEDED(b2->GetContiguousLength(&len))) b->SetCurrentLength(len); b2->Release(); } }
        if (FAILED(L.CreateSample(&s)) || !s) { b->Release(); err = L"Out of memory."; return false; }
        s->AddBuffer(b); b->Release();
        s->SetSampleTime(idx * 10000000LL / fps); s->SetSampleDuration(10000000LL / fps);
        if (!gopOk && (idx - lastKeyAsk >= gop || nIn == 0)) {           // the encoder ignored the keyframe interval: ask for each keyframe
            VARIANT v; memset(&v, 0, sizeof v); v.vt = VT_UI4; v.ulVal = 1; if (api) api->SetValue(&kCAPI_AVEncVideoForceKeyFrame, &v); lastKeyAsk = idx;
        }
        bool ok = false;
        if (async) {
            if (!pump([&] { return needIn > 0; }, 3000)) { s->Release(); if (err.empty()) err = L"The hardware encoder stopped responding."; return false; }
            needIn--;
            HRESULT hr = t->ProcessInput(0, s, 0);
            ok = SUCCEEDED(hr); if (!ok) err = L"The hardware encoder refused a frame.";
        } else {
            HRESULT hr = t->ProcessInput(0, s, 0);
            if (hr == MF_E_NOTACCEPTING) { if (!pullSync()) { s->Release(); return false; } hr = t->ProcessInput(0, s, 0); }
            ok = SUCCEEDED(hr); if (!ok) err = L"The hardware encoder refused a frame.";
            if (ok) ok = pullSync();
        }
        s->Release();
        if (ok) nIn++;
        return ok;
    }
    // can it take a frame right now (never waits)? Capture skips a frame rather than wait for a busy encoder
    bool wantsInput() { if (!async) return true; if (!pump([] { return false; }, 0)) return false; return needIn > 0; }
    // waits up to ms for the encoder to ask for a frame (its request arrives through a callback, a moment after it's ready)
    bool waitInput(int ms) { if (!async) return true; return pump([&] { return needIn > 0; }, std::max(0, ms)) && needIn > 0; }
    // finished access units so far (never waits)
    bool poll(std::vector<EncPkt>& outv) {
        bool ok = async ? pump([] { return false; }, 0) : pullSync();
        while (!ready.empty()) { outv.push_back(std::move(ready.front())); ready.pop_front(); }
        return ok;
    }
    // waits (up to ms) until at least `count` frames have come out
    bool waitOut(int64_t count, int ms) {
        if (nOut >= count) return true;
        if (async) return pump([&] { return nOut >= count; }, ms) && nOut >= count;
        return pullSync();                                            // synchronous: it took the frame in ProcessInput already
    }
    bool flush(std::vector<EncPkt>& outv) {
        if (!t) return false;
        t->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        drained = false;
        bool ok = SUCCEEDED(t->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0));
        if (ok) ok = async ? pump([&] { return drained; }, 10000) : pullSync();
        while (!ready.empty()) { outv.push_back(std::move(ready.front())); ready.pop_front(); }
        return ok;
    }

private:
    IMFTransform* t = nullptr; ICodecAPI* api = nullptr; IMFDXGIDeviceManager* mgr = nullptr; ID3D11Device* dev = nullptr; EventSink* sink = nullptr;
    UINT token = 0; bool async = false, provides = false, drained = false, gopOk = false; DWORD outSize = 0; int needIn = 0; int64_t lastKeyAsk = -1000000;
    std::deque<EncPkt> ready;
    void closeTransform() {
        if (sink) { { std::lock_guard<std::mutex> l(sink->m); sink->stop = true; } }
        if (t && async) { IMFShutdown* sd = nullptr; if (SUCCEEDED(t->QueryInterface(__uuidof(IMFShutdown), (void**)&sd)) && sd) { sd->Shutdown(); sd->Release(); } }
        if (sink) { sink->Release(); sink = nullptr; }
        if (api) { api->Release(); api = nullptr; }
        if (t) { t->Release(); t = nullptr; }
        if (mgr) { mgr->Release(); mgr = nullptr; }
        async = provides = drained = gopOk = false; needIn = 0;
    }
    bool setVal(const GUID& g, UINT32 v) { if (!api) return false; VARIANT x; memset(&x, 0, sizeof x); x.vt = VT_UI4; x.ulVal = v; return SUCCEEDED(api->SetValue(&g, &x)); }
    bool setBool(const GUID& g, bool v) { if (!api) return false; VARIANT x; memset(&x, 0, sizeof x); x.vt = VT_BOOL; x.boolVal = v ? VARIANT_TRUE : VARIANT_FALSE; return SUCCEEDED(api->SetValue(&g, &x)); }
    bool setup(int rcMode, double maxMbps, double avgMbps, int cq, int speed) {
        Lib& L = Lib::get();
        IMFAttributes* at = nullptr;
        if (SUCCEEDED(t->GetAttributes(&at)) && at) { UINT32 a = 0; async = SUCCEEDED(at->GetUINT32(kMF_TRANSFORM_ASYNC, &a)) && a; if (async) at->SetUINT32(kMF_TRANSFORM_ASYNC_UNLOCK, TRUE); at->Release(); }
        if (FAILED(L.CreateDXGIDeviceManager(&token, &mgr)) || !mgr || FAILED(mgr->ResetDevice(dev, token))) { err = L"no D3D11 device manager"; return false; }
        if (FAILED(t->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)mgr))) { err = L"the encoder can't take GPU frames"; return false; }
        if (FAILED(t->QueryInterface(kIID_ICodecAPI, (void**)&api))) api = nullptr;
        const UINT32 maxB = (UINT32)std::min(4.0e9, std::max(0.2, maxMbps) * 1e6), avgB = (UINT32)std::min(4.0e9, std::max(0.2, avgMbps > 0 ? avgMbps : maxMbps * 0.6) * 1e6);
        // rate control, keyframes, no B-frames: set before the media types (several encoders only read them then) and again after
        // (others only take them once the types are set); whichever works
        auto codec = [&] {
            if (rcMode == 1) { setVal(kCAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR); setVal(kCAPI_AVEncCommonMeanBitRate, maxB); }
            else if (rcMode == 0 && setVal(kCAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_Quality)) {
                setVal(kCAPI_AVEncCommonQuality, (UINT32)std::max(1, std::min(100, (int)std::lround(100.0 - (std::max(1, std::min(51, cq)) - 1) * 2.0))));   // NVENC CQ 1..51 -> 100..0
                setVal(kCAPI_AVEncCommonMaxBitRate, maxB);
            } else { setVal(kCAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_PeakConstrainedVBR); setVal(kCAPI_AVEncCommonMeanBitRate, std::min(avgB, maxB)); setVal(kCAPI_AVEncCommonMaxBitRate, maxB); }
            setVal(kCAPI_AVEncCommonBufferSize, maxB);
            if (setVal(kCAPI_AVEncMPVGOPSize, (UINT32)gop)) gopOk = true;
            setVal(kCAPI_AVEncMPVDefaultBPictureCount, 0);               // no reordering: frames come out in order, one per input
            setBool(kCAPI_AVLowLatencyMode, true);
            setVal(kCAPI_AVEncCommonQualityVsSpeed, (UINT32)std::max(0, std::min(100, (speed - 1) * 100 / 6)));
        };
        codec();
        // output type, then input type
        IMFMediaType* o = nullptr; if (FAILED(L.CreateMediaType(&o)) || !o) { err = L"out of memory"; return false; }
        o->SetGUID(kMF_MT_MAJOR_TYPE, kMFMediaType_Video); o->SetGUID(kMF_MT_SUBTYPE, hevc ? kHEVC : kH264);
        o->SetUINT32(kMF_MT_AVG_BITRATE, rcMode == 1 ? maxB : std::min(avgB, maxB));
        o->SetUINT64(kMF_MT_FRAME_SIZE, ((UINT64)w << 32) | (UINT32)h); o->SetUINT64(kMF_MT_FRAME_RATE, ((UINT64)fps << 32) | 1u);
        o->SetUINT64(kMF_MT_PIXEL_ASPECT_RATIO, (1ull << 32) | 1u); o->SetUINT32(kMF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        o->SetUINT32(kMF_MT_MPEG2_PROFILE, hevc ? (UINT32)eAVEncH265VProfile_Main_420_8 : (UINT32)eAVEncH264VProfile_High);
        HRESULT hr = t->SetOutputType(0, o, 0);
        if (FAILED(hr)) { o->DeleteItem(kMF_MT_MPEG2_PROFILE); hr = t->SetOutputType(0, o, 0); }   // some take no profile
        o->Release();
        if (FAILED(hr)) { wchar_t b[96]; swprintf(b, 96, L"%dx%d at %d fps not accepted (0x%08X)", w, h, fps, (unsigned)hr); err = b; return false; }
        IMFMediaType* i = nullptr; bool setIn = false;
        for (DWORD k = 0; !setIn && SUCCEEDED(t->GetInputAvailableType(0, k, &i)) && i; k++) {   // the encoder's own NV12 type, with our size
            GUID sub{}; i->GetGUID(kMF_MT_SUBTYPE, &sub);
            if (sub == kNV12) { i->SetUINT64(kMF_MT_FRAME_SIZE, ((UINT64)w << 32) | (UINT32)h); i->SetUINT64(kMF_MT_FRAME_RATE, ((UINT64)fps << 32) | 1u); setIn = SUCCEEDED(t->SetInputType(0, i, 0)); }
            i->Release(); i = nullptr;
        }
        if (!setIn) {
            if (FAILED(L.CreateMediaType(&i)) || !i) { err = L"out of memory"; return false; }
            i->SetGUID(kMF_MT_MAJOR_TYPE, kMFMediaType_Video); i->SetGUID(kMF_MT_SUBTYPE, kNV12);
            i->SetUINT64(kMF_MT_FRAME_SIZE, ((UINT64)w << 32) | (UINT32)h); i->SetUINT64(kMF_MT_FRAME_RATE, ((UINT64)fps << 32) | 1u);
            i->SetUINT64(kMF_MT_PIXEL_ASPECT_RATIO, (1ull << 32) | 1u); i->SetUINT32(kMF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            setIn = SUCCEEDED(t->SetInputType(0, i, 0)); i->Release();
        }
        if (!setIn) { err = L"NV12 input not accepted"; return false; }
        codec();
        refreshStreamInfo();
        if (async) { IMFMediaEventGenerator* g = nullptr; if (FAILED(t->QueryInterface(__uuidof(IMFMediaEventGenerator), (void**)&g)) || !g) { err = L"no events from the encoder"; return false; }
                     sink = new EventSink(g); g->Release(); if (!sink->start()) { err = L"no events from the encoder"; return false; } }
        t->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        t->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        return true;
    }
    void refreshStreamInfo() {
        MFT_OUTPUT_STREAM_INFO si{}; if (SUCCEEDED(t->GetOutputStreamInfo(0, &si))) { provides = (si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0; outSize = si.cbSize; }
    }
    // handles events until cond() or ms passed (ms 0: just what's there)
    template <class C> bool pump(C cond, int ms) {
        // (to the millisecond: Windows' tick count moves in steps of 15 ms, several frames long)
        static const double tick = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1000.0 / (double)f.QuadPart; }();
        auto at = [] { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (double)t.QuadPart * tick; };
        const double end = at() + ms;
        for (;;) {
            MediaEventType e;
            while (sink->pop(e)) {
                if (e == METransformNeedInput) needIn++;
                else if (e == METransformHaveOutput) { if (!pullOne()) return false; }
                else if (e == METransformDrainComplete) drained = true;
            }
            if (FAILED(sink->error())) { err = L"The hardware encoder reported an error."; return false; }
            if (cond()) return true;
            const double now = at(); if (now >= end) return ms == 0;
            WaitForSingleObject(sink->ev, (DWORD)std::min(std::ceil(end - now), 100.0));
        }
    }
    // one ProcessOutput; 1 = got one, 0 = needs more input, -1 = error
    int pullRaw() {
        Lib& L = Lib::get();
        for (int tries = 0; tries < 3; tries++) {
            IMFSample* own = nullptr; IMFMediaBuffer* ob = nullptr;
            if (!provides) {
                if (FAILED(L.CreateSample(&own)) || FAILED(L.CreateMemoryBuffer(std::max<DWORD>(outSize, (DWORD)std::max(1 << 20, w * h * 2)), &ob)) || FAILED(own->AddBuffer(ob))) { if (own) own->Release(); if (ob) ob->Release(); err = L"Out of memory."; return -1; }
            }
            MFT_OUTPUT_DATA_BUFFER db{}; db.pSample = own; DWORD st = 0;
            HRESULT hr = t->ProcessOutput(0, 1, &db, &st);
            if (db.pEvents) { db.pEvents->Release(); db.pEvents = nullptr; }
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {                  // the encoder changed its output type: take it as it is
                if (db.pSample && db.pSample != own) db.pSample->Release();
                if (own) own->Release(); if (ob) ob->Release();
                IMFMediaType* nt = nullptr; if (SUCCEEDED(t->GetOutputAvailableType(0, 0, &nt)) && nt) { t->SetOutputType(0, nt, 0); nt->Release(); }
                refreshStreamInfo(); continue;
            }
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) { if (own) own->Release(); if (ob) ob->Release(); return 0; }
            if (FAILED(hr)) { if (db.pSample && db.pSample != own) db.pSample->Release(); if (own) own->Release(); if (ob) ob->Release(); err = L"The hardware encoder failed."; return -1; }
            IMFSample* got = db.pSample;
            if (got) {
                EncPkt p; LONGLONG ts = 0; UINT32 cp = 0;
                if (SUCCEEDED(got->GetSampleTime(&ts))) p.idx = (ts * fps + 5000000) / 10000000; else p.idx = nOut;
                p.key = SUCCEEDED(got->GetUINT32(kMFSampleExtension_CleanPoint, &cp)) && cp;
                IMFMediaBuffer* cb = nullptr;
                if (SUCCEEDED(got->ConvertToContiguousBuffer(&cb)) && cb) { BYTE* d = nullptr; DWORD len = 0; if (SUCCEEDED(cb->Lock(&d, nullptr, &len))) { p.data.assign(d, d + len); cb->Unlock(); } cb->Release(); }
                if (!p.data.empty()) {
                    if (!p.key && nOut == 0) p.key = true;            // the first frame is always a keyframe
                    if (seqHeader.empty()) { IMFMediaType* ct = nullptr; UINT32 sz = 0;
                        if (SUCCEEDED(t->GetOutputCurrentType(0, &ct)) && ct) { if (SUCCEEDED(ct->GetBlobSize(kMF_MT_MPEG_SEQUENCE_HEADER, &sz)) && sz && sz < (1u << 20)) {
                            seqHeader.resize(sz); if (FAILED(ct->GetBlob(kMF_MT_MPEG_SEQUENCE_HEADER, seqHeader.data(), sz, nullptr))) seqHeader.clear(); } ct->Release(); } }
                    if (p.key && firstKey.empty()) { firstKey = seqHeader; firstKey.insert(firstKey.end(), p.data.begin(), p.data.end()); }
                    ready.push_back(std::move(p)); nOut++;
                }
                if (got != own) got->Release();
            }
            if (own) own->Release(); if (ob) ob->Release();
            return 1;
        }
        return 0;
    }
    bool pullOne() { return pullRaw() >= 0; }
    bool pullSync() { for (;;) { int r = pullRaw(); if (r < 0) return false; if (r == 0) return true; } }
};

// ---------------------------------------------------------------- decoder (frames to memory, NV12)
struct MfVideoDecoder {
    std::wstring err; bool hw = false;                                // hw: DXVA hardware decoding is on
    int W = 0, H = 0;                                                 // the picture (display) size
    std::unique_ptr<FfAv1> ff;                                        // AV1
    std::unique_ptr<DxvaHevc> dx;                                     // Windows has no HEVC decoder: the GPU's own, driven directly
    ~MfVideoDecoder() { close(); }
    bool useDx(int w, int h, const std::wstring& why) {               // the fallback for HEVC
        dx.reset(new DxvaHevc());
        if (dx->init(w, h)) { W = w; H = h; hw = true; err.clear(); return true; }
        err = why + L" " + dx->err; dx.reset(); return false;
    }
    void close() {
        dx.reset(); ff.reset();
        if (t) { t->Release(); t = nullptr; } if (mgr) { mgr->Release(); mgr = nullptr; }
        if (stage) { stage->Release(); stage = nullptr; } if (ctx) { ctx->Release(); ctx = nullptr; } if (dev) { dev->Release(); dev = nullptr; }
    }
    // codec: 0 H.264, 1 HEVC, 2 AV1 (VidCodec in blend.h). tryHw: DXVA when it works (software decoding otherwise)
    bool init(int codec, int w, int h, double fps, bool tryHw = true) {
        if (codec == 2) { close(); hw = false; W = w; H = h; ff.reset(new FfAv1()); if (ff->init(w, h)) return true; err = ff->err; ff.reset(); return false; }
        const bool hevc = codec == 1;
        comInit();
        Lib& L = Lib::get(); if (!L.ok) { if (hevc) return useDx(w, h, noMfText()); err = noMfText(); return false; }
        W = w; H = h;
        MFT_REGISTER_TYPE_INFO in{kMFMediaType_Video, hevc ? kHEVC : kH264}, out{kMFMediaType_Video, kNV12};
        IMFActivate** acts = nullptr; UINT32 n = 0;
        HRESULT hr = L.TEnumEx(kMFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER, &in, &out, &acts, &n);
        if (FAILED(hr) || !n) { if (acts) CoTaskMemFree(acts);
            if (hevc) return useDx(w, h, L"Windows has no HEVC decoder here, and the GPU's couldn't be used either:");   // no Store extension needed
            err = L"Windows' H.264 decoder isn't available (Windows N edition: install the Media Feature Pack)."; return false; }
        for (UINT32 i = 0; i < n && !t; i++) if (FAILED(acts[i]->ActivateObject(__uuidof(IMFTransform), (void**)&t))) t = nullptr;
        for (UINT32 i = 0; i < n; i++) acts[i]->Release();
        CoTaskMemFree(acts);
        if (!t) { err = L"Windows' video decoder didn't start."; return false; }
        if (tryHw) {                                                  // DXVA: the GPU decodes, frames are copied back to memory
            IMFAttributes* at = nullptr; UINT32 aware = 0;
            if (SUCCEEDED(t->GetAttributes(&at)) && at) { at->GetUINT32(kMF_SA_D3D11_AWARE, &aware); at->Release(); }   // (no low-latency mode: it can break B-frame order)
            if (aware && makeDevice(nullptr, &dev, &ctx) && SUCCEEDED(L.CreateDXGIDeviceManager(&token, &mgr)) && mgr && SUCCEEDED(mgr->ResetDevice(dev, token))
                && SUCCEEDED(t->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)mgr))) hw = true;
            else { if (mgr) { mgr->Release(); mgr = nullptr; } if (ctx) { ctx->Release(); ctx = nullptr; } if (dev) { dev->Release(); dev = nullptr; } }
        }
        IMFMediaType* it = nullptr; if (FAILED(L.CreateMediaType(&it)) || !it) { err = L"Out of memory."; return false; }
        it->SetGUID(kMF_MT_MAJOR_TYPE, kMFMediaType_Video); it->SetGUID(kMF_MT_SUBTYPE, hevc ? kHEVC : kH264);
        it->SetUINT64(kMF_MT_FRAME_SIZE, ((UINT64)w << 32) | (UINT32)h);
        const UINT32 fn = (UINT32)std::lround(std::max(1.0, fps) * 1000.0); it->SetUINT64(kMF_MT_FRAME_RATE, ((UINT64)fn << 32) | 1000u);
        it->SetUINT32(kMF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        hr = t->SetInputType(0, it, 0); it->Release();
        if (FAILED(hr) && hw) {                                       // the hardware path refused this clip: software
            t->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0); hw = false;
            if (mgr) { mgr->Release(); mgr = nullptr; }
            if (SUCCEEDED(L.CreateMediaType(&it)) && it) { it->SetGUID(kMF_MT_MAJOR_TYPE, kMFMediaType_Video); it->SetGUID(kMF_MT_SUBTYPE, hevc ? kHEVC : kH264);
                it->SetUINT64(kMF_MT_FRAME_SIZE, ((UINT64)w << 32) | (UINT32)h); it->SetUINT64(kMF_MT_FRAME_RATE, ((UINT64)fn << 32) | 1000u);
                it->SetUINT32(kMF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive); hr = t->SetInputType(0, it, 0); it->Release(); }
        }
        if (FAILED(hr)) { err = L"Windows' decoder doesn't take this video (size or format)."; return false; }
        if (!pickOutput()) return false;
        t->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        t->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        return true;
    }
    // one access unit (Annex B, parameter sets before a keyframe), time in ms. onFrame(Y, UV, pitch, time ms) for every picture
    // that comes out (display order). false: a decoder error (err)
    using FrameFn = std::function<bool(const uint8_t*, const uint8_t*, int, int64_t)>;
    bool push(const uint8_t* au, size_t n, int64_t tms, bool key, const FrameFn& onFrame) {
        if (ff) { ff->stopped = stopped; bool ok = ff->push(au, n, tms, onFrame); stopped = ff->stopped; if (!ok) err = ff->err; return ok; }
        if (dx) { dx->stopped = stopped; bool ok = dx->push(au, n, tms, key, onFrame); stopped = dx->stopped; if (!ok) err = dx->err; return ok; }
        Lib& L = Lib::get();
        IMFSample* s = nullptr; IMFMediaBuffer* b = nullptr; BYTE* d = nullptr;
        if (FAILED(L.CreateSample(&s)) || FAILED(L.CreateMemoryBuffer((DWORD)n, &b)) || FAILED(b->Lock(&d, nullptr, nullptr))) { if (s) s->Release(); if (b) b->Release(); err = L"Out of memory."; return false; }
        memcpy(d, au, n); b->Unlock(); b->SetCurrentLength((DWORD)n); s->AddBuffer(b); b->Release();
        s->SetSampleTime(tms * 10000); if (key) s->SetUINT32(kMFSampleExtension_CleanPoint, 1);
        HRESULT hr = t->ProcessInput(0, s, 0);
        if (hr == MF_E_NOTACCEPTING) { if (!pull(onFrame)) { s->Release(); return false; } hr = t->ProcessInput(0, s, 0); }
        s->Release();
        if (FAILED(hr)) { err = L"The video decoder refused the clip's data."; return false; }
        return pull(onFrame);
    }
    bool drain(const FrameFn& onFrame) {                              // the pictures still held back (end of a run of frames)
        if (ff) { ff->stopped = stopped; bool ok = ff->drain(onFrame); stopped = ff->stopped; if (!ok) err = ff->err; return ok; }
        if (dx) { dx->stopped = stopped; bool ok = dx->drain(onFrame); stopped = dx->stopped; return ok; }
        t->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0); t->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
        bool ok = pull(onFrame);
        t->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);      // ready for more
        return ok;
    }
    void discard() { if (ff) { ff->discard(); return; } if (dx) { dx->discard(); return; } if (t) { t->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0); t->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0); } }   // jump: drop what's queued
    bool stopped = false;                                             // onFrame returned false: no more frames wanted

private:
    IMFTransform* t = nullptr; IMFDXGIDeviceManager* mgr = nullptr; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; ID3D11Texture2D* stage = nullptr;
    UINT token = 0; bool provides = false; DWORD outSize = 0; int oW = 0, oH = 0; LONG stride = 0; std::vector<uint8_t> frame;
    bool pickOutput() {
        IMFMediaType* ot = nullptr; bool set = false;
        for (DWORD k = 0; !set && SUCCEEDED(t->GetOutputAvailableType(0, k, &ot)) && ot; k++) {
            GUID sub{}; ot->GetGUID(kMF_MT_SUBTYPE, &sub);
            if (sub == kNV12 && SUCCEEDED(t->SetOutputType(0, ot, 0))) {
                set = true; UINT64 fs = 0; if (SUCCEEDED(ot->GetUINT64(kMF_MT_FRAME_SIZE, &fs))) { oW = (int)(fs >> 32); oH = (int)(UINT32)fs; } else { oW = W; oH = H; }
                UINT32 st = 0; stride = SUCCEEDED(ot->GetUINT32(kMF_MT_DEFAULT_STRIDE, &st)) ? (LONG)(INT32)st : oW;
                if (stride <= 0) stride = oW;
            }
            ot->Release(); ot = nullptr;
        }
        if (!set) { err = L"Windows' decoder can't output NV12."; return false; }
        MFT_OUTPUT_STREAM_INFO si{}; if (SUCCEEDED(t->GetOutputStreamInfo(0, &si))) { provides = (si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0; outSize = si.cbSize; }
        if (stage) { stage->Release(); stage = nullptr; }
        return true;
    }
    bool emit(IMFSample* s, const FrameFn& onFrame) {
        LONGLONG ts = 0; s->GetSampleTime(&ts); const int64_t tms = (ts + 5000) / 10000;
        IMFMediaBuffer* b = nullptr; if (FAILED(s->GetBufferByIndex(0, &b)) || !b) return true;
        const int cw = std::min(W, oW), ch = std::min(H, oH);
        frame.resize((size_t)W * H * 3 / 2);
        uint8_t* fy = frame.data(); uint8_t* fuv = frame.data() + (size_t)W * H;
        bool got = false;
        IMFDXGIBuffer* db = nullptr;
        if (hw && SUCCEEDED(b->QueryInterface(__uuidof(IMFDXGIBuffer), (void**)&db)) && db) {   // GPU picture: copy it back
            ID3D11Texture2D* tex = nullptr; UINT sub = 0;
            if (SUCCEEDED(db->GetResource(__uuidof(ID3D11Texture2D), (void**)&tex)) && tex && SUCCEEDED(db->GetSubresourceIndex(&sub))) {
                D3D11_TEXTURE2D_DESC td{}; tex->GetDesc(&td);
                if (stage) { D3D11_TEXTURE2D_DESC sd{}; stage->GetDesc(&sd); if (sd.Width != td.Width || sd.Height != td.Height || sd.Format != td.Format) { stage->Release(); stage = nullptr; } }
                if (!stage) { D3D11_TEXTURE2D_DESC sd = td; sd.ArraySize = 1; sd.MipLevels = 1; sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; sd.MiscFlags = 0;
                              if (FAILED(dev->CreateTexture2D(&sd, nullptr, &stage))) stage = nullptr; }
                if (stage && td.Format == DXGI_FORMAT_NV12) {
                    ctx->CopySubresourceRegion(stage, 0, 0, 0, 0, tex, sub, nullptr);
                    D3D11_MAPPED_SUBRESOURCE m{};
                    if (SUCCEEDED(ctx->Map(stage, 0, D3D11_MAP_READ, 0, &m))) {
                        const uint8_t* y = (const uint8_t*)m.pData; const uint8_t* uv = y + (size_t)m.RowPitch * td.Height;
                        for (int r = 0; r < ch; r++) memcpy(fy + (size_t)r * W, y + (size_t)r * m.RowPitch, (size_t)cw);
                        for (int r = 0; r < ch / 2; r++) memcpy(fuv + (size_t)r * W, uv + (size_t)r * m.RowPitch, (size_t)cw);
                        ctx->Unmap(stage, 0); got = true;
                    }
                }
            }
            if (tex) tex->Release();
            db->Release();
        }
        if (!got) {                                                   // memory picture
            IMF2DBuffer* b2 = nullptr; BYTE* p = nullptr; LONG pitch = 0;
            if (SUCCEEDED(b->QueryInterface(__uuidof(IMF2DBuffer), (void**)&b2)) && b2 && SUCCEEDED(b2->Lock2D(&p, &pitch)) && pitch > 0) {
                const uint8_t* uv = p + (size_t)pitch * oH;
                for (int r = 0; r < ch; r++) memcpy(fy + (size_t)r * W, p + (size_t)r * pitch, (size_t)cw);
                for (int r = 0; r < ch / 2; r++) memcpy(fuv + (size_t)r * W, uv + (size_t)r * pitch, (size_t)cw);
                b2->Unlock2D(); got = true;
            } else {
                BYTE* q = nullptr; DWORD len = 0;
                if (SUCCEEDED(b->Lock(&q, nullptr, &len))) {
                    const size_t need = (size_t)stride * oH * 3 / 2;
                    if (len >= need) { const uint8_t* uv = q + (size_t)stride * oH;
                        for (int r = 0; r < ch; r++) memcpy(fy + (size_t)r * W, q + (size_t)r * stride, (size_t)cw);
                        for (int r = 0; r < ch / 2; r++) memcpy(fuv + (size_t)r * W, uv + (size_t)r * stride, (size_t)cw);
                        got = true; }
                    b->Unlock();
                }
            }
            if (b2) b2->Release();
        }
        b->Release();
        if (!got) { err = L"Couldn't read a decoded picture."; return false; }
        if (!stopped && !onFrame(fy, fuv, W, tms)) stopped = true;
        return true;
    }
    bool pull(const FrameFn& onFrame) {
        Lib& L = Lib::get();
        for (;;) {
            IMFSample* own = nullptr; IMFMediaBuffer* ob = nullptr;
            if (!provides) {
                const DWORD sz = std::max<DWORD>(outSize, (DWORD)((size_t)std::max(stride, (LONG)oW) * std::max(oH, H) * 3 / 2));
                if (FAILED(L.CreateSample(&own)) || FAILED(L.CreateMemoryBuffer(sz, &ob)) || FAILED(own->AddBuffer(ob))) { if (own) own->Release(); if (ob) ob->Release(); err = L"Out of memory."; return false; }
            }
            MFT_OUTPUT_DATA_BUFFER db{}; db.pSample = own; DWORD st = 0;
            HRESULT hr = t->ProcessOutput(0, 1, &db, &st);
            if (db.pEvents) { db.pEvents->Release(); db.pEvents = nullptr; }
            IMFSample* got = db.pSample;
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) { if (got && got != own) got->Release(); if (own) own->Release(); if (ob) ob->Release(); return true; }
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) { if (got && got != own) got->Release(); if (own) own->Release(); if (ob) ob->Release(); if (!pickOutput()) return false; continue; }
            if (FAILED(hr)) { if (got && got != own) got->Release(); if (own) own->Release(); if (ob) ob->Release(); err = L"The video decoder failed on this clip."; return false; }
            bool ok = got ? emit(got, onFrame) : true;
            if (got && got != own) got->Release();
            if (own) own->Release(); if (ob) ob->Release();
            if (!ok) return false;
        }
    }
};

// ---------------------------------------------------------------- NV12 resize (CPU): area average when shrinking, bilinear otherwise
static inline void nv12Scale(const uint8_t* sy, const uint8_t* suv, int sp, int sw, int sh, uint8_t* dy, uint8_t* duv, int dp, int dw, int dh) {
    auto plane = [](const uint8_t* s, int sp2, int sw2, int sh2, uint8_t* d, int dp2, int dw2, int dh2, int comps) {
        const double fx = (double)sw2 / dw2, fy = (double)sh2 / dh2;
        if (fx >= 1.0 && fy >= 1.0) {                                  // area average
            for (int y = 0; y < dh2; y++) {
                const int y0 = (int)(y * fy), y1 = std::max(y0 + 1, std::min(sh2, (int)((y + 1) * fy)));
                for (int x = 0; x < dw2; x++) {
                    const int x0 = (int)(x * fx), x1 = std::max(x0 + 1, std::min(sw2, (int)((x + 1) * fx)));
                    for (int c = 0; c < comps; c++) {
                        unsigned sum = 0, cnt = 0;
                        for (int yy = y0; yy < y1; yy++) { const uint8_t* r = s + (size_t)yy * sp2; for (int xx = x0; xx < x1; xx++) { sum += r[xx * comps + c]; cnt++; } }
                        d[(size_t)y * dp2 + x * comps + c] = (uint8_t)((sum + cnt / 2) / std::max(1u, cnt));
                    }
                }
            }
        } else {                                                       // bilinear, rows split over the CPU's cores (4K upscales)
          auto rows = [&](int ya, int yb) {
            for (int y = ya; y < yb; y++) {
                const double syf = std::max(0.0, (y + 0.5) * fy - 0.5); const int y0 = std::min(sh2 - 1, (int)syf), y1 = std::min(sh2 - 1, y0 + 1); const double wy = syf - y0;
                for (int x = 0; x < dw2; x++) {
                    const double sxf = std::max(0.0, (x + 0.5) * fx - 0.5); const int x0 = std::min(sw2 - 1, (int)sxf), x1 = std::min(sw2 - 1, x0 + 1); const double wx = sxf - x0;
                    for (int c = 0; c < comps; c++) {
                        const double a = s[(size_t)y0 * sp2 + x0 * comps + c], b = s[(size_t)y0 * sp2 + x1 * comps + c], cc = s[(size_t)y1 * sp2 + x0 * comps + c], dd = s[(size_t)y1 * sp2 + x1 * comps + c];
                        d[(size_t)y * dp2 + x * comps + c] = (uint8_t)std::lround((a * (1 - wx) + b * wx) * (1 - wy) + (cc * (1 - wx) + dd * wx) * wy);
                    }
                }
            }
          };
          const int nt = std::max(1, std::min(16, (int)std::thread::hardware_concurrency()));
          if (nt == 1 || (size_t)dw2 * dh2 < 500000) rows(0, dh2);
          else { std::vector<std::thread> th; for (int k = 0; k < nt; k++) th.emplace_back(rows, dh2 * k / nt, dh2 * (k + 1) / nt); for (auto& t : th) t.join(); }
        }
    };
    plane(sy, sp, sw, sh, dy, dp, dw, dh, 1);
    plane(suv, sp, sw / 2, sh / 2, duv, dp, dw / 2, dh / 2, 2);
}

// A D3D11 device plus NV12 upload textures, for encoding frames that are in memory (blur and export without CUDA)
struct MemFrameEncoder {
    std::wstring err; MfVideoEncoder enc; int w = 0, h = 0;
    static const int NT = 6;
    ~MemFrameEncoder() { enc.close(); for (auto& x : tex) if (x) x->Release(); if (stage) stage->Release(); if (ctx) ctx->Release(); if (dev) dev->Release(); }
    bool init(bool hevc, int w_, int h_, int fps, int rcMode, double maxMbps, double avgMbps, int cq, int speed, int gopFrames) {
        w = w_; h = h_;
        // the GPU with an encoder: the first non-software adapter (the one Windows prefers)
        IDXGIFactory1* f = nullptr; IDXGIAdapter1* ad = nullptr; UINT vendor = 0;
        if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f)) && f) {
            for (UINT a = 0; !ad; a++) { IDXGIAdapter1* x = nullptr; if (f->EnumAdapters1(a, &x) != S_OK) break; DXGI_ADAPTER_DESC1 d{}; x->GetDesc1(&d);
                if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) { ad = x; vendor = d.VendorId; } else x->Release(); }
            f->Release();
        }
        const bool ok = makeDevice(ad, &dev, &ctx); if (ad) ad->Release();
        if (!ok) { err = L"Couldn't open the GPU (Direct3D 11)."; return false; }
        D3D11_TEXTURE2D_DESC td{}; td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        for (auto& x : tex) if (FAILED(dev->CreateTexture2D(&td, nullptr, &x))) { td.BindFlags = 0; if (FAILED(dev->CreateTexture2D(&td, nullptr, &x))) { err = L"The GPU can't make NV12 frames."; return false; } }
        D3D11_TEXTURE2D_DESC sd = td; sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(dev->CreateTexture2D(&sd, nullptr, &stage))) { err = L"The GPU can't make NV12 frames."; return false; }
        if (!enc.init(dev, vendor, hevc, w, h, fps, rcMode, maxMbps, avgMbps, cq, speed, gopFrames)) { err = enc.err; return false; }
        return true;
    }
    // frame in memory (NV12, pitch) -> encoder; finished access units are added to out
    bool encode(const uint8_t* y, const uint8_t* uv, int pitch, int64_t idx, std::vector<EncPkt>& out) {
        const int k = (int)(n % NT);
        if (n >= NT && !enc.waitOut(n - NT + 1, 5000)) { err = enc.err.empty() ? L"The hardware encoder stopped responding." : enc.err; return false; }   // that texture is free again
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx->Map(stage, 0, D3D11_MAP_WRITE, 0, &m))) { err = L"GPU upload failed."; return false; }
        uint8_t* dy = (uint8_t*)m.pData; uint8_t* duv = dy + (size_t)m.RowPitch * h;
        for (int r = 0; r < h; r++) memcpy(dy + (size_t)r * m.RowPitch, y + (size_t)r * pitch, (size_t)w);
        for (int r = 0; r < h / 2; r++) memcpy(duv + (size_t)r * m.RowPitch, uv + (size_t)r * pitch, (size_t)w);
        ctx->Unmap(stage, 0);
        ctx->CopyResource(tex[k], stage); ctx->Flush();
        if (!enc.encode(tex[k], idx)) { err = enc.err; return false; }
        n++;
        return enc.poll(out) || (err = enc.err, false);
    }
    bool finish(std::vector<EncPkt>& out) { if (!enc.flush(out)) { err = enc.err.empty() ? L"The hardware encoder failed at the end." : enc.err; return false; } return true; }
private:
    ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; ID3D11Texture2D* tex[NT] = {}; ID3D11Texture2D* stage = nullptr; int64_t n = 0;
};

}  // namespace gmf
#endif
