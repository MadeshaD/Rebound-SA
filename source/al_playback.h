// Only the game thread calls OpenAL. A source may bind one static buffer
// or a FIFO of buffers. AL_SAMPLE_OFFSET is relative to the queue front.
struct Clip {
    void* ctx{};
    unsigned id{},count{},rate{};
    std::unique_ptr<float[]> pcm;
};
Clip clips[512];
constexpr unsigned sampleLimit=4*1024*1024; // 16 MiB per process
unsigned cachedSamples{};
SRWLOCK lock=SRWLOCK_INIT;
struct Playback {
    Source* owner{};
    Clip* parts[queueLimit]{};
    unsigned count{};
    Response response{};
    double cursor{},step{};
    float volume{},emitted{};
    bool restart{},loop{};
};
Playback streams[alVoices];
std::atomic<unsigned> liveStreams{};
unsigned wetStarts{};
struct Guard {
    Guard(){AcquireSRWLockExclusive(&lock);}
    ~Guard(){ReleaseSRWLockExclusive(&lock);}
};
Clip* lookup(void* ctx,unsigned id){
    for(auto& c:clips)if(c.ctx==ctx && c.id==id)return &c;
    return nullptr;
}
void release(Playback& p){
    p.owner->stream=nullptr;
    p={};--liveStreams;
}
void silence(Source& s){
    if(s.stream){Guard guard;release(*s.stream);}
}
void forget(Clip& clip){
    // Protected by lock. Do not retain references across name reuse.
    for(auto& p:streams)if(p.owner)for(unsigned i=0;i<p.count;++i)
        if(p.parts[i]==&clip){release(p);break;}
    cachedSamples-=clip.count;clip={};
}
void __cdecl uploaded(unsigned id,int fmt,const void* bytes,int size,int rate){
    bufferData(id,fmt,bytes,size,rate);
    if(!mainThread() || !id)return;
    void* ctx=context();
    if(!ctx)return;
    Clip* slot=lookup(ctx,id);
    if(slot){Guard guard;forget(*slot);}
    unsigned width=fmt==0x1100?1:fmt==0x1101?2:fmt==0x10010?4:0;
    if(!bytes || !width || size<=0 || size%width || rate<8000 || rate>192000)return;
    unsigned n=unsigned(size)/width;
    if(n>sampleLimit-cachedSamples)return;
    if(!slot)for(auto& c:clips)if(!c.ctx){slot=&c;break;}
    if(!slot)return;
    std::unique_ptr<float[]> pcm(new(std::nothrow)float[n]);
    if(!pcm)return;
    const auto* data=static_cast<const unsigned char*>(bytes);
    for(unsigned i=0;i<n;++i){
        if(width==1)pcm[i]=(data[i]-128)/128.f;
        else if(width==2){short x;memcpy(&x,data+2*i,2);pcm[i]=x/32768.f;}
        else{float x;memcpy(&x,data+4*i,4);pcm[i]=std::isfinite(x)?std::clamp(x,-8.f,8.f):0.f;}
    }
    *slot={ctx,id,n,unsigned(rate),std::move(pcm)};
    cachedSamples+=n;
}
void __cdecl deletedBuffers(int n,const unsigned* ids){
    if(mainThread() && ids && n>0)if(auto ctx=context()){
        Guard guard;
        for(int i=0;i<n;++i)if(auto clip=lookup(ctx,ids[i]))forget(*clip);
    }
    deleteBuffers(n,ids);
}
void __cdecl queued(unsigned id,int n,const unsigned* ids){
    queueBuffers(id,n,ids);
    if(!mainThread() || !ids || n<=0)return;
    if(auto s=find(current(false),id)){
        if(unsigned(n)>queueLimit-s->length){
            s->overflow=true;silence(*s);return;
        }
        if(s->overflow)return;
        std::copy_n(ids,n,s->queue+s->length);s->length+=n;
        s->dirty=true;
    }
}
void __cdecl unqueued(unsigned id,int n,unsigned* ids){
    unqueueBuffers(id,n,ids);
    if(!mainThread() || !ids || n<=0)return;
    if(auto s=find(current(false),id)){
        if(s->overflow || unsigned(n)>s->length || !std::equal(ids,ids+n,s->queue)){
            silence(*s);s->length=0;
            int left=0;getI(id,0x1015,&left);s->overflow=left!=0;return;
        }
        s->onset=-1;s->length-=n;std::memmove(s->queue,s->queue+n,s->length*sizeof(unsigned));
        Guard guard;
        if(auto p=s->stream){
            if(unsigned(n)>=p->count)release(*p);
            else{
                for(int i=0;i<n;++i)p->cursor=std::max(0.,p->cursor-p->parts[i]->count);
                p->count-=n;std::memmove(p->parts,p->parts+n,p->count*sizeof(Clip*));
            }
        }
        s->dirty=true;
    }
}
void publish(Source& s,unsigned buffer,bool start){
    unsigned count=buffer?1:s.length;
    if(!count || s.overflow || !reflectionsOn()){silence(s);return;}
    unsigned length=0;
    Clip* parts[queueLimit];
    for(unsigned i=0;i<count;++i){
        auto clip=lookup(s.room->ctx,buffer?buffer:s.queue[i]);
        if(!clip || (i && clip->rate!=parts[0]->rate)){silence(s);return;}
        parts[i]=clip;length+=clip->count;
    }
    auto param=[&](int name,float fallback){
        float x=fallback;getF(s.id,name,&x);
        return std::isfinite(x)?x:fallback;
    };
    float pitch=param(0x1003,1),level=param(0x100A,1);
    float ref=param(0x1020,1),roll=param(0x1021,1),maximum=param(0x1023,1e9f);
    float distance=s.response.metres;
    int model=getInteger(0xD000);
    if(model==0xD002 || model==0xD004 || model==0xD006)
        distance=std::max(ref,std::min(distance,maximum));
    float attenuation=1;
    if(model==0xD001 || model==0xD002)attenuation=ref/std::max(.0001f,ref+roll*(distance-ref));
    if((model==0xD003 || model==0xD004) && maximum>ref)attenuation=1-roll*(distance-ref)/(maximum-ref);
    if((model==0xD005 || model==0xD006) && ref>0)attenuation=std::pow(std::max(.0001f,distance/ref),-roll);
    float listenerGain=1;getListenerF(0x100A,&listenerGain);
    if(!std::isfinite(listenerGain) || !std::isfinite(attenuation)){silence(s);return;}
    float gain=std::max(param(0x100D,0),std::min(level*attenuation,param(0x100E,1)));
    int looping=0,offset=0;
    getI(s.id,0x1007,&looping);getI(s.id,0x1025,&offset);
    if(start && s.onset>=0 && offset>=s.onset && unsigned(offset-s.onset)<parts[0]->rate/20)
        offset=s.onset;
    Guard guard;
    if(!s.stream)for(auto& p:streams)if(!p.owner){
        p.owner=&s;s.stream=&p;start=true;++liveStreams;break;
    }
    if(!s.stream)return;
    auto& p=*s.stream;
    p.step=std::clamp(double(parts[0]->rate)*pitch/Room::rate,.001,16.);
    p.emitted=std::clamp(level*listenerGain,0.f,1.f);
    p.volume=std::clamp(gain*listenerGain,0.f,1.f);
    p.loop=looping!=0;p.response=s.response;
    double delta=p.cursor-offset;
    if(p.loop)delta=std::remainder(delta,double(length));
    if(start || p.parts[0]!=parts[0] || std::abs(delta)>parts[0]->rate*.12*pitch){
        p.restart=true;p.cursor=std::max(0,offset);++wetStarts;
    }
    p.count=count;std::copy_n(parts,count,p.parts);
}
template<class Submit> void mix(Submit submit){
    if(!liveStreams || !TryAcquireSRWLockExclusive(&lock))return;
    for(unsigned i=0;i<alVoices;++i){
        auto& p=streams[i];
        if(!p.owner || !p.count)continue;
        unsigned part=0,base=0;
        ExternalBlock b{};
        b.restart=p.restart;b.loop=p.loop;b.response=p.response;
        b.volume=p.volume;b.emitted=p.emitted;
        unsigned k=0;
        for(;k<frames;++k){
            while(part<p.count && p.cursor>=base+p.parts[part]->count){
                base+=p.parts[part++]->count;
                if(part==p.count && p.loop){
                    p.cursor=std::fmod(p.cursor,double(base));part=base=0;
                }
            }
            if(part==p.count)break;
            const auto& c=*p.parts[part];
            unsigned at=unsigned(p.cursor)-base;
            float x=c.pcm[at];
            float y=at+1<c.count?c.pcm[at+1]:part+1<p.count?p.parts[part+1]->pcm[0]:p.loop?p.parts[0]->pcm[0]:0.f;
            b.pcm[k]=x+float(p.cursor-unsigned(p.cursor))*(y-x);
            p.cursor+=p.step;
        }
        if(!k)continue; // wait for stop, seek, or the next queued buffer
        p.restart=false;
        ReleaseSRWLockExclusive(&lock);
        if(b.volume>0)submit(bassVoices+i,b);
        if(!TryAcquireSRWLockExclusive(&lock))return;
    }
    ReleaseSRWLockExclusive(&lock);
}
