// New OpenAL sources start with empty EFX sends. Reserve the last send only
// until the application writes to it. Never replace an application's filter.
namespace al3d {
void* (__cdecl *context)();
void* (__cdecl *device)(void*);
char (__cdecl *isSource)(unsigned), (__cdecl *isFilter)(unsigned);
void (__cdecl *getFilterI)(unsigned,int,int*), (__cdecl *getFilterF)(unsigned,int,float*);
void (__cdecl *getBufferI)(unsigned,int,int*);
char (__cdecl *extension)(void*,const char*);
void (__cdecl *deviceInt)(void*,int,int,int*);
void (__cdecl *gen)(int,unsigned*), (__cdecl *remove)(int,const unsigned*);
void (__cdecl *play)(unsigned), (__cdecl *sourceI)(unsigned,int,int);
void (__cdecl *source3I)(unsigned,int,int,int,int);
void (__cdecl *getI)(unsigned,int,int*), (__cdecl *get3F)(unsigned,int,float*,float*,float*);
void (__cdecl *genSlots)(int,unsigned*), (__cdecl *genEffects)(int,unsigned*);
void (__cdecl *slotI)(unsigned,int,int), (__cdecl *slotF)(unsigned,int,float);
void (__cdecl *effectI)(unsigned,int,int), (__cdecl *effectF)(unsigned,int,float);
void (__cdecl *genFilters)(int,unsigned*), (__cdecl *filterI)(unsigned,int,int), (__cdecl *filterF)(unsigned,int,float);
void (__cdecl *destroy)(void*);
struct RoomState {
    void* ctx{};
    unsigned slot{},effect{},scratchFilter{};
    int send=-1;
    DWORD updated{};
    int decay=-1,earlyDelay=-1,lateDelay=-1,mode=-1;
    float gain=-1;
};
RoomState rooms[8];
void (__cdecl *setFV)(unsigned,int,const float*);
void (__cdecl *set3F)(unsigned,int,float,float,float);
struct Source {
    RouteState route{};
    Vec world{},applied{};
    bool redirected{};
    float appliedLow=1,appliedHigh=1;
    RoomState* room{};
    unsigned id{};
    bool hostFilter{},hostSend{},attached{};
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
    if(!dev || !extension(dev,"ALC_EXT_EFX"))return &r;
    int maxSends=0;deviceInt(dev,0x20003,1,&maxSends);
    if(maxSends>=2){
        genSlots(1,&r.slot);genEffects(1,&r.effect);
        if(r.slot && r.effect){
            r.send=maxSends-1;effectI(r.effect,0x8001,1);
            slotF(r.slot,2,0);
        }
    }
    genFilters(1,&r.scratchFilter);
    if(r.scratchFilter)filterI(r.scratchFilter,0x8001,1);
    return &r;
}
Source* find(RoomState* r,unsigned id){
    if(!r || !id)return nullptr;
    for(auto& s:sources)if(s.room==r && s.id==id)return &s;
    return nullptr;
}
void __cdecl generated(int count,unsigned* ids){
    gen(count,ids);
    if(!mainThread() || !ids || count<=0)return;
    auto r=current(true);
    if(!r)return;
    for(int i=0;i<count;i++){
        if(!ids[i])continue;
        for(auto& s:sources)if(!s.room){s={};s.room=r;s.id=ids[i];break;}
    }
}
void __cdecl deleted(int count,const unsigned* ids){
    if(mainThread() && ids){
        auto r=current(false);
        for(int i=0;i<count;i++)if(auto s=find(r,ids[i]))*s={};
    }
    remove(count,ids);
}
void __cdecl destroyed(void* ctx){
    if(mainThread())for(auto& r:rooms)if(r.ctx==ctx){
        for(auto& s:sources)if(s.room==&r)s={};
        r={};break;
    }
    destroy(ctx);
}
void __cdecl positioned(unsigned id,int param,float x,float y,float z){
    if(param==0x1004 && mainThread())if(auto s=find(current(false),id)){
        s->world={x,y,z};
        if(s->redirected){
            s->applied=routedPosition(s->world,s->route);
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
    if(mainThread() && param==0x20005)if(auto s=find(current(false),id)){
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
void __cdecl sendAssigned(unsigned id,int param,int slot,int index,int filter){
    source3I(id,param,slot,index,filter);
    if(mainThread() && param==0x20006)if(auto s=find(current(false),id)){
        if(index==s->room->send){s->hostSend=true;s->attached=false;}
    }
}
bool enabled{};
unsigned wetStarts{};
void roomSettings(RoomState& r,DWORD now){
    if(r.send<0)return;
    if(r.updated && now-r.updated<75)return;
    r.updated=now;
    int mode=int(wallEcho.load())+2*int(lateReverb.load());
    int decay=std::clamp(decayMs.load()*decayPercent.load()/100,100,20000);
    int early=echoDelayMs.load(),late=preDelayMs.load();
    if(mode!=r.mode || decay!=r.decay || early!=r.earlyDelay || late!=r.lateDelay){
        if(mode==1){
            effectI(r.effect,0x8001,4); // AL_EFFECT_ECHO
            effectF(r.effect,1,std::clamp(.001f*early+.035f,0.f,.207f));
            effectF(r.effect,2,.017f);
            effectF(r.effect,4,.28f);
        }else{
            effectI(r.effect,0x8001,1); // AL_EFFECT_REVERB
            effectF(r.effect,5,decay*.001f);
            effectF(r.effect,7,(mode&1)?1.f:0.f);
            effectF(r.effect,8,std::clamp(early*.001f+.018f,0.f,.3f));
            effectF(r.effect,9,(mode&2)?1.25f:0.f);
            effectF(r.effect,10,std::clamp(late*.001f+.012f,0.f,.1f));
        }
        slotI(r.slot,1,r.effect);
        r.mode=mode;r.decay=decay;r.earlyDelay=early;r.lateDelay=late;
    }
    float gain=enabled && mode?std::clamp(enclosure.load()*.001f*wet.load(),0.f,1.f):0.f;
    if(mode==1)gain*=.22f;
    if(gain!=r.gain){slotF(r.slot,2,gain);r.gain=gain;}
}
void update(Source& s,bool running,DWORD now){
    if(!isSource(s.id)){s={};return;}
    int relative=0;getI(s.id,0x202,&relative);
    bool spatial=enabled && running && !relative;
    if(spatial){
        int buffer=0,channels=0;getI(s.id,0x1009,&buffer);
        if(buffer){getBufferI(unsigned(buffer),0x2003,&channels);spatial=channels==1;}
    }
    bool send=spatial && (wallEcho.load() || lateReverb.load());
    if(!s.hostSend && s.room->send>=0 && send!=s.attached){
        source3I(s.id,0x20006,send?int(s.room->slot):0,s.room->send,0);s.attached=send;
    }
    ExternalPath path{};
    if(spatial && directOcclusion){
        Vec p{};get3F(s.id,0x1004,&p.x,&p.y,&p.z);
        if(!s.redirected || p.x!=s.applied.x || p.y!=s.applied.y || p.z!=s.applied.z)s.world=p;
        path=externalPath(s.world,s.route);
    }else s.route={};
    if(s.route.route>0 || s.redirected){
        s.applied=routedPosition(s.world,s.route);
        set3F(s.id,0x1004,s.applied.x,s.applied.y,s.applied.z);
        s.redirected=s.route.route>0;
    }
    if((!s.hostFilter || s.lowPass) && s.room->scratchFilter &&
       (path.low!=s.appliedLow || path.high!=s.appliedHigh)){
        bool filtered=path.low!=1 || path.high!=1;
        unsigned filter=0;
        if(filtered || s.lowPass){
            filter=s.room->scratchFilter;
            filterF(filter,1,s.baseGain*path.low);
            filterF(filter,2,s.baseHigh*std::clamp(path.high/std::max(.0001f,path.low),0.f,1.f));
        }
        sourceI(s.id,0x20005,int(filter));
        s.appliedLow=path.low;s.appliedHigh=path.high;
    }
    s.checked=now;
}
void __cdecl played(unsigned id){
    if(mainThread())if(auto s=find(current(false),id)){
        DWORD now=GetTickCount();roomSettings(*s->room,now);update(*s,true,now);
        if(s->attached)++wetStarts;
    }
    play(id);
}
void tick(bool active,DWORD now){
    enabled=active;
    if(!context)return;
    auto r=current(false);
    if(!r)return;
    roomSettings(*r,now);
    static unsigned cursor=0;
    for(unsigned j=0,n=0;j<std::size(sources) && n<2;j++){
        auto& s=sources[cursor++%std::size(sources)];
        if(s.room!=r || (s.checked && now-s.checked<90))continue;
        if(!isSource(s.id)){s={};continue;}
        int state=0;getI(s.id,0x1010,&state);
        update(s,state==0x1012,now);++n;
    }
}
}
