#pragma once
// The two endpoints are band gains from the geometric transmission query.
// Keep stereo state independent and ramp both gains on the sample clock.
struct ExternalWall {
    float low[2]{}, bass=1, treble=1;
    template<class T> void process(T* data,unsigned count,unsigned channels,unsigned rate,float lo,float hi){
        if(!count || !rate || !channels || channels>2)return;
        if(lo==1 && hi==1 && bass==1 && treble==1)return;
        const float pole=-std::expm1(-6.2831853f*850/rate);
        const float smooth=-std::expm1(-1.f/(.045f*rate));
        for(unsigned i=0;i<count;i++){
            bass+=smooth*(lo-bass);treble+=smooth*(hi-treble);
            for(unsigned c=0;c<channels;c++){
                auto& sample=data[i*channels+c];
                float x=float(sample);
                low[c]+=pole*(x-low[c]);
                float y=bass*low[c]+treble*(x-low[c]);
                if constexpr(std::is_same_v<T,short>) y=std::clamp(y,-32768.f,32767.f);
                sample=static_cast<T>(y);
            }
        }
        if(std::abs(bass-lo)<.0001f)bass=lo;
        if(std::abs(treble-hi)<.0001f)treble=hi;
    }
};
