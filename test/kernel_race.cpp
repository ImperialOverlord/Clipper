// The two builds of the big blending kernels race for the first launches and the faster one stays (blend.h: KernelRace), with a stand-in driver.
// Build (Windows, clang): see build.sh's flags, with this file instead of main.cpp
#define NOMINMAX
#include <windows.h>
#include <io.h>
#include "../src/blend.h"
#include <cassert>
static double g_now = 0; static std::vector<double*> g_ev; static int g_calls[4]; static long long g_events;
static double cost(void* f) { return f == (void*)1 ? 3.0 : f == (void*)2 ? 2.0 : f == (void*)3 ? 4.0 : f == (void*)4 ? 5.0 : 1.0; }
static CUresult CUDAAPI evCreate(CUevent* e, unsigned) { *e = (CUevent) new double(0); return CUDA_SUCCESS; }
static CUresult CUDAAPI evDestroy(CUevent e) { delete (double*)e; return CUDA_SUCCESS; }
static CUresult CUDAAPI evRecord(CUevent e, CUstream) { *(double*)e = g_now; g_events++; return CUDA_SUCCESS; }
static CUresult CUDAAPI evOk(CUevent) { return CUDA_SUCCESS; }
static CUresult CUDAAPI evEl(float* ms, CUevent a, CUevent b) { *ms = (float)(*(double*)b - *(double*)a); return CUDA_SUCCESS; }
static CUresult CUDAAPI go(CUfunction f, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, CUstream, void**, void**) { g_now += cost((void*)f); if ((size_t)f <= 4) g_calls[(size_t)f - 1]++; return CUDA_SUCCESS; }
static CUresult CUDAAPI any1(CUstream) { return CUDA_SUCCESS; } static CUresult CUDAAPI anyM(CUmodule) { return CUDA_SUCCESS; } static CUresult CUDAAPI anyF(CUdeviceptr) { return CUDA_SUCCESS; }
int main() {
    CudaFunctions fn{}; fn.cuEventCreate = evCreate; fn.cuEventDestroy = evDestroy; fn.cuEventRecord = evRecord; fn.cuEventSynchronize = evOk; fn.cuEventQuery = evOk; fn.cuLaunchKernel = go;
    fn.cuStreamDestroy = any1; fn.cuModuleUnload = anyM; fn.cuMemFree = anyF;
    { CudaBackend b; b.cu = &fn; b.evEl = evEl;
      b.fSynthF = b.fRace[0][0] = (CUfunction)1; b.fRace[0][1] = (CUfunction)2; b.fSynth = b.fRace[1][0] = (CUfunction)3; b.fRace[1][1] = (CUfunction)4; b.fDown = (CUfunction)9;
      b.fName[(CUfunction)9] = "down"; double truth = 0;
      for (int i = 0; i < 4000; i++) { b.launch(b.fSynthF, 64, 64, nullptr); b.launch(b.fSynth, 64, 64, nullptr); b.launch(b.fDown, 64, 64, nullptr); truth += 1; }
      b.harvest(true);
      printf("calls %d %d %d %d, picks %d %d, events %lld for 12000 launches, other kernels %.2f s of %.2f\n", g_calls[0], g_calls[1], g_calls[2], g_calls[3], g_kernelRace[0].pick, g_kernelRace[1].pick, g_events, b.took["down"], truth / 1000);
      assert(g_kernelRace[0].pick == 1 && g_kernelRace[1].pick == 0 && g_calls[0] < 60 && g_calls[3] < 60 && g_events < 4000 && fabs(b.took["down"] - truth / 1000) < 0.4); b.cu = &fn; }
    puts("ok"); return 0;
}
