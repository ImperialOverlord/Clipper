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
    PtrJoin ptr; std::vector<PtrJoin::From> from;                     // the pointer's data of the parts, and which frame of which part each frame is
    MkvTrackInfo video;
    int64_t duration=0, frames=0, written=0, audioAt=0;
    bool direct=true, sound=false, begun=false;
    MkvStreamWriter writer;
    AcLimiter lim; size_t limSkip=0; int64_t pcmAt=0;                // the mix's limiter, its first (empty) answers, samples written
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
            p.fps=v->defDur ? mkvRate(v->defDur) : (n-1)*1000.0/(hi-lo);
            if(p.fps<1||p.fps>1000) return fail(L"Invalid frame rate.");
            p.first=lo+std::llround(std::max(0.,p.src.tIn)*1000);
            p.last=hi+std::llround(1000/p.fps);
            if(p.src.tOut>0) p.last=std::min<int64_t>(p.last,lo+std::llround(p.src.tOut*1000));
            if(p.last<=p.first) return fail(L"Invalid trim.");
            p.start=duration;
            duration+=p.last-p.first;
            if(p.src.tIn>0||p.src.tOut>0||v->priv!=video.priv||v->codec!=video.codec) direct=false;
        }
        std::vector<std::wstring> files; for(auto& p:parts) files.push_back(p.src.path); ptr.read(files);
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
        lim.init(48000,.98f); limSkip=lim.delay(); pcmAt=0;
        begun=writer.begin(f,tracks);
        return begun;
    }
    // The clips' sound, a second at a time (MixFeed: every clip's tracks run through, so the pieces join), through one limiter over the whole
    // timeline: a loud moment is turned down just before it, never bent (that was heard as crackle), and its level carries on from piece to piece and
    // clip to clip. It answers 5 ms later: those come with the next piece, the last with silence.
    bool open(MixFeed& feed,MkvReader& rd,const Part& p) {
        feed.strict=true; feed.sec=1; feed.begin(rd,p.first,p.last);
        for(auto& t:rd.tracks){
            if(t.type!=2||std::find(p.src.mute.begin(),p.src.mute.end(),t.num)!=p.src.mute.end()) continue;
            if(!feed.add(t,std::find(p.src.mono.begin(),p.src.mono.end(),t.num)!=p.src.mono.end(),trackLevel(p.src.levels,t.num)/100.f)) return fail(L"Cannot decode a selected audio track.");
        }
        feed.start(48000); feed.lim=AcLimiter(); feed.lim.init(48000,1e9f); feed.skip=feed.lim.delay();   // (never brings anything down: that's the timeline's)
        return true;
    }
    bool mix(MixFeed& feed,bool last) {
        std::vector<float> x; if(!feed.next(x)) return fail(L"Cannot decode a selected audio track.");
        const size_t n=x.size()/2,D=lim.delay(); last=last&&feed.done>=feed.total;
        std::vector<int16_t> pcm; pcm.reserve((n+D)*2);
        for(size_t i=0;i<n+(last?D:0);i++){
            float l,r; lim.step(i<n?x[2*i]:0.f,i<n?x[2*i+1]:0.f,l,r);
            if(limSkip){limSkip--;continue;}
            pcm.push_back((int16_t)std::lround(32767*std::max(-1.f,std::min(1.f,l)))); pcm.push_back((int16_t)std::lround(32767*std::max(-1.f,std::min(1.f,r))));
        }
        for(size_t off=0,m=pcm.size()/2;off<m;){
            const size_t k=std::min<size_t>(2400,m-off);
            if(!writer.block(2,(pcmAt+24)/48,true,false,(uint8_t*)&pcm[2*off],4*k))return false;
            off+=k; pcmAt+=(int64_t)k;
        }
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
            video.codec="V_MPEG4/ISO/AVC"; for(auto& p:parts) if(p.fps!=parts[0].fps) video.defDur=0;   // (parts of different rates: no rate of its own)
            double mbps=std::min(180.,std::max(12.,video.w*video.h*fps*.25e-6));
            if(!enc.init(false,(int)video.w,(int)video.h,fps,1,mbps,mbps,0,6,2*fps)) return fail(enc.err);
        }
        size_t audioPart=0;
        std::unique_ptr<MkvReader> audio; MixFeed feed;
        auto mixTo=[&](int64_t stamp){
            while(sound&&audioPart<parts.size()&&audioAt<=stamp){
                auto& part=parts[audioPart];
                if(!audio) {
                    audio=std::make_unique<MkvReader>();
                    if(!audio->open(part.src.path.c_str()))return fail(L"Cannot read audio.");
                    audio->moveEarlier(part.src.levels.late);
                    if(!open(feed,*audio,part))return false;
                }
                if(g_blendCancel||!mix(feed,audioPart+1==parts.size()))return false;
                audioAt=part.start+feed.done/48;
                if(feed.done>=feed.total){audioAt=part.start+part.last-part.first;feed=MixFeed();audio.reset();++audioPart;}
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
            auto startFrame=frames; std::vector<int64_t> ats; const int nth=(int)(&p-parts.data());
            if(direct){
                for(auto& b:rd.blocks)if(b.track==v->num){
                    if(frames==startFrame&&!b.key)return fail(L"Clip does not begin on a keyframe.");
                    if(!update(b.t-p.first)||!rd.read(b,buf)||!writer.block(1,p.start+b.t-p.first,b.key,b.key,buf.data(),buf.size()))return false;
                    if(!mixTo(p.start+b.t-p.first))return false;
                    ++frames;++written; ats.push_back(b.t);
                }
            }else{
                if(vidCodec(*v)<0||!vidSetup(*v))return fail(L"Precise sequence trims need H.264, HEVC or AV1.");
                std::vector<const MkvBlockRef*> vids;
                size_t first=0;
                for(auto& b:rd.blocks) if(b.track==v->num){if(b.key&&b.t<=p.first)first=vids.size();vids.push_back(&b);}
                std::vector<uint8_t> ps;int lenSize=4;
                blendParamSets(*v,ps,lenSize);
                gmf::MfVideoDecoder dec;
                if(!dec.init(vidCodec(*v),(int)v->w,(int)v->h,p.fps))return fail(dec.err);
                bool good=true;
                auto onFrame=[&](const uint8_t* y,const uint8_t* uv,int pitch,int64_t t){
                    if(t>=p.last)return false;
                    if(t+1000./p.fps<=p.first+.001)return true;
                    int64_t at=std::max<int64_t>(0,t-p.first);
                    if(frames>startFrame&&at==0)return true;
                    stamps[frames]=p.start+at;
                    if(!update(at)||!enc.encode(y,uv,pitch,frames,packets)||!drain()){good=false;return false;}
                    ++frames; ats.push_back(t); return true;
                };
                if(!mfDecodeRun(rd,dec,vids,first,vids.size(),ps,lenSize,onFrame,&g_blendCancel,error)||!good)
                    return fail(enc.err.empty()?error:enc.err);
            }
            if(frames==startFrame)return fail(L"No frames in the chosen range.");
            if(ptr.any){ std::sort(ats.begin(),ats.end()); for(int64_t t:ats) from.push_back(ptr.at(nth,t)); }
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
        if(ok&&movie.ptr.any) ptrAttach(stage.c_str(),movie.ptr.make(stage.c_str(),movie.from));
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
    if(args[1]==L"late" && args.size()==5 && g_ed.active && g_ed.itemId==id){   // Sync: this track that much earlier (us; 0: as recorded)
        const uint64_t n=_wcstoui64(args[3].c_str(),nullptr,10); const int us=std::clamp(_wtoi(args[4].c_str()),0,1000000); const auto before=g_ed.levels;
        if(us)g_ed.levels.late[n]=us;else g_ed.levels.late.erase(n);
        if(!edApply(false))g_ed.levels=before;
        edRepaint();return;
    }
    if(args[1]==L"state"&&args.size()>=5&&g_ed.active&&g_ed.itemId==id){
        {std::lock_guard<std::mutex> l(g_qMtx);for(auto& q:g_queue)if(q.id==id&&q.state==Q_RUN)return;}
        g_ed.tIn=_wtoi64(args[3].c_str())/1000000.;
        g_ed.tOut=_wtoi64(args[4].c_str())/1000000.;
        g_ed.mute.clear();g_ed.mono.clear();g_ed.levels.clear();
        for(size_t k=5;k<args.size();k++){
            auto n=_wtoi64(args[k].c_str());
            auto pos=args[k].find(L':');
            const auto at=args[k].find(L'@');
            if(n>0&&at!=std::wstring::npos) {
                int us=_wtoi(args[k].c_str()+at+1); if(us>0&&us<=1000000)g_ed.levels.late[n]=us;
            } else if(n>0&&pos!=std::wstring::npos) {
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
