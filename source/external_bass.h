namespace bass3d {
struct Info {DWORD rate,channels,flags,type,resolution,plugin,sample;const char* name;};
using Dsp=void(CALLBACK*)(DWORD,DWORD,void*,DWORD,void*);
using Sync=void(CALLBACK*)(DWORD,DWORD,DWORD,void*);
BOOL(WINAPI *position)(DWORD,const Vec*,const Vec*,const Vec*);
BOOL(WINAPI *getInfo)(DWORD,Info*);
BOOL(WINAPI *getAttribute)(DWORD,DWORD,float*);
DWORD(WINAPI *getConfig)(DWORD);
DWORD(WINAPI *setDsp)(DWORD,Dsp,void*,int);
DWORD(WINAPI *setDspEx)(DWORD,Dsp,void*,int,DWORD);
BOOL(WINAPI *attributes3d)(DWORD,DWORD*,float*,float*,DWORD*,DWORD*,float*);
DWORD(WINAPI *setSync)(DWORD,DWORD,unsigned long long,Sync,void*);
BOOL(WINAPI *channelLock)(DWORD,BOOL);
DWORD(WINAPI *active)(DWORD);
void (WINAPI *apply3D)();
struct Channel {
    RouteState route;
    DWORD handle{},rate{};
    bool floats{},enabled{},running{};
    ExternalWall filter;
    ExternalPath path;
    Vec world{};
    float gain{},pan{};
    DWORD checked{};
    unsigned head{},tail{};
    double cursor{},step{1};
};
Channel channels[24];
constexpr unsigned sampleCapacity=16384;
static_assert((sampleCapacity & (sampleCapacity-1))==0);
float sampleBuffers[std::size(channels)][sampleCapacity]{};
SRWLOCK lock=SRWLOCK_INIT;
void CALLBACK freed(DWORD,DWORD handle,DWORD,void* user){
    AcquireSRWLockExclusive(&lock);
    auto& c=*static_cast<Channel*>(user);
    if(c.handle==handle)c.handle=0;
    ReleaseSRWLockExclusive(&lock);
}
void CALLBACK seek(DWORD,DWORD handle,DWORD,void* user){
    AcquireSRWLockExclusive(&lock);
    auto& c=*static_cast<Channel*>(user);
    if(c.handle==handle){c.tail=c.head;c.cursor=0;c.filter={};}
    ReleaseSRWLockExclusive(&lock);
}
void CALLBACK dsp(DWORD,DWORD handle,void* data,DWORD bytes,void* user){
    if(!data)return;
    AcquireSRWLockExclusive(&lock);
    auto& c=*static_cast<Channel*>(user);
    if(c.handle==handle && c.enabled){
        auto& samples=sampleBuffers[&c-channels];
        auto process=[&](auto* pcm,float scale){
            unsigned n=bytes/sizeof(*pcm);
            for(unsigned i=0;i<n;i++){
                if(c.head-c.tail>=sampleCapacity){++c.tail;c.cursor=0;}
                samples[c.head++&(sampleCapacity-1)]=float(pcm[i])*scale;
            }
            c.filter.process(pcm,n,1,c.rate,c.path.low,c.path.high);
        };
        if(c.floats)process(static_cast<float*>(data),1.f);
        else process(static_cast<short*>(data),1.f/32768);
    }
    ReleaseSRWLockExclusive(&lock);
}
BOOL WINAPI observe(DWORD handle,const Vec* pos,const Vec* facing,const Vec* velocity){
    if(!pos || GetCurrentThreadId()!=gameThread.load() || !std::isfinite(pos->x+pos->y+pos->z))
        return position(handle,pos,facing,velocity);
    Vec world{pos->x,pos->z,pos->y};
    AcquireSRWLockExclusive(&lock);
    Channel* empty=nullptr;
    for(auto& c:channels){
        if(c.handle==handle){
            auto routed=c.enabled?routedPosition(world,c.route):world;
            Vec output{routed.x,routed.z,routed.y};
            ReleaseSRWLockExclusive(&lock);
            BOOL ok=position(handle,&output,facing,velocity);
            if(ok){
                AcquireSRWLockExclusive(&lock);
                if(c.handle==handle)c.world=world;
                ReleaseSRWLockExclusive(&lock);
            }
            return ok;
        }
        if(!c.handle && !empty)empty=&c;
    }
    ReleaseSRWLockExclusive(&lock);
    BOOL result=position(handle,pos,facing,velocity);
    if(!result)return result;
    Info info{};
    if(!empty || !getInfo(handle,&info) || !(info.flags&8) || (info.flags&(0x200000|1)) ||
       info.channels!=1 || info.rate<8000 || info.rate>192000 || !channelLock(handle,TRUE))return result;
    // While locked, a newly attached DSP cannot race the registration of its free sync.
    bool fp=setDspEx || (info.flags&256) || getConfig(9);
    AcquireSRWLockExclusive(&lock);
    empty->handle=handle;empty->world=world;empty->head=empty->tail=0;empty->cursor=0;
    empty->enabled=empty->running=false;empty->route={};empty->path={};empty->filter={};empty->checked=0;
    empty->rate=info.rate;empty->floats=fp;empty->gain=0;
    ReleaseSRWLockExclusive(&lock);
    if(setSync(handle,8,0,freed,empty)){
        if(setDspEx)setDspEx(handle,dsp,empty,0,2); // BASS_DSP_FLOAT
        else setDsp(handle,dsp,empty,0);
        setSync(handle,11,0,seek,empty);
    }
    else freed(0,handle,0,empty);
    channelLock(handle,FALSE);
    return result;
}
void tick(bool enabled,DWORD now){
    if(!position)return;
    unsigned queries=0;bool changed=false;
    static unsigned round=0;
    for(unsigned j=0;j<std::size(channels);j++){
        auto& c=channels[(j+round)%std::size(channels)];
        AcquireSRWLockExclusive(&lock);
        DWORD h=c.handle,last=c.checked;
        Vec pos=c.world;RouteState route=c.route;
        bool wasRouted=route.route>0;
        if(!enabled){c.route={};c.enabled=false;c.tail=c.head;c.cursor=0;c.filter={};}
        ReleaseSRWLockExclusive(&lock);
        if(!enabled && h && wasRouted){
            Vec raw{pos.x,pos.z,pos.y};position(h,&raw,nullptr,nullptr);changed=true;
        }
        if(!h || !enabled || queries>=1 || (last && now-last<70))continue;
        ++queries;
        float volume=0,hz=0;
        DWORD mode=0;
        bool positional=attributes3d(h,&mode,nullptr,nullptr,nullptr,nullptr,nullptr) && mode==0;
        bool playing=positional && active(h)==1 && getAttribute(h,2,&volume) && getAttribute(h,1,&hz);
        volume*=std::min<DWORD>(10000,getConfig(5))*.0001f;
        if(!playing)route={};
        auto path=playing?externalPath(pos,route):ExternalPath{};
        auto output=routedPosition(pos,route);
        if(wasRouted || route.route>0){
            Vec raw{output.x,output.z,output.y};position(h,&raw,nullptr,nullptr);changed=true;
        }
        auto dir=difference(output,listener);
        float pan=dot3(unit(dir),read<Vec>(0xB6F028+0x974));
        AcquireSRWLockExclusive(&lock);
        if(c.handle==h){
            c.enabled=positional;c.running=playing;c.checked=now;c.path=path;c.route=route;
            c.pan=std::clamp(pan,-1.f,1.f);
            c.gain=playing?std::clamp(volume,0.f,1.f):0;
            c.step=std::clamp(hz,100.f,192000.f)/Room::rate;
            if(!playing){c.tail=c.head;c.cursor=0;}
        }
        ReleaseSRWLockExclusive(&lock);
    }
    if(changed && apply3D)apply3D();
    round=(round+1)%std::size(channels);
}
void mix(float* mono,float* side,unsigned count){
    if(!TryAcquireSRWLockExclusive(&lock))return;
    for(auto& c:channels){
        if(!c.handle || !c.running || !c.enabled)continue;
        auto& samples=sampleBuffers[&c-channels];
        for(unsigned i=0;i<count;i++){
            unsigned advance=unsigned(c.cursor+c.step);
            if(c.head-c.tail<std::max(2u,advance))break;
            float a=samples[c.tail&(sampleCapacity-1)],b=samples[(c.tail+1)&(sampleCapacity-1)];
            float x=(a+float(c.cursor)*(b-a))*c.gain;
            mono[i]+=x;side[i]+=c.pan*x;
            c.cursor+=c.step-advance;c.tail+=advance;
        }
    }
    ReleaseSRWLockExclusive(&lock);
}
}
