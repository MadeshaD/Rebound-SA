#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <xmmintrin.h>
#include "mix_health.h"
#include <mmsystem.h>
#include <tlhelp32.h>
#include <type_traits>
#include <dsound.h>
#include <dshow.h>
#include <mmreg.h>
#include <mediaobj.h>
#include <mediaerr.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <cwchar>
#include <memory>
#include <iterator>
#include <new>
#include "room.h"
#include "acoustics.h"
#include "space.h"
#include "return_diffusion.h"
#include "transient_audio.h"
#include "voice_response.h"
#include "steam_return.h"
#include <string>
#include <cstdio>
#include "limiter.h"
#include "playback.h"

#include "direct_tone.h"
#include "underwater.h"
#include "air_path.h"
#include "concussion.h"

namespace healthAudio {
std::atomic<bool> enabled{true}, cjVoice[64]{};
std::atomic<int> threshold{15},strength{100};
std::atomic<float> master{};
std::atomic<uint64_t> stateWord{};
std::atomic<unsigned> stateVersion{};
std::atomic<DWORD> updated{};
// These are process-lifetime flags in the supported game. Checking them at
// the audio boundary also covers menu sounds before the next gameplay tick.
bool excluded(){
    auto flag=[](uintptr_t addr){return *reinterpret_cast<volatile const BYTE*>(addr)!=0;};
    return flag(0xBA67A4) || flag(0xB7CB48) || flag(0xB7CB49) || flag(0xB5F851);
}
injury::State snapshot(){
    const uint64_t word=stateWord.load();
    if(!word || GetTickCount()-updated.load()>1500 || excluded())return {};
    return {(word&65535)/65535.f,((word>>16)&32767)/32767.f,false,float(word>>32)/16384.f};
}
void publish(injury::State s){
    updated=GetTickCount();
    uint64_t word=s.bypass?0:(uint64_t(s.blastRing*16384.f+.5f)<<32)|0x80000000u|(uint32_t(s.fade*32767.f+.5f)<<16)|uint32_t(s.amount*65535.f+.5f);
    if(bool(stateWord.exchange(word))!=bool(word))++stateVersion;
}
}
#include "direct_dmo.h"
#include "speech_buffer.h"
#include "radio_buffer.h"
#include "static_water.h"
#include "endpoint.h"
#include "shared_output.h"
#include "speech_playback.h"

extern "C" __declspec(dllexport) HRESULT WINAPI DllGetClassObject(REFCLSID cls,REFIID id,void** out){
    if(cls!=directfx::cls)return CLASS_E_CLASSNOTAVAILABLE;
    static directfx::Factory factory;return factory.QueryInterface(id,out);
}

