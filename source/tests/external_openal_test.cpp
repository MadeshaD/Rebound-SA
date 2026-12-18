// Loopback tests use the system's OpenAL Soft runtime. No speakers are opened.
#include <atomic>
#include <cassert>
#include <cstring>
#include <cstdio>
#include <cstdint>
#include <iterator>
#include <memory>
#include <mutex>
#include <dlfcn.h>
#include "../acoustics.h"
#include "../air_path.h"
#include "../response.h"
#include "../route_state.h"
#define __cdecl
using DWORD=uint32_t;
using SRWLOCK=std::mutex;
#define SRWLOCK_INIT {}
void AcquireSRWLockExclusive(SRWLOCK* l){l->lock();}
void ReleaseSRWLockExclusive(SRWLOCK* l){l->unlock();}
bool TryAcquireSRWLockExclusive(SRWLOCK* l){return l->try_lock();}
std::atomic<unsigned> gameThread{1};
unsigned GetCurrentThreadId(){return 1;}
constexpr unsigned frames=Room::frames,bassVoices=24,alVoices=32;
bool airAbsorption=false,directOcclusion=true;
std::atomic<bool> wallEcho{true},lateReverb{true};
std::atomic<float> wet{1};
bool reflectionsOn(){return wet.load()>0 && (wallEcho.load() || lateReverb.load());}
struct Source : RouteState{Vec pos{};struct{Vec position{};}geometry;DWORD checked{};};
float strength=1;
bool detour=false;
Response measureSource(Source& s,DWORD,int&,int&){
    Response r{};r.visibility=0;r.metres=magnitude(s.pos);
    s.route=detour?.7f:0;
    for(auto& x:r.transmission)x=strength;
    return r;
}
Vec routedPosition(Vec p,const RouteState& s){return s.route>0?Vec{2,0,0}:p;}
#include "../external_response.h"
#include "../external_openal.h"

