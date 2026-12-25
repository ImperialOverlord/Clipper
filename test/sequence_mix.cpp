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
 int audio=0,video=0;size_t heard=0;for(auto& b:rd.blocks){if(b.track==1)video++;else{std::vector<uint8_t> buf;if(!rd.read(b,buf))return 4;
 int v=*(int16_t*)buf.data();if(abs(v-(b.t<100?1100:1000))>1){printf("value %d at %lld",v,b.t);return 5;}audio++;heard+=buf.size()/4;}}
 if(video!=12||audio!=5||heard!=9600)return 6;   // (every sample there, none twice)
 puts("PASS sequence, gain, mute and stereo mix");
 // two loud tones over full scale: held under it, and still two clean tones (bending them made harmonics: heard as crackle)
 {MkvJob k;k.w=k.h=16;k.hvcc={1,2,3};k.fps=60;for(int i=0;i<180;i++){auto v=std::make_shared<VPkt>();v->idx=i;v->key=!(i%60);v->d={1,2,3};k.video.push_back(v);}
  for(int t=0;t<2;t++){MkvAudioTrack a;auto q=std::make_shared<APkt>();q->start=0;q->d.resize(48000*3*2);for(int i=0;i<48000*3;i++)for(int c=0;c<2;c++)q->d[i*2+c]=(int16_t)(26000*sin(6.283185307179586*(t?700:500)*i/48000.));a.pk={q};k.audio.push_back(a);}
  f=_wfopen(L"editor-loud.mkv",L"wb");if(!f||!mkv_write(k,f)||fclose(f))return 20;
  cutlist::Movie n;n.id=1;cutlist::Part q;q.src.path=L"editor-loud.mkv";q.src.levels[2]=150;n.parts.push_back(q);
  f=_wfopen(L"editor-loud-mix.mkv",L"wb");if(!f||!n.render(f)||fclose(f))return 21;
  MkvReader l;if(!l.open(L"editor-loud-mix.mkv"))return 22;std::vector<int16_t> pcm;for(auto& b:l.blocks)if(b.track==2){std::vector<uint8_t> z;if(!l.read(b,z))return 23;pcm.insert(pcm.end(),(int16_t*)z.data(),(int16_t*)(z.data()+z.size()));}
  int peak=0;for(auto v:pcm)peak=std::max(peak,abs((int)v));auto at=[&](double hz){double a=0,b=0;for(int i=48000;i<96000;i++){const double w=6.283185307179586*hz*i/48000.;a+=pcm[i*2]*cos(w);b+=pcm[i*2]*sin(w);}return sqrt(a*a+b*b)/24000;};
  const double tone=at(500),bad=std::max(at(1500),at(2100));printf("loud mix: peak %d, tone %.0f, harmonics %.1f dB\n",peak,tone,20*log10((bad+1e-9)/tone));
  if(pcm.size()!=48000*3*2||peak>32200||20*log10((bad+1e-9)/tone)>-45)return 24;puts("PASS loud sequence mix");}
}

