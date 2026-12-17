// Pass an Annex B HEVC IDR (one frame, with parameter sets) and an output path.
#include <windows.h>
#include <cassert>
#include "../src/record_log.h"
int main(int argc,char** argv) {
    assert(argc==3);
    auto in=fopen(argv[1],"rb"); assert(in);
    std::vector<uint8_t> src(1<<20),nal;
    src.resize(fread(src.data(),1,src.size(),in)); fclose(in);
    auto hv=mkv_build_hvcc(src.data(),src.size()); assert(!hv.empty());
    mkv_annexb_to_len(src.data(),src.size(),nal);
    auto f=fopen("recovery-test.bin","w+b"); assert(f);
    MkvAudioTrack t; t.name="Stereo"; t.rate=48000; t.ch=2;
    assert(rec_log::begin(f,320,180,60,false,hv,{t}));
    int16_t audio[1600]{};
    for (int i=0;i<12;i++) {
        assert(rec_log::append(f,{i,(unsigned)nal.size(),1},nal.data()));
        assert(rec_log::append(f,{800*i,sizeof audio,2},audio));
    }
    rewind(f); MkvJob j; bool torn;
    assert(rec_log::recover(f,j,torn) && !torn && j.video.size()==12 && j.audio[0].pk.size()==12);
    fseek(f,0,SEEK_END); assert(fwrite("bad",1,3,f)==3);
    rewind(f); assert(rec_log::recover(f,j,torn) && torn && j.video.size()==12);
    j.comment="Recovery check";
    auto out=fopen(argv[2],"wb"); assert(out && mkv_write(j,out) && !fclose(out));
    auto pos=j.video[5]->off;
    fseek(f,(long)pos,SEEK_SET); int b=fgetc(f);
    fseek(f,(long)pos,SEEK_SET); fputc(b^1,f); rewind(f);
    assert(rec_log::recover(f,j,torn) && torn && j.video.size()==5);
    rewind(f); fputc(0,f); rewind(f); assert(!rec_log::recover(f,j,torn));
    fclose(f); puts("PASS complete, torn tail, corrupt packet, invalid header");
}
