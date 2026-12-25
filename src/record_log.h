#pragma once
#include "mkv.h"

// Private v28 spill format, little endian. Inline descriptors make every complete
// packet recoverable without a separate index or a second media write.
namespace rec_log {
struct Header { uint32_t magic, w, h, fps, avc, extra, tracks; };
struct Track { uint32_t rate, ch, flac, name; };
struct Packet { int64_t pts; uint32_t size, kind; }; // 0 inter, 1 key, 2+ audio, kPointer: a piece of the pointer's data (pointer.h)
constexpr uint32_t kPointer=0xFFFFFFF0u;
static_assert(sizeof(Packet)==16 && sizeof(Header)==28 && sizeof(Track)==16);
inline bool put(FILE* f,const void* p,size_t n) { return !n || fwrite(p,1,n,f)==n; }
inline bool get(FILE* f,void* p,size_t n) { return !n || fread(p,1,n,f)==n; }
inline bool begin(FILE* f,int w,int h,int fps,bool avc,const std::vector<uint8_t>& extra,const std::vector<MkvAudioTrack>& audio) {
    Header a{0x38325043u,(unsigned)w,(unsigned)h,(unsigned)fps,avc,(unsigned)extra.size(),(unsigned)audio.size()};
    if (!put(f,&a,sizeof a) || !put(f,extra.data(),extra.size())) return false;
    for (const auto& t:audio) {
        Track b{(unsigned)t.rate,(unsigned)t.ch,t.flac,(unsigned)t.name.size()};
        if (!put(f,&b,sizeof b) || !put(f,t.name.data(),t.name.size())) return false;
    }
    return true;
}
inline uint32_t check(Packet p,const void* bytes) {
    // Hash whole words to keep this inexpensive even at high bit rates.
    uint64_t v=0xcbf29ce484222325ULL ^ uint64_t(p.pts) ^ (uint64_t(p.kind)<<32) ^ p.size;
    auto b=static_cast<const uint8_t*>(bytes);
    uint32_t n=p.size;
    while(n>=8) { uint64_t x; memcpy(&x,b,8); v=(v^x)*1099511628211ULL; b+=8; n-=8; }
    while(n--) v=(v^*b++)*1099511628211ULL;
    return uint32_t(v^(v>>32));
}
inline bool append(FILE* f,Packet p,const void* bytes) {
    uint32_t hash=check(p,bytes);
    return p.size && put(f,&p,sizeof p) && put(f,bytes,p.size) && put(f,&hash,sizeof hash);
}
// Reconstruct only the verified prefix. Refuse implausible sizes/timestamps
// before allocating buffers or building muxer timelines.
inline bool recover(FILE* f,MkvJob& j,bool& torn,std::vector<std::vector<uint8_t>>* pointer=nullptr) {
    Header a{};
    if (!get(f,&a,sizeof a) || a.magic!=0x38325043u || !a.w || !a.h || a.w>32768 || a.h>32768 ||
        !a.fps || a.fps>2000 || a.avc>1 || !a.extra || a.extra>(1u<<20) || a.tracks>120) return false;
    j=MkvJob(); j.w=a.w; j.h=a.h; j.fps=a.fps; j.avc=a.avc!=0;
    j.hvcc.resize(a.extra); if (!get(f,j.hvcc.data(),a.extra)) return false;
    for (unsigned i=0;i<a.tracks;++i) {
        Track b{};
        if (!get(f,&b,sizeof b) || !b.rate || b.rate>768000 || !b.ch || b.ch>64 ||
            b.flac>1 || (b.flac && b.ch>8) || b.name>65536) return false;
        MkvAudioTrack t; t.rate=b.rate; t.ch=b.ch; t.flac=b.flac!=0; t.name.resize(b.name);
        if (!get(f,t.name.data(),b.name)) return false;
        j.audio.push_back(std::move(t));
    }
    std::vector<uint8_t> bytes;
    torn=true;
    for (;;) {
        Packet p{}; size_t n=fread(&p,1,sizeof p,f);
        if (!n && feof(f)) { torn=false; break; }
        if (n!=sizeof p || !p.size || p.size>(128u<<20) || (p.kind>=2+a.tracks && p.kind!=kPointer) ||
            p.pts < -10000000LL || p.pts > 1000000000000LL) break;
        auto off=MKV_FTELL(f); if (off<0) return false;
        bytes.resize(p.size); uint32_t hash;
        if (!get(f,bytes.data(),p.size) || !get(f,&hash,sizeof hash) || hash!=check(p,bytes.data())) break;
        if (p.kind==kPointer) { if (pointer) pointer->push_back(bytes); }
        else if (p.kind<2) {
            if (j.video.empty() && p.kind!=1) return false;
            if (p.pts<0 || (!j.video.empty() && std::llabs(p.pts-j.video.back()->idx)>int64_t(a.fps)*3600)) break;
            auto v=std::make_shared<VPkt>(); v->idx=p.pts; v->key=p.kind==1; v->size=p.size; v->off=off;
            j.video.push_back(v);
        } else {
            auto& t=j.audio[p.kind-2]; if (p.size%(2*t.ch)) break;
            auto c=std::make_shared<APkt>(); c->start=p.pts; c->bytes=p.size; c->off=off; t.pk.push_back(c);
        }
    }
    if (ferror(f) || j.video.empty()) return false;
    j.load=[f](uint64_t off,uint32_t n,void* dst) { return !MKV_FSEEK(f,off,SEEK_SET) && get(f,dst,n); };
    return true;
}
}
