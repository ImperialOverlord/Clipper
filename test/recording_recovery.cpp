#include "main.cpp"
const int Recorder::NP;
#define CHECK(x) do{ if(!(x)){printf("failed %d\n",__LINE__);return 1;} }while(0)
int main(){
 g_set.clipping=false;
 engCommand("profile\tC:\\\\Videos\\\\Game\t138\t88\t21\t22");
 engCommand("replaykeys\t25\t113\t16\t114\t98");
 auto a=effectiveCapture();
 CHECK(g_profileDir==L"C:\\Videos\\Game"&&a.fps==138&&a.mbps==88&&a.cq==21&&a.clipSec==123);
 engCommand("profile\t\t0\t0\t0\t0");CHECK(g_profileDir.empty()&&effectiveCapture().fps==g_set.fps);
 engCommand("gains\t200\t0\t145");CHECK(g_audioGains.size()==3&&g_audioGains[0]==200);
 engCommand("blurdir\tC:\\\\Blur");CHECK(g_blurDir==L"C:\\Blur");
 CHECK(isBlendOutput(L"Clip (Smart Blur).mkv"));
 g_rec.s.fps=60;g_rec.encW=128;g_rec.encH=128;g_rec.hvcc={1,2,3};
 for(int i=0;i<=600;i++){auto v=std::make_shared<VPkt>();v->idx=i;v->key=(i%60)==0;v->d={1,2,3,4};g_rec.vq.push_back(v);}
 MkvJob job;std::shared_ptr<DiskRing> ring;
 CHECK(g_rec.snapshot(job,ring,3)&&job.video.front()->idx==420);
 CHECK(g_rec.snapshot(job,ring,3,120)&&job.video.front()->idx==120);
 FILE* f=tmpfile();CHECK(f);
 CHECK(rec_log::begin(f,128,128,60,true,g_rec.hvcc,{}));
 CHECK(rec_log::append(f,{0,4,1},"abcd"));
 CHECK(rec_log::append(f,{1,4,0},"ghij"));
 fwrite("broken",1,6,f);rewind(f);MkvJob recovered;bool torn=false;
 CHECK(rec_log::recover(f,recovered,torn)&&torn&&recovered.video.size()==2);
 fclose(f);
 auto test=uniqueSaveId();reserveRecordingSpace(test);const bool wine=GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"wine_get_version")!=nullptr;
 CHECK(g_headroom!=INVALID_HANDLE_VALUE||wine);                       // (Wine can't reserve)
 if(g_headroom!=INVALID_HANDLE_VALUE)CloseHandle(g_headroom);CHECK(GetFileAttributesW((test+L".reserve").c_str())==INVALID_FILE_ATTRIBUTES);
 g_rec.run=true;
 const auto now=GetTickCount64();
 g_rec.lastPacket=now;
 CHECK(recordReady(now));CHECK(!recordReady(now+1600));
 g_rec.hvcc.clear();CHECK(!recordReady(now));
 for(int i=0;i<10;i++)CHECK(canResume(now+i*4000));CHECK(!canResume(now+41000)&&canResume(now+50000));   // (ten tries in 45 s, then it's given up; later ones count afresh)
 g_rec.generation=5;
 WndProc(nullptr,WM_RESTART,4,(LPARAM)new std::wstring(L"old"));
 CHECK(g_rec.generation==5&&g_restarts==0);
 g_recPending=true;g_resuming=true;
 recToggle();CHECK(!g_recPending&&!g_resuming);
 g_set.clipping=true;
 g_freq=10000000;
 // capture that doesn't come back: a recording just asked for waits a minute, one that was running as long as it takes (four hours)
 g_recPending=true;g_resuming=true;g_requestAt=GetTickCount64()-61000;
 WndProc(nullptr,WM_TIMER,63,0);CHECK(g_recPending&&g_resuming);
 g_requestAt=GetTickCount64()-4ull*3600000-1000;
 WndProc(nullptr,WM_TIMER,63,0);CHECK(!g_recPending&&!g_resuming);
 g_recPending=true;g_resuming=false;g_requestAt=GetTickCount64()-61000;
 WndProc(nullptr,WM_TIMER,63,0);CHECK(!g_recPending);
 g_rec.run=false;
 puts("PASS fresh frame gate, stale restart, recovery limit, pending cancellation, timeout");
 puts("PASS profile, keys, replay anchors, gain IPC, blur path, watch filter, torn journal, reserve.");
}

