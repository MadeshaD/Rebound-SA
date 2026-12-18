#include "../mix_health.h"
#include "../stem_queue.h"
#include "../acoustics.h"
#include <cassert>
#include <cstdio>

int main(){
    Stems block[384]{},s;
    for(unsigned i=0;i<384;++i)block[i].world[0]=float(i);
    StemQueue queue;
    for(int k=0;k<20000;k++){
        assert(queue.push(block,384));
        for(unsigned i=0;i<384;++i)assert(queue.pop(1.,s) && s.world[0]==float(i));
        assert(queue.size()==0);
    }
    assert(!queue.pop(1.,s));
    MixHealth h;
    uint32_t now=0xfffff000u;
    unsigned misses=0;
    for(unsigned t=0;t<5000;t+=10)h.update(now+t,misses);
    h.update(now+5000,++misses);
    assert(!h.reduced && h.reserve==8);
    // Session trace from the first bad five-second interval to recovery.
    unsigned counts[]={51,146,251,340,461,598,679,760,842,924,1004,1086,1171,1248,1331,1412,1416};
    now+=5010;
    for(unsigned target:counts){
        unsigned start=misses;
        for(unsigned i=1;i<=500;++i){
            misses=start+(target-start)*i/500;
            h.update(now,misses);now+=10;
        }
        assert(h.reduced && h.reserve==64);
    }
    for(unsigned i=0;i<3000;i++){h.update(now,misses);now+=10;}
    assert(!h.reduced && !h.reserve);
    ReflectionTone tone{};
    assert(tone.tick(NAN)==0 && tone.tick(.5f)>0);
    float samples[]={0,.25f,-.5f,INFINITY};
    assert(validReturn(samples,3) && !validReturn(samples,4));
    puts("1416 simulated underruns, automatic recovery, queue wrap and filter reset passed");
}
