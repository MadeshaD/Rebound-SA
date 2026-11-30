#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <dlfcn.h>
#include "AL/al.h"
#include "AL/alc.h"
#include "AL/alext.h"
#define __cdecl
using DWORD=uint32_t;
std::atomic<unsigned> gameThread{1};
unsigned GetCurrentThreadId(){return 1;}
DWORD GetTickCount(){return 12000;}
struct Vec{float x,y,z;};struct ExternalPath{float low=1,high=1;};
#include "../route_state.h"
float gain=1;bool detour=false;
ExternalPath externalPath(Vec,RouteState& state){state.route=detour?.7f:0;return {gain,gain};}
Vec routedPosition(Vec p,const RouteState& state){return state.route>0?Vec{2,0,0}:p;}
std::atomic<int> decayMs{750},decayPercent{100},echoDelayMs{0},preDelayMs{0},enclosure{820};
std::atomic<bool> wallEcho{true},lateReverb{true};std::atomic<float> wet{1};
bool directOcclusion=true;
#include "../external_openal.h"
template<class T>void bind(T& fn,const char* name){fn=reinterpret_cast<T>(dlsym(RTLD_DEFAULT,name));assert(fn);}
double render(bool spatial,bool echo,bool reverb,float opening){
    using namespace al3d;
    static auto loop=reinterpret_cast<LPALCLOOPBACKOPENDEVICESOFT>(alcGetProcAddress(nullptr,"alcLoopbackOpenDeviceSOFT"));
    auto d=loop(nullptr);assert(d);
    int attrs[]={ALC_FORMAT_CHANNELS_SOFT,ALC_STEREO_SOFT,ALC_FORMAT_TYPE_SOFT,ALC_FLOAT_SOFT,ALC_FREQUENCY,48000,0};
    auto ctx=alcCreateContext(d,attrs);assert(ctx);alcMakeContextCurrent(ctx);
    wallEcho=echo;lateReverb=reverb;enabled=true;gain=opening;
    unsigned b=0,s=0;alGenBuffers(1,&b);generated(1,&s);
    short impulse[2400]={};for(int i=0;i<240;i++)impulse[i]=(i%2?16000:-16000);
    alBufferData(b,AL_FORMAT_MONO16,impulse,sizeof impulse,48000);
    assigned(s,AL_BUFFER,b);assigned(s,AL_SOURCE_RELATIVE,!spatial);alSource3f(s,AL_POSITION,0,0,-2);
    played(s);auto src=find(current(false),s);assert(src && src->attached==(spatial&&(echo||reverb)));
    if(spatial){
        detour=true;update(*src,true,12001);Vec p{};alGetSource3f(s,AL_POSITION,&p.x,&p.y,&p.z);assert(p.x==2);
        float moved[]={0,0,-3};positionedVector(s,AL_POSITION,moved);update(*src,true,12002);assert(src->world.z==-3);
        detour=false;update(*src,true,12003);alGetSource3f(s,AL_POSITION,&p.x,&p.y,&p.z);assert(p.x==0 && p.z==-3);
        positioned(s,AL_POSITION,0,0,-2);
    }
    assert((src->appliedLow<1 || src->appliedHigh<1)==(spatial&&opening<.5f));
    static float samples[48000*2];auto renderSamples=reinterpret_cast<LPALCRENDERSAMPLESSOFT>(alcGetProcAddress(d,"alcRenderSamplesSOFT"));
    renderSamples(d,samples,48000);
    double tail=0,dry=0;for(int i=0;i<96000;i++)(i<2400?dry:tail)+=samples[i]*samples[i];
    assert(alGetError()==0);deleted(1,&s);alDeleteBuffers(1,&b);alcMakeContextCurrent(nullptr);destroyed(ctx);alcCloseDevice(d);
    printf("spatial=%d echo=%d late=%d open=%.2f attack=%.8f tail=%.8f\n",spatial,echo,reverb,opening,dry,tail);
    return (echo||reverb)?tail:dry;
}
int main(){
    bind(al3d::context,"alcGetCurrentContext");
    bind(al3d::device,"alcGetContextsDevice");
    bind(al3d::extension,"alcIsExtensionPresent");
    bind(al3d::deviceInt,"alcGetIntegerv");
    bind(al3d::isFilter,"alIsFilter");bind(al3d::getFilterI,"alGetFilteri");bind(al3d::getFilterF,"alGetFilterf");
    bind(al3d::isSource,"alIsSource");
    bind(al3d::getBufferI,"alGetBufferi");
    bind(al3d::gen,"alGenSources");
    bind(al3d::remove,"alDeleteSources");
    bind(al3d::play,"alSourcePlay");
    bind(al3d::sourceI,"alSourcei");
    bind(al3d::source3I,"alSource3i");
    bind(al3d::getI,"alGetSourcei");
    bind(al3d::set3F,"alSource3f");
    bind(al3d::get3F,"alGetSource3f");
    bind(al3d::genSlots,"alGenAuxiliaryEffectSlots");
    bind(al3d::genEffects,"alGenEffects");
    bind(al3d::slotI,"alAuxiliaryEffectSloti");
    bind(al3d::slotF,"alAuxiliaryEffectSlotf");
    bind(al3d::effectI,"alEffecti");
    bind(al3d::effectF,"alEffectf");
    bind(al3d::genFilters,"alGenFilters");
    bind(al3d::filterI,"alFilteri");
    bind(al3d::filterF,"alFilterf");
    bind(al3d::destroy,"alcDestroyContext");
    assert(render(true,true,true,1)>.000001);
    assert(render(true,true,false,1)>.000001);
    assert(render(true,false,true,1)>.000001);
    assert(render(false,true,true,1)<.000001);
    double clear=render(true,false,false,1);
    assert(render(true,false,false,.05f)<clear*.65);
}
