// Windows console integration test. Run in a disposable folder with a single-frame
// 320x180 HEVC IDR file named idr.hevc. No capture devices or GUI are opened.
#include "../src/main.cpp"
#include <cassert>
int main() {
    auto f=fopen("idr.hevc","rb"); assert(f);
    std::vector<uint8_t> src(1<<20),nal;
    src.resize(fread(src.data(),1,src.size(),f)); fclose(f);
    auto& g=g_rec;
    g.encW=320; g.encH=180; g.s.fps=60;
    g.hvcc=mkv_build_hvcc(src.data(),src.size()); assert(!g.hvcc.empty());
    mkv_annexb_to_len(src.data(),src.size(),nal);
    wchar_t cwd[MAX_PATH]{}; assert(GetCurrentDirectoryW(MAX_PATH,cwd));
    auto dir=joinPath(cwd,L"test_"+uniqueSaveId());
    SetEnvironmentVariableW(L"TMP",dir.c_str()); SetEnvironmentVariableW(L"TEMP",dir.c_str()); assert(ensureDir(dir));
    g_defaultDir=g_set.dir=dir;
    {
        DiskRing d; assert(d.open(128));
        uint8_t one[80]{1},two[80]{2},read[80]{};
        uint64_t p1,p2;
        assert(d.append(one,80,p1) && d.append(two,80,p2));
        assert(!d.read(p1,80,read) && d.read(p2,80,read) && !memcmp(two,read,80));
        puts("PASS disk ring wrap and invalidation");
    }
    RecSession r;
    auto log=joinPath(dir,L"Recording_test.cp28.recording");
    r.wf=newOutput(log); assert(r.wf && !newOutput(log));
    g.curOn=true; g.geos={{320,180,0,0,320,180}}; { CursorData::Shape q; q.id=1; q.w=q.h=8; q.bgra.assign(256,255); q.inv.assign(64,0); g.curShapes[1]=q; }
    auto push=[&](int i,bool key){{ std::lock_guard<std::mutex> l(g.cm); g.curQ.push_back({i,i*10,5,1,PTR_PAINTED,i,0,i*10,5,qpc(),0,0,0}); } g.storePkt(nal.data(),nal.size(),i,key,120);};
    push(0,true); push(1,false); assert(recPoll(r) && r.video.size()==2);
    g.vq.clear(); push(6,false); assert(recPoll(r) && r.needKey && r.video.size()==2);
    push(7,true); assert(recPoll(r) && r.gap && !r.needKey);
    push(8,false); assert(recPoll(r) && r.video.size()==4);
    assert(!fclose(r.wf));
    Sleep(30); recoverRecordings(); while(g_saving) Sleep(5);
    auto recovered=joinPath(dir,L"Recording_test_recovered.mkv");
    double rate,dur; clipFpsLen(recovered,rate,dur);
    assert(rate>59 && dur>0.14 && GetFileAttributesW(log.c_str())==INVALID_FILE_ATTRIBUTES);
    {
        MkvReader rd; std::vector<uint8_t> b; CursorData c; assert(rd.open(recovered.c_str()) && rd.readAtt("clipper-cursor.bin",b) && c.parse(b) && c.shapes.size()==1);
        std::map<int64_t,int> x; for(auto& q:c.samples) if(q.vis) x[q.frame]=q.x; assert(x[0]==0 && x[1]==10 && x[7]==70 && x[8]==80);
        puts("PASS the pointer's data in a recovered recording");
    }
    auto ready=joinPath(dir,L"Clipper28_test.mkv.ready");
    assert(CopyFileW(recovered.c_str(),ready.c_str(),TRUE));
    assert(!placeFile(ready,dir,L"Recording_test_recovered").empty());
    assert(GetFileAttributesW(joinPath(dir,L"Recording_test_recovered_2.mkv").c_str())!=INVALID_FILE_ATTRIBUTES);
    assert(CopyFileW(recovered.c_str(),ready.c_str(),TRUE)); Sleep(30);
    recoverRecordings(); while(g_saving) Sleep(5);
    assert(GetFileAttributesW(joinPath(dir,L"Recovered_clip.mkv").c_str())!=INVALID_FILE_ATTRIBUTES);
    puts("PASS exclusive creation, overrun resync, startup recovery, collision, staged clip");
    AutoAnalysis a; BlurSettings b; std::string report;
    a.plan(3,60,320,180,nullptr);
    assert(a.decide(60,b,report) && b.interpolate && !b.deduplicate);
    a.plan(120,60,320,180,nullptr);
    for(int i=0;i<12;i++) a.pairs.push_back({i/3,false,0,0,0,1,30});
    assert(a.decide(60,b,report) && b.interpolate);
    CpuBackend cpu; InterpEngine e; InterpSettings s;
    s.srcFps=60;s.outFps=60;s.interpFps=1920;s.weights.assign(33,1./33);
    s.hq=s.dynamic=s.hudSharp=s.dedup=true; s.weightsFor=[](int n,std::vector<double>& w){w.assign(n,1./n);};
    const int W=128,H=96;
    assert(e.init(&cpu,W,H,W,s));
    std::vector<uint8_t> dst(W*H*3/2); int count=0;
    e.outBuf=[&](int64_t){return (uint64_t)(uintptr_t)dst.data();};
    e.emit=[&](uint64_t,int64_t k){assert(k==count++); assert(std::abs(int(dst[100])-(k<4?20:220))<=1);return true;};
    for(int i=0;i<8;i++){
        auto ptr=e.acquireFrame(); assert(ptr); auto p=(uint8_t*)(uintptr_t)ptr;
        memset(p,i<4?20:220,W*H); memset(p+W*H,128,W*H/2); assert(e.pushFrame(ptr,i));
    }
    assert(e.finish() && count==8 && e.cuts==1);
    puts("PASS short scan, missed motion, dedup hold, hard cut, exact frame count");
}
