#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

// Owned by the render worker. Count failed output packets, not silent samples.
struct MixHealth {
    uint32_t window{},lastMiss{},entered{},lastCount{},misses{},reserve{};
    bool reduced{};
    void update(uint32_t now,uint32_t count){
        auto delta=count-lastCount;
        lastCount=count;
        if(now-window>=500){window=now;misses=0;}
        if(delta){
            misses+=delta;lastMiss=now;
            reserve=std::min(64u,reserve+8u);
            if(misses>=4 && !reduced){reduced=true;entered=now;}
        }else{
            if(reduced && now-entered>=6000 && now-lastMiss>=3000)reduced=false;
            if(reserve && now-lastMiss>=10000){reserve-=8;lastMiss=now-8000;}
        }
    }
};
inline bool validReturn(const float* data,unsigned n){
    for(unsigned i=0;i<n;++i)if(!std::isfinite(data[i]))return false;
    return true;
}