namespace {
std::atomic<bool> logging{false},airAbsorption{true};
std::atomic<bool> sdkReverbReady{},fieldReady{},hrtfReady{};
std::atomic<unsigned> queueUnderruns{},limitedBlocks{},outputError{},outputMode{};
std::wstring logPath;
bool stadiumActive{};
int currentArea{};

struct Hit {Vec point; float pad; Vec normal; char padding[8]; unsigned char material; char end[7];};
static_assert(sizeof(Hit)==44 && sizeof(void*)==4);
template<typename T> T read(uintptr_t addr) {
    T result; memcpy(&result,reinterpret_cast<void*>(addr),sizeof(result)); return result;
}
#include "spatial.h"
#include "propagation.h"
constexpr int frames=Room::frames;
constexpr unsigned bassVoices=24, alVoices=32;
constexpr unsigned totalVoices=64+bassVoices+alVoices;
#include "response.h"
#include "field.h"
struct Voice : ReturnVoice {
    IDirectSoundBuffer* buffer{};
    DWORD samples{},bankRate{};
    AirEq airEq;
    int lastEq=0;
    DWORD nextEq{};
    double cursor{};
    unsigned offPhase{};
    bool synced{};
    int channel=-1;
    std::unique_ptr<short[]> pcm;
    DWORD pcmSamples{}, prefix{}, lastPosition{};
    std::unique_ptr<SpeechPlayback> player;
    bool isPlayer{};
    bool intro{};
};
Voice voices[64];
std::array<std::array<float,64>,2> retiredField{};
std::array<std::array<float,4>,2> retiredBus{}; // Protected by voiceLock.
SRWLOCK voiceLock=SRWLOCK_INIT;
std::atomic<int> enclosure{-1};
std::atomic<unsigned> sceneGeneration{};
std::atomic<bool> ready{false};
std::atomic<float> lateralReturn[2]{},lateralRange[2]{{30.f},{30.f}};
std::atomic<DWORD> lastFrame{0};
std::atomic<float> wet{1.f},quietFloorGain{.12589254f},speechMix{.35f},farGainDb{24.f};
std::atomic<bool> speech[64]{},ambientVoice[64]{};
std::atomic<int> wallEq[64]{};
std::wstring iniPath;
int reloadKey=VK_F8;
std::atomic<float> reflectedHigh{1.f};
using AudioService=void (__thiscall*)(void*);
AudioService nextAudioService{};

using Trace=bool (__cdecl*)(const Vec&,const Vec&,Hit&,void*&,
                           bool,bool,bool,bool,bool,bool,bool,bool);
#include "garage.h"
bool directOcclusion=true;
struct EmitterGeometry {
    uintptr_t owner{};
    Vec position{};
    bool door{},floorImpact{};
};
thread_local const EmitterGeometry* tracingEmitter{};
thread_local bool tracingDirect{};
struct TraceScope {
    explicit TraceScope(const EmitterGeometry& source){tracingEmitter=&source;tracingDirect=true;}
    ~TraceScope(){tracingEmitter=nullptr;tracingDirect=false;}
};
bool castRay(Vec a,Vec b,Hit& hit,void*& entity){
    auto cast=reinterpret_cast<Trace>(0x56BA00);
    if(!cast(a,b,hit,entity,true,false,false,true,true,false,false,false))return false;
    if(!tracingEmitter || !entity)return true;
    const auto& source=*tracingEmitter;
    if(tracingDirect && source.floorImpact && contactFloor(a,b,source.position,hit.point,hit.normal))return false;
    bool self=uintptr_t(entity)==source.owner;
    if(!self && source.door && hit.material==50){
        Vec delta{hit.point.x-source.position.x,hit.point.y-source.position.y,hit.point.z-source.position.z};
        self=magnitude(delta)<2.5f;
    }
    if(!self)return true;
    // Retry this segment without the emitting object. Respect another mod's active exclusion.
    auto& ignored=*reinterpret_cast<void**>(0xB7CD68);
    if(ignored)return true;
    ignored=entity;entity=nullptr;
    bool found=cast(a,b,hit,entity,true,false,false,true,true,false,false,false);
    ignored=nullptr;
    return found;
}
float distance(Vec origin,Vec ray,float range,unsigned char* material=nullptr) {
    Vec end{origin.x+ray.x*range,origin.y+ray.y*range,origin.z+ray.z*range};
    Hit hit{};void* entity=nullptr;
    if (!castRay(origin,end,hit,entity)) return range;
    if (material) *material=hit.material;
    return std::clamp((hit.point.x-origin.x)*ray.x+(hit.point.y-origin.y)*ray.y+(hit.point.z-origin.z)*ray.z,0.f,range);
}
#include "stadium.h"
int stadiumModel=-1;
bool stadiumEntity(uintptr_t entity,int area){
    if(!entity)return false;
    const unsigned model=read<unsigned short>(entity+0x22);
    if(read<unsigned char>(entity+0x2f)!=area || !stadium::matches(model,area))return false;
    stadiumModel=int(model);
    return true;
}
bool inStadium(int area,DWORD now){
    static int previousArea=-1;
    static DWORD checked{},lastHit{};
    static Vec lastPosition{};
    if(!stadium::candidateArea(area)){previousArea=area;lastHit=0;stadiumModel=-1;return false;}
    Vec position{};
    reinterpret_cast<void(__cdecl*)(Vec*,int)>(0x56E010)(&position,-1);
    bool moved=magnitude(difference(position,lastPosition))>30.f;
    if(area!=previousArea || moved){checked=now-250;lastHit=0;stadiumModel=-1;}
    previousArea=area;
    if(now-checked>=250){
        checked=now;lastPosition=position;
        position.z+=1.f;
        for(Vec direction:{Vec{0,0,-1},{0,0,1},{1,0,0},{-1,0,0},{0,1,0},{0,-1,0}}){
            Hit hit{};void* entity{};
            // Classification only: ignore physical props, vehicles and peds.
            // Acoustic traces elsewhere still use the complete supported scene.
            auto trace=reinterpret_cast<Trace>(0x56BA00);
            if(trace(position,advance(position,direction,180.f),hit,entity,
                     true,false,false,false,true,false,false,false) &&
               stadiumEntity(uintptr_t(entity),area)){lastHit=now;break;}
        }
    }
    return lastHit && now-lastHit<1500;
}
Vec listener{};
std::atomic<int> decayMs{450};
float roofWeight=0,listenerSurface=0,listenerCeiling=0;
std::atomic<int> tunnelBoostDb{12};
bool interiors=false;
float probeRadius=120.f,sourceRadius=400.f;
std::atomic<float> largeRoomAmount{0},corridorAmount{0},enclosedAmount{0};
bool waterEnabled=true;
bool waterGeometry=false;
float depthAt(Vec p){
    float surface{};
    if(!waterGeometry || !std::isfinite(p.x+p.y+p.z) || read<int>(0xB72914)!=0)return 0;
    bool hit=reinterpret_cast<bool(__cdecl*)(float,float,float,float*,bool,Vec*)>(0x6EB690)(p.x,p.y,p.z,&surface,true,nullptr);
    return hit?std::clamp((surface-p.z-.12f)/.6f,0.f,1.f):0.f;
}
constexpr uintptr_t hardware=0xB5F8B8;
struct WaterSourceCache {uintptr_t owner{};DWORD sampled{};};
WaterSourceCache waterSources[64];
bool radioHook{};
uintptr_t playerPed{};
std::wstring pluginDirectory(){return iniPath.substr(0,iniPath.find_last_of(L"/\\")+1);}
HRESULT WINAPI createStreamBuffer(IDirectSound* ds,const DSBUFFERDESC* desc,IDirectSoundBuffer** out,IUnknown* outer){
    HRESULT h=ds->CreateSoundBuffer(desc,out,outer);
    if(SUCCEEDED(h) && out && *out && !outer && desc->lpwfxFormat && desc->lpwfxFormat->nChannels==2){
        directfx::start(pluginDirectory());
        if(directfx::ready)RadioBuffer::wrap(out,desc->lpwfxFormat->nSamplesPerSec);
    }
    return h;
}
std::atomic<DWORD> gameThread{0};

std::atomic<int> coverPercent{},diffusionPercent{},spanMetres{10};

std::atomic<int> materialPercent{};
#include "live_direct.h"
#include "doppler.h"
bool alternativePitch=false;
std::atomic<float> wetEq[2][3];
std::atomic<bool> wallEcho{true},lateReverb{true};
std::atomic<float> cityReturn{},openSky{},streetGain{},streetBoost{1.58f},rangeScale{2.f};
std::atomic<float> speechRangeScale{1.f};
constexpr unsigned entryExitDoor=0xA3;
bool transitionLayout{};
bool isPedSpeech(short bank,unsigned event){
    return (bank>=20 && bank<=25) || event==0x34 || event==0x35;
}
Vec gameAudioPosition(const Vec& world){
    Vec relative{};
    reinterpret_cast<void(__cdecl*)(Vec*,const Vec*)>(0x4D80B0)(&relative,&world);
    return relative;
}
// GTA computes distance attenuation before assigning hardware voices.
void __fastcall calculateWorldVolume(uintptr_t sound,void*){
    auto& distanceScale=*reinterpret_cast<float*>(sound+0x18);
    float original=distanceScale;
    const unsigned event=read<unsigned>(sound+0xc);
    float scale=isPedSpeech(read<short>(sound),event)
              ? speechRangeScale.load() : rangeScale.load();
    const bool world=!(read<unsigned short>(sound+0x56)&65);
    if(world && event==entryExitDoor && playerPed && transitionLayout && read<uintptr_t>(0x96A7D4)){
        Vec pos=read<Vec>(sound+0x24),player{};
        reinterpret_cast<void(__cdecl*)(Vec*,int)>(0x56E010)(&player,-1);
        scale*=doorwayRollOff(magnitude(difference(player,pos)),magnitude(gameAudioPosition(pos)));
    }
    bool extend=world && original>0 && std::isfinite(original*scale) && scale!=1.f;
    if(extend)distanceScale=original*scale;
    reinterpret_cast<void(__thiscall*)(uintptr_t)>(0x4efa10)(sound);
    if(extend)distanceScale=original;
}
std::atomic<int> echoStretch{100},echoDelayMs{0},preDelayMs{0},decayPercent{100};
std::atomic<int> lowDecayPercent{100},highDecayPercent{100};
struct SurfacePlane {Hit hit{};void* entity{};};
struct WallReturns {
    Arrival side[2]{};
    void include(Arrival path){
        auto& current=side[path.pan>0.f];
        if(path.gain>current.gain)current=path;
    }
    float peak()const{return std::max(side[0].gain,side[1].gain);}
};
WallReturns firstBounce(Vec source,float direct,Vec right,int& budget,const SurfacePlane* candidates,unsigned count){
    WallReturns best{};
    for(unsigned i=0;i<count;i++){
        const auto& plane=candidates[i];
        if(!plane.entity || budget<2)continue;
        Vec point{};
        if(!bouncePoint(listener,source,plane.hit.point,unit(plane.hit.normal),point))continue;
        Vec incoming=unit(difference(point,listener));
        float leg=magnitude(difference(point,listener));
        float total=leg+magnitude(difference(source,point));
        if(total-direct>140.f)continue;
        // Hit the actual face, not merely its infinite supporting plane.
        Hit face{};void* entity{};--budget;
        if(!castRay(listener,advance(point,incoming,.12f),face,entity) ||
           magnitude(difference(face.point,point))>.09f || std::abs(dot3(unit(face.normal),unit(plane.hit.normal)))<.97f)continue;
        Hit obstruction{};void* blocker{};--budget;
        Vec toward=unit(difference(source,point));
        if(castRay(advance(point,toward,.06f),source,obstruction,blocker))continue;
        float reflectivity=1.f-live::surface(face.material)->absorption[1];
        auto reflected=arrival(total,direct,.78f*reflectivity*(direct+6.f)/(total+6.f),dot3(right,incoming));
        reflected.bearing=incoming;
        best.include(reflected);
    }
    return best;
}
struct NearbySpace { Vec point{}; float strength{},time{},openAir{},covered{}; bool valid{}; };
NearbySpace neighbours[32]{};
std::atomic<float> neighbouringDecay{0.f};
float entranceLeak=1.f;
void scanNeighbour(unsigned index,Vec dir,float reach){
    auto& n=neighbours[index]; n={};
    if(distance(listener,dir,reach)<reach-.05f)return;
    Vec point=advance(listener,dir,reach),side{-dir.y,dir.x,0};
    float h=distance(point,{0,0,1},60);
    float a=distance(point,side,45),b=distance(point,advance({},side,-1),45);
    float ahead=distance(point,dir,55);
    float behind=distance(point,advance({},dir,-1),55);
    float width=a+b;
    float walls=std::clamp((78.f-width)/50.f,0.f,1.f);
    float covered=std::clamp((60.f-h)/12.f,0.f,1.f);
    // Verify that the cover persists along the passage instead of inferring
    // its depth from a horizontal ray escaping through the end of an arch.
    float depth=0;
    for(int sign:{-1,1}){
        float span=sign>0?ahead:behind;
        for(float step:{6.f,18.f}){
            if(span<step)break;
            Vec farther=advance(point,dir,sign*step);
            if(distance(farther,{0,0,1},60)>=59.8f)break;
            depth+=step==6.f?6.f:12.f;
        }
    }
    float corridor=covered*std::clamp(depth/30.f,0.f,1.f)*(.32f+.68f*walls);
    float alley=(1.f-covered)*walls*std::clamp((ahead+behind)/48.f,0.f,1.f);
    n={point,corridor+.47f*alley,.55f+3.8f*corridor+1.0f*alley,
       (1.f-covered)*(1.f-walls),covered,true};
}
bool reflectionsOn(){return wet.load()>0 && (wallEcho.load() || lateReverb.load());}
int measure() {
    reinterpret_cast<void (__cdecl*)(Vec*,int)>(0x56E010)(&listener,-1);
    listener.z+=0.65f;
    if (!std::isfinite(listener.x+listener.y+listener.z)) return -1;
    if(!reflectionsOn())return 0;
    float height=distance(listener,{0,0,1},probeRadius);

    constexpr Vec axes[]={{1,0,0},{.92388f,.38268f,0},{.70711f,.70711f,0},
        {.38268f,.92388f,0},{0,1,0},{-.38268f,.92388f,0},{-.70711f,.70711f,0},{-.92388f,.38268f,0}};
    // One isolated ray may hit a pillar. Use the middle of three neighbouring
    // directions, retaining broad walls and reusing the same 16 collision tests.
    float rays[16],rayAbsorption[16];
    float weight=0,absorption=0,midAbsorption=0;
    for (int i=0;i<8;i++) {
        Vec dir=axes[i];
        for (int sign : {1,-1}) {
            unsigned char material=0;
            float range=distance(listener,{sign*dir.x,sign*dir.y,0},probeRadius,&material);
            rays[i+(sign<0?8:0)]=range;
            rayAbsorption[i+(sign<0?8:0)]=live::surface(material)->absorption[1];
            float influence=1-range/probeRadius;
            absorption+=influence*live::surface(material)->absorption[2];
            midAbsorption+=influence*live::surface(material)->absorption[1];
            weight+=influence;
        }
    }
    materialPercent=weight>.001f ? int(100*absorption/weight) : 0;
    auto wallAt=[&](int i) {
        float a=rays[(i+15)%16],b=rays[i],c=rays[(i+1)%16];
        return std::max(std::min(a,b),std::min(std::max(a,b),c));
    };
    float width=2*probeRadius,length=0,nearest=probeRadius,opposite=probeRadius;
    int across=0;
    for (int i=0;i<8;i++) {
        float r=wallAt(i),l=wallAt(i+8);
        if (l+r<width) {width=l+r;across=i;}
        length=std::max(length,rays[i]+rays[i+8]);
        if (std::min(l,r)<nearest) {nearest=std::min(l,r);opposite=std::max(l,r);}
    }
    // Project actual wall bearings onto the listener's stereo axis. Use the
    // median range to keep an isolated pole from becoming a whole side wall.
    Vec right=unit(read<Vec>(0xB6F028+0x974));
    float strength[2]{},sideRange[2]{probeRadius,probeRadius};
    float sideEnergy[2]{},weightedRange[2]{};
    unsigned shortRays=0;
    bool longBothWays=false;
    float boundedSpan=width;
    for(int i=0;i<16;i++){
        int oppositeIndex=(i+8)%16;
        if(rays[i]<14.f)++shortRays;
        longBothWays|=rays[i]>12.f && rays[oppositeIndex]>12.f;
        if(rays[i]<probeRadius-.2f && rays[oppositeIndex]<probeRadius-.2f)
            boundedSpan=std::max(boundedSpan,rays[i]+rays[oppositeIndex]);
        float range=std::max(rays[i],wallAt(i));
        float amplitude=surfaceReturn(range,probeRadius,rayAbsorption[i]);
        float pan=std::clamp(dot3(axes[i%8],right)*(i<8?1.f:-1.f),-1.f,1.f);
        for(int ch=0;ch<2;ch++){
            float candidate=amplitude*std::sqrt(.5f*(1.f+(ch?pan:-pan)));
            strength[ch]=std::max(strength[ch],candidate);
            float weight=candidate*candidate;
            sideEnergy[ch]+=weight;
            weightedRange[ch]+=weight*range;
        }
    }
    for(int ch=0;ch<2;ch++){
        if(sideEnergy[ch]>0.f)sideRange[ch]=weightedRange[ch]/sideEnergy[ch];
        lateralReturn[ch]=strength[ch];
        lateralRange[ch]=sideRange[ch];
    }
    // A ray leaving through a doorway gives a lower bound on free space
    // outside, not the length of a garage surrounded by nearby walls.
    if(height<12.f && !longBothWays){
        float spans[8];
        for(int i=0;i<8;i++)spans[i]=rays[i]+rays[i+8];
        std::sort(spans,spans+8);
        length=std::min(length,1.35f*spans[6]);
    }
    if(height<6.f && shortRays>=13 && !longBothWays)length=std::min(length,boundedSpan);
    int hits=0;
    for (float range:rays) if (range<probeRadius-.2f) ++hits;
    // Probe the same facades above the listener. A low fence should
    // contribute less late energy than a tall wall at the same distance.
    float facadeHeight=0;
    float streetBody=0.f;
    if(height>=probeRadius-.2f && width<100.f){
        streetBody=streetFacades(listener,axes,rays,across,width,probeRadius,facadeHeight,
                                 [](Vec origin,Vec dir,float reach){return distance(origin,dir,reach);});
    }
    static Vec lastScan{};
    static unsigned phase=0;
    if(magnitude(difference(listener,lastScan))>12.f)std::fill_n(neighbours,32,NearbySpace{});
    lastScan=listener;
    constexpr float reaches[]={5,12,24,40};
    for(unsigned j=0;j<8;j++){
        unsigned k=phase+4*j, bearing=k%8;
        Vec direction=axes[(2*bearing)%8];
        if(bearing>=4)direction=advance({},direction,-1);
        scanNeighbour(k,direction,reaches[k/8]);
    }
    phase=(phase+1)%4;
    float opening=0,roofSum=0,count=0,previewTime=0;
    for(const auto& n:neighbours)if(n.valid){
        float range=magnitude(difference(n.point,listener));
        if(range>48.f)continue;
        float nearness=1.f/(1.f+.07f*range);
        opening=std::max(opening,n.openAir*nearness);
        previewTime=std::max(previewTime,n.time*n.strength*std::min(1.f,1.7f*nearness));
        if(range<27.f){roofSum+=n.covered*nearness;count+=nearness;}
    }
    float continuity=count>0?roofSum/count:1.f;
    entranceLeak=1.f-opening*(.48f+.32f*(1.f-continuity));
    neighbouringDecay=previewTime;
    unsigned pairs=0;
    for(int i=0;i<8;++i)if(rays[i]<probeRadius-.2f && rays[i+8]<probeRadius-.2f)++pairs;
    bool sky=height>=probeRadius-.2f;
    openSky=sky?1.f:0.f;
    // Require a broad vertical facade above head height, and space across the street.
    float urban=0.f;
    if(sky && width>14.f){
        int best=0;
        for(int i=1;i<16;i++)if(wallAt(i)<wallAt(best))best=i;
        float base=wallAt(best);
        if(base<45.f){
            Vec elevated=listener;elevated.z+=5.f;
            Vec dir=axes[best%8];if(best>=8)dir=advance({},dir,-1);
            float upper=distance(elevated,dir,probeRadius);
            urban=std::clamp(1.f-std::abs(upper-base)/(3.f+.2f*base),0.f,1.f)
                 *std::clamp((width-14.f)/12.f,0.f,1.f)*std::clamp((45.f-base)/15.f,0.f,1.f);
        }
    }
    streetGain=std::max(urban,streetBody);
    cityReturn=streetBody;
    float hall=largeEnclosure(height,probeRadius,width,length,pairs/8.f);
    largeRoomAmount=hall;
    float closed=std::clamp((probeRadius-height)/(.2f*probeRadius),0.f,1.f)
                 *std::min(1.f,pairs/4.f);
    auto space=assessSpace(height,width,length,nearest,hits/16.f,facadeHeight,hall,closed,
                           weight>.001f?midAbsorption/weight:.14f);
    if(closed>0){
        float retain=1.f-closed*(1.f-entranceLeak);
        space.returnLevel*=retain;space.diffusion*=retain;space.tunnel*=retain;
        space.decay=.35f+(space.decay-.35f)*retain;
        space.corridor*=retain;
    }
    space.diffusion+=.32f*streetBody;
    space.returnLevel=std::min(1.f,space.returnLevel+.28f*streetBody);
    space.decay+=.85f*streetBody;
    corridorAmount=space.corridor;
    enclosedAmount=space.enclosure;
    if(airAbsorption && live::started){
        IPLAirAbsorptionModel model{};float bands[IPL_NUM_BANDS]{};
        live::AirAbsorptionCalculate(live::context,{0,0,0},{nearest+opposite,0,0},&model,bands);
        reflectedHigh=std::clamp(bands[2],0.f,1.f);
    }else reflectedHigh=1.f;
    float averageAbsorption=weight>.001f?midAbsorption/weight:.14f;
    listenerSurface=surfaceReturn(nearest,probeRadius,averageAbsorption);
    listenerCeiling=surfaceReturn(height,probeRadius,averageAbsorption);
    roofWeight=space.tunnel;
    coverPercent=int(100*space.tunnel);
    diffusionPercent=int(100*space.diffusion);
    spanMetres=int(length);
    decayMs=int(1000*space.decay);
    return int(1000*space.returnLevel);
}

constexpr uintptr_t manager=0xB62CB0;
bool isPlayerSpeech(uintptr_t sound){
    return playerPed && (read<uintptr_t>(sound+4)==playerPed+0x294 ||
        (read<uintptr_t>(sound+8)==playerPed && isPedSpeech(read<short>(sound),read<unsigned>(sound+0xc))));
}
int worldChannel(IDirectSoundBuffer** output){
    int base=read<short>(manager+2), count=read<unsigned short>(manager);
    uintptr_t map=read<uintptr_t>(manager+0x87F4);
    if(!map || base<0 || count<1 || base+count>64)return -1;
    for(int i=0;i<count;i++){
        auto channel=read<uintptr_t>(hardware+0xE64+4*(base+i));
        if(channel+8!=reinterpret_cast<uintptr_t>(output))continue;
        int id=read<short>(map+2*i);
        return id>=0 && id<300 && !(read<unsigned short>(manager+4+0x74*id+0x56)&65)?base+i:-1;
    }
    return -1;
}

std::atomic<bool> eqAttached[64]{};
HRESULT createNativeBuffer(IDirectSound* ds,const DSBUFFERDESC* original,IDirectSoundBuffer** out,IUnknown* outer){
    int slot=worldChannel(out);
    int physical=-1;
    for(int j=0;j<std::min(64,int(read<unsigned short>(hardware+0x8e)));j++){
        if(read<uintptr_t>(hardware+0xe64+4*j)+8==uintptr_t(out)){
            physical=j;
            eqAttached[j]=false;directfx::attached[j]=false;directfx::waterAttached[j]=false;
            immersion::drowning[j]=false;immersion::source[j]=0;
            if(GetCurrentThreadId()==gameThread)waterSources[j]={};
            break;
        }
    }
    if(!(original->dwFlags&DSBCAPS_CTRL3D) || slot<0){
        const auto* fmt=original->lpwfxFormat;
        if(physical>=0 && directfx::ready && fmt && fmt->nChannels==1 && fmt->nAvgBytesPerSec &&
           original->dwBufferBytes>=fmt->nAvgBytesPerSec*.150){
            DSBUFFERDESC desc=*original;
            desc.dwFlags=(desc.dwFlags&~DSBCAPS_LOCHARDWARE)|DSBCAPS_LOCSOFTWARE|DSBCAPS_CTRLFX;
            auto h=ds->CreateSoundBuffer(&desc,out,outer);
            if(SUCCEEDED(h)){
                if(directfx::install(*out,directfx::waterOnlyBase+physical,fmt->nSamplesPerSec)){
                    directfx::waterAttached[physical]=true;return h;
                }
                (*out)->Release();*out=nullptr;
            }
        }
        return ds->CreateSoundBuffer(original,out,outer);
    }
    DSBUFFERDESC desc=*original;
    desc.dwFlags=(desc.dwFlags&~DSBCAPS_LOCHARDWARE)|DSBCAPS_LOCSOFTWARE;
    if(headphones)desc.guid3DAlgorithm=DS3DALG_HRTF_FULL;
    const auto* fmt=desc.lpwfxFormat;
    if(fmt && desc.dwBufferBytes>=fmt->nAvgBytesPerSec*.150){
        desc.dwFlags|=DSBCAPS_CTRLFX;
        HRESULT hr=ds->CreateSoundBuffer(&desc,out,outer);
        if(SUCCEEDED(hr)){
            bool sdk=directfx::install(*out,slot,fmt->nSamplesPerSec);
            if(sdk || addAirEq(*out)){
                eqAttached[slot]=!sdk;directfx::attached[slot]=sdk;directfx::waterAttached[slot]=sdk;
                return hr;
            }
            (*out)->Release();*out=nullptr;
        }
        desc.dwFlags&=~DSBCAPS_CTRLFX;
    }
    if(headphones){
        HRESULT hr=ds->CreateSoundBuffer(&desc,out,outer);
        if(SUCCEEDED(hr))return hr;
    }
    return ds->CreateSoundBuffer(original,out,outer);
}

HRESULT WINAPI createSpatial(IDirectSound* ds,const DSBUFFERDESC* desc,IDirectSoundBuffer** out,IUnknown* outer){
    HRESULT h=createNativeBuffer(ds,desc,out,outer);
    if(FAILED(h) || !out || !*out || !(desc->dwFlags&DSBCAPS_CTRLVOLUME))return h;
    int base=read<short>(manager+2),count=read<unsigned short>(manager);
    auto map=read<uintptr_t>(manager+0x87F4);
    if(!map || base<0 || count<1 || base+count>64)return h;
    for(int i=0;i<count;i++){
        if(read<uintptr_t>(hardware+0xe64+4*(base+i))+8!=uintptr_t(out))continue;
        int id=read<short>(map+2*i);
        bool cj=id>=0 && id<300 && isPlayerSpeech(manager+4+0x74*id);
        healthAudio::cjVoice[base+i]=cj;
        if(cj)SpeechBuffer::wrap(out);
        break;
    }
    return h;
}
// Read the registered emitter's forward vector only for oriented sound events.
float facingLoss(uintptr_t sound,Vec pos){
    unsigned event=read<unsigned>(sound+0xc);
    if(event!=0x34 && event!=0x35 && event!=0x5f)return 0;
    uintptr_t entity=read<uintptr_t>(sound+8);
    if(!entity)return 0;
    uintptr_t matrix{};Vec forward{};
    if(!ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(entity+0x14),&matrix,sizeof(matrix),nullptr)
        || !matrix || !ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(matrix+0x10),&forward,sizeof(forward),nullptr))return 0;
    Vec toward{listener.x-pos.x,listener.y-pos.y,listener.z-pos.z};
    float len=magnitude(toward)*magnitude(forward);
    if(!(len>.01f && std::isfinite(len)))return 0;
    float cosine=std::clamp((toward.x*forward.x+toward.y*forward.y+toward.z*forward.z)/len,-1.f,1.f);
    return (event==0x5f?4.f:3.f)*(1-cosine);
}
#include "route_state.h"
struct Source : RouteState {
    EmitterGeometry geometry{};
    float roomSend{}, entrance{}, surface{}, connection{};
    int id=-1;
    DWORD checked{};
    bool panel{};
    unsigned event{};
    float send{},targetLoss{},loss{};
    Vec pos{};
    DWORD seen{};
};
std::atomic<bool> engineVoice[64]{};
// CVehicle::m_vehicleAudio and its twelve engine CAESound pointers (SA 1.0).
// Game-thread only. Each pool supplies an allocation bitmap indexed by slot.
bool livePhysical(uintptr_t address){
    if(address<0x10000)return false;
    struct Pool {uintptr_t global;unsigned stride;};
    constexpr Pool pools[]={{0xB74494,0xA18},{0xB74490,0x7C4},{0xB7449C,0x19C}};
    for(auto layout:pools){
        auto pool=read<uintptr_t>(layout.global);
        if(!pool)continue;
        auto base=read<uintptr_t>(pool), flags=read<uintptr_t>(pool+4);
        int count=read<int>(pool+8);
        if(!base || !flags || count<=0 || address<base)continue;
        auto offset=address-base;
        unsigned index=offset/layout.stride;
        if(index<unsigned(count) && offset%layout.stride==0 && !(read<BYTE>(flags+index)&0x80))return true;
    }
    return false;
}
bool vehicleEngineSound(uintptr_t audio,uintptr_t sound){
    if(!audio)return false;
    uintptr_t entity=read<uintptr_t>(audio+4);
    if(!entity || audio!=entity+0x138 || !livePhysical(entity) || (read<BYTE>(entity+0x36)&7)!=2)return false;
    for(unsigned i=0;i<12;i++)
        if(read<uintptr_t>(audio+0xe4+8*i+4)==sound)return true;
    return false;
}
std::atomic<int> losses[64]{};
Source sources[64]; // Sound manager thread only.
constexpr uintptr_t volumeCalls[]={0x4F0813,0x4F0907,0x4F09AE};

