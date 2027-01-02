// The blur's GPU kernels on AMD and Intel graphics: OpenCL, made to look like the few CUDA calls the blending engine uses (CudaBackend runs on
// it unchanged, through a CudaFunctions table).
//
// The kernels are the NVIDIA ones, turned into OpenCL C at build time (tools/gen_cl.py) - the same arithmetic, multiply and add kept apart, so the
// picture is the CPU engine's bit for bit. The graphics driver compiles them on the user's PC once; what it makes is kept
// (%LOCALAPPDATA%\Clipper\gpu) until Clipper's kernels, the driver or the card change.
// What a card needs: OpenCL C 2.0 or 3.0 with pointers that work for every kind of memory, and shared virtual memory (an address that's the same
// for the program and for the card: the engine keeps addresses in its lists). AMD: every card since 2014. Intel: every one since 2015.
// Without that - or when anything here fails - blurring runs on the CPU, with the same result.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#define CLAPI __stdcall
#else
#define CLAPI
#include <dlfcn.h>
#include <strings.h>
#endif
extern "C" { typedef struct ClObj_* ClObj; }                          // (every kind of OpenCL object is a pointer)
struct ClRt {
    typedef int I; typedef unsigned U; typedef uint64_t L; typedef size_t Z;
    // ---- the functions used
    I(CLAPI* clGetPlatformIDs)(U, ClObj*, U*) = nullptr; I(CLAPI* clGetPlatformInfo)(ClObj, U, Z, void*, Z*) = nullptr; I(CLAPI* clGetDeviceIDs)(ClObj, L, U, ClObj*, U*) = nullptr; I(CLAPI* clGetDeviceInfo)(ClObj, U, Z, void*, Z*) = nullptr;
    ClObj(CLAPI* clCreateContext)(const intptr_t*, U, const ClObj*, void*, void*, I*) = nullptr; I(CLAPI* clReleaseContext)(ClObj) = nullptr;
    ClObj(CLAPI* clCreateCommandQueueWithProperties)(ClObj, ClObj, const L*, I*) = nullptr; I(CLAPI* clReleaseCommandQueue)(ClObj) = nullptr; I(CLAPI* clFlush)(ClObj) = nullptr; I(CLAPI* clFinish)(ClObj) = nullptr;
    ClObj(CLAPI* clCreateProgramWithSource)(ClObj, U, const char**, const Z*, I*) = nullptr; ClObj(CLAPI* clCreateProgramWithBinary)(ClObj, U, const ClObj*, const Z*, const unsigned char**, I*, I*) = nullptr;
    I(CLAPI* clBuildProgram)(ClObj, U, const ClObj*, const char*, void*, void*) = nullptr; I(CLAPI* clGetProgramBuildInfo)(ClObj, ClObj, U, Z, void*, Z*) = nullptr; I(CLAPI* clGetProgramInfo)(ClObj, U, Z, void*, Z*) = nullptr; I(CLAPI* clReleaseProgram)(ClObj) = nullptr;
    ClObj(CLAPI* clCreateKernel)(ClObj, const char*, I*) = nullptr; I(CLAPI* clReleaseKernel)(ClObj) = nullptr; I(CLAPI* clSetKernelArg)(ClObj, U, Z, const void*) = nullptr; I(CLAPI* clSetKernelArgSVMPointer)(ClObj, U, const void*) = nullptr;
    I(CLAPI* clSetKernelExecInfo)(ClObj, U, Z, const void*) = nullptr; I(CLAPI* clGetKernelWorkGroupInfo)(ClObj, ClObj, U, Z, void*, Z*) = nullptr;
    I(CLAPI* clEnqueueNDRangeKernel)(ClObj, ClObj, U, const Z*, const Z*, const Z*, U, const ClObj*, ClObj*) = nullptr;
    void*(CLAPI* clSVMAlloc)(ClObj, L, Z, U) = nullptr; void(CLAPI* clSVMFree)(ClObj, void*) = nullptr;
    I(CLAPI* clEnqueueSVMMemcpy)(ClObj, U, void*, const void*, Z, U, const ClObj*, ClObj*) = nullptr; I(CLAPI* clEnqueueSVMMemFill)(ClObj, void*, const void*, Z, Z, U, const ClObj*, ClObj*) = nullptr;
    I(CLAPI* clEnqueueMarkerWithWaitList)(ClObj, U, const ClObj*, ClObj*) = nullptr; I(CLAPI* clWaitForEvents)(U, const ClObj*) = nullptr; I(CLAPI* clGetEventInfo)(ClObj, U, Z, void*, Z*) = nullptr; I(CLAPI* clGetEventProfilingInfo)(ClObj, U, Z, void*, Z*) = nullptr; I(CLAPI* clReleaseEvent)(ClObj) = nullptr;

