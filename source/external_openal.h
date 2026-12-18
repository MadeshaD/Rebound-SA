namespace al3d {
void* (__cdecl *context)();
void* (__cdecl *device)(void*);
char (__cdecl *isSource)(unsigned), (__cdecl *isFilter)(unsigned);
void (__cdecl *getFilterI)(unsigned,int,int*), (__cdecl *getFilterF)(unsigned,int,float*);
void (__cdecl *getBufferI)(unsigned,int,int*);
char (__cdecl *extension)(void*,const char*);
void (__cdecl *gen)(int,unsigned*), (__cdecl *remove)(int,const unsigned*);
void (__cdecl *play)(unsigned), (__cdecl *sourceI)(unsigned,int,int);
void (__cdecl *getI)(unsigned,int,int*), (__cdecl *get3F)(unsigned,int,float*,float*,float*);
void (__cdecl *genFilters)(int,unsigned*), (__cdecl *filterI)(unsigned,int,int), (__cdecl *filterF)(unsigned,int,float);
void (__cdecl *destroy)(void*);
void (__cdecl *getF)(unsigned,int,float*), (__cdecl *getListenerF)(int,float*);
int (__cdecl *getInteger)(int);
void (__cdecl *bufferData)(unsigned,int,const void*,int,int);
void (__cdecl *deleteBuffers)(int,const unsigned*);
void (__cdecl *queueBuffers)(unsigned,int,const unsigned*);
void (__cdecl *unqueueBuffers)(unsigned,int,unsigned*);
void (__cdecl *stop)(unsigned),(__cdecl *pauseSource)(unsigned),(__cdecl *rewindSource)(unsigned);
constexpr unsigned queueLimit=64;
struct Playback;
struct RoomState {void* ctx{};unsigned scratchFilter{};};
RoomState rooms[8];
void (__cdecl *setFV)(unsigned,int,const float*);
void (__cdecl *set3F)(unsigned,int,float,float,float);
struct Source {
    Source(){} // Initialize the pool at load time instead of storing 256 copies in the ASI.
    ::Source emitter{};
    Response response{};
    Playback* stream{};
    unsigned queue[queueLimit]{},length{};
    bool overflow{},dirty{},playing{},restart{};
    int onset=-1;
    Vec world{},applied{};
    bool redirected{};
    float appliedLow=1,appliedHigh=1;
    RoomState* room{};
    unsigned id{};
    bool hostFilter{};
    float baseGain=1,baseHigh=1;
    bool lowPass{};
    DWORD checked{};
};
Source sources[256];
bool mainThread(){return GetCurrentThreadId()==gameThread.load();}
RoomState* current(bool create){
    void* ctx=context();
    if(!ctx)return nullptr;
    RoomState* empty=nullptr;
    for(auto& r:rooms){
        if(r.ctx==ctx)return &r;
        if(!r.ctx && !empty)empty=&r;
    }
    if(!create || !empty)return nullptr;
    auto& r=*empty;
    r.ctx=ctx;
    auto dev=device(ctx);
    if(!dev || !genFilters || !extension(dev,"ALC_EXT_EFX"))return &r;
    genFilters(1,&r.scratchFilter);
    if(r.scratchFilter)filterI(r.scratchFilter,0x8001,1);
    return &r;
}
Source* find(RoomState* r,unsigned id){
    if(!r || !id)return nullptr;
    for(auto& s:sources)if(s.room==r && s.id==id)return &s;
    return nullptr;
}
#include "al_playback.h"
void clear(Source& s){silence(s);s={};}
void __cdecl generated(int count,unsigned* ids){
    gen(count,ids);
    if(!mainThread() || !ids || count<=0)return;
    auto r=current(true);
    if(!r)return;
    for(int i=0;i<count;i++){
        if(!ids[i])continue;
        if(auto old=find(r,ids[i]))clear(*old);
        for(auto& s:sources)if(!s.room){s={};s.room=r;s.id=ids[i];break;}
    }
}
void __cdecl deleted(int count,const unsigned* ids){
    if(mainThread() && ids){
        auto r=current(false);
        for(int i=0;i<count;i++)if(auto s=find(r,ids[i]))clear(*s);
    }
    remove(count,ids);
}
void __cdecl destroyed(void* ctx){
    if(mainThread() && ctx){
        for(auto& r:rooms)if(r.ctx==ctx){
            for(auto& s:sources)if(s.room==&r)clear(s);
            r={};break;
        }
        Guard guard;
        for(auto& c:clips)if(c.ctx==ctx)forget(c);
    }
    destroy(ctx);
}
void __cdecl positioned(unsigned id,int param,float x,float y,float z){
    if(param==0x1004 && mainThread())if(auto s=find(current(false),id)){
        s->world={x,y,z};
        if(s->redirected){
            s->applied=routedPosition(s->world,s->emitter);
            set3F(id,param,s->applied.x,s->applied.y,s->applied.z);return;
        }
    }
    set3F(id,param,x,y,z);
}
void __cdecl positionedVector(unsigned id,int param,const float* values){
    if(param==0x1004 && values)positioned(id,param,values[0],values[1],values[2]);
    else setFV(id,param,values);
}
void __cdecl assigned(unsigned id,int param,int value){
    sourceI(id,param,value);
    if(!mainThread())return;
    if(param==0x1009 || param==0x202 || (param>=0x1024 && param<=0x1026)){
        if(auto s=find(current(false),id)){
            if(param==0x1009){s->length=0;s->overflow=false;}
            silence(*s);s->onset=-1;s->dirty=true;s->checked=0;
        }
    }
    if(param==0x20005 && genFilters)if(auto s=find(current(false),id)){
        s->hostFilter=value!=0;s->checked=0;s->appliedLow=s->appliedHigh=1;
        s->lowPass=false;s->baseGain=s->baseHigh=1.f;
        if(value && isFilter(unsigned(value))){
            int type=0;getFilterI(unsigned(value),0x8001,&type);
            if(type==1){
                s->lowPass=true;
                getFilterF(unsigned(value),1,&s->baseGain);
                getFilterF(unsigned(value),2,&s->baseHigh);
            }
        }
    }
}
bool enabled{};
void update(Source& s,bool running,DWORD now,bool probe){
    int relative=0,buffer=0;
    if(running)getI(s.id,0x202,&relative);
    bool spatial=enabled && running && !relative;
    if(spatial){
        if(!s.length && !s.overflow)getI(s.id,0x1009,&buffer);
        unsigned first=buffer?unsigned(buffer):s.length?s.queue[0]:0;
        int channels=0;
        if(first)getBufferI(first,0x2003,&channels);
        spatial=channels==1;
    }
    if(spatial && (probe || !s.playing)){
        Vec p{};get3F(s.id,0x1004,&p.x,&p.y,&p.z);
        if(!s.redirected || p.x!=s.applied.x || p.y!=s.applied.y || p.z!=s.applied.z)s.world=p;
        spatial=std::isfinite(s.world.x+s.world.y+s.world.z);
        if(spatial)s.response=externalResponse(s.emitter,s.world,now);
    }
    if(!spatial){s.emitter={};s.response={};silence(s);}
    if(s.emitter.route>0 || s.redirected){
        s.applied=routedPosition(s.world,s.emitter);
        set3F(s.id,0x1004,s.applied.x,s.applied.y,s.applied.z);
        s.redirected=s.emitter.route>0;
    }
    // EFX only exposes a low-pass on the direct path. Map the measured
    // bands to that filter. No auxiliary slot or reverb is created.
    float low=s.response.gain(0),high=s.response.gain(2);
    if(airAbsorption && spatial && s.room->scratchFilter){
        float db=-.11512925f*std::min(s.response.metres,2000.f);
        low*=std::exp(db*airDbPerMetre[0]);high*=std::exp(db*airDbPerMetre[3]);
    }
    if((!s.hostFilter || s.lowPass) && s.room->scratchFilter &&
       (low!=s.appliedLow || high!=s.appliedHigh)){
        bool filtered=low!=1 || high!=1;
        unsigned filter=0;
        if(filtered || s.lowPass){
            filter=s.room->scratchFilter;
            filterF(filter,1,s.baseGain*low);
            filterF(filter,2,s.baseHigh*std::clamp(high/std::max(.0001f,low),0.f,1.f));
        }
        sourceI(s.id,0x20005,int(filter));
        s.appliedLow=low;s.appliedHigh=high;
    }
    if(spatial)publish(s,unsigned(buffer),s.restart);
    s.playing=running;s.restart=s.dirty=false;s.onset=-1;
    if(probe || !spatial)s.checked=now;
}
void __cdecl played(unsigned id){
    play(id);
    if(mainThread())if(auto r=current(true)){
        auto s=find(r,id);
        // Existing sources may have an unobserved host filter. Never replace it.
        if(!s && id && isSource(id))for(auto& entry:sources)if(!entry.room){
            s=&entry;s->room=r;s->id=id;s->hostFilter=true;break;
        }
        if(s){
            // Preserve a short attack between alSourcePlay and the next game tick.
            getI(id,0x1025,&s->onset);
            s->dirty=s->restart=true;s->checked=0;
        }
    }
}
void end(unsigned id){
    if(mainThread())if(auto s=find(current(false),id)){
        silence(*s);s->onset=-1;s->playing=false;s->dirty=true;s->checked=0;
    }
}
void __cdecl stopped(unsigned id){stop(id);end(id);}
void __cdecl paused(unsigned id){pauseSource(id);end(id);}
void __cdecl rewound(unsigned id){rewindSource(id);end(id);}
void tick(bool active,DWORD now){
    if(!context)return;
    bool resumed=active && !enabled;
    enabled=active;
    auto r=current(false);
    // Only the owning context can tell us whether the source is still playing.
    // Drop orphaned returns instead of looping cached samples indefinitely.
    static DWORD lastSweep{};
    if(liveStreams && (!active || now-lastSweep>=250)){
        lastSweep=now;
        for(auto& s:sources)if(s.stream && (!active || (s.room!=r && now-s.checked>750))){
            silence(s);s.checked=0;
        }
    }
    if(!r)return;
    if(resumed)for(auto& s:sources)if(s.room==r)s.checked=0;
    static unsigned cursor{};
    unsigned probes=0,polls=0;
    for(unsigned j=0;j<std::size(sources);++j){
        auto& s=sources[cursor++%std::size(sources)];
        if(s.room!=r)continue;
        if(!active && !s.playing && !s.redirected && !s.dirty)continue;
        bool probe=!s.checked || now-s.checked>=100;
        if(active && !s.dirty && (!probe || (!s.playing && polls++>=2)))continue;
        if(active && probe && probes>=2)break;
        if(!isSource(s.id)){clear(s);continue;}
        int state=0;
        if(active)getI(s.id,0x1010,&state);
        bool running=state==0x1012;
        if(probe && running)++probes;
        update(s,running,now,probe);
    }
}
}