template<class T> void bind(T& fn,const char* name){
    fn=reinterpret_cast<T>(dlsym(RTLD_DEFAULT,name));assert(fn);
}
int main(){
    auto lib=dlopen("libopenal.so.1",RTLD_NOW|RTLD_GLOBAL);
    assert(lib);
    void* (*loopback)(const char*);
    void* (*create)(void*,const int*);
    char (*makeCurrent)(void*),(*closeDevice)(void*);
    void (*render)(void*,void*,int),(*buffers)(int,unsigned*);
    int (*error)();
    bind(loopback,"alcLoopbackOpenDeviceSOFT");bind(render,"alcRenderSamplesSOFT");
    bind(create,"alcCreateContext");bind(makeCurrent,"alcMakeContextCurrent");bind(closeDevice,"alcCloseDevice");
    bind(buffers,"alGenBuffers");bind(error,"alGetError");
    bind(al3d::context,"alcGetCurrentContext");bind(al3d::device,"alcGetContextsDevice");
    bind(al3d::extension,"alcIsExtensionPresent");bind(al3d::destroy,"alcDestroyContext");
    bind(al3d::isFilter,"alIsFilter");bind(al3d::getFilterI,"alGetFilteri");bind(al3d::getFilterF,"alGetFilterf");
    bind(al3d::isSource,"alIsSource");bind(al3d::getBufferI,"alGetBufferi");
    bind(al3d::gen,"alGenSources");bind(al3d::remove,"alDeleteSources");
    bind(al3d::play,"alSourcePlay");bind(al3d::sourceI,"alSourcei");
    bind(al3d::getI,"alGetSourcei");bind(al3d::getF,"alGetSourcef");
    bind(al3d::getListenerF,"alGetListenerf");bind(al3d::getInteger,"alGetInteger");
    bind(al3d::set3F,"alSource3f");bind(al3d::get3F,"alGetSource3f");
    bind(al3d::genFilters,"alGenFilters");bind(al3d::filterI,"alFilteri");bind(al3d::filterF,"alFilterf");
    bind(al3d::bufferData,"alBufferData");bind(al3d::deleteBuffers,"alDeleteBuffers");
    bind(al3d::queueBuffers,"alSourceQueueBuffers");bind(al3d::unqueueBuffers,"alSourceUnqueueBuffers");
    bind(al3d::stop,"alSourceStop");bind(al3d::pauseSource,"alSourcePause");
    using namespace al3d;
    auto d=loopback(nullptr);assert(d);
    int attrs[]={0x1990,0x1501,0x1991,0x1406,0x1007,48000,0};
    auto ctx=create(d,attrs);assert(ctx && makeCurrent(ctx));
    unsigned b[2]{},s=0;buffers(2,b);generated(1,&s);
    short impulse[768]{};
    for(int i=0;i<240;i++)impulse[i]=(i%2?16000:-16000);
    uploaded(b[0],0x1101,impulse,sizeof impulse,48000);
    uploaded(b[1],0x1101,impulse,sizeof impulse,48000);
    assert(cachedSamples==1536);
    assigned(s,0x1009,b[0]);positioned(s,0x1004,0,0,-2);
    auto src=find(current(false),s);assert(src);
    unsigned calls=0;
    auto submit=[&](unsigned index,const ExternalBlock& block){
        assert(index==bassVoices && block.volume==.5f);
        if(!calls)assert(block.restart && block.pcm[0]==-16000/32768.f);
        ++calls;
    };
    played(s);tick(true,1000);
    assert(liveStreams==1 && src->stream);
    mix(submit);mix(submit);mix(submit);
    assert(calls==2);
    static float audio[48000*2];
    render(d,audio,48000);
    double dry=0,tail=0;
    for(unsigned i=0;i<96000;++i)(i<2400?dry:tail)+=audio[i]*audio[i];
    assert(dry>0 && tail<1e-8);
    tick(true,1150);assert(!liveStreams);
    strength=.05f;played(s);tick(true,1300);
    assert(src->appliedLow==.05f);
    render(d,audio,48000);
    double blocked=0;for(auto x:audio)blocked+=x*x;
    assert(blocked<.65*dry);
    strength=1;detour=true;played(s);tick(true,1500);
    Vec p{};get3F(s,0x1004,&p.x,&p.y,&p.z);assert(p.x==2);
    float moved[]={0,0,-3};positionedVector(s,0x1004,moved);
    detour=false;tick(true,1700);get3F(s,0x1004,&p.x,&p.y,&p.z);
    assert(p.x==0 && p.z==-3);
    assigned(s,0x202,1);tick(true,1800);assert(!liveStreams);
    stopped(s);assigned(s,0x202,0);assigned(s,0x1009,0);
    positioned(s,0x1004,0,0,-2);
    queued(s,2,b);played(s);tick(true,2000);
    assert(src->stream && src->stream->count==2);
    calls=0;mix(submit);mix(submit);mix(submit);assert(calls==3);
    render(d,audio,800);
    unsigned done{};unqueued(s,1,&done);assert(done==b[0]);
    mix(submit);mix(submit);assert(calls==4);
    paused(s);assert(!liveStreams);
    stopped(s);assigned(s,0x1009,0);assigned(s,0x1009,b[1]);
    assigned(s,0x1007,1);played(s);tick(true,2200);
    calls=0;for(int j=0;j<7;++j)mix(submit);
    assert(calls==7);
    // A non-current context must not leave a cached loop in the wet mixer.
    auto other=create(d,attrs);assert(other && makeCurrent(other));
    tick(true,3100);assert(!liveStreams);
    assert(makeCurrent(ctx));destroyed(other);
    tick(true,3300);assert(liveStreams==1);
    wallEcho=lateReverb=false;tick(true,3500);assert(!liveStreams);
    airAbsorption=true;wallEcho=true;tick(true,3700);
    assert(src->stream && src->appliedHigh<1);
    airAbsorption=false;tick(true,3900);assert(src->appliedHigh==1);
    unsigned host=0;genFilters(1,&host);filterI(host,0x8001,1);
    filterF(host,1,.6f);filterF(host,2,.8f);
    assigned(s,0x20005,int(host));strength=.25f;tick(true,4100);
    assert(src->lowPass && src->hostFilter && src->appliedLow==.25f);
    float original{};getFilterF(host,1,&original);assert(original==.6f);
    tick(false,4300);assert(!liveStreams && src->appliedLow==1);
    getFilterF(host,2,&original);assert(original==.8f);
    stopped(s);deleted(1,&s);deletedBuffers(2,b);assert(!cachedSamples && !error());
    makeCurrent(nullptr);destroyed(ctx);closeDevice(d);
    printf("OpenAL loopback dry=%.6f occluded=%.6f independent tail=%.9f\n",dry,blocked,tail);
    dlclose(lib);
}