    bool ok = false; std::string name, why, driver; U vendor = 0; L mem = 0; bool shared = false;   // why: not usable; shared: part of the processor
    ClObj ctx = nullptr, dev = nullptr, q0 = nullptr; std::string opt, key; Z maxGroup = 256; CudaFunctions fn{};
    std::mutex m;                                                      // a kernel's arguments and its launch belong together
    // memory: every buffer is an allocation of its own; kernels are told of all of them, as they also reach them through addresses in lists
    std::map<uint64_t, Z> bufs; std::atomic<unsigned> epoch{1}; std::mutex bm;
    struct Queue { ClObj q; std::atomic<int> n{0}; };
    Queue main0{nullptr}; std::vector<ClObj> queues; std::mutex qm;     // (all of them: a buffer is let go when nothing that was told of it is still at work, whichever stretch of the clip it was for)
    void finishAll() { clFinish(q0); std::lock_guard<std::mutex> l(qm); for (auto q : queues) clFinish(q); }
    struct Kernel { ClObj k = nullptr; std::string args; unsigned told = 0; Z group = 0; double ns = 0; ClObj ev = nullptr; Z evGroups = 0; unsigned turn = 0; };   // ns: what a group of it took on this card; ev: the launch that's being timed
    // Windows resets a graphics driver whose card is busy with one thing for 2 s, and a small one in the processor takes about that for the biggest kernels:
    // no launch is longer than kSlice, it goes in strips then (the kernels know their place in the grid by get_global_id alone)
    static constexpr double kSlice = 60e6;
    Z rows(Kernel* f, Z gx, Z gy) {
        if (f->ev) { I s = 1; if (clGetEventInfo(f->ev, 0x11D3, sizeof s, &s, nullptr) || s <= 0) { L t0 = 0, t1 = 0; if (!s && !clGetEventProfilingInfo(f->ev, 0x1282, 8, &t0, nullptr) && !clGetEventProfilingInfo(f->ev, 0x1283, 8, &t1, nullptr) && t1 > t0) f->ns = std::max(f->ns * .95, (double)(t1 - t0) / (double)f->evGroups); clReleaseEvent(f->ev); f->ev = nullptr; } }
        if (gx * gy <= 64) return gy; return std::max<Z>(1, f->ns > 0 ? (Z)std::min((double)gy, kSlice / (f->ns * (double)gx)) : gy / 16); }   // (not timed yet: sixteen strips)
    struct Module { std::vector<ClObj> progs; std::map<std::string, Kernel*> ks; std::vector<Kernel*> sharp; };
    struct Event { ClObj e = nullptr; };
    struct Up { std::vector<uint8_t> b; ClObj e = nullptr; }; std::deque<Up*> ups; std::mutex um;   // what's on its way to the card (the caller may change its own at once)
    std::function<void(int, int)> building;                            // the driver compiles the kernels: how many of how many are done

    static const uint64_t kSharp = 16;                                 // stands for the address of ic_g_sharp
    ClObj queue(CUstream s) { return s ? ((Queue*)s)->q : q0; }
    void used(CUstream s) { Queue* q = s ? (Queue*)s : &main0; if (++q->n >= 12) { q->n = 0; clFlush(queue(s)); } }   // (handed to the card a few at a time)
    void pushed(CUstream s) { (s ? (Queue*)s : &main0)->n = 0; clFlush(queue(s)); }
    static CUresult err(I r) { return r == 0 ? CUDA_SUCCESS : r == -4 || r == -5 || r == -6 ? (CUresult)2 : (CUresult)(r < 0 ? 2000 - r : 2000 + r); }   // (-4 -5 -6: no memory or resources left)
    std::string text(ClObj d, U what) { Z n = 0; if (clGetDeviceInfo(d, what, 0, nullptr, &n) || !n) return ""; std::string s(n, 0); clGetDeviceInfo(d, what, n, &s[0], nullptr); while (!s.empty() && !s.back()) s.pop_back(); return s; }
    template <class T> T num(ClObj d, U what) { T v{}; Z n = 0; if (clGetDeviceInfo(d, what, 0, nullptr, &n) || n > sizeof v) return T{}; clGetDeviceInfo(d, what, n, &v, nullptr); return v; }

