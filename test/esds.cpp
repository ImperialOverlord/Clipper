#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include <random>
static bool esdsConfig(const uint8_t* p, size_t n, std::vector<uint8_t>& out) {
    size_t q = 0; for (int depth = 0; depth < 8 && q < n; depth++) {
        const int tag = p[q++]; size_t len = 0; for (int b = 0; b < 4; b++) { if (q >= n) return false; const uint8_t v = p[q++]; len = len << 7 | (v & 0x7F); if (!(v & 0x80)) break; }
        if (len > n - q) len = n - q;
        if (tag == 5) { if (!len || len >= 64) return false; out.assign(p + q, p + q + len); return true; }
        if (tag == 3) { if (len < 3) return false; const int f = p[q + 2]; size_t skip = 3 + (f & 0x80 ? 2 : 0); if (f & 0x40) { if (q + skip >= n) return false; skip += 1 + p[q + skip]; } if (f & 0x20) skip += 2; q += skip; }
        else if (tag == 4) { if (len < 13) return false; q += 13; }
        else q += len; }
    return false;
}

int main(){ std::mt19937 r(1); int bad=0; for(int it=0;it<200000;it++){ std::vector<uint8_t> asc(2+r()%6); for(auto&x:asc)x=(uint8_t)r(); int lenBytes=1+r()%4; auto put=[&](std::vector<uint8_t>&v,int tag,const std::vector<uint8_t>&b){ v.push_back(tag); size_t n=b.size(); for(int i=lenBytes-1;i>=0;i--) v.push_back((uint8_t)((n>>(7*i)&0x7F)|(i?0x80:0))); v.insert(v.end(),b.begin(),b.end()); };
 std::vector<uint8_t> dc{0x40,0x15}; for(int i=0;i<11;i++)dc.push_back(r()%3?5:(uint8_t)r()); put(dc,5,asc); std::vector<uint8_t> es{(uint8_t)r(),(uint8_t)r()}; int f=(r()%2?0x80:0)|(r()%4==0?0x40:0)|(r()%2?0x20:0); es.push_back(f); if(f&0x80){es.push_back(5);es.push_back(5);} if(f&0x40){int u=r()%9; es.push_back(u); for(int i=0;i<u;i++)es.push_back(5);} if(f&0x20){es.push_back(5);es.push_back(5);} put(es,4,dc); put(es,6,{2}); std::vector<uint8_t> v; put(v,3,es); std::vector<uint8_t> o; if(!esdsConfig(v.data(),v.size(),o)||o!=asc)bad++; 
 size_t cut=r()%v.size(); std::vector<uint8_t> t(v.begin(),v.begin()+cut); esdsConfig(t.data(),t.size(),o); for(auto&x:t)if(r()%5==0)x=(uint8_t)r(); esdsConfig(t.data(),t.size(),o);} printf("bad %d\n",bad); return bad; }
