#pragma once
// The two endpoints are band gains from the geometric transmission query.
// Keep stereo state independent and ramp both gains on the sample clock.
struct ExternalWall {
    float low[2]{}, bass=1, treble=1, pan=0,blend=0;
    template<class T> void process(T* data,unsigned count,unsigned channels,unsigned rate,float lo,float hi,float targetPan=0,float targetBlend=0){
        if(!count || !rate || !channels || channels>2)return;
        if(lo==1 && hi==1 && bass==1 && treble==1 && blend==0 && targetBlend==0)return;
        const float pole=-std::expm1(-6.2831853f*850/rate);
        const float smooth=-std::expm1(-1.f/(.045f*rate));
        for(unsigned i=0;i<count;i++){
            pan+=smooth*(targetPan-pan);blend+=smooth*(targetBlend-blend);
            bass+=smooth*(lo-bass);treble+=smooth*(hi-treble);
            for(unsigned c=0;c<channels;c++){
                auto& sample=data[i*channels+c];
                float x=float(sample);
                low[c]+=pole*(x-low[c]);
                float y=bass*low[c]+treble*(x-low[c]);
                if constexpr(std::is_same_v<T,short>) y=std::clamp(y,-32768.f,32767.f);
                sample=static_cast<T>(y);
            }
            if(channels==2 && blend>0){
                auto frame=data+i*2;
                float mono=.5f*(float(frame[0])+float(frame[1]));
                for(unsigned c=0;c<2;++c){
                    float target=mono*std::sqrt(std::max(0.f,1.f+(c?pan:-pan)));
                    float v=float(frame[c])+blend*(target-float(frame[c]));
                    if constexpr(std::is_same_v<T,short>)v=std::clamp(v,-32768.f,32767.f);
                    frame[c]=static_cast<T>(v);
                }
            }
        }
        if(std::abs(blend-targetBlend)<.0001f)blend=targetBlend;
        if(std::abs(pan-targetPan)<.0001f)pan=targetPan;
        if(std::abs(bass-lo)<.0001f)bass=lo;
        if(std::abs(treble-hi)<.0001f)treble=hi;
    }
};