    bool load() {
#ifdef _WIN32
        HMODULE h = LoadLibraryExW(L"OpenCL.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); if (!h) { why = "no OpenCL from the graphics driver (update it)"; return false; }
        #define CLF(n) *(void**)&n = (void*)GetProcAddress(h, #n); if (!n) { why = "the graphics driver's OpenCL is too old (no " #n ")"; return false; }
#else
        void* h = dlopen(getenv("CL_LIB") ? getenv("CL_LIB") : "libOpenCL.so.1", RTLD_NOW); if (!h) { why = dlerror(); return false; }
        #define CLF(n) *(void**)&n = dlsym(h, #n); if (!n) { why = "no " #n; return false; }
#endif
        CLF(clGetPlatformIDs) CLF(clGetPlatformInfo) CLF(clGetDeviceIDs) CLF(clGetDeviceInfo) CLF(clCreateContext) CLF(clReleaseContext) CLF(clCreateCommandQueueWithProperties) CLF(clReleaseCommandQueue) CLF(clFlush) CLF(clFinish)
        CLF(clCreateProgramWithSource) CLF(clCreateProgramWithBinary) CLF(clBuildProgram) CLF(clGetProgramBuildInfo) CLF(clGetProgramInfo) CLF(clReleaseProgram) CLF(clCreateKernel) CLF(clReleaseKernel) CLF(clSetKernelArg) CLF(clSetKernelArgSVMPointer)
        CLF(clSetKernelExecInfo) CLF(clGetKernelWorkGroupInfo) CLF(clEnqueueNDRangeKernel) CLF(clSVMAlloc) CLF(clSVMFree) CLF(clEnqueueSVMMemcpy) CLF(clEnqueueSVMMemFill) CLF(clEnqueueMarkerWithWaitList) CLF(clWaitForEvents)
        CLF(clGetEventInfo) CLF(clGetEventProfilingInfo) CLF(clReleaseEvent)
        #undef CLF
        return true;
    }
    // the best graphics card that can do it: one with memory of its own before one in the processor, then the bigger
    bool pick() {
        ClObj ps[16]; U np = 0; if (clGetPlatformIDs(16, ps, &np) || !np) { why = "no graphics card with OpenCL"; return false; }
        double best = -1; std::string last; std::string std2;
        for (U i = 0; i < np && i < 16; i++) {
            ClObj ds[16]; U nd = 0;
#ifdef CLRT_ANY_DEVICE
            const L kind = 0xffffffffull;
#else
            const L kind = 4;                                          // CL_DEVICE_TYPE_GPU
#endif
            if (clGetDeviceIDs(ps[i], kind, 16, ds, &nd)) continue;
            for (U k = 0; k < nd && k < 16; k++) {
                ClObj d = ds[k]; const std::string n = text(d, 0x102B), ver = text(d, 0x102F), cver = text(d, 0x103D); const int maj = ver.size() > 7 ? atoi(ver.c_str() + 7) : 0;
                const L svm = num<L>(d, 0x1053), bits = num<U>(d, 0x100D); const std::string ext = text(d, 0x1030);
                std::string o; if (maj == 2) o = "-cl-std=CL2.0"; else if (maj >= 3) o = "-cl-std=CL3.0";
                if (maj >= 3) {                                        // (3.0: what 2.0 had to have is a choice)
                    if (!num<U>(d, 0x1069)) { last = n + ": no pointers for every kind of memory"; continue; }   // CL_DEVICE_GENERIC_ADDRESS_SPACE_SUPPORT
                }
                if (o.empty()) { last = n + ": OpenCL " + std::to_string(maj) + " only"; continue; }
                if (!(svm & 1)) { last = n + ": no shared virtual memory"; continue; }
                if (bits != 64) { last = n + ": 32-bit addresses"; continue; }
                const bool own = !num<U>(d, 0x1035); const double sc = (own ? 1e6 : 0) + (double)num<U>(d, 0x1002) * num<U>(d, 0x100C) * 1e-3;   // (its own memory; compute units x MHz)
                if (sc <= best) continue;
                best = sc; dev = d; name = n; driver = text(d, 0x102D); vendor = num<U>(d, 0x1001); mem = num<L>(d, 0x101F); shared = !own; maxGroup = num<Z>(d, 0x1004); std2 = o;
                if (num<L>(d, 0x101B) & 128) std2 += " -cl-fp32-correctly-rounded-divide-sqrt";
                if (std::string b = text(d, 0x4038); !b.empty() && vendor == 0x1002) name = b;   // (AMD: the card's name in the shops)
                key = name + "|" + driver + "|" + ver + "|" + cver;
            }
        }
        if (!dev) { why = last.empty() ? "no graphics card with OpenCL" : last; return false; }
        opt = std2 + " -cl-no-signed-zeros"; I r = 0; ctx = clCreateContext(nullptr, 1, &dev, nullptr, nullptr, &r); if (!ctx) { why = "OpenCL couldn't start on " + name + " (error " + std::to_string(r) + ")"; return false; }
        opt = std2;
        q0 = newQueue(); if (!q0) { why = "no OpenCL queue on " + name; return false; } main0.q = q0;
        return true;
    }
    ClObj newQueue() { const L p[] = {0x1093, 2 /*CL_QUEUE_PROFILING_ENABLE*/, 0}; I r = 0; return clCreateCommandQueueWithProperties(ctx, dev, p, &r); }   // (in order, as CUDA's)

    // ---- kernels
    static uint64_t hash(const std::string& s, uint64_t h = 1469598103934665603ull) { for (unsigned char c : s) h = (h ^ c) * 1099511628211ull; return h; }
    std::string cacheDir, source; std::vector<std::pair<std::string, std::string>> table;   // table: a kernel's name, its arguments (gen_cl.py)
    // compiled in several programs at once: the big kernels one each, the rest in a few
    static const std::vector<std::vector<std::string>>& groups() {
        static const std::vector<std::vector<std::string>> g = {{"k_synth"}, {"k_synth_fast"}, {"k_draw"}, {"k_draw_cam"}, {"k_plan", "k_plan_fill", "k_cam_vote"}, {"k_lite", "k_lite_l", "k_lite_own", "k_lite_vote", "k_lite_mask", "k_lite_spread", "k_lite_done", "k_strip"},
            {"k_ovl_hold", "k_ovl_sharp", "k_hud_vec", "k_hud_see", "k_hud_hid", "k_hud_fill", "k_hud_plate", "k_hud_back", "k_hud_cells"}, {"k_ovl_mask", "k_ovl_commit", "k_ovl_scatter", "k_ovl_count", "k_ovl_ctx", "k_ovl_fill", "k_hud_cell", "k_hud_edge", "k_hud_line"},
            {"k_me", "k_refine", "k_refine_l", "k_small", "k_small_end", "k_obj_l", "k_obj", "k_obj2", "k_obj_end", "k_own"}, {}};   // (the last one: all others)
        return g;
    }
    std::string file(const std::string& defs) const { char b[64]; snprintf(b, sizeof b, "cl_%016llx.bin", (unsigned long long)hash(key + "|" + opt + "|" + defs, hash(source))); return cacheDir + b; }
    static FILE* openFile(const std::string& p, bool w) {
#ifdef _WIN32
        const int n = MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, nullptr, 0); std::wstring u(n ? n - 1 : 0, 0); if (n) MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, &u[0], n); return _wfopen(u.c_str(), w ? L"wb" : L"rb");
#else
        return fopen(p.c_str(), w ? "wb" : "rb");
#endif
    }
    static void moveFile(const std::string& a, const std::string& b) {
#ifdef _WIN32
        auto u = [](const std::string& p) { const int n = MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, nullptr, 0); std::wstring s(n ? n - 1 : 0, 0); if (n) MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, &s[0], n); return s; }; MoveFileExW(u(a).c_str(), u(b).c_str(), MOVEFILE_REPLACE_EXISTING);