constexpr uintptr_t positionCalls[]={0x4F085A,0x4F0A9F};

// The original voice stays on the game device. Supply an apparent direction
// to its normal 3D position update, preserving the original radial distance.
void __fastcall sourcePosition(uintptr_t hw,void*,int base,int index,const Vec* original,int flags){
    using SetPosition=void (__thiscall*)(uintptr_t,int,int,const Vec*,int);
    const int slot=short(base)+short(index);
    Vec routed{},panelPosition{};
    if(original && hw==hardware && slot>=0 && slot<64 && GetCurrentThreadId()==gameThread){
        const Source& src=sources[slot];
        if(src.id>=0 && src.panel && directOcclusion && enclosure>=0){
            panelPosition=gameAudioPosition(src.pos);
            original=&panelPosition;
        }
        if(directOcclusion && src.id>=0 && src.route>0 && enclosure>=0 && GetTickCount()-src.checked<500){
            routed=gameAudioPosition(src.entry);
            float len=magnitude(routed),radius=magnitude(*original);
            if(len>.1f && std::isfinite(len+radius)){
                const float weight=src.shadow;
                Vec blend{(1-weight)*original->x+weight*radius*routed.x/len,
                          (1-weight)*original->y+weight*radius*routed.y/len,
                          (1-weight)*original->z+weight*radius*routed.z/len};
                float norm=magnitude(blend);
                if(norm>.01f){routed={blend.x*radius/norm,blend.y*radius/norm,blend.z*radius/norm};original=&routed;}
            }
        }
    }
    reinterpret_cast<SetPosition>(0x4D8920)(hw,base,index,original,flags);
}

