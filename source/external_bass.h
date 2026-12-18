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
BOOL(WINAPI *removeSync)(DWORD,DWORD);
BOOL(WINAPI *channelLock)(DWORD,BOOL);
DWORD(WINAPI *active)(DWORD);
void (WINAPI *apply3D)();
BOOL(WINAPI *factors)(float*,float*,float*);
DWORD(WINAPI *available)(DWORD,void*,DWORD);
constexpr unsigned capacity=32768,mask=capacity-1;
struct ReleaseEffect {
    void operator()(directfx::Effect* e)const{e->Release();}
};
using Insert=std::unique_ptr<directfx::Effect,ReleaseEffect>;
struct Channel {
    Source emitter{};
    Response response{};
    DWORD handle{},checked{},volumeConfig{},sampleBytes{},rate{};
    bool floats{},enabled{},running{},restart{},loop{},capture{};
    directfx::Controls controls;
    Insert direct;
    std::unique_ptr<float[]> samples;
    Vec world{};
    float volume{},emitted{};
    unsigned head{},tail{};
    double cursor{},step{1};
    void discard(){tail=head;cursor=0;restart=true;}
};
Channel channels[bassVoices];
SRWLOCK lock=SRWLOCK_INIT;
std::atomic<unsigned> registered{};
bool activeScene{};
void CALLBACK freed(DWORD,DWORD handle,DWORD,void* user){
    AcquireSRWLockExclusive(&lock);
    auto& c=*static_cast<Channel*>(user);
    if(c.handle==handle && handle){
        c.handle=0;c.discard();--registered;
        // Reclaim the sample store outside the mixer lock.
        auto samples=std::move(c.samples);
        auto direct=std::move(c.direct);
        ReleaseSRWLockExclusive(&lock);
        return;
    }
    ReleaseSRWLockExclusive(&lock);
}
void CALLBACK seek(DWORD,DWORD handle,DWORD reason,void* user){
    // A natural loop is continuous audio. Do not throw away buffered samples.
    if(reason==0)return;
    AcquireSRWLockExclusive(&lock);
    auto& c=*static_cast<Channel*>(user);
    if(c.handle==handle){c.discard();c.controls.neutral();c.checked=0;}
    ReleaseSRWLockExclusive(&lock);
}
void CALLBACK dsp(DWORD,DWORD handle,void* data,DWORD bytes,void* user){
    if(!data || !bytes)return;
    auto& c=*static_cast<Channel*>(user);
    AcquireSRWLockExclusive(&lock);
    if(c.handle==handle && c.enabled){
        if(c.capture){
            auto* fifo=c.samples.get();
            auto copy=[&](auto* pcm,float scale){
                unsigned n=bytes/sizeof(*pcm);
                for(unsigned i=0;i<n;++i){
                    float x=pcm[i]*scale;
                    fifo[c.head++&mask]=std::isfinite(x)?x:0.f;
                }
                if(c.head-c.tail>capacity){c.tail=c.head-capacity;c.cursor=0;c.restart=true;}
            };
            if(c.floats)copy(static_cast<float*>(data),1.f);
            else copy(static_cast<short*>(data),1.f/32768);
        }
        // Preserve the insert until this callback finishes, even during teardown.
        auto* effect=c.direct.get();
        if(effect)effect->AddRef();
        ReleaseSRWLockExclusive(&lock);
        if(effect){effect->Process(bytes,static_cast<BYTE*>(data),0,0);effect->Release();}
        return;
    }
    ReleaseSRWLockExclusive(&lock);
}
BOOL WINAPI observe(DWORD handle,const Vec* pos,const Vec* facing,const Vec* velocity){
    if(!handle || !pos || GetCurrentThreadId()!=gameThread.load() || !std::isfinite(pos->x+pos->y+pos->z))
        return position(handle,pos,facing,velocity);
    Vec world{pos->x,pos->z,pos->y};
    AcquireSRWLockExclusive(&lock);
    Channel* empty=nullptr;
    for(auto& c:channels){
        if(c.handle==handle){
            auto routed=c.enabled?routedPosition(world,c.emitter):world;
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
    Info info{};
    if(!result || !empty || !getInfo(handle,&info) || !(info.flags&8) || (info.flags&(0x200000|1)) ||
       info.channels!=1 || info.rate<8000 || info.rate>192000 || !channelLock(handle,TRUE))return result;
    bool fp=setDspEx || (info.flags&256) || getConfig(9);
    DWORD mode=0;
    bool initial=activeScene && attributes3d(handle,&mode,nullptr,nullptr,nullptr,nullptr,nullptr) && mode==0;
    auto& c=*empty;
    auto fifo=std::unique_ptr<float[]>(new(std::nothrow)float[capacity]);
    Insert insert(new(std::nothrow)directfx::Effect);
    if(insert && !insert->attachExternal(c.controls,info.rate,fp))insert.reset();
    AcquireSRWLockExclusive(&lock);
    c.handle=handle;c.world=world;c.head=0;c.discard();
    c.samples.swap(fifo);c.enabled=initial;c.running=false;c.capture=c.samples && initial && reflectionsOn();
    c.emitter={};c.response={};c.checked=0;
    c.rate=info.rate;c.floats=fp;c.loop=bool(info.flags&4);c.sampleBytes=info.flags&256?4:2;
    c.volumeConfig=info.type==1?4:(info.type&0x20000)?6:5;
    c.controls.neutral();c.direct.swap(insert);++registered;
    ReleaseSRWLockExclusive(&lock);
    DWORD sync=setSync(handle,8,0,freed,&c);
    // Tap before downstream effects so their reverb cannot feed the room again.
    DWORD effect=sync?(setDspEx?setDspEx(handle,dsp,&c,10000,2):setDsp(handle,dsp,&c,10000)):0;
    if(effect)setSync(handle,11,0,seek,&c);
    else{
        if(sync && removeSync)removeSync(handle,sync);
        freed(0,handle,0,&c);
    }
    channelLock(handle,FALSE);
    return result;
}
void tick(bool enabled,DWORD now){
    if(!enabled && !activeScene)return;
    activeScene=enabled;
    if(!registered)return;
    static unsigned cursor{};
    bool changed=false;
    for(unsigned j=0;j<bassVoices;j++){
        auto& c=channels[cursor++%bassVoices];
        AcquireSRWLockExclusive(&lock);
        DWORD h=c.handle;
        if(!h || (enabled && c.checked && now-c.checked<100)){
            ReleaseSRWLockExclusive(&lock);continue;
        }
        Vec pos=c.world;Source emitter=c.emitter;
        bool wasRouted=emitter.route>0;
        if(!enabled){
            c.emitter={};c.enabled=c.running=c.capture=false;c.checked=0;c.discard();c.controls.neutral();
        }
        ReleaseSRWLockExclusive(&lock);
        if(!enabled){
            if(wasRouted){Vec raw{pos.x,pos.z,pos.y};position(h,&raw,nullptr,nullptr);changed=true;}
            continue;
        }
        float volume=0,hz=0,nearDist=1,farDist=1e9f,rolloff=1.f;
        DWORD mode=0;
        bool positional=attributes3d(h,&mode,&nearDist,&farDist,nullptr,nullptr,nullptr) && mode==0;
        bool playing=positional && active(h)==1 && getAttribute(h,2,&volume) && getAttribute(h,1,&hz)
                     && std::isfinite(volume) && std::isfinite(hz) && hz>0 && volume>0;
        if(!playing)emitter={};
        auto response=playing?externalResponse(emitter,pos,now):Response{};
        if(wasRouted || emitter.route>0){
            auto routed=routedPosition(pos,emitter);
            Vec raw{routed.x,routed.z,routed.y};position(h,&raw,nullptr,nullptr);changed=true;
        }
        if(playing && factors && !factors(nullptr,&rolloff,nullptr))rolloff=1.f;
        float emitted=playing?std::clamp(volume*std::min<DWORD>(10000,getConfig(c.volumeConfig))*.0001f,0.f,1.f):0.f;
        float range=std::max(0.f,std::min(response.metres,farDist)-nearDist);
        float gain=emitted/(1.f+std::max(0.f,rolloff)*range/std::max(.01f,nearDist));
        if(!std::isfinite(gain))gain=0;
        DWORD ahead=playing && available && c.volumeConfig==5?available(h,nullptr,0):~DWORD(0);
        AcquireSRWLockExclusive(&lock);
        if(c.handle==h){
            c.enabled=positional;c.running=playing;c.checked=now;c.emitter=emitter;c.response=response;
            c.volume=gain;c.emitted=emitted;
            c.step=playing?std::clamp(hz,100.f,192000.f)/Room::rate:1;
            c.capture=c.samples && positional && reflectionsOn();
            c.controls.metres=airAbsorption?response.metres:0;
            c.controls.visibility=response.visibility;
            for(int k=0;k<3;++k)c.controls.transmission[k]=response.transmission[k];
            if(!playing || !c.capture)c.discard();
            else if(ahead!=~DWORD(0) && c.head-c.tail>ahead/c.sampleBytes+c.rate/10){
                c.tail=c.head-ahead/c.sampleBytes;c.cursor=0;c.restart=true;
            }
        }
        ReleaseSRWLockExclusive(&lock);
        if(playing)break;
    }
    if(changed && apply3D)apply3D();
}
template<class Submit> void mix(Submit submit){
    if(!registered || !TryAcquireSRWLockExclusive(&lock))return;
    for(unsigned index=0;index<bassVoices;++index){
        auto& c=channels[index];
        if(!c.handle || !c.running || !c.capture || c.head-c.tail<2)continue;
        ExternalBlock b{};
        b.restart=c.restart;b.loop=c.loop;b.response=c.response;b.volume=c.volume;b.emitted=c.emitted;
        auto* fifo=c.samples.get();
        unsigned i=0;
        for(;i<frames;i++){
            unsigned advance=unsigned(c.cursor+c.step);
            if(c.head-c.tail<std::max(2u,advance))break;
            float x=fifo[c.tail&mask],y=fifo[(c.tail+1)&mask];
            b.pcm[i]=x+float(c.cursor)*(y-x);
            c.cursor+=c.step-advance;c.tail+=advance;
        }
        c.restart=i<frames;
        ReleaseSRWLockExclusive(&lock);
        if(i && b.volume>0)submit(index,b);
        if(!TryAcquireSRWLockExclusive(&lock))return;
    }
    ReleaseSRWLockExclusive(&lock);
}
}
