// A stand-in for NVIDIA's driver: nvcuda.dll, nvcuvid.dll and nvEncodeAPI64.dll in one, so the whole blur (src/blend.h: decoding, the kernels with exactly
// the arguments they are given, encoding, the file) runs on a PC without such a card. The kernels are src/kernels.cu itself, compiled for the CPU and run a
// thread after the other; every buffer ends at a page nothing may touch. The "decoder" hands out the pictures of a raw file, the "encoder" writes what it
// is given to another.
//   build: see test/fake_nvidia.sh (Windows DLLs, three copies of this one). FK_NV12=frames in display order (NV12), FK_W FK_H FK_FPS of that clip,
//   FK_OUT=file for the encoder's pictures (FK_OUT2.. for a second, third session), FK_PS / FK_PS264=an HEVC / H.264 Annex B file whose first units are the parameter sets,
//   FK_VRAM=MB of graphics memory in all (4096), FK_USED=MB others have, FK_THREADS (2), FK_SLOW=ms a launch takes at least, FK_FAIL=n: the n-th launch fails
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>
#include <atomic>
#include "ffnvcodec/dynlink_loader.h"
#include "ffnvcodec/nvEncodeAPI.h"
#define FK_E(n) ((CUresult)(n))
#define CUDA_ERROR_INVALID_VALUE FK_E(1)
#define CUDA_ERROR_OUT_OF_MEMORY FK_E(2)
#ifndef CUDA_ERROR_NOT_FOUND_
#define FKNF FK_E(500)
#endif
#define EX extern "C" __declspec(dllexport)
// ---- the kernels
static thread_local int t_gx, t_gy, t_bx, t_by;
#define __nvvm_read_ptx_sreg_ctaid_x() (t_gx / t_bx)
#define __nvvm_read_ptx_sreg_ctaid_y() (t_gy / t_by)
#define __nvvm_read_ptx_sreg_ntid_x() t_bx
#define __nvvm_read_ptx_sreg_ntid_y() t_by
#define __nvvm_read_ptx_sreg_tid_x() (t_gx % t_bx)
#define __nvvm_read_ptx_sreg_tid_y() (t_gy % t_by)
#define __nvvm_atom_add_gen_i(p, v) __atomic_fetch_add((p), (v), __ATOMIC_RELAXED)
static inline void fk_min(unsigned* p, unsigned v) { unsigned o = __atomic_load_n(p, __ATOMIC_RELAXED); while (o > v && !__atomic_compare_exchange_n(p, &o, v, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {} }
static inline void fk_max(unsigned* p, unsigned v) { unsigned o = __atomic_load_n(p, __ATOMIC_RELAXED); while (o < v && !__atomic_compare_exchange_n(p, &o, v, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {} }
#define __nvvm_atom_min_gen_ui(p, v) fk_min((p), (v))
#define __nvvm_atom_max_gen_ui(p, v) fk_max((p), (v))
#include "kernels.cu"
#undef G
struct Kern { const char* name; int args; void (*run)(void** p, int nx, int ny, int bx, int by, int threads); };
template <class... A, size_t... I> static void go(void (*f)(A...), void** p, int nx, int ny, int bx, int by, int threads, std::index_sequence<I...>) {
    std::tuple<std::remove_const_t<std::remove_reference_t<A>>...> a{*(std::remove_const_t<std::remove_reference_t<A>>*)p[I]...}; std::atomic<int> row{0};
    auto work = [&] { t_bx = bx; t_by = by; for (int y; (y = row++) < ny;) for (int x = 0; x < nx; x++) { t_gx = x; t_gy = y; f(std::get<I>(a)...); } };
    std::vector<std::thread> t; for (int i = 1; i < threads && ny > 32; i++) t.emplace_back(work); work(); for (auto& q : t) q.join();
}
template <class... A> static constexpr int count(void (*)(A...)) { return (int)sizeof...(A); }
template <class... A> static void start(void (*f)(A...), void** p, int nx, int ny, int bx, int by, int th) { go(f, p, nx, ny, bx, by, th, std::index_sequence_for<A...>{}); }
#define K(n) {#n, count(n), [](void** p, int nx, int ny, int bx, int by, int th) { start(n, p, nx, ny, bx, by, th); }},
static const Kern kK[] = {
#include "fake_kernels.inc"
};
static int num(const char* n, int d) { const char* e = getenv(n); return e && *e ? atoi(e) : d; }
static std::mutex g_m; static size_t g_used = 0, g_peak = 0; static std::map<uint64_t, std::pair<void*, size_t>> g_mem; static std::atomic<long long> g_launch{0};
static size_t total() { return (size_t)num("FK_VRAM", 4096) << 20; } static size_t others() { return (size_t)num("FK_USED", 0) << 20; }
struct Bye { ~Bye() { if (num("FK_SAY", 1) && g_launch) { FILE* f = fopen("fk_log.txt", "a"); if (f) { fprintf(f, "launches %lld, most graphics memory %.0f MB, left %zu buffers\n", (long long)g_launch, g_peak / 1048576., g_mem.size()); fclose(f); } } } }; static Bye g_bye;
// ---- nvcuda.dll
EX CUresult __stdcall cuInit(unsigned) { return CUDA_SUCCESS; }
EX CUresult __stdcall cuDriverGetVersion(int* v) { *v = 12070; return CUDA_SUCCESS; }
EX CUresult __stdcall cuDeviceGetCount(int* n) { *n = 1; return CUDA_SUCCESS; }
EX CUresult __stdcall cuDeviceGet(CUdevice* d, int) { *d = 0; return CUDA_SUCCESS; }
EX CUresult __stdcall cuDeviceGetName(char* n, int l, CUdevice) { snprintf(n, l, "Stand-in RTX 3060"); return CUDA_SUCCESS; }
EX CUresult __stdcall cuDeviceGetAttribute(int* v, int a, CUdevice) { *v = a == CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR ? num("FK_MAJOR", 8) : a == CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR ? num("FK_MINOR", 6) : 1; return CUDA_SUCCESS; }
EX CUresult __stdcall cuDeviceTotalMem_v2(size_t* b, CUdevice) { *b = total(); return CUDA_SUCCESS; }
EX CUresult __stdcall cuMemGetInfo_v2(size_t* f, size_t* t) { std::lock_guard<std::mutex> l(g_m); *t = total(); const size_t u = g_used + others(); *f = u < *t ? *t - u : 0; return CUDA_SUCCESS; }
EX CUresult __stdcall cuCtxCreate_v2(CUcontext* c, unsigned, CUdevice) { static int n = 0; *c = (CUcontext)(uintptr_t)(0x1000 + 16 * ++n); return CUDA_SUCCESS; }
EX CUresult __stdcall cuCtxPushCurrent_v2(CUcontext) { return CUDA_SUCCESS; } EX CUresult __stdcall cuCtxPopCurrent_v2(CUcontext* c) { if (c) *c = nullptr; return CUDA_SUCCESS; } EX CUresult __stdcall cuCtxDestroy_v2(CUcontext) { return CUDA_SUCCESS; }
EX CUresult __stdcall cuCtxSetCurrent(CUcontext) { return CUDA_SUCCESS; }
EX CUresult __stdcall cuMemAlloc_v2(CUdeviceptr* d, size_t n) {
    std::lock_guard<std::mutex> l(g_m); if (!n) return CUDA_ERROR_INVALID_VALUE; if (g_used + others() + n > total()) return CUDA_ERROR_OUT_OF_MEMORY;
    const size_t full = ((n + 4095) & ~(size_t)4095) + 8192; uint8_t* p = (uint8_t*)VirtualAlloc(nullptr, full, MEM_RESERVE, PAGE_NOACCESS); if (!p) return CUDA_ERROR_OUT_OF_MEMORY; if (!VirtualAlloc(p + 4096, full - 8192, MEM_COMMIT, PAGE_READWRITE)) return CUDA_ERROR_OUT_OF_MEMORY;
    memset(p + 4096, 0xA5, full - 8192); uint8_t* u = p + full - 4096 - ((n + 15) & ~(size_t)15); g_used += n; g_peak = std::max(g_peak, g_used); g_mem[(uint64_t)(uintptr_t)u] = {p, n}; *d = (CUdeviceptr)(uintptr_t)u; return CUDA_SUCCESS; }
EX CUresult __stdcall cuMemFree_v2(CUdeviceptr d) { std::lock_guard<std::mutex> l(g_m); auto it = g_mem.find((uint64_t)d); if (it == g_mem.end()) { fprintf(stderr, "FAKE: free of an unknown buffer\n"); return CUDA_ERROR_INVALID_VALUE; } g_used -= it->second.second; VirtualFree(it->second.first, 0, MEM_RELEASE); g_mem.erase(it); return CUDA_SUCCESS; }
EX CUresult __stdcall cuMemAllocPitch_v2(CUdeviceptr* d, size_t* p, size_t w, size_t h, unsigned) { *p = (w + 511) & ~(size_t)511; return cuMemAlloc_v2(d, *p * h); }
EX CUresult __stdcall cuMemHostAlloc(void** p, size_t n, unsigned) { *p = malloc(n); return *p ? CUDA_SUCCESS : CUDA_ERROR_OUT_OF_MEMORY; } EX CUresult __stdcall cuMemAllocHost_v2(void** p, size_t n) { return cuMemHostAlloc(p, n, 0); } EX CUresult __stdcall cuMemFreeHost(void* p) { free(p); return CUDA_SUCCESS; }
EX CUresult __stdcall cuMemsetD8Async(CUdeviceptr d, unsigned char v, size_t n, CUstream) { memset((void*)(uintptr_t)d, v, n); return CUDA_SUCCESS; }
static CUresult copy2(const CUDA_MEMCPY2D* m) { const uint8_t* s = m->srcMemoryType == CU_MEMORYTYPE_HOST ? (const uint8_t*)m->srcHost : (const uint8_t*)(uintptr_t)m->srcDevice; uint8_t* d = m->dstMemoryType == CU_MEMORYTYPE_HOST ? (uint8_t*)m->dstHost : (uint8_t*)(uintptr_t)m->dstDevice;
    s += m->srcY * m->srcPitch + m->srcXInBytes; d += m->dstY * m->dstPitch + m->dstXInBytes; for (size_t y = 0; y < m->Height; y++) memcpy(d + y * m->dstPitch, s + y * m->srcPitch, m->WidthInBytes); return CUDA_SUCCESS; }
EX CUresult __stdcall cuMemcpy2D_v2(const CUDA_MEMCPY2D* m) { return copy2(m); } EX CUresult __stdcall cuMemcpy2DAsync_v2(const CUDA_MEMCPY2D* m, CUstream) { return copy2(m); }
EX CUresult __stdcall cuMemcpyHtoD_v2(CUdeviceptr d, const void* s, size_t n) { memcpy((void*)(uintptr_t)d, s, n); return CUDA_SUCCESS; } EX CUresult __stdcall cuMemcpyHtoDAsync_v2(CUdeviceptr d, const void* s, size_t n, CUstream) { return cuMemcpyHtoD_v2(d, s, n); }
EX CUresult __stdcall cuMemcpyDtoH_v2(void* d, CUdeviceptr s, size_t n) { memcpy(d, (void*)(uintptr_t)s, n); return CUDA_SUCCESS; } EX CUresult __stdcall cuMemcpyDtoHAsync_v2(void* d, CUdeviceptr s, size_t n, CUstream) { return cuMemcpyDtoH_v2(d, s, n); }
EX CUresult __stdcall cuMemcpyDtoD_v2(CUdeviceptr d, CUdeviceptr s, size_t n) { memmove((void*)(uintptr_t)d, (void*)(uintptr_t)s, n); return CUDA_SUCCESS; } EX CUresult __stdcall cuMemcpyDtoDAsync_v2(CUdeviceptr d, CUdeviceptr s, size_t n, CUstream) { return cuMemcpyDtoD_v2(d, s, n); }
EX CUresult __stdcall cuStreamCreate(CUstream* s, unsigned) { *s = (CUstream)(uintptr_t)0x77; return CUDA_SUCCESS; } EX CUresult __stdcall cuStreamDestroy_v2(CUstream) { return CUDA_SUCCESS; } EX CUresult __stdcall cuStreamSynchronize(CUstream) { return CUDA_SUCCESS; }
EX CUresult __stdcall cuStreamQuery(CUstream) { return CUDA_SUCCESS; } EX CUresult __stdcall cuStreamWaitEvent(CUstream, CUevent, unsigned) { return CUDA_SUCCESS; }
EX CUresult __stdcall cuEventCreate(CUevent* e, unsigned) { *e = (CUevent)malloc(8); return CUDA_SUCCESS; } EX CUresult __stdcall cuEventDestroy_v2(CUevent e) { free(e); return CUDA_SUCCESS; } EX CUresult __stdcall cuEventRecord(CUevent, CUstream) { return CUDA_SUCCESS; }
EX CUresult __stdcall cuEventQuery(CUevent) { return CUDA_SUCCESS; } EX CUresult __stdcall cuEventSynchronize(CUevent) { return CUDA_SUCCESS; } EX CUresult __stdcall cuEventElapsedTime(float* ms, CUevent, CUevent) { *ms = .1f; return CUDA_SUCCESS; }
EX CUresult __stdcall cuModuleLoadData(CUmodule* m, const void*) { *m = (CUmodule)(uintptr_t)0x99; return CUDA_SUCCESS; } EX CUresult __stdcall cuModuleUnload(CUmodule) { return CUDA_SUCCESS; }
EX CUresult __stdcall cuModuleGetFunction(CUfunction* f, CUmodule, const char* n) { std::string s = n; if (s.size() > 3 && s.compare(s.size() - 3, 3, "_lo") == 0) s.resize(s.size() - 3); for (auto& k : kK) if (s == k.name) { *f = (CUfunction)(void*)&k; return CUDA_SUCCESS; } fprintf(stderr, "FAKE: no kernel %s\n", n); return FKNF; }
EX CUresult __stdcall cuModuleGetGlobal(CUdeviceptr* d, size_t* n, CUmodule, const char* name) { if (strcmp(name, "ic_g_sharp")) return FKNF; *d = (CUdeviceptr)(uintptr_t)&ic_g_sharp; *n = sizeof(int); return CUDA_SUCCESS; }
EX CUresult __stdcall cuLaunchKernel(CUfunction f, unsigned gx, unsigned gy, unsigned, unsigned bx, unsigned by, unsigned, unsigned, CUstream, void** p, void**) {
    const long long n = ++g_launch; if (num("FK_FAIL", 0) && n == num("FK_FAIL", 0)) return FK_E(719); static const int th = num("FK_THREADS", 2), slow = num("FK_SLOW", 0); if (slow) Sleep(slow); ((const Kern*)f)->run(p, (int)(gx * bx), (int)(gy * by), (int)bx, (int)by, th); return CUDA_SUCCESS; }
EX CUresult __stdcall cuGetErrorName(CUresult, const char** s) { *s = "error"; return CUDA_SUCCESS; } EX CUresult __stdcall cuGetErrorString(CUresult, const char** s) { *s = "error"; return CUDA_SUCCESS; }
#define NO(n) EX CUresult __stdcall n() { fprintf(stderr, "FAKE: " #n " isn't there\n"); return FK_E(801); }
NO(cuDeviceComputeCapability) NO(cuCtxGetCurrent) NO(cuCtxSetLimit) NO(cuMemAllocManaged) NO(cuMemcpy) NO(cuMemcpyAsync) NO(cuCtxGetDevice) NO(cuDevicePrimaryCtxRetain) NO(cuDevicePrimaryCtxRelease) NO(cuDevicePrimaryCtxSetFlags) NO(cuDevicePrimaryCtxGetState) NO(cuDevicePrimaryCtxReset)
NO(cuStreamAddCallback) NO(cuLinkCreate) NO(cuLinkAddData) NO(cuLinkComplete) NO(cuLinkDestroy) NO(cuTexObjectCreate) NO(cuTexObjectDestroy) NO(cuGLGetDevices_v2) NO(cuGraphicsGLRegisterImage) NO(cuGraphicsUnregisterResource) NO(cuGraphicsMapResources) NO(cuGraphicsUnmapResources)
NO(cuGraphicsSubResourceGetMappedArray) NO(cuGraphicsResourceGetMappedPointer_v2) NO(cuArrayCreate_v2) NO(cuArray3DCreate_v2) NO(cuArrayDestroy) NO(cuD3D11GetDevice) NO(cuD3D11GetDevices) NO(cuGraphicsD3D11RegisterResource)
NO(cuvidGetDecodeStatus) NO(cuvidReconfigureDecoder) NO(cuvidCtxLockCreate) NO(cuvidCtxLockDestroy) NO(cuvidCtxLock) NO(cuvidCtxUnlock) NO(cuvidCreateVideoSource) NO(cuvidCreateVideoSourceW) NO(cuvidDestroyVideoSource) NO(cuvidSetVideoSourceState) NO(cuvidGetVideoSourceState) NO(cuvidGetSourceVideoFormat) NO(cuvidGetSourceAudioFormat)
// ---- nvcuvid.dll: pictures come out in the order of their times, a few packets behind, as the real parser's do
struct FkP { CUVIDPARSERPARAMS p; std::multiset<long long> t; int n = 0, seen = 0, surf = 1; bool seq = false; };
struct FkD { FILE* f; int W, H, P, nm = 0; std::vector<uint8_t*> buf; }; static long long g_pic[4096]; static std::mutex g_dm; static std::atomic<int> g_pics{0}; static std::map<unsigned long long, CUdeviceptr> g_map;
EX CUresult __stdcall cuvidGetDecoderCaps(CUVIDDECODECAPS* c) { c->bIsSupported = !(c->eCodecType == cudaVideoCodec_AV1 && getenv("FK_NOAV1")); c->nMaxWidth = c->nMaxHeight = 8192; c->nMaxMBCount = 262144; c->nMinWidth = c->nMinHeight = 48; c->nOutputFormatMask = 1; return CUDA_SUCCESS; }
EX CUresult __stdcall cuvidCreateVideoParser(CUvideoparser* p, CUVIDPARSERPARAMS* q) { FkP* k = new FkP; k->p = *q; *p = (CUvideoparser)k; return CUDA_SUCCESS; }
EX CUresult __stdcall cuvidDestroyVideoParser(CUvideoparser p) { delete (FkP*)p; return CUDA_SUCCESS; }
static bool out(FkP* k, size_t keep) { while (k->t.size() > keep) { const long long t = *k->t.begin(); k->t.erase(k->t.begin()); const int at = g_pics++ & 4095; g_pic[at] = t; CUVIDPICPARAMS pp{}; pp.CurrPicIdx = at; if (!k->p.pfnDecodePicture(k->p.pUserData, &pp)) return false; CUVIDPARSERDISPINFO d{}; d.picture_index = at; d.progressive_frame = 1; d.timestamp = t; if (!k->p.pfnDisplayPicture(k->p.pUserData, &d)) return false; } return true; }
EX CUresult __stdcall cuvidParseVideoData(CUvideoparser p, CUVIDSOURCEDATAPACKET* s) {
    if (const char* n = getenv("FK_BITS")) if (s->payload_size) if (FILE* f = fopen(n, "ab")) { const unsigned z = (unsigned)s->payload_size, c = (unsigned)((FkP*)p)->p.CodecType; fwrite(&z, 4, 1, f); fwrite(&c, 4, 1, f); fwrite(s->payload, 1, z, f); fclose(f); }   // (what the parser is given)
    FkP* k = (FkP*)p; if (s->flags & CUVID_PKT_DISCONTINUITY) k->t.clear();
    if (s->payload_size && !k->seq) { CUVIDEOFORMAT f{}; f.codec = k->p.CodecType; f.progressive_sequence = 1; f.coded_width = (num("FK_W", 0) + 15) & ~15; f.coded_height = (num("FK_H", 0) + 15) & ~15; f.display_area.right = num("FK_W", 0); f.display_area.bottom = num("FK_H", 0); f.chroma_format = cudaVideoChromaFormat_420; f.min_num_decode_surfaces = 6; if (!k->p.pfnSequenceCallback(k->p.pUserData, &f)) return FK_E(999); k->seq = true; }
    if (s->payload_size && (s->flags & CUVID_PKT_TIMESTAMP)) k->t.insert(s->timestamp); return out(k, s->flags & CUVID_PKT_ENDOFSTREAM ? 0 : (size_t)k->p.ulMaxDisplayDelay + 3) ? CUDA_SUCCESS : FK_E(999); }
EX CUresult __stdcall cuvidCreateDecoder(CUvideodecoder* d, CUVIDDECODECREATEINFO* c) { FkD* k = new FkD; k->f = fopen(getenv("FK_NV12") ? getenv("FK_NV12") : "in.nv12", "rb"); if (!k->f) { fprintf(stderr, "FAKE: no FK_NV12\n"); delete k; return FK_E(999); } k->W = (int)c->ulTargetWidth; k->H = (int)c->ulTargetHeight; k->P = (k->W + 255) & ~255; *d = (CUvideodecoder)k; return CUDA_SUCCESS; }
EX CUresult __stdcall cuvidDestroyDecoder(CUvideodecoder d) { FkD* k = (FkD*)d; if (k->nm) fprintf(stderr, "FAKE: %d pictures still mapped\n", k->nm); fclose(k->f); delete k; return CUDA_SUCCESS; }
EX CUresult __stdcall cuvidDecodePicture(CUvideodecoder, CUVIDPICPARAMS*) { return CUDA_SUCCESS; }
EX CUresult __stdcall cuvidMapVideoFrame64(CUvideodecoder d, int at, unsigned long long* p, unsigned* pitch, CUVIDPROCPARAMS*) {
    FkD* k = (FkD*)d; const size_t fb = (size_t)k->W * k->H * 3 / 2; const double fps = getenv("FK_FPS") ? atof(getenv("FK_FPS")) : 60; const long long n = std::llround((double)g_pic[at] / 1e7 * fps); const int HH = (k->H + 1) & ~1; uint8_t* b = (uint8_t*)malloc((size_t)k->P * HH * 3 / 2);
    std::vector<uint8_t> z(fb, 128); if (_fseeki64(k->f, n * (long long)fb, SEEK_SET) || fread(z.data(), 1, fb, k->f) != fb) fprintf(stderr, "FAKE: no picture %lld\n", n); for (int y = 0; y < k->H * 3 / 2; y++) memcpy(b + (size_t)y * k->P, z.data() + (size_t)y * k->W, k->W); k->nm++; *p = (unsigned long long)(uintptr_t)b; *pitch = (unsigned)k->P; return CUDA_SUCCESS; }
EX CUresult __stdcall cuvidUnmapVideoFrame64(CUvideodecoder d, unsigned long long p) { ((FkD*)d)->nm--; free((void*)(uintptr_t)p); return CUDA_SUCCESS; }
EX CUresult __stdcall cuvidMapVideoFrame(CUvideodecoder d, int at, unsigned long long* p, unsigned* pitch, CUVIDPROCPARAMS* v) { return cuvidMapVideoFrame64(d, at, p, pitch, v); } EX CUresult __stdcall cuvidUnmapVideoFrame(CUvideodecoder d, unsigned long long p) { return cuvidUnmapVideoFrame64(d, p); }
// ---- nvEncodeAPI64.dll
struct FkE { FILE* f = nullptr; bool h264 = false, at = false; int W = 0, H = 0, fp = 1, gop = 120; std::vector<uint8_t> ps; uint64_t n = 0; struct In { uint8_t* p; int pitch; }; struct Bs { std::vector<uint8_t> d; uint64_t ts = 0; bool key = false; }; std::vector<std::pair<Bs*, uint64_t>> wait; }; static std::atomic<int> g_ses{0}, g_open{0};
static NVENCSTATUS NVENCAPI eOpen(NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS*, void** e) { if (g_open >= num("FK_SESSIONS", 8)) return NV_ENC_ERR_OUT_OF_MEMORY; g_open++; const int k = ++g_ses; FkE* q = new FkE; char nm[32]; snprintf(nm, sizeof nm, k == 1 ? "FK_OUT" : "FK_OUT%d", k); if (const char* o = getenv(num("FK_OUTAT", 0) ? "FK_OUT" : nm)) { q->f = num("FK_OUTAT", 0) && k > 1 ? fopen(o, "r+b") : fopen(o, "wb"); q->at = num("FK_OUTAT", 0) != 0; }   // (FK_OUTAT: every session's pictures into one file, each at its place)
    *e = q; return NV_ENC_SUCCESS; }
static NVENCSTATUS NVENCAPI eCount(void*, uint32_t* n) { *n = 2; return NV_ENC_SUCCESS; } static NVENCSTATUS NVENCAPI eGuids(void*, GUID* g, uint32_t, uint32_t* n) { g[0] = NV_ENC_CODEC_H264_GUID; g[1] = NV_ENC_CODEC_HEVC_GUID; *n = 2; return NV_ENC_SUCCESS; }
static NVENCSTATUS NVENCAPI eCaps(void*, GUID, NV_ENC_CAPS_PARAM* c, int* v) { *v = c->capsToQuery == NV_ENC_CAPS_NUM_MAX_BFRAMES ? num("FK_B", 3) : c->capsToQuery == NV_ENC_CAPS_WIDTH_MAX || c->capsToQuery == NV_ENC_CAPS_HEIGHT_MAX ? 8192 : c->capsToQuery == NV_ENC_CAPS_NUM_ENCODER_ENGINES ? 1 : 3; return NV_ENC_SUCCESS; }
static NVENCSTATUS NVENCAPI ePreset(void*, GUID, GUID, NV_ENC_TUNING_INFO, NV_ENC_PRESET_CONFIG* c) { c->presetCfg.gopLength = 120; c->presetCfg.frameIntervalP = 1; return NV_ENC_SUCCESS; }
// (the parameter sets: the first units of a real file)
static void eSets(FkE* q, const char* env, const char* def, bool h264) { FILE* f = fopen(getenv(env) ? getenv(env) : def, "rb"); if (!f) return; uint8_t b[4096]; const size_t n = fread(b, 1, sizeof b, f); fclose(f);
    for (size_t i = 0; i + 5 < n;) { if (b[i] || b[i + 1] || (b[i + 2] != 1 && !(b[i + 2] == 0 && b[i + 3] == 1))) { i++; continue; } const size_t h = b[i + 2] == 1 ? i + 3 : i + 4; const int t = h264 ? b[h] & 31 : b[h] >> 1 & 63; size_t j = h; while (j + 3 < n && !(b[j] == 0 && b[j + 1] == 0 && (b[j + 2] == 1 || (b[j + 2] == 0 && b[j + 3] == 1)))) j++;
        if (h264 ? t == 7 || t == 8 : t >= 32 && t <= 34) { q->ps.insert(q->ps.end(), {0, 0, 0, 1}); q->ps.insert(q->ps.end(), b + h, b + j); } i = j; } }
static NVENCSTATUS NVENCAPI eInit(void* e, NV_ENC_INITIALIZE_PARAMS* p) { FkE* q = (FkE*)e; q->h264 = !memcmp(&p->encodeGUID, &NV_ENC_CODEC_H264_GUID, sizeof(GUID)); if (q->h264) eSets(q, "FK_PS264", "ps.h264", true); else eSets(q, "FK_PS", "ps.hevc", false); q->W = (int)p->encodeWidth; q->H = (int)p->encodeHeight; q->fp = std::max(1, (int)p->encodeConfig->frameIntervalP); q->gop = (int)p->encodeConfig->gopLength; return NV_ENC_SUCCESS; }
static NVENCSTATUS NVENCAPI eBs(void*, NV_ENC_CREATE_BITSTREAM_BUFFER* b) { b->bitstreamBuffer = (NV_ENC_OUTPUT_PTR) new FkE::Bs; return NV_ENC_SUCCESS; } static NVENCSTATUS NVENCAPI eBsX(void*, NV_ENC_OUTPUT_PTR b) { delete (FkE::Bs*)b; return NV_ENC_SUCCESS; }
static NVENCSTATUS NVENCAPI eReg(void*, NV_ENC_REGISTER_RESOURCE* r) { r->registeredResource = new FkE::In{(uint8_t*)r->resourceToRegister, (int)r->pitch}; return NV_ENC_SUCCESS; } static NVENCSTATUS NVENCAPI eUnreg(void*, NV_ENC_REGISTERED_PTR r) { delete (FkE::In*)r; return NV_ENC_SUCCESS; }
static NVENCSTATUS NVENCAPI eMap(void*, NV_ENC_MAP_INPUT_RESOURCE* m) { m->mappedResource = m->registeredResource; m->mappedBufferFmt = NV_ENC_BUFFER_FORMAT_NV12; return NV_ENC_SUCCESS; } static NVENCSTATUS NVENCAPI eUnmap(void*, NV_ENC_INPUT_PTR) { return NV_ENC_SUCCESS; }
static NVENCSTATUS NVENCAPI eEncode(void* e, NV_ENC_PIC_PARAMS* p) { FkE* q = (FkE*)e; if (p->encodePicFlags & NV_ENC_PIC_FLAG_EOS) { q->wait.clear(); return NV_ENC_SUCCESS; } const FkE::In* in = (const FkE::In*)p->inputBuffer; if (q->f && q->at) _fseeki64(q->f, (long long)p->inputTimeStamp * q->W * q->H * 3 / 2, SEEK_SET); if (q->f) for (int y = 0; y < q->H * 3 / 2; y++) fwrite(in->p + (size_t)y * in->pitch, 1, q->W, q->f);
    FkE::Bs* b = (FkE::Bs*)p->outputBitstream; b->key = q->n % q->gop == 0; b->ts = p->inputTimeStamp; b->d.clear(); if (b->key) b->d = q->ps; b->d.insert(b->d.end(), {0, 0, 0, 1, (uint8_t)(q->h264 ? (b->key ? 0x65 : 0x41) : b->key ? 19 << 1 : 1 << 1), 1}); for (int i = 0; i < 40; i++) b->d.push_back((uint8_t)(17 + (q->n * 31 + i * 7) % 200)); q->n++; return NV_ENC_SUCCESS; }
static NVENCSTATUS NVENCAPI eLock(void*, NV_ENC_LOCK_BITSTREAM* l) { FkE::Bs* b = (FkE::Bs*)l->outputBitstream; l->bitstreamBufferPtr = b->d.data(); l->bitstreamSizeInBytes = (uint32_t)b->d.size(); l->outputTimeStamp = b->ts; l->pictureType = b->key ? NV_ENC_PIC_TYPE_IDR : NV_ENC_PIC_TYPE_P; return NV_ENC_SUCCESS; } static NVENCSTATUS NVENCAPI eUnlock(void*, NV_ENC_OUTPUT_PTR) { return NV_ENC_SUCCESS; }
static NVENCSTATUS NVENCAPI eSeq(void* e, NV_ENC_SEQUENCE_PARAM_PAYLOAD* s) { FkE* q = (FkE*)e; if (q->ps.size() > s->inBufferSize) return NV_ENC_ERR_GENERIC; memcpy(s->spsppsBuffer, q->ps.data(), q->ps.size()); *s->outSPSPPSPayloadSize = (uint32_t)q->ps.size(); return NV_ENC_SUCCESS; }
static NVENCSTATUS NVENCAPI eClose(void* e) { FkE* q = (FkE*)e; if (q->f) fclose(q->f); delete q; g_open--; return NV_ENC_SUCCESS; }
EX NVENCSTATUS NVENCAPI NvEncodeAPIGetMaxSupportedVersion(uint32_t* v) { *v = (NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION; return NV_ENC_SUCCESS; }
EX NVENCSTATUS NVENCAPI NvEncodeAPICreateInstance(NV_ENCODE_API_FUNCTION_LIST* l) { l->nvEncOpenEncodeSessionEx = eOpen; l->nvEncGetEncodeGUIDCount = eCount; l->nvEncGetEncodeGUIDs = eGuids; l->nvEncGetEncodeCaps = eCaps; l->nvEncGetEncodePresetConfigEx = ePreset; l->nvEncInitializeEncoder = eInit; l->nvEncCreateBitstreamBuffer = eBs; l->nvEncDestroyBitstreamBuffer = eBsX;
    l->nvEncRegisterResource = eReg; l->nvEncUnregisterResource = eUnreg; l->nvEncMapInputResource = eMap; l->nvEncUnmapInputResource = eUnmap; l->nvEncEncodePicture = eEncode; l->nvEncLockBitstream = eLock; l->nvEncUnlockBitstream = eUnlock; l->nvEncGetSequenceParams = eSeq; l->nvEncDestroyEncoder = eClose; return NV_ENC_SUCCESS; }
