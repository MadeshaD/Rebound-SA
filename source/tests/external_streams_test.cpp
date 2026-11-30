#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <mutex>
#include <type_traits>
#define __cdecl
#define __thiscall
#define CALLBACK
#define WINAPI
using DWORD=uint32_t;using LONG=int32_t;using BOOL=int;using BYTE=unsigned char;
enum{TRUE=1,FALSE=0};
using SRWLOCK=std::mutex;
#define SRWLOCK_INIT {}
void AcquireSRWLockExclusive(SRWLOCK* l){l->lock();}
void ReleaseSRWLockExclusive(SRWLOCK* l){l->unlock();}
bool TryAcquireSRWLockExclusive(SRWLOCK* l){return l->try_lock();}
struct Vec{float x,y,z;}; Vec listener{};
Vec difference(Vec a,Vec b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
float dot3(Vec a,Vec b){return a.x*b.x+a.y*b.y+a.z*b.z;}
float magnitude(Vec p){return sqrt(dot3(p,p));}
Vec unit(Vec v){float d=magnitude(v);return d?Vec{v.x/d,v.y/d,v.z/d}:Vec{};}
struct Room{static constexpr int rate=32000;};
bool directOcclusion=true;float sourceRadius=400;float sdkGain(float v){return v;}
namespace live{bool started=true;struct Result{float occlusion,transmission[3];};
Result query(Vec,bool,float,int&){return {0,{.35f,.14f,.04f}};}}
namespace directfx{std::atomic<float> parkedLow{1},parkedHigh{1},parkedPan{0},parkedBlend{0};}
constexpr uintptr_t car=0x100000;
bool valid=true;
bool livePhysical(uintptr_t p){return valid && p==car;}
template<class T>T read(uintptr_t p){
    if constexpr(std::is_same_v<T,Vec>)return p==car+4?Vec{8,0,0}:Vec{1,0,0};
    else return p==car+0x36?2:p==car+0x138+4?car:0;
}
unsigned GetCurrentThreadId(){return 1;}
std::atomic<unsigned> gameThread{1};
#include "../external_filter.h"
#include "../route_state.h"
#include "../voice_response.h"
Vec advance(Vec a,Vec d,float t){return {a.x+d.x*t,a.y+d.y*t,a.z+d.z*t};}
struct Hit{Vec point,normal;};
bool tracingDirect=false;
float wallWidth=1000,wallCenter=0,cameraSign=1;
Vec gameAudioPosition(const Vec& world){
    auto d=difference(world,listener);
    return {-cameraSign*d.y,cameraSign*d.x,d.z};
}
bool castRay(Vec a,Vec b,Hit& hit,void*&){
    if((a.x<4)==(b.x<4) || a.x==b.x)return false;
    hit.point=advance(a,difference(b,a),(4-a.x)/(b.x-a.x));
    hit.normal={a.x<4?-1.f:1.f,0,0};
    return std::abs(hit.point.y-wallCenter)<wallWidth;
}
float distance(Vec a,Vec dir,float len){Hit hit{};void* obj{};return castRay(a,advance(a,dir,len),hit,obj)?magnitude(difference(hit.point,a)):len;}
bool outsideCorner(Vec,Vec,Vec,Vec,Vec,Vec,Vec&){return false;}
template<class T>float obstruction(Vec,Vec,T){return 0;}
#include "../world_routing.h"
#include "../external_geometry.h"
#include "../external_bass.h"
int main(){
    constexpr auto settings=car+0x138+0x80;
    updateRadioOwner(settings,0,true,100);assert(parkedOwner==car && directfx::parkedHigh==.04f);
    updateRadioOwner(settings,car,true,110);assert(!parkedOwner && directfx::parkedLow==1 && directfx::parkedHigh==1);
    valid=false;updateRadioOwner(settings,0,true,220);assert(!parkedOwner);valid=true;
    updateRadioOwner(settings,0,false,300);assert(!parkedOwner);
    using namespace bass3d;
    Vec pos{8,2,5};
    position=[](DWORD,const Vec*,const Vec*,const Vec*){return 1;};
    getInfo=[](DWORD,Info* info){*info={};info->channels=1;info->flags=8;info->rate=32000;return 1;};
    getAttribute=[](DWORD,DWORD a,float* v){*v=a==2?.5f:32000;return 1;};
    getConfig=[](DWORD k)->DWORD{return k==5?10000:1;};
    channelLock=[](DWORD,BOOL){return 1;};active=[](DWORD)->DWORD{return 1;};
    attributes3d=[](DWORD,DWORD* m,float*,float*,DWORD*,DWORD*,float*){*m=0;return 1;};
    setSync=[](DWORD,DWORD,unsigned long long,Sync,void*)->DWORD{return 1;};
    setDsp=[](DWORD,Dsp,void*,int)->DWORD{return 1;};
    assert(observe(17,&pos,nullptr,nullptr));tick(true,1000);
    auto& c=channels[0];assert(c.handle==17 && c.world.y==5 && c.world.z==2);
    float pcm[8192];for(int i=0;i<8192;i++)pcm[i]=i%2?.5f:-.5f;
    dsp(1,17,pcm,sizeof(pcm),&c);assert(std::abs(pcm[8191])<.08);
    float m[128]{},side[128]{};mix(m,side,128);assert(std::abs(m[79]-.25f)<1e-6f);
    tick(false,1001);assert(c.head==c.tail);float x=.71f;dsp(1,17,&x,4,&c);assert(x==.71f);
    freed(1,17,0,&c);assert(c.handle==0);
    wallWidth=.8f;
    updateRadioOwner(settings,0,true,1500);
    assert(parkedRoute.route>0 && directfx::parkedHigh>.4f);
    Vec origin{8,0,0};assert(observe(18,&origin,nullptr,nullptr));tick(true,1800);
    assert(c.route.route>0 && c.path.high>.4f);
    auto virtualPos=routedPosition(c.world,c.route);
    assert(std::abs(virtualPos.y)>.2f && std::abs(magnitude(virtualPos)-8.f)<.001f);
    wallWidth=1000;tick(true,2000);assert(!c.route.route && c.path.high<.05f);
    updateRadioOwner(settings,0,true,2000);assert(!parkedRoute.route && directfx::parkedBlend==0);
    ExternalWall radioMix;
    float stereo[16384];
    std::fill_n(stereo,16384,.3f);
    radioMix.process(stereo,8192,2,32000,1,1,1,1);
    assert(stereo[16383]>.4f && stereo[16382]<.04f);
    // Opposite mouths of an alley. Check emitted L/R samples with the camera
    // facing both ways; the second update must reuse the same world path.
    for(float side : {-1.f,1.f}){
        wallCenter=-side*10.f;wallWidth=11.f;
        cameraSign=1;
        updateRadioOwner(settings,0,true,2300);
        assert(parkedRoute.route>0 && parkedRoute.entry.y*side>0);
        Vec entry=parkedRoute.entry;
        for(float facing : {1.f,-1.f}){
            cameraSign=facing;
            updateRadioOwner(settings,0,true,2301);
            assert(parkedRoute.entry.y==entry.y);
            float expected=-side*facing;
            assert(directfx::parkedPan.load()*expected>0);
            ExternalWall mix;
            std::fill_n(stereo,16384,.3f);
            mix.process(stereo,8192,2,32000,1,1,directfx::parkedPan,directfx::parkedBlend);
            assert((stereo[16383]-stereo[16382])*expected>.01f);
        }
        updateRadioOwner(settings,car,true,2302);
        assert(directfx::parkedBlend==0 && directfx::parkedPan==0);
    }
    printf("BASS and radio: verified detour, sealed wall, routing direction and playback lifecycle: PASS\n");
}
