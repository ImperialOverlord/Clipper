#pragma once
#include <sstream>
// The cut list is a snapshot. An export never mutates or deletes a source.
namespace cutlist {
struct Part {
    QItem src;
    int64_t first=0, last=0, start=0;
    double fps=0;
};
struct Movie {
    int id;
    std::vector<Part> parts;
    MkvTrackInfo video;
    int64_t duration=0, frames=0, written=0, audioAt=0;
    bool direct=true, sound=false, begun=false;
    MkvStreamWriter writer;
    std::wstring error;
    bool fail(const std::wstring& s) { error=s; return false; }
    bool prepare() {
        for(auto& p:parts) {
            MkvReader rd;
            if(!rd.open(p.src.path.c_str())) return fail(L"Cannot open " + baseName(p.src.path));
            const MkvTrackInfo* v=nullptr;
            if (!rd.skippedTracks.empty()) return fail(L"Unsupported tracks. Convert this clip first.");
            for(auto& t:rd.tracks) {
                if(t.type==1 && !v) v=&t;
                if(t.type==2 && std::find(p.src.mute.begin(),p.src.mute.end(),t.num)==p.src.mute.end()) {
                    if(!audioDecodable(t)) return fail(L"Mix supports PCM and FLAC. Mute unsupported tracks before exporting.");
                    sound=true;
                }
            }
            if(!v||!v->w||!v->h) return fail(L"No usable video.");
            if(!duration) video=*v;
            if(video.w!=v->w || video.h!=v->h) return fail(L"Choose clips with matching dimensions.");
            int64_t lo=INT64_MAX, hi=INT64_MIN, n=0;
            for(auto& b:rd.blocks) if(b.track==v->num) {lo=std::min(lo,b.t);hi=std::max(hi,b.t);++n;}
            if(n<2||hi<=lo) return fail(L"Not enough frames.");
            p.fps=v->defDur ? 1e9/v->defDur : (n-1)*1000.0/(hi-lo);
            if(p.fps<1||p.fps>1000) return fail(L"Invalid frame rate.");
            p.first=lo+std::llround(std::max(0.,p.src.tIn)*1000);
            p.last=hi+std::llround(1000/p.fps);
            if(p.src.tOut>0) p.last=std::min<int64_t>(p.last,lo+std::llround(p.src.tOut*1000));
            if(p.last<=p.first) return fail(L"Invalid trim.");
            p.start=duration;
            duration+=p.last-p.first;
            if(p.src.tIn>0||p.src.tOut>0||v->priv!=video.priv||v->codec!=video.codec) direct=false;
        }
        return duration>0;
    }
    bool begin(FILE* f) {
        EB tracks,te,vi;
        te.u(0xD7,1); te.u(0x73C5,1); te.u(0x83,1); te.s(0x86,video.codec);
        if(!video.priv.empty()) te.bin(0x63A2,video.priv);
        if(video.defDur) te.u(0x23E383,video.defDur);
        vi.u(0xB0,video.w);vi.u(0xBA,video.h);te.el(0xE0,vi);tracks.el(0xAE,te);
        if(sound) {
            EB a,au;
            a.u(0xD7,2); a.u(0x73C5,2); a.u(0x83,2); a.s(0x86,"A_PCM/INT/LIT"); a.s(0x536E,"Stereo mix");
            au.f(0xB5,48000);au.u(0x9F,2);au.u(0x6264,16);a.el(0xE1,au);tracks.el(0xAE,a);
        }
        begun=writer.begin(f,tracks);
        return begun;
    }
    // Two seconds of audio at a time, independent of timeline length.
    bool mix(MkvReader& rd,const Part& p,int64_t from,int64_t to) {
        const size_t n=(size_t)(to-from)*48;
        std::vector<float> sum(n*2);
        for(auto& t:rd.tracks){
            if(t.type!=2||std::find(p.src.mute.begin(),p.src.mute.end(),t.num)!=p.src.mute.end()) continue;
            std::vector<float> samples; int rate=0;
            if(!decodeTrackStereo(rd,t,p.first+from,p.first+to,samples,rate,true)||samples.size()<2||rate<=0)
                return fail(L"Cannot decode a selected audio track.");
            if(std::find(p.src.mono.begin(),p.src.mono.end(),t.num)!=p.src.mono.end()){
                MonoMixer mx;mx.runF(samples.data(),(int64_t)samples.size()/2,rate);
            }
            const float gain=trackLevel(p.src.levels,t.num)/100.f;
            for(size_t i=0;i<n;i++){
                double x=i*(rate/48000.);
                size_t k=std::min((size_t)x,samples.size()/2-1), j=std::min(k+1,samples.size()/2-1);
                float frac=(float)(x-std::floor(x));
                for(size_t c=0;c<2;c++) sum[2*i+c]+=gain*(samples[2*k+c]*(1-frac)+samples[2*j+c]*frac);
            }
        }
        std::vector<int16_t> pcm(n*2);
        for(size_t i=0;i<pcm.size();i++){
            float x=sum[i],a=std::fabs(x);
            if(a>.9f) x=std::copysign(.9f+.1f*std::tanh((a-.9f)*10),x);
            pcm[i]=(int16_t)std::lround(32767*x);
        }
        for(size_t off=0;off<n;off+=2400)
            if(!writer.block(2,p.start+from+off/48,true,false,(uint8_t*)&pcm[2*off],4*std::min<size_t>(2400,n-off)))return false;
        return true;
    }
    bool render(FILE* f) {
        if(!prepare())return false;
        gmf::MemFrameEncoder enc;
        std::vector<gmf::EncPkt> packets;
        std::vector<uint8_t> buf;
        std::map<int64_t,int64_t> stamps;
        int fps=(int)std::lround(parts[0].fps);
        if(direct){ if(!begin(f))return false; }
        else {
            video.codec="V_MPEG4/ISO/AVC";video.defDur=0;
            double mbps=std::min(180.,std::max(12.,video.w*video.h*fps*.25e-6));
            if(!enc.init(false,(int)video.w,(int)video.h,fps,1,mbps,mbps,0,6,2*fps)) return fail(enc.err);
        }
        size_t audioPart=0;
        std::unique_ptr<MkvReader> audio;
        auto mixTo=[&](int64_t stamp){
            while(sound&&audioPart<parts.size()&&audioAt<=stamp){
                auto& part=parts[audioPart];
                if(!audio) {
                    audio=std::make_unique<MkvReader>();
                    if(!audio->open(part.src.path.c_str()))return fail(L"Cannot read audio.");
                }
                int64_t end=part.start+part.last-part.first;
                int64_t stop=std::min<int64_t>(audioAt+1000,end);
                if(g_blendCancel||!mix(*audio,part,audioAt-part.start,stop-part.start))return false;
                audioAt=stop;
                if(audioAt>=end){audio.reset();++audioPart;}
            }
            return true;
        };
        auto drain=[&](){
            for(auto& pkt:packets){
                if(pkt.idx!=written||!stamps.count(pkt.idx))return fail(L"Encoder reordered the timeline.");
                if(!begun){
                    auto src=enc.enc.seqHeader;src.insert(src.end(),pkt.data.begin(),pkt.data.end());
                    video.priv=mp4_avcc(src.data(),src.size());
                    if(video.priv.empty()||!begin(f))return false;
                }
                mkv_annexb_to_len(pkt.data.data(),pkt.data.size(),buf);
                if(!writer.block(1,stamps.at(pkt.idx),pkt.key,pkt.key,buf.data(),buf.size()))return false;
                if(!mixTo(stamps.at(pkt.idx)))return false;
                stamps.erase(pkt.idx);++written;
            }
            packets.clear();return true;
        };
        for(auto& p:parts){
            if(g_blendCancel)return false;
            MkvReader rd;
            if(!rd.open(p.src.path.c_str()))return fail(L"Cannot read next clip.");
            const MkvTrackInfo* v=nullptr;
            for(auto& t:rd.tracks)if(t.type==1){v=&t;break;}
            if(!v||v->w!=video.w||v->h!=video.h)return fail(L"Source changed during export.");
            auto update=[&](int64_t at){
                if(g_blendCancel)return false;
                if((frames&15)==0){
                    {std::lock_guard<std::mutex> l(g_qMtx);
                     for(auto& q:g_queue)if(q.id==id)q.prog=(double)(p.start+at)/duration;}
                    postQueueRefresh(false);
                }
                return true;
            };
            auto startFrame=frames;
            if(direct){
                for(auto& b:rd.blocks)if(b.track==v->num){
                    if(frames==startFrame&&!b.key)return fail(L"Clip does not begin on a keyframe.");
                    if(!update(b.t-p.first)||!rd.read(b,buf)||!writer.block(1,p.start+b.t-p.first,b.key,b.key,buf.data(),buf.size()))return false;
                    if(!mixTo(p.start+b.t-p.first))return false;
                    ++frames;++written;
                }
            }else{
                bool avc=v->codec=="V_MPEG4/ISO/AVC";
                if(!avc&&v->codec!="V_MPEGH/ISO/HEVC")return fail(L"Precise sequence trims need AVC or HEVC.");
                std::vector<const MkvBlockRef*> vids;
                size_t first=0;
                for(auto& b:rd.blocks) if(b.track==v->num){if(b.key&&b.t<=p.first)first=vids.size();vids.push_back(&b);}
                std::vector<uint8_t> ps;int lenSize=4;
                blendParamSets(*v,avc,ps,lenSize);
                gmf::MfVideoDecoder dec;
                if(!dec.init(!avc,(int)v->w,(int)v->h,p.fps))return fail(dec.err);
                bool good=true;
                auto onFrame=[&](const uint8_t* y,const uint8_t* uv,int pitch,int64_t t){
                    if(t>=p.last)return false;
                    if(t+1000./p.fps<=p.first+.001)return true;
                    int64_t at=std::max<int64_t>(0,t-p.first);
                    if(frames>startFrame&&at==0)return true;
                    stamps[frames]=p.start+at;
                    if(!update(at)||!enc.encode(y,uv,pitch,frames,packets)||!drain()){good=false;return false;}
                    ++frames;return true;
                };
                if(!mfDecodeRun(rd,dec,vids,first,vids.size(),ps,lenSize,onFrame,&g_blendCancel,error)||!good)
                    return fail(enc.err.empty()?error:enc.err);
            }
            if(frames==startFrame)return fail(L"No frames in the chosen range.");
        }
        if(!direct&&(!enc.finish(packets)||!drain()))return fail(enc.err.empty()?error:enc.err);
        if(!begun||frames!=written)return fail(L"Some frames were not encoded.");
        if(!mixTo(duration))return false;
        return writer.finish((double)duration);
    }
};
static void publish(Movie movie, std::wstring dir, std::wstring base){
    HRESULT hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    std::wstring stage=joinPath(dir,base+L"."+uniqueSaveId()+L".part"),dst;
    FILE* f=newOutput(stage);
    if(f){
        bool ok=false;
        try{
            ok=movie.render(f)&&!fflush(f)&&!ferror(f)&&!_commit(_fileno(f));
        }catch(...){movie.error=L"Insufficient resources for sequence.";}
        ok=fclose(f)==0&&ok;
        if(ok&&!g_blendCancel){
            MkvReader check;
            ok=check.open(stage.c_str());
            int64_t count=0;
            for(auto& b:check.blocks)if(b.track==1)++count;
            ok=ok&&count==movie.frames;
        }
        if(ok&&!g_blendCancel) dst=placeFile(stage,dir,base);
        if(dst.empty())DeleteFileW(stage.c_str());
    }
    {
        std::lock_guard<std::mutex> l(g_qMtx);
        for(auto it=g_queue.begin();it!=g_queue.end();++it)if(it->id==movie.id){
            if(dst.empty())g_queue.erase(it);
            else{
                it->state=Q_IDLE;it->path=dst;it->prog=0;it->clipTime=clipTimeOf(dst);
                it->note=L"Sequence saved";g_lastResult=dst;
            }
            break;
        }
    }
    if(!dst.empty())completedExport(dst);
    if(SUCCEEDED(hr))CoUninitialize();
    auto msg=new std::wstring(!dst.empty()?L"Sequence saved: "+dst:g_blendCancel?L"Sequence cancelled.":
                             movie.error.empty()?L"Couldn't write sequence. Check disk space or the encoder.":movie.error);
    if(!PostMessageW(g_wnd,WM_BLENDDONE,g_blendCancel?1:0,(LPARAM)msg))delete msg;
}
}
static void editor43(const std::vector<std::wstring>& args){
    if(args.size()<3)return;
    int id=_wtoi(args[2].c_str());
    if(args[1]==L"gain" && args.size()==5 && g_ed.active && g_ed.itemId==id){
        const uint64_t n=_wcstoui64(args[3].c_str(),nullptr,10);
        int value=_wtoi(args[4].c_str());
        auto it=std::find_if(g_ed.tracks.begin(),g_ed.tracks.end(),[&](auto& t){return t.num==n;});
        if(it==g_ed.tracks.end()||value<0||value>200||(!it->decodable&&value!=0&&value!=100))return;
        const bool changed=edMuted(n)!=(value==0);
        {
            std::lock_guard<std::mutex> l(g_qMtx);
            for(auto& q:g_queue)if(q.id==id&&q.state!=Q_RUN){
                if(value==100||!value)g_ed.levels.erase(n);else g_ed.levels[n]=value;
                q.levels=g_ed.levels;
                if(changed){
                    if(!value)g_ed.mute.push_back(n);
                    else g_ed.mute.erase(std::remove(g_ed.mute.begin(),g_ed.mute.end(),n),g_ed.mute.end());
                    q.mute=g_ed.mute;
                }
                break;
            }
        }
        if(changed){edTrackBoxes();edRepaint();refreshQueue();}
        return;
    }
    if(args[1]==L"state"&&args.size()>=5&&g_ed.active&&g_ed.itemId==id){
        {std::lock_guard<std::mutex> l(g_qMtx);for(auto& q:g_queue)if(q.id==id&&q.state==Q_RUN)return;}
        g_ed.tIn=_wtoi64(args[3].c_str())/1000000.;
        g_ed.tOut=_wtoi64(args[4].c_str())/1000000.;
        g_ed.mute.clear();g_ed.mono.clear();g_ed.levels.clear();
        for(size_t k=5;k<args.size();k++){
            auto n=_wtoi64(args[k].c_str());
            auto pos=args[k].find(L':');
            if(n>0&&pos!=std::wstring::npos) {
                int level=_wtoi(args[k].c_str()+pos+1);
                if(level>0&&level<=200&&level!=100)g_ed.levels[n]=level;
            } else if(n>0)g_ed.mute.push_back(n);
            if(n<0)g_ed.mono.push_back(-n);
        }
        edApply(false);edTrackBoxes();edRepaint();return;
    }
    if(args[1]!=L"render"||args.size()<4||g_clipOnly)return;
    if(g_blendRunning){status(L"Finish the current export first.");return;}
    if(g_blendThread.joinable())g_blendThread.join();
    cutlist::Movie movie;
    SYSTEMTIME now;GetLocalTime(&now);
    auto base=fmt(L"Sequence_%04d-%02d-%02d_%02d-%02d-%02d",now.wYear,now.wMonth,now.wDay,now.wHour,now.wMinute,now.wSecond);
    std::wstring dir=g_set.dir;
    if(!ensureDir(dir)){status(L"Cannot create sequence folder.");return;}
    {
        std::lock_guard<std::mutex> l(g_qMtx);
        for(size_t k=2;k<args.size();k++){
            int key=_wtoi(args[k].c_str());
            if(key<=0)return;
            auto it=std::find_if(g_queue.begin(),g_queue.end(),[&](auto& q){return q.id==key;});
            if(it==g_queue.end()){status(L"Sequence source removed. Check the list.");return;}
            cutlist::Part p;p.src=*it;
            movie.parts.push_back(std::move(p));
        }
        QItem item;item.id=movie.id=g_qNextId++;item.state=Q_RUN;item.path=joinPath(dir,base+L".mkv");
        item.note=L"Mixing sequence";item.blur=false;
        g_queue.push_back(item);
    }
    g_blendRunning=true;g_blendCancel=false;g_blendStopEarly=false;g_qAddedWhileRunning=false;g_runAll=true;
    g_blendThread=std::thread(cutlist::publish,std::move(movie),dir,base);
    refreshQueue();
}