void __fastcall sourceVolume(uintptr_t hw,void*,int base,int index,float db,int flags) {
    using SetVolume=void (__thiscall*)(uintptr_t,int,int,float,int);
    int physical=short(base)+short(index);
    if (hw==hardware && physical>=0 && physical<64 && index>=0 &&
        index<read<unsigned short>(manager) && GetCurrentThreadId()==gameThread) {
        auto& src=sources[physical];
        auto map=read<uintptr_t>(manager+0x87F4);
        int id=map ? read<short>(map+2*index) : -1;
        uintptr_t sound=manager+4+0x74*unsigned(std::max(id,0));
        bool personal=false;
        const bool cj=id>=0 && id<300 && isPlayerSpeech(sound);
        healthAudio::cjVoice[physical]=cj;
        if(cj && playerPed && read<uintptr_t>(sound+4)==playerPed+0x294){
            short context=read<short>(playerPed+0x294+0xb0);
            personal=context==357 || context==341;
        }
        immersion::drowning[physical]=personal;

        if (enclosure.load()<0 || id<0 || id>=300 || (read<unsigned short>(sound+0x56)&65)) {
            if(src.id>=0)directfx::controls[physical].neutral();
            src={};
        } else {
            DWORD now=GetTickCount();
            bool starting=src.id!=id || uintptr_t(__builtin_return_address(0))==volumeCalls[0]+5;
            if (starting) { src={};
                directfx::controls[physical].neutral();
                wallEq[physical]=0;src.id=id;src.checked=now-180;src.send=roofWeight>.5f?.15f:1.f; }
            src.pos=read<Vec>(sound+0x24);
            src.pos.z+=0.32f;
            const auto* panel=activePanel(read<uintptr_t>(sound+4),now);
            src.panel=panel!=nullptr;
            if(panel)src.pos=panel->nearest(listener);
            const float metres=std::min(1000.f,magnitude(difference(src.pos,listener)));
            airDistance[physical]=int(10*metres);
            directfx::controls[physical].metres=airAbsorption?metres:0.f;
            unsigned event=read<unsigned>(sound+0xc);
            int bank=read<short>(sound);
            src.event=event;
            uintptr_t owner=read<uintptr_t>(sound+8);
            uintptr_t audioOwner=read<uintptr_t>(sound+4);
            engineVoice[physical]=vehicleEngineSound(audioOwner,sound);
            if(event==entryExitDoor){
                src.panel=false;
                src.loss=src.targetLoss=src.route=src.shadow=0;
                wallEq[physical]=0;
                auto& ctrl=directfx::controls[physical];
                ctrl.visibility=1.f;
                for(auto& band:ctrl.transmission)band=1.f;
            }
            if(!owner && audioOwner)owner=read<uintptr_t>(audioOwner+4);
            src.geometry={panel?panel->entity:owner,src.pos,bank==31 || (event>=0x9f && event<=entryExitDoor) || event==0x13e || event==0x13f,
                          bank==2 && audioOwner==0xB6BC90+0x4BC && (read<unsigned short>(sound+0x56)&0x420)==0x420};
            if(starting && event!=entryExitDoor && directOcclusion && enclosure>=0){
                // The first playback volume can precede the next budgeted spatial update.
                static DWORD lastTick{};static unsigned checks{};
                DWORD tick=read<DWORD>(0xB7CB84);
                if(tick!=lastTick){lastTick=tick;checks=0;}
                float distanceToListener=metres;
                if(checks<8 && distanceToListener>.1f && distanceToListener<sourceRadius){
                    ++checks;
                    TraceScope scope(src.geometry);
                    Hit hit{};void* obstacle{};
                    if(castRay(listener,src.pos,hit,obstacle)){
                        float visibility=0.f;
                        Vec side=unit(Vec{listener.y-src.pos.y,src.pos.x-listener.x,0});
                        if(magnitude(side)>.5f){
                            for(float offset:{-.9f,.9f}){
                                Vec bend=advance(hit.point,side,offset);
                                Hit other{};void* object{};
                                if(!castRay(listener,bend,other,object) && !castRay(bend,src.pos,other,object))
                                    visibility+=.42f;
                            }
                        }
                        auto& control=directfx::controls[physical];
                        control.visibility=visibility;
                        float average=0;
                        for(int k=0;k<3;k++){
                            float pass=live::surface(hit.material)->transmission[k];
                            control.transmission[k]=pass;average+=pass/3.f;
                        }
                        float gain=visibility+(1.f-visibility)*average;
                        src.loss=src.targetLoss=-20.f*std::log10(std::max(.001f,gain));
                    }
                }
            }
            if(starting){
                // A horn in the player's car shares the measured listener space.
                // Seed both sends now: a tap may end before the emitter is probed.
                float nearby=std::clamp(1.f-metres/10.f,0.f,1.f);
                float sharedRoof=nearby*roofWeight;
                float transfer=std::pow(10.f,-src.targetLoss/40.f);
                src.surface=tunnelWeight(listenerSurface,listenerCeiling,sharedRoof,enclosedAmount.load());
                src.roomSend=sharedRoof*transfer;
                src.send=((1.f-nearby)*src.send+nearby*(1.f-.45f*sharedRoof))*transfer;
                Response seed{};
                seed.roof=sharedRoof;seed.surface=src.surface;
                seed.send=src.send;seed.local=src.roomSend;
                AcquireSRWLockExclusive(&sceneLock);
                sceneView.response[physical]=seed;
                ReleaseSRWLockExclusive(&sceneLock);
            }
            ambientVoice[physical]=(bank>=7 && bank<=17) || bank==30 || bank==40;
            speech[physical]=isPedSpeech(bank,event);
            float intrinsic=read<float>(sound+0x14);
            emissionDb[physical]=std::isfinite(intrinsic)?int(100*std::clamp(intrinsic,-80.f,12.f)):0;
            db-=facingLoss(sound,src.pos);
            float dt=std::min<DWORD>(now-src.seen,100)*.001f;
            src.seen=now;
            src.loss+=(1.f-std::exp(-dt/(src.targetLoss>src.loss?.16f:.075f)))*(src.targetLoss-src.loss);
            if(directOcclusion && !directfx::attached[physical]){
                float applied=std::max(-100.f,db-src.loss);
                losses[physical]=int(100*std::max(0.f,db-applied));
                db=applied;
            }else losses[physical]=0;
        }
        auto& water=waterSources[physical];
        uintptr_t owner=id>=0 && id<300 && !(read<unsigned short>(sound+0x56)&65)?read<uintptr_t>(sound+8):0;
        if(!owner && id>=0 && id<300 && !(read<unsigned short>(sound+0x56)&65)){
            auto audio=read<uintptr_t>(sound+4);if(audio)owner=read<uintptr_t>(audio+4);
        }

        if(!waterEnabled || !livePhysical(owner) || !(read<BYTE>(owner+0x41)&1)){
            immersion::source[physical]=0;water.owner=0;
        }else if(owner!=water.owner || GetTickCount()-water.sampled>=100){
            immersion::source[physical]=depthAt(read<Vec>(sound+0x24));
            water.sampled=GetTickCount();water.owner=owner;
        }
        spatialVoice[physical]=src.id>=0;
        if(src.id<0){losses[physical]=0;engineVoice[physical]=false;wallEq[physical]=0;}
    }
    reinterpret_cast<SetVolume>(0x4D8870)(hw,base,index,db,flags);
}

