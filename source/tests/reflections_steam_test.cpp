#include "../phonon.h"
#include "../acoustics.h"
#include "../response.h"
#include "../air_path.h"
#include "../voice_response.h"
#include "../playback.h"
#include "../sdk_direct.h"
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>

constexpr int frames=Room::frames,totalVoices=120;
using SRWLOCK=int;
#define SRWLOCK_INIT 0
bool headphones=true;
struct SteamReturn {
    IPLContext context{};
    template<class T>bool bind(T& func,const char* name){
        char symbol[80]{};
        auto n=strcspn(name+1,"@");assert(n<sizeof symbol);
        memcpy(symbol,name+1,n);
        func=reinterpret_cast<T>(dlsym(RTLD_DEFAULT,symbol));
        return func!=nullptr;
    }
};
#include "../field.h"
std::atomic<int> echoStretch{100},coverPercent{0};
std::atomic<float> farGainDb{0},corridorAmount{0},tunnelBoostDb{0},speechMix{1},quietFloorGain{1};
bool airAbsorption=false;
#include "../reflection_mix.h"

static void testEffects(SteamReturn& sdk){
    SoundField field;
    assert(field.start(sdk));
    printf("Steam Audio %d Hz, %d frames, HRTF %d\n",Room::rate,frames,field.hrtf!=nullptr);
    assert(field.hrtf);
    IPLAudioSettings settings{Room::rate,frames};
    IPLReflectionEffectSettings config{IPL_REFLECTIONEFFECTTYPE_PARAMETRIC,0,1};
    IPLReflectionEffect effect{};
    assert(iplReflectionEffectCreate(sdk.context,&settings,&config,&effect)==IPL_STATUS_SUCCESS);
    IPLReflectionEffectParams params{};
    params.type=IPL_REFLECTIONEFFECTTYPE_PARAMETRIC;
    params.numChannels=1;
    for(auto& t:params.reverbTimes)t=1;
    float in[frames]{},out[frames]{},*a=in,*b=out;
    IPLAudioBuffer src{1,frames,&a},dst{1,frames,&b};
    in[1]=1;double energy=0;
    for(int i=0;i<130;++i){
        iplReflectionEffectApply(effect,&params,&src,&dst,nullptr);
        for(float x:out){assert(std::isfinite(x));energy+=x*x;}
        in[1]=0;
    }
    assert(energy>0);
    // Synthetic changing siren, voiced tone and sharp transients over long tails.
    for(int block=0;block<12000;++block){
        float decay=(block/300)%2?4.707f:4.535f;
        params.reverbTimes[0]=1.23f*decay;
        params.reverbTimes[1]=decay;
        params.reverbTimes[2]=.41f*decay;
        for(int i=0;i<frames;++i){
            double t=double(block*frames+i)/Room::rate;
            in[i]=.15*std::sin(4900*t+80*std::sin(4*t));
            if(block%250<100)in[i]+=.2*std::sin(1200*t);
            if(block%17==0 && i==0)in[i]+=.6f;
        }
        iplReflectionEffectApply(effect,&params,&src,&dst,nullptr);
        float peak=0;
        for(float x:out){assert(std::isfinite(x));peak=std::max(peak,std::abs(x));}
        assert(peak>1.e-8f && peak<100.f);
    }
    iplReflectionEffectRelease(&effect);
    float mono[frames]{},side[frames]{},room[2*frames]{},ambisonics[frames]{},arrivals[2*frames]{};
    MixBuses buses{mono,side,room,ambisonics};
    Response r{};
    r.send=1;r.local=.5f;r.direction={.6f,.8f,0};
    r.paths.wall[0]={100,.5f,-1,{}};
    static ArrivalQueue queue;
    ReturnVoice voice{};
    mixReflections(voice,buses,r,queue,sceneView.camera,true,8,1,1,0,0,false,false,false,
        [](int i){return i==150?.5f:0.f;});
    for(float sample:mono)assert(sample==0); // measured wall replaces the generic tap
    queue.drain(arrivals,frames);
    assert(arrivals[500]>0 && arrivals[501]==0 && room[300]!=0 && ambisonics[150]!=0);
    field.add(totalVoices-1,ambisonics,r.direction);
    float blend=0;field.spatialize(room,sceneView,1,blend);
    for(float x:room)assert(std::isfinite(x));
    auto farPath=arrival(171.5f,0,1,0);
    assert(farPath.delay==24000);
    farPath.delay*=3;queue.add(0,farPath,1);
    int hits=0;
    for(unsigned base=0;base<75000;base+=frames){
        queue.drain(arrivals,frames);
        for(unsigned j=0;j<frames;++j)if(arrivals[2*j]!=0){assert(base+j==72000);++hits;}
    }
    assert(hits==1);
}
int main(){
    SteamReturn sdk;
    IPLContextSettings settings{};settings.version=STEAMAUDIO_VERSION;
    assert(iplContextCreate(&settings,&sdk.context)==IPL_STATUS_SUCCESS);
    testEffects(sdk);
    iplContextRelease(&sdk.context);
    AirPath filter;filter.configure(48000);
    assert(filter.process(.75f)==.75f);
    filter.update(125);
    float high=0;
    for(int i=0;i<4096;++i)high=filter.process(i%2?-1:1);
    assert(std::abs(high)<.35f);
    filter.update(0);assert(filter.process(0)==0 && filter.process(.75f)==.75f);
    float bands[]={.8f,.3f,.04f};
    auto p=sdkDirectParams(.5f,bands,48000);
    assert(!(p.flags&IPL_DIRECTEFFECTFLAGS_APPLYAIRABSORPTION));
    assert(p.transmission[2]==.04f);
}
