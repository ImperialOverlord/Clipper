#include "../src/interp_engine.h"
#include <cassert>
#include <cstdio>
void manual(double gamma){
 CpuBackend cpu; InterpEngine e; InterpSettings s;
 s.srcFps=s.interpFps=120; s.outFps=60;
 s.manualBlend=true;s.sampleStep=0;s.continuous=s.overlay=s.retime=s.linear=false;s.rgbGamma=gamma;
 s.weights={.2,.3,.5};
 constexpr int W=128,H=96;
 assert(e.init(&cpu,W,H,W,s));
 std::vector<uint8_t> dst(W*H*3/2); int count=0;
 e.outBuf=[&](int64_t){return (uint64_t)(uintptr_t)dst.data();};
 e.emit=[&](uint64_t,int64_t k){
   double expected=16+219*std::pow(k==0?.5:.2,1/gamma);
   printf("gamma %g frame %lld got %d expected %.2f\n",gamma,(long long)k,dst[100],expected);fflush(stdout);
   assert(std::abs(dst[100]-expected)<.6 && dst[W*H+2]==128);count++;return true;};
 for(int j=0;j<4;j++){auto h=e.acquireFrame();auto p=(uint8_t*)(uintptr_t)h;
 memset(p,j==1?235:16,W*H);memset(p+W*H,128,W*H/2);assert(e.pushFrame(h,j));}
 assert(e.finish()&&count==2);
}
int main(){manual(1);manual(2);
 constexpr int W=160,H=96,N=W*H,bw=W/8,bh=H/8;
 std::vector<unsigned char> A(N*3/2,128),B=A,M(N*6);
 std::fill_n(A.data(),N,40);std::fill_n(B.data(),N,40);
 std::vector<short> F(4096),G(4096);
 for(int y=32;y<56;y++)for(int x=40;x<56;x++){
   A[y*W+x]=220;B[y*W+x+32]=220;
   F[2*(y/8*bw+x/8)]=32;G[2*(y/8*bw+x/8+4)]=-32;
 }
 for(int y=0;y<(bh+IC_TILE-1)/IC_TILE;y++)for(int x=0;x<ic_tiles_w(bw);x++)
    ic_tiles_block(F.data(),G.data(),F.data()+2*bw*bh,bw,bh,x,y);
 ic_sublist sl{};sl.hq=1;sl.n=1;sl.step=.5f;sl.smk=0;sl.t1[0]=1;sl.w[0]=1;
 std::vector<float> Y(N),UV(N/2);
 for(int x=36;x<94;x+=2)
    ic_synth_quad(A.data(),B.data(),W,W,H,F.data(),G.data(),bw,bh,0,&sl,Y.data(),UV.data(),x/2,22,nullptr,nullptr,nullptr,nullptr);
 float low=255,high=0;
 for(int x=56;x<72;x++){low=std::min(low,Y[44*W+x]);high=std::max(high,Y[44*W+x]);}
 printf("crossing luma %.2f..%.2f (ideal 130)\n",low,high);fflush(stdout);
 assert(low>115 && high<145);
 int pos=48*W+80;M[pos]=M[4*N+pos]=255;A[pos]=213;A[N+24*W+80]=68;
 Y[pos]=80;Y[pos+1]=99;UV[24*W+80]=139;
 ic_ovl_sharp_quad(Y.data(),UV.data(),A.data(),M.data(),W,W,H,0,40,24);
 assert(Y[pos]==213 && Y[pos+1]==99 && UV[24*W+80]==68);
 // A learned thin reticle changes luminance against a moving backdrop.
 std::vector<ic_u8> state(ic_ovl_state_bytes(W,H));
 auto ctx=ic_ovl_ctx(state.data(),W,H)+3*(6*bw+10);
 ctx[0]=15;ctx[2]=1;
 for(int x=80;x<85;x++){
    int off=48*W+x;A[off]=220;B[off]=65;
    state[off]=6;state[N+off]=255;
 }
 for(int x=80;x<85;x++) ic_ovl_count(A.data(),B.data(),W,W,H,F.data(),bw,bh,state.data(),x,48);
 for(int x=80;x<85;x++) ic_ovl_mask_px(state.data(),M.data(),W,H,x,48);
 assert(M[pos+2]>=254);
 ic_ovl_sharp_quad(Y.data(),UV.data(),B.data(),M.data(),W,W,H,0,41,24);
 assert(Y[pos+2]==65);
 puts("PASS crossing, changed thin HUD, shared chroma and adjacent background");
}