// Collision queries run once the main game update has returned. Audio
// callbacks only copy the current position and consume the cached result.
#include "world_routing.h"
#include "source_geometry.h"
void updateSources(DWORD now) {
    static unsigned next=0;
    // Recent listener positions supply actual points inside passages of arbitrary orientation.
    auto& head=trailHead;
    unsigned& count=trailCount;
    auto separation=[](Vec a,Vec b){return magnitude({a.x-b.x,a.y-b.y,a.z-b.z});};
    float moved=count?separation(listener,trail[(head+15)%16]):1000.f;
    if(moved>45)count=0;
    if(!count || moved>=1.5f){trail[head]=listener;head=(head+1)%16;count=std::min(16u,count+1);}
    int budget=72;
    int bounceBudget=24;

    for (unsigned n=0;n<64 && budget>=54;n++) {
        Source& src=sources[next];
        unsigned slot=next;
        next=(next+1)%64;
        if (src.id<0 || now-src.seen>200 || now-src.checked<150) continue;
        auto response=measureSource(src,now,budget,bounceBudget);
        AcquireSRWLockExclusive(&sceneLock);
        sceneView.response[slot]=response;
        ReleaseSRWLockExclusive(&sceneLock);
        wallEq[slot]=response.eq;
        if(directfx::attached[slot]){
            auto& control=directfx::controls[slot];
            control.visibility=response.visibility;
            for(int k=0;k<3;k++)control.transmission[k]=response.transmission[k];
        }
    }
}

StaticWater waterCopies[64];
void refreshStaticWater(){
    int count=std::min(64,int(read<unsigned short>(hardware+0x8e)));
    auto stream=read<uintptr_t>(hardware+0xe10);
    for(int slot=0;slot<count;slot++){
        auto channel=read<uintptr_t>(hardware+0xe64+4*slot);
        if(!channel || channel==stream || directfx::waterAttached[slot]){waterCopies[slot].forget();continue;}
        if(!waterCopies[slot].active() && immersion::listener.load()==0 && immersion::source[slot].load()==0)continue;
        waterCopies[slot].update(read<IDirectSoundBuffer*>(channel+8),read<uintptr_t>(channel+0x84),immersion::channel(slot));
    }
}
// Copy the static sound bank sample while the game owns the channel.
// The mixer queries playback state but never locks the game's playback buffer.
HRESULT WINAPI play(IDirectSoundBuffer* b,uintptr_t channel,DWORD flags) {
    auto nativePlay=[&](){return b->Play(0,0,flags);};
    if(!b)return E_POINTER;
    if(!ready.load())return nativePlay();
    WAVEFORMATEX fmt{}; DSBCAPS caps{}; caps.dwSize=sizeof(caps);
    if (FAILED(b->GetFormat(&fmt,sizeof(fmt),nullptr)) || fmt.wFormatTag!=WAVE_FORMAT_PCM ||
        fmt.nChannels!=1 || fmt.wBitsPerSample!=16 || FAILED(b->GetCaps(&caps)) || caps.dwBufferBytes<4) return nativePlay();
    int physical=-1;
    const int count=std::min(64,int(read<unsigned short>(hardware+0x8e)));
    for (int i=0;i<count;i++) {
        if (read<uintptr_t>(hardware+0xE64+4*i)==channel) {physical=i;break;}
    }
    if (physical<0) return nativePlay();
    if(GetCurrentThreadId()==gameThread && !directfx::waterAttached[physical])
        waterCopies[physical].update(b,read<uintptr_t>(channel+0x84),immersion::channel(physical));
    Voice fresh{};
    if(eqAttached[physical] && (caps.dwFlags&DSBCAPS_CTRLFX))fresh.airEq=getAirEq(b);
    fresh.looping=(flags&DSBPLAY_LOOPING)!=0;
    fresh.samples=caps.dwBufferBytes/2;
    fresh.bankRate=fmt.nSamplesPerSec;
    fresh.isPlayer=healthAudio::cjVoice[physical].load();
    const int gameBase=read<short>(manager+2),index=physical-gameBase;
    const auto gameMap=read<uintptr_t>(manager+0x87f4);
    if(GetCurrentThreadId()==gameThread && gameMap && gameBase>=0 && index>=0 && index<read<unsigned short>(manager)){
        int sound=read<short>(gameMap+2*index);
        fresh.isPlayer=sound>=0 && sound<300 && isPlayerSpeech(manager+4+0x74*sound);
    }
    DWORD bytes=read<DWORD>(channel+(fresh.looping ? 0x68 : 0x2c));
    DWORD prefix=fresh.looping ? read<DWORD>(channel+0x64) : 0;
    if (bytes>=2 && bytes<=8*1024*1024 && !((bytes|prefix)&1) &&
        prefix<bytes && prefix<=caps.dwBufferBytes) {
        fresh.pcmSamples=bytes/2;
        fresh.prefix=prefix/2;
        fresh.pcm.reset(new(std::nothrow) short[fresh.pcmSamples]);
        SIZE_T copied=0;
        auto src=read<const void*>(channel+0x84);
        if (fresh.pcm && (!ReadProcessMemory(GetCurrentProcess(),src,fresh.pcm.get(),bytes,&copied)
                          || copied!=bytes)) fresh.pcm.reset();
        DWORD position=0;
        if (SUCCEEDED(b->GetCurrentPosition(&position,nullptr))) {
            fresh.lastPosition=position/2;
            fresh.intro=prefix && read<BYTE>(channel+0x60) && position>=caps.dwBufferBytes-prefix;
        }
    }
    if(fresh.isPlayer && fresh.pcm){
        SpeechRoute* route{};
        b->QueryInterface(speechRouteId,(void**)&route);
        if(!route && GetCurrentThreadId()==gameThread && (caps.dwFlags&DSBCAPS_CTRLVOLUME) &&
           read<IDirectSoundBuffer*>(channel+8)==b){
            auto** storage=reinterpret_cast<IDirectSoundBuffer**>(channel+8);
            SpeechBuffer::wrap(storage);
            b=*storage;b->QueryInterface(speechRouteId,(void**)&route);
        }
        if(route){
            fresh.player.reset(new(std::nothrow)SpeechPlayback(route,physical,directfx::attached[physical]));
            if(!fresh.player)route->Release();
            else if(gameOutput::live() && gameOutput::hasSDK && healthAudio::snapshot().amount>0.f)
                fresh.player->setRoute(true);
        }
    }
    HRESULT hr=nativePlay();
    if(FAILED(hr))return hr;
    AcquireSRWLockExclusive(&voiceLock);
    // A paused loop can retain its buffer until this physical channel is reused.
    Voice& slot=voices[physical];
    for(auto& v:voices) if(v.buffer && (&v==&slot || v.buffer==b)){
        retiredField[v.isPlayer][v.channel]+=v.lastAmbient;
        for(unsigned k=0;k<v.lastBus.size();++k)retiredBus[v.isPlayer][k]+=v.lastBus[k];
        v.buffer->Release();v={};
    }
    if(fresh.pcm){
        b->AddRef();fresh.buffer=b;fresh.channel=physical;
        slot=std::move(fresh);
    }
    ReleaseSRWLockExclusive(&voiceLock);
    return hr;
}

#include "external_geometry.h"
#include "external_response.h"
#include "external_bass.h"
#include "external_openal.h"
#include "external_imports.h"

#include "mixer.h"
#include "output_worker.h"

injury::Concussion concussion;
bool explosionHooks{};
unsigned blastHits{};
struct ExplosionDamage {
    uintptr_t player{};
    float nestedLoss{};
};
ExplosionDamage* activeExplosion{}; // Accessed only on the game thread.
void __cdecl explosionDamage(const Vec& point,float radius,float visible,void* victim,void* creator,bool bomb,float damage){
    using Trigger=void(__cdecl*)(const Vec&,float,float,void*,void*,bool,float);
    const auto original=reinterpret_cast<Trigger>(0x56B790);
    auto player=[](){return reinterpret_cast<uintptr_t(__cdecl*)(int)>(0x56E210)(-1);};
    if(GetCurrentThreadId()!=gameThread.load() || !concussion.enabled || !concussion.strength || healthAudio::excluded()){
        original(point,radius,visible,victim,creator,bomb,damage);return;
    }
    ExplosionDamage event{player()};
    if(!event.player){original(point,radius,visible,victim,creator,bomb,damage);return;}
    const auto vitality=[&](){return read<float>(event.player+0x540)+read<float>(event.player+0x548);};
    const float before=vitality();
    Vec position{};reinterpret_cast<void(__cdecl*)(Vec*,int)>(0x56E010)(&position,-1);
    const float metres=magnitude(difference(position,point));
    auto* parent=activeExplosion;
    activeExplosion=&event;
    original(point,radius,visible,victim,creator,bomb,damage);
    activeExplosion=parent;
    if(player()!=event.player)return;
    const float total=std::max(0.f,before-vitality());
    if(parent && parent->player==event.player)parent->nestedLoss+=total;
    const float loss=total-event.nestedLoss;
    if(loss>0 && metres<concussion.radius){
        concussion.hit(event.player,read<DWORD>(0xB7CB84),loss,metres);
        ++blastHits;
    }
}

