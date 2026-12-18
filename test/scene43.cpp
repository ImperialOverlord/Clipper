#define _USE_MATH_DEFINES
#include <cstdlib>
#include <cstdio>
#include "../src/interp_engine.h"
#include <cassert>
int main(){
    constexpr int W=96,H=64;
    for(auto fps:{60.,120.}){
        CpuBackend cpu;
        InterpEngine e;
        InterpSettings s;
        s.srcFps=s.outFps=60; s.interpFps=fps; s.weights={.25,.5,.25};
        assert(e.init(&cpu,W,H,W,s));
        std::vector<unsigned char> out(e.frameBytes());
        e.outBuf=[&](int64_t){return (uint64_t)(uintptr_t)out.data();};
        int count=0;
        e.emit=[&](uint64_t,int64_t k){
            count++;
            assert(std::abs(int(out[W*H/2])-(k<6?35:60))<=1);
            return true;
        };
        for(int i=0;i<12;i++){
            auto h=e.acquireFrame();
            assert(h);
            auto p=(unsigned char*)(uintptr_t)h;
            memset(p,i<6?35:60,W*H);
            memset(p+W*H,128,W*H/2);
            assert(e.pushFrame(h,i));
        }
        assert(e.finish()&&count==12&&e.cuts==1);
    }
    SceneDelta pan;
    for(int y=0;y<16;y++)pan.add(y%2?1200:-1200,48);
    assert(!pan.boundary(16,48,25));
    puts("scene tests passed");
}