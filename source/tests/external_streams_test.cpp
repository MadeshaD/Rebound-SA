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
namespace directfx{std::atomic<float> parkedLow{1},parkedHigh{1};}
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
    printf("Parked radio obstruction, seat re-entry, deleted car, station stop, positional BASS dry/wet, pause and free: PASS\n");
}