int option(const wchar_t* group,const wchar_t* key,int def,int high,const wchar_t* oldGroup=nullptr){
    constexpr int missing=-32768;
    int value=int(GetPrivateProfileIntW(group,key,missing,iniPath.c_str()));
    if(value==missing && oldGroup)value=int(GetPrivateProfileIntW(oldGroup,key,def,iniPath.c_str()));
    return std::clamp(value==missing?def:value,0,high);
}
void writeStatus(bool force=false){
    if(!logging.load())return;
    static DWORD last{};
    DWORD now=GetTickCount();
    if(!force && now-last<5000)return;
    last=now;
    unsigned active=0,attached=0,speechCount=0,routes=0,blocked=0,submerged=0;
    for(unsigned i=0;i<64;i++){
        if(sources[i].id<0 || now-sources[i].seen>200)continue;
        ++active;attached+=directfx::attached[i].load();
        speechCount+=speech[i].load();routes+=sources[i].route>0.f;
        blocked+=sources[i].shadow>.01f;submerged+=immersion::source[i].load()>.01f;
    }
    unsigned echoes=0,entries=0;
    AcquireSRWLockShared(&sceneLock);
    for(unsigned i=0;i<64;i++){
        if(sources[i].id<0 || now-sources[i].seen>200)continue;
        for(auto path:sceneView.response[i].paths.wall)echoes+=path.gain>0;
        entries+=sceneView.response[i].paths.entryEcho.gain>0;
    }
    ReleaseSRWLockShared(&sceneLock);
    FILE* file=_wfopen(logPath.c_str(),L"a");
    if(!file)return;
    std::fprintf(file,"t=%lu area=%d stadium=%d stadiumModel=%d acousticsActive=%d outputReady=%d outputError=%u\n",
        now,currentArea,int(stadiumActive),stadiumModel,int(enclosure.load()>=0),int(ready.load()),outputError.load());
    unsigned alSources=0, alSends=0, alBlocked=0, bassStreams=0,bassRoutes=0,alRoutes=0;
    for(const auto& source:al3d::sources)if(source.room){
        alRoutes+=source.redirected;++alSources;alSends+=source.stream!=nullptr;alBlocked+=source.appliedLow<1 || source.appliedHigh<1;
    }
    AcquireSRWLockShared(&bass3d::lock);
    for(const auto& source:bass3d::channels)if(source.handle && source.running){
        ++bassStreams;bassRoutes+=source.emitter.route>0;
    }
    ReleaseSRWLockShared(&bass3d::lock);
    std::fprintf(file,"  external imports=%u openalSources=%u openalWet=%u openalWetStarts=%u openalOccluded=%u bass3DPlaying=%u parkedRadio=%d radioLow=%.3f radioHigh=%.3f bassRoutes=%u openalRoutes=%u radioRoute=%d radioPan=%.3f\n",
        externalAudio::installed,alSources,alSends,al3d::wetStarts,alBlocked,bassStreams,int(parkedOwner!=0),directfx::parkedLow.load(),directfx::parkedHigh.load(),bassRoutes,alRoutes,int(parkedRoute.route>0),directfx::parkedPan.load());
    std::fprintf(file,"  commonMixer bassBlocks=%u openalBlocks=%u cachedOpenALSamples=%u\n",
        externalBlocks[0].load(),externalBlocks[1].load(),al3d::cachedSamples);
    std::fprintf(file,"  SDK directSimulation=%d directFactory=%d reverb=%d ambisonicsDecoder=%d HRTF=%d DopplerHook=%d radioHook=%d\n",
        int(live::started),int(directfx::ready.load() && directfx::activation!=INVALID_HANDLE_VALUE),int(sdkReverbReady.load()),
        int(fieldReady.load()),int(hrtfReady.load()),int(alternativePitch),int(radioHook));
    std::fprintf(file,"  voices active=%u SteamDirect=%u compatibility=%u speech=%u blocked=%u detours=%u wallReturns=%u entranceReturns=%u\n",
        active,attached,active-attached,speechCount,blocked,routes,echoes,entries);
    std::fprintf(file,"  effects echo=%d reverb=%d wet=%.2f decayMs=%d street=%.3f enclosure=%.3f corridor=%.3f ambisonics=%d headphones=%d\n",
        int(wallEcho.load()),int(lateReverb.load()),wet.load(),decayMs.load(),cityReturn.load(),
        enclosedAmount.load(),corridorAmount.load(),int(useField.load()),int(headphones.load()));
    std::fprintf(file,"  water enabled=%d listener=%.3f sources=%u radioFiltered=%d steamWater=%d radioChain=%d cutoffHz=%d lossDb=%d modulation=%d\n",
        int(waterEnabled),immersion::listener.load(),submerged,int(directfx::streamWet.load()),int(directfx::ready.load()),int(directfx::streamActive.load()),
        immersion::cutoff.load(),immersion::loss.load(),immersion::modulation.load());
    std::fprintf(file,"  concussion hook=%d hits=%u intensity=%.3f\n",int(explosionHooks),blastHits,concussion.value(read<DWORD>(0xB7CB84)));
    auto injury=healthAudio::snapshot();
    std::fprintf(file,"  lowHealth enabled=%d threshold=%d strength=%d amount=%.3f deathGain=%.3f bypass=%d outputMix=%d\n",
        int(healthAudio::enabled.load()),healthAudio::threshold.load(),healthAudio::strength.load(),
        injury.amount,injury.fade,int(injury.bypass),int(gameOutput::live()));
    std::fprintf(file,"  injuryMix endpointHook=%d clients=%u packets=%u steamTail=%d stemUnderruns=%u\n",
        int(gameOutput::hooked.load()),gameOutput::wrapped.load(),gameOutput::packets.load(),int(gameOutput::hasSDK.load()),gameOutput::underruns.load());
    std::fprintf(file,"  propagation materials=1 volumeSampling=1 routing=1 airAbsorption=%d directivity=1 directOcclusion=%d roomRadius=%.1f sourceRadius=%.1f fieldRadius=%d worldRange=%.2f speechRange=%.2f\n",
        int(airAbsorption.load()),int(directOcclusion),probeRadius,sourceRadius,fieldRadius.load(),rangeScale.load(),speechRangeScale.load());
    std::fprintf(file,"  recovery reserveMs=%u reduced=%d overloads=%u invalidBlocks=%u rendered=%u audible=%u rejected=%u\n",
        gameOutput::reserveMs.load(),int(reduced.load()),overloads.load(),invalidBlocks.load(),
        rendered.load(),audible.load(),rejected.load());
    constexpr const char* modes[]={"offline","game","wasapi-shared","waveOut"};
    std::fprintf(file,"  mixer output=%s rate=%d float=1 bufferMs=%u queueUnderruns=%u limitedBlocks=%u\n",
        modes[outputMode.load()],Room::rate,gameOutput::bufferMs.load(),queueUnderruns.load(),limitedBlocks.load());
    std::fclose(file);
}
void loadSettings(){
    bool wasLogging=logging.load();
    logging=option(L"General",L"Logging",0,1);
    if(logging && !wasLogging){
        logPath=iniPath.substr(0,iniPath.size()-4)+L".log";
        if(FILE* file=_wfopen(logPath.c_str(),L"w")){
            std::fputs("Rebound.SA 0.74\nStatus every 5 seconds. Counters are cumulative for this game session.\n",file);
            std::fclose(file);
        }
    }
    const wchar_t* sections[]={L"EchoEQ",L"ReverbEQ"};
    const wchar_t* bands[]={L"LowDb",L"MidDb",L"HighDb"};
    constexpr int toneDefaults[2][3]={{0,0,-6},{-6,0,0}};
    for(int b=0;b<2;b++)for(int k=0;k<3;k++){
        int db=std::clamp(int(GetPrivateProfileIntW(sections[b],bands[k],toneDefaults[b][k],iniPath.c_str())),-18,12);
        wetEq[b][k]=std::pow(10.f,db/20.f);
    }
    rangeScale=.01f*std::max(100,option(L"Spatial",L"WorldSoundRangePercent",200,300));
    speechRangeScale=.01f*std::max(25,option(L"Spatial",L"PedSpeechRangePercent",100,300));
    streetBoost=std::pow(10.f,.05f*option(L"Levels",L"StreetBoostDb",12,12,L"Reverb"));
    wet=.01f*option(L"Levels",L"WetPercent",100,150,L"Reverb");
    probeRadius=float(std::max(40,option(L"Propagation",L"RoomProbeRadius",120,200)));
    sourceRadius=float(std::max(50,option(L"Propagation",L"SourceRadius",400,600)));
    waterEnabled=option(L"Underwater",L"Enabled",1,1);
    healthAudio::enabled=option(L"LowHealth",L"Enabled",1,1);
    healthAudio::threshold=std::max(10,option(L"LowHealth",L"ThresholdPercent",15,50));
    healthAudio::strength=option(L"LowHealth",L"StrengthPercent",100,100);
    concussion.enabled=option(L"Concussion",L"Enabled",1,1);
    concussion.radius=float(std::max(1,option(L"Concussion",L"Radius",18,100)));
    concussion.fullDamage=float(std::max(1,option(L"Concussion",L"FullDamage",50,200)));
    concussion.strength=.01f*option(L"Concussion",L"StrengthPercent",100,100);
    concussion.recovery=float(std::max(1,option(L"Concussion",L"MaxDurationSeconds",8,30)));
    concussion.ringing=.01f*std::max(100,option(L"Concussion",L"RingingPercent",250,400));
    if(!concussion.enabled || !concussion.strength)concussion.clear();
    immersion::loss=option(L"Underwater",L"AttenuationDb",0,36);
    immersion::cutoff=std::max(100,option(L"Underwater",L"CutoffHz",420,3000));
    immersion::modulation=option(L"Underwater",L"ModulationPercent",12,35);
    echoStretch=std::max(25,option(L"Echo",L"StretchPercent",100,300));
    echoDelayMs=option(L"Echo",L"DelayMs",0,250);
    preDelayMs=option(L"Reverb",L"PreDelayMs",0,250);
    decayPercent=std::max(25,option(L"Reverb",L"DecayPercent",100,250));
    lowDecayPercent=std::max(50,option(L"Reverb",L"LowDecayPercent",100,200));
    highDecayPercent=std::max(50,option(L"Reverb",L"HighDecayPercent",100,200));
    tunnelBoostDb=option(L"Levels",L"TunnelBoostDb",12,18,L"Reverb");
    quietFloorGain=std::pow(10.f,-.05f*option(L"Levels",L"QuietContrastDb",18,48,L"Reverb"));
    farGainDb=option(L"Levels",L"DistantBoostDb",24,24,L"Reverb");
    speechMix=.01f*option(L"Levels",L"SpeechWetPercent",35,100,L"Reverb");
    interiors=option(L"General",L"Interiors",0,1,L"Reverb");

    wallEcho=option(L"Effects",L"Echo",option(L"Propagation",L"WallEcho",1,1),1);
    lateReverb=option(L"Effects",L"Reverb",1,1);

    gameOutput::bufferMs=std::max(16,option(L"Audio",L"BufferMs",32,96));
    airAbsorption=option(L"Propagation",L"AirAbsorption",1,1);
    directOcclusion=option(L"Propagation",L"DirectOcclusion",1,1);

    headphones=option(L"Spatial",L"Headphones",1,1);

    fieldRadius=std::max(25,option(L"Spatial",L"AmbisonicsRadius",240,600));
    useField=option(L"Spatial",L"Ambisonics",1,1);
    reloadKey=std::max(1,option(L"Controls",L"ReloadKey",119,254));
    writeStatus(true);
}
injury::Life life;
bool wasDead{};
DoorMotions doorMotion;
bool warmBanks{};
constexpr int collisionBank=39,doorBank=51,collisionSlot=2,doorSlot=31;
bool bankReady(int bank,int slot){
    return reinterpret_cast<bool(__thiscall*)(uintptr_t,int,int)>(0x4D88C0)(hardware,bank,slot);
}
void requestBank(int bank,int slot){
    reinterpret_cast<void(__thiscall*)(uintptr_t,int,int)>(0x4D88A0)(hardware,bank,slot);
}
void serviceDoor(int area,DWORD tick){
    doorMotion.service(area,tick,[]{return bankReady(doorBank,doorSlot);},[](Vec position){
        // Use the native bank, variation, position and distance curve.
        using PlayDoor=void(__thiscall*)(uintptr_t,short,unsigned,const Vec&,float,float);
        reinterpret_cast<PlayDoor>(0x4DC6D0)(0xB6BC90+0x1F50,1,entryExitDoor,position,0.f,1.f);
    });
}
void __fastcall entryDoorMovement(uintptr_t audio,void*,unsigned event,uintptr_t leaf){
    if(audio!=0xB6BC90+0x1F50 || event!=entryExitDoor || !leaf){
        if(leaf)reinterpret_cast<void(__thiscall*)(uintptr_t,unsigned,uintptr_t)>(0x4DC9F0)(audio,event,leaf);
        return;
    }
    uintptr_t matrix=read<uintptr_t>(leaf+0x14);
    Vec position=read<Vec>(matrix?matrix+0x30:leaf+4);
    const int area=read<int>(0xB72914);
    const DWORD tick=read<DWORD>(0xB7CB84);
    Vec player{};
    if(playerPed)reinterpret_cast<void(__cdecl*)(Vec*,int)>(0x56E010)(&player,-1);
    bool nearby=playerPed && magnitude(difference(position,player))<8.f;
    if(doorMotion.movement(leaf,area,position,nearby,tick) && !bankReady(doorBank,doorSlot)){
        if(read<BYTE>(hardware+1))warmBanks=true;
        else requestBank(doorBank,doorSlot);
    }
    serviceDoor(area,tick);
}

