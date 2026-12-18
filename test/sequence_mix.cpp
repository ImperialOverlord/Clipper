#include "main.cpp"
const int Recorder::NP;
int main(){
 // A left-only source must stay stereo unless the export's Mono button is on.
 for(bool flac:{false,true})for(bool fold:{false,true}){
   MkvTrackInfo t;t.codec=flac?"A_FLAC":"A_PCM/INT/LIT";t.bits=16;t.ch=2;t.rate=48000;
   std::vector<int16_t> input(960);
   for(size_t i=0;i<input.size();i+=2)input[i]=12000;
   std::vector<uint8_t> buf;
   if(flac){t.priv=flac_header(48000,2,480);flac_frame(buf,input.data(),480,2,0,48000);}
   else{buf.resize(input.size()*2);memcpy(buf.data(),input.data(),buf.size());}
   MonoBlock block;
   if(!block.init(t,fold,50)||!block.apply(buf))return 13;
   AudioBlockDec dec;int channels=0;std::vector<int16_t> samples;
   if(!dec.init(t)||!dec.decode(buf,samples,channels)||channels!=2||samples.size()!=960)return 14;
   if(abs(samples[958]-6000)>1||abs(samples[959]-(fold?6000:0))>1)return 15;
 }
 puts("PASS mono on/off with 50 percent gain for PCM and FLAC");
 MkvJob j;j.w=j.h=16;j.hvcc={1,2,3}; j.fps=60;
 for(int i=0;i<6;i++){auto v=std::make_shared<VPkt>();v->idx=i;v->key=!i;v->d={1,2,3};j.video.push_back(v);}
 for(int i=0;i<2;i++){MkvAudioTrack a;a.flac=i==0;auto p=std::make_shared<APkt>();p->start=0;p->d.assign(9600,i==0?500:100);a.pk={p};j.audio.push_back(a);}
 FILE* f=_wfopen(L"editor-source.mkv",L"wb");if(!f||!mkv_write(j,f)||fclose(f))return 1;
 std::wstring error;std::string info;
 if(!losslessTrim(L"editor-source.mkv",L"levels.mkv",-1,-1,{},{},{{2,50},{3,200}},error,info))return 7;
 MkvReader result;if(!result.open(L"levels.mkv")||result.tracks.size()!=3)return 8;
 for(auto& t:result.tracks)if(t.type==2){
   AudioBlockDec dec;if(!dec.init(t))return 9;
   bool seen=false;
   for(auto& b:result.blocks)if(b.track==t.num){
     std::vector<uint8_t> buf;std::vector<int16_t> samples;int channels=0;
     if(!result.read(b,buf)||!dec.decode(buf,samples,channels)||samples.empty())return 10;
     for(auto v:samples)if(abs(v-(t.num==2?250:200))>1)return 11;
     seen=true;
   }
   if(!seen)return 12;
 }
 puts("PASS separate PCM and FLAC volume export");
 cutlist::Movie m;m.id=1;cutlist::Part p;p.src.path=L"editor-source.mkv";p.src.levels[2]=200;m.parts.push_back(p);p.src.mute={3};m.parts.push_back(p);
 f=_wfopen(L"editor-mix.mkv",L"wb");if(!f||!m.render(f)||fclose(f)){wprintf(L"render failed %ls",m.error.c_str());return 2;}
 MkvReader rd;if(!rd.open(L"editor-mix.mkv")||rd.tracks.size()!=2)return 3;
 int audio=0,video=0;for(auto& b:rd.blocks){if(b.track==1)video++;else{std::vector<uint8_t> buf;if(!rd.read(b,buf))return 4;
 int v=*(int16_t*)buf.data();if(abs(v-(b.t<100?1100:1000))>1){printf("value %d at %lld",v,b.t);return 5;}audio++;}}
 if(video!=12||audio!=4)return 6;
 puts("PASS sequence, gain, mute and stereo mix");
}