#else
        rename(a.c_str(), b.c_str());
#endif
    }
    ClObj program(const std::string& defs, std::string& log) {
        const std::string f = cacheDir.empty() ? "" : file(defs); I r = 0;
        if (!f.empty()) if (FILE* h = openFile(f, false)) {            // made before by this driver on this card
            std::vector<unsigned char> b; fseek(h, 0, SEEK_END); b.resize((size_t)std::max(0l, ftell(h))); fseek(h, 0, SEEK_SET); const bool got = b.size() > 64 && fread(b.data(), 1, b.size(), h) == b.size(); fclose(h);
            if (got) { const unsigned char* bp = b.data(); const Z bn = b.size(); I st = 0; ClObj p = clCreateProgramWithBinary(ctx, 1, &dev, &bn, &bp, &st, &r); if (p && !r && !st && !clBuildProgram(p, 1, &dev, opt.c_str(), nullptr, nullptr)) return p; if (p) clReleaseProgram(p); }
        }
        const char* s = source.c_str(); const Z n = source.size(); ClObj p = clCreateProgramWithSource(ctx, 1, &s, &n, &r); if (!p) { log = "error " + std::to_string(r); return nullptr; }
        if ((r = clBuildProgram(p, 1, &dev, (opt + defs).c_str(), nullptr, nullptr))) {
            Z k = 0; clGetProgramBuildInfo(p, dev, 0x1183, 0, nullptr, &k); std::string t(k, 0); if (k) clGetProgramBuildInfo(p, dev, 0x1183, k, &t[0], nullptr); log = "error " + std::to_string(r) + ": " + t.substr(0, 400); clReleaseProgram(p); return nullptr; }
        if (!f.empty()) { Z k = 0; if (!clGetProgramInfo(p, 0x1165, sizeof k, &k, nullptr) && k) { std::vector<unsigned char> b(k); unsigned char* bp = b.data();
            if (!clGetProgramInfo(p, 0x1166, sizeof bp, &bp, nullptr)) { char tmp[32]; snprintf(tmp, sizeof tmp, ".%llx", (unsigned long long)(uintptr_t)&k); if (FILE* h = openFile(f + tmp, true)) { const bool ok2 = fwrite(b.data(), 1, k, h) == k; fclose(h); if (ok2) moveFile(f + tmp, f); } } } }
        return p;
    }
    CUresult makeModule(Module* md) {
        const auto& g = groups(); std::map<std::string, bool> placed; for (auto& v : g) for (auto& k : v) placed[k] = true;
        std::vector<std::string> defs(g.size()), logs(g.size()); std::vector<std::vector<std::string>> names = g; std::vector<ClObj> progs(g.size(), nullptr);
        for (auto& t : table) if (!placed.count(t.first)) names.back().push_back(t.first);
        for (size_t i = 0; i < g.size(); i++) { for (auto& k : names[i]) defs[i] += " -DK_" + k; defs[i] += " -DK_k_set_sharp"; }
        std::atomic<int> next{0}, done{0}; const int n = (int)g.size(); std::vector<std::thread> th; const int nt = std::max(1, std::min(n, (int)std::thread::hardware_concurrency()));
        for (int w = 0; w < nt; w++) th.emplace_back([&] { for (int i; (i = next++) < n;) { progs[i] = program(defs[i], logs[i]); const int d = ++done; if (building) building(d, n); } });
        for (int k = 1; done < n; k++) { std::this_thread::sleep_for(std::chrono::milliseconds(100)); if (building && k % 20 == 0 && k < 24000) building(done, n); }   // (the driver's compiler can take minutes for the biggest one: it's at work, not stuck)
        for (auto& t : th) t.join();
        std::map<std::string, std::string> ar(table.begin(), table.end());
        for (int i = 0; i < n; i++) {
            if (!progs[i]) { why = "the graphics driver couldn't compile the kernels (" + logs[i] + ")"; for (auto p : progs) if (p) clReleaseProgram(p); return (CUresult)200; }
            md->progs.push_back(progs[i]);
            auto add = [&](const std::string& nm, const std::string& a) -> Kernel* { I r = 0; ClObj k = clCreateKernel(progs[i], nm.c_str(), &r); if (!k) return nullptr; Kernel* q = new Kernel; q->k = k; q->args = a; clGetKernelWorkGroupInfo(k, dev, 0x11B0, sizeof q->group, &q->group, nullptr); return q; };
            for (auto& nm : names[i]) if (Kernel* k = add(nm, ar[nm])) md->ks[nm] = k;
            if (Kernel* k = add("k_set_sharp", "i")) md->sharp.push_back(k);
        }
        return CUDA_SUCCESS;
    }
    CUresult launch(Kernel* f, U gx, U gy, U bx, U by, CUstream st, void** a) {
        std::lock_guard<std::mutex> l(m);
        for (U i = 0; i < f->args.size(); i++) { I r = 0; const char c = f->args[i];
            if (c == 'P') r = clSetKernelArgSVMPointer(f->k, i, *(void**)a[i]);
            else r = clSetKernelArg(f->k, i, c == 'i' ? 4 : c == 'c' ? sizeof(ic_curpair) : c == 'r' ? sizeof(ic_rect2) : sizeof(ic_hold), a[i]);
            if (r) return err(r); }
        if (f->told != epoch) { std::lock_guard<std::mutex> l2(bm); std::vector<uint64_t> v; for (auto& b : bufs) v.push_back(b.first); f->told = epoch; if (!v.empty()) if (const I r = clSetKernelExecInfo(f->k, 0x11B6, v.size() * 8, v.data())) return err(r); }
        const Z g[2] = {(Z)gx * bx, (Z)gy * by}, lo[2] = {bx, by}; const bool fits = (Z)bx * by <= maxGroup && (!f->group || (Z)bx * by <= f->group);
        const Z step = rows(f, gx, gy); const bool time = !f->ev && (Z)gx * gy > 64 && (f->ns <= 0 || ++f->turn % 16 == 0);
        for (Z y = 0; y < gy; y += step) { const Z n = std::min(step, (Z)gy - y), from[2] = {0, y * by}, some[2] = {g[0], n * by}; const bool t = time && !f->ev;
            if (const I r = clEnqueueNDRangeKernel(queue(st), f->k, 2, step < gy ? from : nullptr, some, fits ? lo : nullptr, 0, nullptr, t ? &f->ev : nullptr)) { if (t) f->ev = nullptr; return err(r); }
            if (t) f->evGroups = (Z)gx * n; if (step < gy) pushed(st); else used(st); }
        return CUDA_SUCCESS;
    }
    // host -> card: read before this returns, as CUDA does (a copy of ours goes on its way; the caller's may change)
    CUresult up(uint64_t dst, const void* src, Z n, CUstream st) {
        if (!n) return CUDA_SUCCESS; Up* u = nullptr;
        { std::lock_guard<std::mutex> l(um);
          for (size_t i = 0; i < ups.size(); i++) { I s = 1; Up* v = ups[i]; if (v->e && !clGetEventInfo(v->e, 0x11D3, sizeof s, &s, nullptr) && s > 0) continue; if (v->b.size() < n || v->b.size() > 16 * n + 65536) continue; u = v; ups.erase(ups.begin() + i); break; }
          if (!u && ups.size() > 64) { u = ups.front(); ups.pop_front(); } }
        if (!u) u = new Up; if (u->e) { clWaitForEvents(1, &u->e); clReleaseEvent(u->e); u->e = nullptr; }
        if (u->b.size() < n) u->b.resize(n); memcpy(u->b.data(), src, n);
        const I r = clEnqueueSVMMemcpy(queue(st), 0, (void*)(uintptr_t)dst, u->b.data(), n, 0, nullptr, &u->e); if (r) u->e = nullptr; else pushed(st);
        std::lock_guard<std::mutex> l(um); ups.push_back(u); return err(r);
    }
    CUresult copy2d(const CUDA_MEMCPY2D* c, CUstream st, bool wait) {
        const bool toHost = c->dstMemoryType == CU_MEMORYTYPE_HOST, fromHost = c->srcMemoryType == CU_MEMORYTYPE_HOST; ClObj q = queue(st);
        const uint8_t* s = (fromHost ? (const uint8_t*)c->srcHost : (const uint8_t*)(uintptr_t)c->srcDevice) + c->srcY * c->srcPitch + c->srcXInBytes; uint8_t* d = (toHost ? (uint8_t*)c->dstHost : (uint8_t*)(uintptr_t)c->dstDevice) + c->dstY * c->dstPitch + c->dstXInBytes;
        if (fromHost) { for (Z y = 0; y < c->Height; y++) if (const CUresult r = up((uint64_t)(uintptr_t)(d + y * c->dstPitch), s + y * c->srcPitch, c->WidthInBytes, st); r != CUDA_SUCCESS) return r; return wait ? err(clFinish(q)) : CUDA_SUCCESS; }
        I r = 0;
        if (c->srcPitch == c->dstPitch) r = clEnqueueSVMMemcpy(q, 0, d, s, c->srcPitch * (c->Height - 1) + c->WidthInBytes, 0, nullptr, nullptr);
        else for (Z y = 0; y < c->Height && !r; y++) r = clEnqueueSVMMemcpy(q, 0, d + y * c->dstPitch, s + y * c->srcPitch, c->WidthInBytes, 0, nullptr, nullptr);
        if (r) return err(r); if (wait) return err(clFinish(q)); pushed(st); return CUDA_SUCCESS;
    }
};
static ClRt& clRt();
// ---- the CUDA calls
namespace clc {
static CUresult CUDAAPI memAlloc(CUdeviceptr* p, size_t n) { ClRt& R = clRt(); void* v = R.clSVMAlloc(R.ctx, 1, std::max<size_t>(n, 16), 64); *p = (CUdeviceptr)(uintptr_t)v; if (!v) return (CUresult)2; std::lock_guard<std::mutex> l(R.bm); R.bufs[(uint64_t)(uintptr_t)v] = n; ++R.epoch; return CUDA_SUCCESS; }
static CUresult CUDAAPI memFree(CUdeviceptr p) { ClRt& R = clRt(); if (!p) return CUDA_SUCCESS; { std::lock_guard<std::mutex> l(R.m); std::lock_guard<std::mutex> l2(R.bm); R.bufs.erase((uint64_t)p); ++R.epoch; } R.finishAll(); R.clSVMFree(R.ctx, (void*)(uintptr_t)p); return CUDA_SUCCESS; }
static CUresult CUDAAPI fill(CUdeviceptr p, unsigned char v, size_t n, CUstream s) { ClRt& R = clRt(); if (!n) return CUDA_SUCCESS; const int r = R.clEnqueueSVMMemFill(R.queue(s), (void*)(uintptr_t)p, &v, 1, n, 0, nullptr, nullptr); if (!r) R.used(s); return ClRt::err(r); }
static CUresult CUDAAPI dtod(CUdeviceptr d, CUdeviceptr a, size_t n, CUstream s) { ClRt& R = clRt(); const int r = R.clEnqueueSVMMemcpy(R.queue(s), 0, (void*)(uintptr_t)d, (void*)(uintptr_t)a, n, 0, nullptr, nullptr); if (!r) R.used(s); return ClRt::err(r); }
static CUresult CUDAAPI dtoh(void* d, CUdeviceptr a, size_t n, CUstream s) { ClRt& R = clRt(); const int r = R.clEnqueueSVMMemcpy(R.queue(s), 0, d, (void*)(uintptr_t)a, n, 0, nullptr, nullptr); if (!r) R.pushed(s); return ClRt::err(r); }
static ClRt::Module* g_mod = nullptr;
static CUresult CUDAAPI htod(CUdeviceptr d, const void* a, size_t n, CUstream s) { ClRt& R = clRt();
    if ((uint64_t)d == ClRt::kSharp) { if (!g_mod) return (CUresult)1; void* p[] = {(void*)a}; for (auto* k : g_mod->sharp) if (const CUresult r = R.launch(k, 1, 1, 1, 1, s, p); r != CUDA_SUCCESS) return r; return CUDA_SUCCESS; }
    return R.up((uint64_t)d, a, n, s); }
static CUresult CUDAAPI loadData(CUmodule* m, const void*) { ClRt& R = clRt(); static std::mutex once; std::lock_guard<std::mutex> l(once); if (!g_mod) { auto* md = new ClRt::Module; if (const CUresult r = R.makeModule(md); r != CUDA_SUCCESS) { delete md; return r; } g_mod = md; } *m = (CUmodule)g_mod; return CUDA_SUCCESS; }   // (kept as long as the program runs)
static CUresult CUDAAPI unload(CUmodule) { return CUDA_SUCCESS; }
static CUresult CUDAAPI getFn(CUfunction* f, CUmodule m, const char* n) { auto* md = (ClRt::Module*)m; auto it = md->ks.find(n); if (it == md->ks.end()) return (CUresult)500; *f = (CUfunction)it->second; return CUDA_SUCCESS; }
static CUresult CUDAAPI getGlobal(CUdeviceptr* p, size_t* n, CUmodule, const char*) { *p = (CUdeviceptr)ClRt::kSharp; *n = 4; return CUDA_SUCCESS; }
static CUresult CUDAAPI streamNew(CUstream* s, unsigned) { ClRt& R = clRt(); ClObj q = R.newQueue(); if (!q) return (CUresult)2; auto* x = new ClRt::Queue; x->q = q; *s = (CUstream)x; std::lock_guard<std::mutex> l(R.qm); R.queues.push_back(q); return CUDA_SUCCESS; }
static CUresult CUDAAPI streamEnd(CUstream s) { ClRt& R = clRt(); if (s) { { std::lock_guard<std::mutex> l(R.qm); R.queues.erase(std::remove(R.queues.begin(), R.queues.end(), R.queue(s)), R.queues.end()); } R.clFinish(R.queue(s)); R.clReleaseCommandQueue(R.queue(s)); delete (ClRt::Queue*)s; } return CUDA_SUCCESS; }
static CUresult CUDAAPI streamWait(CUstream s) { ClRt& R = clRt(); return ClRt::err(R.clFinish(R.queue(s))); }
static CUresult CUDAAPI evNew(CUevent* e, unsigned) { *e = (CUevent)new ClRt::Event; return CUDA_SUCCESS; }
static CUresult CUDAAPI evEnd(CUevent e) { ClRt& R = clRt(); auto* x = (ClRt::Event*)e; if (x) { if (x->e) R.clReleaseEvent(x->e); delete x; } return CUDA_SUCCESS; }
static CUresult CUDAAPI evRec(CUevent e, CUstream s) { ClRt& R = clRt(); auto* x = (ClRt::Event*)e; if (x->e) { R.clReleaseEvent(x->e); x->e = nullptr; } const int r = R.clEnqueueMarkerWithWaitList(R.queue(s), 0, nullptr, &x->e); if (r) x->e = nullptr; else R.pushed(s); return ClRt::err(r); }
static CUresult CUDAAPI evWait(CUevent e) { ClRt& R = clRt(); auto* x = (ClRt::Event*)e; return x->e ? ClRt::err(R.clWaitForEvents(1, &x->e)) : CUDA_SUCCESS; }
static CUresult CUDAAPI evAsk(CUevent e) { ClRt& R = clRt(); auto* x = (ClRt::Event*)e; if (!x->e) return CUDA_SUCCESS; int s = 1; const int r = R.clGetEventInfo(x->e, 0x11D3, sizeof s, &s, nullptr); return r ? ClRt::err(r) : s == 0 ? CUDA_SUCCESS : s < 0 ? ClRt::err(s) : CUDA_ERROR_NOT_READY; }
static CUresult CUDAAPI evTime(float* ms, CUevent a, CUevent b) { ClRt& R = clRt(); uint64_t t0 = 0, t1 = 0; auto *x = (ClRt::Event*)a, *y = (ClRt::Event*)b; if (!x->e || !y->e || R.clGetEventProfilingInfo(x->e, 0x1283, 8, &t0, nullptr) || R.clGetEventProfilingInfo(y->e, 0x1283, 8, &t1, nullptr) || t1 < t0) return (CUresult)1; *ms = (float)((double)(t1 - t0) * 1e-6); return CUDA_SUCCESS; }
static CUresult CUDAAPI run(CUfunction f, unsigned gx, unsigned gy, unsigned, unsigned bx, unsigned by, unsigned, unsigned, CUstream s, void** a, void**) { return clRt().launch((ClRt::Kernel*)f, gx, gy, bx, by, s, a); }
static CUresult CUDAAPI c2d(const CUDA_MEMCPY2D* c) { return clRt().copy2d(c, nullptr, true); }
static CUresult CUDAAPI c2dA(const CUDA_MEMCPY2D* c, CUstream s) { return clRt().copy2d(c, s, false); }
static CUresult CUDAAPI hostNew(void** p, size_t n) { *p = malloc(n + 64); return *p ? CUDA_SUCCESS : (CUresult)2; }
static CUresult CUDAAPI hostNew3(void** p, size_t n, unsigned) { return hostNew(p, n); }
static CUresult CUDAAPI hostEnd(void* p) { free(p); return CUDA_SUCCESS; }
static CUresult CUDAAPI push(CUcontext) { return CUDA_SUCCESS; }
static CUresult CUDAAPI pop(CUcontext* c) { if (c) *c = nullptr; return CUDA_SUCCESS; }
}
#include "kernels_cl.h"
static ClRt& clRt() {
    static ClRt R; static std::once_flag once;
    std::call_once(once, [] {
        if (!R.load() || !R.pick()) return;
        CudaFunctions& c = R.fn; c.cuMemAlloc = clc::memAlloc; c.cuMemFree = clc::memFree; c.cuMemsetD8Async = clc::fill; c.cuMemcpyDtoDAsync = clc::dtod; c.cuMemcpyDtoHAsync = clc::dtoh; c.cuMemcpyHtoDAsync = clc::htod;
        c.cuModuleLoadData = clc::loadData; c.cuModuleUnload = clc::unload; c.cuModuleGetFunction = clc::getFn; c.cuModuleGetGlobal = clc::getGlobal; c.cuStreamCreate = clc::streamNew; c.cuStreamDestroy = clc::streamEnd; c.cuStreamSynchronize = clc::streamWait;
        c.cuEventCreate = clc::evNew; c.cuEventDestroy = clc::evEnd; c.cuEventRecord = clc::evRec; c.cuEventSynchronize = clc::evWait; c.cuEventQuery = clc::evAsk; c.cuLaunchKernel = clc::run; c.cuMemcpy2D = clc::c2d; c.cuMemcpy2DAsync = clc::c2dA;
        c.cuCtxPushCurrent = clc::push; c.cuCtxPopCurrent = clc::pop;
        R.source = clSource(); for (auto& k : kClKernels) R.table.push_back({k[0], k[1]});
        if (R.source.empty()) { R.why = "this build has no OpenCL kernels"; return; }
        R.ok = true;
    });
    return R;
}