void __fastcall restartSoundEffects(uintptr_t engine,void*){
    // CGame::InitialiseWhenRestarting calls this after the save has loaded and
    // before AudioEngine.Restart. Pause/resume never enters this call site.
    enclosure=-1;playerPed=0;earValid=false;changingSeat=false;
    reinterpret_cast<void(__thiscall*)(uintptr_t)>(0x507C30)(engine);
    immersion::listener=0;life={};wasDead=false;concussion.clear();
    healthAudio::stateWord=0;++healthAudio::stateVersion;
    doorMotion={};trailCount=0;roofWeight=listenerSurface=listenerCeiling=0;
    std::fill_n(neighbours,32,NearbySpace{});
    std::fill_n(panels,16,DoorPanel{});
    const int channelCount=std::min(64,int(read<unsigned short>(hardware+0x8e)));
    AcquireSRWLockExclusive(&voiceLock);
    for(int i=0;i<64;++i){
        auto& v=voices[i];
        if(v.buffer){v.buffer->Release();v={};}
        sources[i]={};losses[i]=0;
        airDistance[i]=wallEq[i]=emissionDb[i]=0;
        spatialVoice[i]=0;engineVoice[i]=ambientVoice[i]=speech[i]=healthAudio::cjVoice[i]=false;
        waterSources[i]={};immersion::source[i]=0.f;immersion::drowning[i]=false;
        directfx::controls[i].neutral();
    }
    retiredField={};retiredBus={};
    ++sceneGeneration;
    ReleaseSRWLockExclusive(&voiceLock);
    parkedRadio(false,0);bass3d::tick(false,GetTickCount());al3d::tick(false,GetTickCount());
    AcquireSRWLockExclusive(&sceneLock);sceneView=SceneView{};ReleaseSRWLockExclusive(&sceneLock);
    // Attachment flags describe a real buffer and are replaced on allocation.
    for(int i=0;i<64;++i){
        if(!waterCopies[i].active())continue;
        auto channel=i<channelCount?read<uintptr_t>(hardware+0xE64+4*i):0;
        if(channel && channel!=read<uintptr_t>(hardware+0xE10))
            waterCopies[i].restore(read<IDirectSoundBuffer*>(channel+8),read<uintptr_t>(channel+0x84));
        else waterCopies[i].forget();
    }
    warmBanks=true;
}
void updateAcoustics() {
    if(gameThread.load()!=GetCurrentThreadId())gameThread=GetCurrentThreadId();
    DWORD now=GetTickCount();
    externalAudio::scan(now);
    static bool reloadHeld=false;
    DWORD pid=0;
    if(GetAsyncKeyState(reloadKey)&0x8000)GetWindowThreadProcessId(GetForegroundWindow(),&pid);
    bool pressed=pid && pid==GetCurrentProcessId();
    if(pressed && !reloadHeld)loadSettings();
    reloadHeld=pressed;
    static bool started=false;
    static bool triedDirect=false;
    if(!triedDirect){
        triedDirect=true;
        const auto directory=pluginDirectory();
        directfx::start(directory);
        live::started=live::start(directory+L"phonon.dll");
    }
    if (!started) {
        HANDLE h=CreateThread(nullptr,0,worker,nullptr,0,nullptr);
        if (h) {CloseHandle(h);started=true;}
    }
    lastFrame=now;static DWORD last=now-100;
    bool paused=read<BYTE>(0xBA67A4)||read<BYTE>(0xB7CB48)||read<BYTE>(0xB7CB49);
    auto ped=paused?uintptr_t{}:reinterpret_cast<uintptr_t(__cdecl*)(int)>(0x56E210)(-1);

    unsigned playerIndex=read<BYTE>(0xB7CD74);
    bool wasted=playerIndex<2 && read<BYTE>(0xB7CD98+0x190*playerIndex+0xdc)==1;
    float screenAlpha=read<float>(0xB6F028+0xbfc);
    float sfx=read<float>(hardware+0x414)*read<float>(hardware+0x41c);
    healthAudio::master=std::isfinite(sfx)?std::clamp(sfx,0.f,1.f):0.f;
    const bool excluded=paused || healthAudio::excluded();
    const float hp=ped?read<float>(ped+0x540):0.f;

    if(!paused){
        if((ped && concussion.owner!=ped) || (wasDead && ped && hp>0 && !wasted) || excluded)concussion.clear();
        wasDead=wasted || (ped && hp<=0);
    }
    const float impact=concussion.enabled?concussion.value(read<DWORD>(0xB7CB84)):0.f;
    const bool low=healthAudio::enabled.load() && healthAudio::strength.load()>0;
    auto state=life.update(ped!=0,hp,ped?read<float>(ped+0x544):0.f,wasted,screenAlpha,
        healthAudio::threshold,low?healthAudio::strength.load():100,low || impact>0,excluded);
    if(!low)state.amount=0;
    healthAudio::publish(concussion.mix(state,impact));
    float targetWater=0;
    if(waterEnabled && ped){
        targetWater=read<float>(0xC8132C)>=.5f?1.f:0.f;
        auto vehicle=reinterpret_cast<uintptr_t(__cdecl*)(int,bool)>(0x56E0D0)(-1,false);
        if(vehicle && (read<BYTE>(vehicle+0x41)&1)){
            Vec seat{};reinterpret_cast<void(__cdecl*)(Vec*,int)>(0x56E010)(&seat,-1);
            seat.z+=.45f;targetWater=std::max(targetWater,depthAt(seat));
        }
    }
    playerPed=ped;
    immersion::listener=targetWater;
    refreshStaticWater();
    currentArea=read<int>(0xB72914);
    if(!paused && ped){
        // The loader discards bank requests while effects loading is disabled.
        // Wait for the first gameplay frame that can actually enqueue them.
        if(warmBanks && !read<BYTE>(hardware+1)){
            if(!bankReady(collisionBank,collisionSlot))requestBank(collisionBank,collisionSlot);
            if(!bankReady(doorBank,doorSlot))requestBank(doorBank,doorSlot);
            warmBanks=false;
        }
        serviceDoor(currentArea,read<DWORD>(0xB7CB84));
    }
    stadiumActive=ped && inStadium(currentArea,now);
    if ((!interiors && currentArea!=0 && !stadiumActive) || !ped) {
        enclosure=-1;earValid=false;last=now-100;
        parkedRadio(false,now);bass3d::tick(false,now);al3d::tick(false,now);writeStatus();return;
    }
    if(alternativePitch)updateEar();
    if (enclosure.load()<0 || now-last>=100) {
        last=now;enclosure=measure();
    }
    {
        constexpr uintptr_t camera=0xB6F028+0x974;
        Vec right=unit(read<Vec>(camera)),ahead=unit(read<Vec>(camera+16)),up=unit(read<Vec>(camera+32));
        if(magnitude(right)>.99f && magnitude(ahead)>.99f && magnitude(up)>.99f){
            AcquireSRWLockExclusive(&sceneLock);
            sceneView.camera={audioVector(right),audioVector(up),audioVector(ahead),{}};
            ReleaseSRWLockExclusive(&sceneLock);
        }
    }
    bool acoustic=enclosure.load()>=0;
    if(acoustic)updateSources(now);
    parkedRadio(acoustic,now);bass3d::tick(acoustic,now);al3d::tick(acoustic,now);
    writeStatus();
}
void __fastcall serviceAudio(void* engine,void*) {
    updateAcoustics();
    nextAudioService(engine);
}
bool matches(uintptr_t addr,const char* sig,size_t size) {
    MEMORY_BASIC_INFORMATION m{};
    auto p=reinterpret_cast<void*>(addr);
    return VirtualQuery(p,&m,sizeof(m)) && m.State==MEM_COMMIT && !(m.Protect&(PAGE_NOACCESS|PAGE_GUARD))
        && !memcmp(p,sig,size);
}
using GameDeviceCreate=HRESULT(WINAPI*)(LPCGUID,IDirectSound**,IUnknown*);
HRESULT WINAPI createGameDevice(LPCGUID device,IDirectSound** out,IUnknown* outer){
    gameOutput::arm(pluginDirectory()+L"phonon.dll");
    gameOutput::opening=GetCurrentThreadId();
    auto original=read<GameDeviceCreate>(0x85801c);
    HRESULT h=original(device,out,outer);
    gameOutput::opening=0;
    return h;
}
void install(HMODULE mod) {
    constexpr uintptr_t audio=0x4f10af, tick=0x53e98b;
    constexpr uintptr_t createSite=0x4F0DB6;
    if(uintptr_t(GetModuleHandleW(nullptr))!=0x400000 || !matches(tick,"\xe8",1) ||
       !matches(tick+5,"\x8b\x15\x38\x70\xc1\x00\x52",7))return;
    const bool nativePlay=matches(audio,"\x6a\x00\x6a\x00\x50\xff\x51\x30",8);
    const bool nativeCreate=matches(createSite,"\x8b\x08\x50\xff\x51\x0c",6);
    if(!nativePlay && !nativeCreate)return;
    // The audio service can already have a compatible wrapper. Validate the
    // resolved call target, independent of hooks on the preceding game tick.
    const auto serviceTarget=tick+5+read<int32_t>(tick+1);
    MEMORY_BASIC_INFORMATION target{};
    if(!VirtualQuery(reinterpret_cast<const void*>(serviceTarget),&target,sizeof(target)) ||
       target.State!=MEM_COMMIT || (target.Protect&PAGE_GUARD) ||
       !(target.Protect&(PAGE_EXECUTE|PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY)))
        return;
    // A replacement at one call site must not disable unrelated processing.
    // Leave foreign instructions and destinations exactly as they are.
    auto nativeCall=[](uintptr_t site,uintptr_t callee){
        return matches(site,"\xe8",1) && site+5+read<int32_t>(site+1)==callee;
    };
    wchar_t path[MAX_PATH];DWORD n=GetModuleFileNameW(mod,path,MAX_PATH);
    if (!n || n>=MAX_PATH || n<4) return;
    wcscpy(path+n-4,L".ini");
    iniPath=path;
    if(!option(L"General",L"Enabled",1,1,L"Reverb"))return;
    loadSettings();

    nextAudioService=reinterpret_cast<AudioService>(serviceTarget);
    auto a=reinterpret_cast<BYTE*>(audio),t=reinterpret_cast<BYTE*>(tick);
    DWORD oldA{},oldT,tmp,oldV;
    auto volumePage=reinterpret_cast<void*>(volumeCalls[0]);
    if(nativePlay && !VirtualProtect(a,8,PAGE_EXECUTE_READWRITE,&oldA))return;
    if (!VirtualProtect(volumePage,0x600,PAGE_EXECUTE_READWRITE,&oldV)) {if(nativePlay)VirtualProtect(a,8,oldA,&tmp);return;}
    if (VirtualProtect(t,5,PAGE_EXECUTE_READWRITE,&oldT)) {
        HMODULE pinned;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                               reinterpret_cast<LPCWSTR>(mod),&pinned)) {
            // Both original CALLs share one executable page. Install them together.
            constexpr uintptr_t first=0x7374DA, delayed=0x7376A4;
            if(matches(first,"\xe8\xb1\x42\xe3\xff\x83\xc4\x1c",8) &&
               matches(delayed,"\xe8\xe7\x40\xe3\xff\x83\xc4\x1c",8)){
                auto* page=reinterpret_cast<void*>(first);
                DWORD saved{};
                if(VirtualProtect(page,delayed+5-first,PAGE_EXECUTE_READWRITE,&saved)){
                    for(uintptr_t site:{first,delayed}){
                        uint32_t offset=uintptr_t(explosionDamage)-(site+5);
                        memcpy(reinterpret_cast<void*>(site+1),&offset,4);
                    }
                    FlushInstructionCache(GetCurrentProcess(),page,delayed+5-first);
                    VirtualProtect(page,delayed+5-first,saved,&tmp);explosionHooks=true;
                }
            }
            auto replaceCall=[&](uintptr_t site,uintptr_t target){
                DWORD protection;
                auto* instruction=reinterpret_cast<BYTE*>(site);
                if(!VirtualProtect(instruction,5,PAGE_EXECUTE_READWRITE,&protection))return;
                uint32_t rel=target-(site+5);
                memcpy(instruction+1,&rel,4);
                FlushInstructionCache(GetCurrentProcess(),instruction,5);
                VirtualProtect(instruction,5,protection,&tmp);
            };
            // Independent optional fixes, restricted to verified native layouts.
            transitionLayout=matches(0x440F79,"\x8b\x0d\xd4\xa7\x96\x00",6);
            if(matches(0x53C78E,"\xe8\x9d\xb4\xfc\xff\xb9\x90\xbc\xb6\x00",10) &&
               matches(0x4DA050,"\x6a\x02\x6a\x27",4) && matches(0x4DC6F9,"\x6a\x1f\x6a\x33",4))
                replaceCall(0x53C78E,uintptr_t(restartSoundEffects));
            if(matches(0x506F5A,"\x81\xc1\x50\x1f\x00\x00\xe8\x8b\x5a\xfd\xff",11) &&
               matches(0x4DCA48,"\x6a\x01\x8b\xce\xe8\x7f\xfc\xff\xff",9) &&
               matches(0x4DC6F9,"\x6a\x1f\x6a\x33",4))
                replaceCall(0x506F60,uintptr_t(entryDoorMovement));
            constexpr uintptr_t audioCreate=0x4d99f0;
            if(matches(audioCreate,"\xff\x15\x1c\x80\x85\x00\x85\xc0",8)){
                DWORD protection;auto* site=reinterpret_cast<BYTE*>(audioCreate);
                if(VirtualProtect(site,6,PAGE_EXECUTE_READWRITE,&protection)){
                    uint32_t rel=uintptr_t(createGameDevice)-(audioCreate+5);
                    site[0]=0xe8;memcpy(site+1,&rel,4);site[5]=0x90;
                    FlushInstructionCache(GetCurrentProcess(),site,6);
                    VirtualProtect(site,6,protection,&tmp);
                }
            }
            constexpr uintptr_t volumeSite=0x4f041a;
            if(matches(volumeSite,"\xe8\xf1\xf5\xff\xff",5) && matches(0x4efa5c,"\xd8\x76\x18",3)){
                DWORD old;
                auto operand=reinterpret_cast<void*>(volumeSite+1);
                if(VirtualProtect(operand,4,PAGE_EXECUTE_READWRITE,&old)){
                    uint32_t offset=uintptr_t(calculateWorldVolume)-volumeSite-5;
                    memcpy(operand,&offset,4);
                    FlushInstructionCache(GetCurrentProcess(),operand,4);
                    VirtualProtect(operand,4,old,&tmp);
                }
            }
            waterGeometry=matches(0x6eb690,"\x8b\x54\x24\x0c",4);
            constexpr uintptr_t streamCreate=0x4f238f;
            if(matches(streamCreate,"\x8b\x08\x50\xff\x51\x0c\x85\xc0",8)){
                DWORD protection;
                auto site=reinterpret_cast<BYTE*>(streamCreate);
                if(VirtualProtect(site,6,PAGE_EXECUTE_READWRITE,&protection)){
                    uint32_t rel=uintptr_t(createStreamBuffer)-(streamCreate+6);
                    site[0]=0x50;site[1]=0xe8;std::memcpy(site+2,&rel,4);
                    FlushInstructionCache(GetCurrentProcess(),site,6);
                    VirtualProtect(site,6,protection,&protection);radioHook=true;
                }
            }
            bool compatible=true;
            for(auto site:doorCalls)compatible &= matches(site,"\xe8",1) && site+5+read<int32_t>(site+1)==0x449ff0;
            DWORD oldDoor;
            auto doorPage=reinterpret_cast<void*>(doorCalls[0]);
            constexpr size_t span=doorCalls[3]+5-doorCalls[0];
            if(compatible && VirtualProtect(doorPage,span,PAGE_EXECUTE_READWRITE,&oldDoor)){
                for(auto site:doorCalls){
                    uint32_t displacement=uintptr_t(findPanels)-(site+5);
                    memcpy(reinterpret_cast<void*>(site+1),&displacement,4);
                }
                FlushInstructionCache(GetCurrentProcess(),doorPage,span);
                VirtualProtect(doorPage,span,oldDoor,&tmp);
            }
            {
                constexpr uintptr_t calls[]={0x4ef42d,0x4f06db,0x4f0936,0x4f09dd};
                void (*wrappers[])()={pitchESI,pitchEDI,pitchOffset,pitchOffset};
                bool original=true;
                for(auto site:calls)original &= matches(site,"\xe8",1) && site+5+read<int32_t>(site+1)==0x4d7e40;
                // Preserve protection per site, including the installer's outer page protection.
                DWORD previous[4]{};int writable=0;
                if(original)for(;writable<4;writable++){
                    if(!VirtualProtect(reinterpret_cast<void*>(calls[writable]),5,PAGE_EXECUTE_READWRITE,&previous[writable]))break;
                }
                if(writable==4){
                    for(int i=0;i<4;i++){
                        uint32_t rel=uintptr_t(wrappers[i])-calls[i]-5;
                        memcpy(reinterpret_cast<void*>(calls[i]+1),&rel,4);
                        FlushInstructionCache(GetCurrentProcess(),reinterpret_cast<void*>(calls[i]),5);
                    }
                    alternativePitch=true;
                }
                while(writable>0){--writable;VirtualProtect(reinterpret_cast<void*>(calls[writable]),5,previous[writable],&tmp);}
            }
            BYTE patch[]={0x56,0x50,0xe8,0,0,0,0,0x90};
            uint32_t disp=uintptr_t(play)-(audio+7);
            if(nativePlay){memcpy(patch+3,&disp,4);memcpy(a,patch,8);}
            disp=uintptr_t(serviceAudio)-(tick+5);memcpy(t+1,&disp,4);
            for(uintptr_t site:volumeCalls)if(nativeCall(site,0x4D8870)){
                disp=uintptr_t(sourceVolume)-(site+5);
                memcpy(reinterpret_cast<void*>(site+1),&disp,4);
            }
            for(uintptr_t site:positionCalls)if(nativeCall(site,0x4D8920)){
                disp=uintptr_t(sourcePosition)-(site+5);
                memcpy(reinterpret_cast<void*>(site+1),&disp,4);
            }
            if(nativeCreate){
                BYTE code[]={0x50,0xe8,0,0,0,0};
                disp=uintptr_t(createSpatial)-(createSite+6);
                memcpy(code+2,&disp,4);memcpy(reinterpret_cast<void*>(createSite),code,sizeof(code));
            }
            FlushInstructionCache(GetCurrentProcess(),volumePage,0x600);
            FlushInstructionCache(GetCurrentProcess(),a,8);FlushInstructionCache(GetCurrentProcess(),t,5);
        }
        VirtualProtect(t,5,oldT,&tmp);
    }
    VirtualProtect(volumePage,0x600,oldV,&tmp);
    if(nativePlay)VirtualProtect(a,8,oldA,&tmp);
}
}
BOOL WINAPI DllMain(HMODULE mod,DWORD reason,LPVOID) {
    if(reason==DLL_PROCESS_ATTACH) install(mod);
    return TRUE;
}
