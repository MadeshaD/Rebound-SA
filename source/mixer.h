immersion::Transmission emitterWater[64],listenerWater[2];

#include "reflection_mix.h"

std::atomic<bool> reduced{};
std::atomic<unsigned> overloads{},invalidBlocks{},rendered{},audible{},rejected{};
std::atomic<unsigned> externalBlocks[2]{};
void mixExternal(MixBuses buses,ArrivalQueue& queue,SoundField& field,
                 const IPLCoordinateSpace3& camera,bool spatial){
    static ReturnVoice histories[bassVoices+alVoices];
    auto submit=[&](unsigned index,const ExternalBlock& b){
        auto& v=histories[index];
        if(logging)++externalBlocks[index<bassVoices?0:1];
        const auto& r=b.response;
        unsigned slot=index+64;
        if(b.restart){
            v={};
            std::fill_n(field.previous[slot],4,0.f);
        }
        v.looping=b.loop;
        float mono[frames];
        buses.fieldMono=spatial?mono:nullptr;
        auto db=[](float x){return 20.f*std::log10(std::max(.00001f,x));};
        mixReflections(v,buses,r,queue,camera,b.restart,r.metres,b.volume,b.emitted,
            db(b.emitted),db(b.volume),false,false,false,[&](int i){return b.pcm[i];});
        if(spatial)field.add(slot,mono,r.direction);
    };
    bass3d::mix(submit);
    al3d::mix(submit);
}

bool mixVoice(Voice& v,MixBuses buses,bool active,unsigned queuedFrames,const Response& response,ArrivalQueue& queue,const IPLCoordinateSpace3& camera) {
    auto fadeVoice=[&](){
        if(!v.synced && !v.lastAmbient)return;
        buses.fade(v.lastBus);
        if(buses.fieldMono){
            for(int i=0;i<128;i++)buses.fieldMono[i]=v.lastAmbient*(1.f-(i+1)/128.f);
        }
        v.lastAmbient=0;
    };
    DWORD status,hz,bytePos;
    auto b=v.buffer;
    if(FAILED(b->GetStatus(&status))){fadeVoice();return false;}
    if(!(status&DSBSTATUS_PLAYING)){
        fadeVoice();v.synced=false;
        return v.looping; // GTA can resume the same buffer without invoking the hooked Play site.
    }
    float metres=.1f*airDistance[v.channel].load();
    if(v.airEq){
        float airDb=airAbsorption?std::min(30.f,airDbPerMetre[3]*metres):0.f;
        int eqStep=spatialVoice[v.channel]?std::min(60,int((airDb+.01f*wallEq[v.channel].load())*2+.5f)):0;
        DWORD eqTime=GetTickCount();
        if(eqStep!=v.lastEq && (!v.nextEq || LONG(eqTime-v.nextEq)>=0)){
            eqStep=v.lastEq+std::clamp(eqStep-v.lastEq,-3,3);
            v.nextEq=eqTime+32;
            DSFXParamEq params{8000.f,24.f,-.5f*eqStep};
            if(SUCCEEDED(v.airEq->SetAllParameters(&params)))v.lastEq=eqStep;
        }
    }
    LONG volume;
    if (!active || !spatialVoice[v.channel] || FAILED(b->GetVolume(&volume)) || (volume+losses[v.channel].load()<=-7000 && (std::max(response.connection,response.outdoor)<.05f || volume<=-10000)) ||
        FAILED(b->GetFrequency(&hz)) || hz==0 || hz>200000 ||
        FAILED(b->GetCurrentPosition(&bytePos,nullptr))) { fadeVoice();v.synced=false; return true; }
    double step=double(hz)/Room::rate;
    double actual=(bytePos/2)%v.samples;
    if (actual<v.lastPosition) v.intro=false;
    v.lastPosition=DWORD(actual);
    // A looping DirectSound buffer can contain several copies of the same
    // sound-bank loop. Resetting at the buffer boundary can skip part of a cycle.
    const DWORD loopFrames=v.pcmSamples-v.prefix;
    bool resync=!v.synced || (!v.looping && std::abs(actual-v.cursor)>hz*.09);
    double target=actual;
    if(v.looping){
        if(v.intro && actual>=v.samples-v.prefix)target=actual-(v.samples-v.prefix);
        else target=v.prefix+std::fmod(actual,double(loopFrames));
        target+=queuedFrames*step;
        if(target>=v.pcmSamples)target=v.prefix+std::fmod(target-v.prefix,double(loopFrames));
        if(!resync && target>=v.prefix && v.cursor>=v.prefix){
            double error=phaseDifference(target,v.cursor,loopFrames);
            // Ignore normal DirectSound cursor jitter. Confirm a large error over several blocks.
            if(std::abs(error)>hz*.038){
                if(++v.offPhase>=4){resync=true;}
            }else{
                v.offPhase=0;
                if(std::abs(error)>hz*.010)step*=1.+std::clamp(error/hz*.1,-.002,.002);
            }
        }
    }
    if(resync){v.cursor=target;v.synced=true;v.offPhase=0;}
    if(!v.looping && v.cursor>=v.pcmSamples){fadeVoice();return true;}
    DWORD start=DWORD(v.cursor);
    double frac=v.cursor-start;
    const DWORD ramp=std::min<DWORD>(loopFrames/4,std::max<DWORD>(1,hz/500));
    auto sample=[&](DWORD idx)->float {
        DWORD pos=start+idx;
        if(!v.looping)return pos<v.pcmSamples?v.pcm[pos]:0.f;
        if(pos<v.prefix)return v.pcm[pos];
        DWORD offset=(pos-v.prefix)%loopFrames;
        float value=v.pcm[v.prefix+offset];
        // Remove an endpoint step without changing the loop period or pitch.
        if(offset<ramp){
            float t=1.f-float(offset)/ramp;
            value+=(float(v.pcm[v.pcmSamples-1])-v.pcm[v.prefix])*t*t;
        }
        return value;
    };
    float voiceDb=.01f*(volume+losses[v.channel].load());
    float sourceGain=std::pow(10.f,.05f*std::min(0.f,voiceDb));
    // Per-channel state belongs to the worker. A new sound starts with clean history.
    auto& sub=emitterWater[v.channel];
    const auto medium=immersion::settings(immersion::source[v.channel].load()*(1.f-immersion::listener.load()));
    if(resync)sub.clear();
    auto resample=[&](int i){
        const double p=frac+i*step;
        const DWORD j=DWORD(p);
        const float x=sample(j);
        return x+float(p-j)*(sample(j+1)-x);
    };
    float sourcePCM[frames];
    const bool throughWater=sub.needsAudio(medium.wet);
    if(throughWater){
        for(int i=0;i<frames;i++)sourcePCM[i]=resample(i)/32768.f;
        for(unsigned i=0;i<frames;i+=immersion::block)sub.process(sourcePCM+i,medium);
    }else sub.noteDry();
    float emittedDb=.01f*emissionDb[v.channel].load();
    mixReflections(v,buses,response,queue,camera,resync,metres,sourceGain,
        std::pow(10.f,.05f*emittedDb),emittedDb,voiceDb,engineVoice[v.channel],speech[v.channel],ambientVoice[v.channel],
        [&](int i){return throughWater?sourcePCM[i]:resample(i)/32768.f;});
    v.cursor+=frames*step;
    if(v.looping && v.cursor>=v.pcmSamples){
        v.cursor=v.prefix+std::fmod(v.cursor-v.prefix,double(loopFrames));
    }
    return true;
}

template<bool Player>
void render(float* out,SteamReturn& steam,SteamReturn (&emit)[2], SoundField& field,unsigned queuedFrames,float* protectedDry,bool protect,bool retire=false) {
    static Room room,longRoom{true};
    static WetLimiter<frames> limiter;
    static ArrivalQueue queue;
    WetLimiter<frames>::Block wetBlock{};
    float roomIn[frames*2]{};
    float input[frames]{},stereoSide[frames]{};
    int state=retire || !reflectionsOn() || GetTickCount()-lastFrame.load()>1500 ? -1 : enclosure.load();
    static float early[2][32768]{},wallGain[2]{},farMix[2]{},axialMix=0,covered=0,diffuse=0;
    static ReturnDiffusion diffusion[2];
    static ReflectionTone tone[2][2];
    static DirectTone equalizer[2][2];
    static bool eqReady=false;
    if(!eqReady){for(auto& bus:equalizer)for(auto& eq:bus)eq.configure(Room::rate);eqReady=true;}
    static bool invalid=false,previousReduced=false;
    const bool light=reduced.load();
    const bool sdkLate=steam.effect && !light;
    static unsigned lastScene{};
    const unsigned generation=sceneGeneration.load();
    const bool resetScene=generation!=lastScene || invalid;
    invalid=false;
    lastScene=generation;
    const float hall=largeRoomAmount.load();
    float settings[2][3];static float smooth[2][3]={{1,1,1},{1,1,1}};
    for(int b=0;b<2;b++)for(int k=0;k<3;k++){
        smooth[b][k]+=.15f*(wetEq[b][k].load()-smooth[b][k]);
        settings[b][k]=smooth[b][k];
    }
    float echo[2*frames]{};
    static unsigned head;
    float metres[]={lateralRange[0].load(),lateralRange[1].load()};
    float farTarget[2],gains[2];
    for(int ch=0;ch<2;ch++) {
        farTarget[ch]=std::clamp((metres[ch]-3)/22,0.f,1.f);
        gains[ch]=1.20f*lateralReturn[ch].load();
    }
    static float level;
    float blockWet=wet.load();
    float target=std::max(state,0)*0.001f*blockWet;
    SceneView view;
    AcquireSRWLockShared(&sceneLock);
    view=sceneView;
    ReleaseSRWLockShared(&sceneLock);
    static float blend=0.f;
    static float decayEnvelope=450.f, bassReturn[2]{};
    static bool silent=false;
    static float low[2][2]{},hallBass[2]{};
    static float lateLow[2]{};
    static Room emitterFallback[2];
    static int lastStretch=100,lastEchoDelay=0,lastPreDelay=0;
    static float delayed[2][2][16384]{};
    static unsigned delayHead=0;
    static float taps[2][16384]{};static unsigned tapHead=0;
    static float soft=0,enclosedMix=0,corridorMix=0;
    static float sizeMix=0,skyBlend=0,urbanGain=1,city=0;
    if(resetScene || (state<0 && !silent)){
        for(auto& channel:diffusion)channel={};
        listenerWater[Player].clear();
        std::memset(low,0,sizeof low);
        std::fill_n(hallBass,2,0.f);
        std::memset(delayed,0,sizeof delayed);
        std::memset(taps,0,sizeof taps);
        std::memset(queue.stereo,0,sizeof queue.stereo);
        steam.clear<frames>(resetScene);
        for(auto& e:emit)e.clear<frames>(resetScene);
        for(auto& r:emitterFallback)r.clear();
        for(auto& ch:early)std::fill_n(ch,32768,0.f);
        for(auto& bus:tone)for(auto& f:bus)f={};
        for(auto& bus:equalizer)for(auto& f:bus)f.clear();
        room.clear();longRoom.clear();limiter={};
        covered=diffuse=blend=level=0;
        std::fill_n(lateLow,2,0.f);
        std::fill_n(bassReturn,2,0.f);
        decayEnvelope=450.f;
        if(resetScene){
            std::memset(field.previous,0,sizeof field.previous);
            if constexpr(!Player)for(auto& filter:emitterWater)filter.clear();
            if(field.available)field.resetDecoder(field.dec);
            std::fill_n(wallGain,2,0.f);std::fill_n(farMix,2,0.f);
            soft=axialMix=enclosedMix=corridorMix=sizeMix=skyBlend=city=0.f;
            urbanGain=1.f;
        }
    }
    if(previousReduced!=light && !resetScene){
        if(light){
            longRoom.clear();
            for(auto& room:emitterFallback)room.clear();
        }else{
            steam.clear<frames>(false);
            for(auto& e:emit)e.clear<frames>(false);
        }
    }
    previousReduced=light;
    silent=state<0;
    bool enabled=useField.load() && !light, spatial=state>=0 && field.available && (enabled || blend>0.f);
    static bool previousSpatial=false;
    if(!spatial && previousSpatial && !resetScene)field.resetDecoder(field.dec);
    previousSpatial=spatial;
    if(spatial)std::memset(field.mix,0,sizeof(field.mix));
    MixBuses buses{input,stereoSide,roomIn,nullptr};
    static float directional[64][frames];
    const int stretch=echoStretch.load();
    bool mixed[64]{};
    AcquireSRWLockExclusive(&voiceLock);
    buses.fade(retiredBus[Player]);
    auto outgoing=retiredField[Player];
    retiredField[Player].fill(0.f);
    for(auto& v:voices){
        if(!v.buffer || v.isPlayer!=Player)continue;
        if constexpr(Player)if(v.player){
            v.player->setRoute(protect);
            if(v.player->diverted)v.player->mix(v.buffer,v.pcm.get(),v.pcmSamples,v.prefix,v.samples,
                v.bankRate,v.looping,v.intro,queuedFrames,view.response[v.channel].pan,protectedDry);
        }
        int slot=v.channel;
        float* mono=directional[slot];
        if(spatial){std::fill_n(mono,frames,0.f);buses.fieldMono=mono;}
        bool keep=mixVoice(v,buses,state>=0,queuedFrames,view.response[slot],queue,view.camera);
        mixed[slot]=spatial;
        if(!keep){v.buffer->Release();v={};}
    }
    ReleaseSRWLockExclusive(&voiceLock);
    if(state<0){std::fill_n(out,frames*2,0.f);return;}
    if constexpr(!Player)mixExternal(buses,queue,field,view.camera,spatial);
    float arrivals[frames*2];queue.drain(arrivals,frames);
    if(spatial){
        for(int slot=0;slot<64;slot++){
            if(outgoing[slot]!=0){
                for(int k=0;k<4;k++){
                    float last=field.previous[slot][k]*outgoing[slot];
                    for(int i=0;i<128;i++)field.mix[k][i]+=last*(1.f-(i+1)/128.f);
                }
            }
            auto* mono=directional[slot];
            if(mixed[slot] && std::any_of(mono,mono+frames,[](float x){return x!=0.f;}))
                field.add(slot,mono,view.response[slot].direction);
        }
        field.spatialize(roomIn,view,enabled?1.f:0.f,blend);
    }
    // A bad decoder block must not poison the delays and both returns.
    if(!validReturn(roomIn,2*frames) || !validReturn(input,frames) || !validReturn(stereoSide,frames)){
        invalid=true;
        std::fill_n(roomIn,2*frames,0.f);
        std::fill_n(input,frames,0.f);std::fill_n(stereoSide,frames,0.f);
    }
    float diffuseTarget=diffusionPercent.load()*.01f;
    float coverTarget=coverPercent.load()*.01f;
    float axialTarget=std::clamp((spanMetres.load()-24)/82.f,0.f,1.f);
    soft+=.04f*(materialPercent.load()*.01f-soft);
    float high=reflectedHigh.load()*(1.f-.58f*soft);
    // One update per 8 ms block. Let energy stored under the roof ring out at the exit.
    float wantedDecay=float(decayMs.load());
    decayEnvelope+=(wantedDecay-decayEnvelope)*(wantedDecay>decayEnvelope?.035f:(wantedDecay<800.f && enclosedAmount.load()>.75f?.035f:.005f));
    static float echoEnabled=1.f,reverbEnabled=1.f;
    const float reverbTarget=lateReverb.load()?1.f:0.f;
    const float echoTarget=wallEcho.load()?1.f:0.f;
    const bool renderLate=reverbTarget>0 || reverbEnabled>0;
    const bool renderEarly=echoTarget>0 || echoEnabled>0;
    const float duration=.01f*decayPercent.load();
    const float lowTime=.01f*lowDecayPercent.load(),highTime=.01f*highDecayPercent.load();
    const int echoOffset=Room::rate/1000*echoDelayMs.load(),lateOffset=Room::rate/1000*preDelayMs.load();
    int decay=int(decayEnvelope);
    room.setDecay(int(duration*std::min(decay,1050)));
    if(!sdkLate)longRoom.setDecay(int(duration*decay));
    enclosedMix+=.045f*(enclosedAmount.load()-enclosedMix);
    corridorMix+=.045f*(corridorAmount.load()-corridorMix);
    float emitterSeconds=duration*(std::max(1.65f,neighbouringDecay.load())*(1.f-enclosedMix)+enclosedMix*decayEnvelope*.001f);
    float sizeTarget=std::clamp((decay-430)/1250.f,0.f,1.f);
    float lateInput[frames]{}, lateOutput[frames]{};
    auto stretchedTap=[&](const float* line,unsigned at,unsigned mask,unsigned n,int i){
        auto read=[&](int percent){return line[(at-(n*percent+50)/100)&mask];};
        float current=read(stretch);
        if(stretch==lastStretch)return current;
        float old=read(lastStretch);
        return old+(current-old)*float(i+1)/frames;
    };
    city+=.045f*(cityReturn.load()-city);
    skyBlend+=.1f*(openSky.load()-skyBlend);
    urbanGain+=.05f*(1.f+streetGain.load()*(streetBoost.load()-1.f)-urbanGain);
    for (int i=0;i<frames;i++) {
        level+=(target-level)*0.00006000f;
        float send=input[i]*level;
        diffuse+=0.00006000f*(diffuseTarget-diffuse);
        covered+=0.00006000f*(coverTarget-covered);
        axialMix+=0.00006000f*(axialTarget-axialMix);
        early[0][head]=send-.75f*level*stereoSide[i];
        early[1][head]=send+.75f*level*stereoSide[i];
        float wall[2];
        for (int ch=0;ch<2;ch++) {
            // Fixed read offsets keep each return at the original pitch. Only
            // the amplitudes change as the room estimate changes.
            wallGain[ch]+=0.00006667f*(gains[ch]-wallGain[ch]);
            farMix[ch]+=0.00005333f*(farTarget[ch]-farMix[ch]);
            auto tap=[&](unsigned n) { return stretchedTap(early[ch],head,32767,Room::scaled(n),i); };
            const unsigned spread=ch*47;
            float close=.62f*tap(349+spread)+.38f*tap(719+spread);
            float distant=.58f*tap(1777+spread)+.42f*tap(3083+spread);
            float gain=wallGain[ch];
            float mix=farMix[ch];
            wall[ch]=gain*(close+(distant-close)*mix);
            float shortAxis=tap(1597+ch*103),longAxis=tap(3863+ch*193);
            float axis=shortAxis+(longAxis-shortAxis)*axialMix;
            wall[ch]+=.48f*covered*axis;
            wall[ch]+=corridorMix*(.40f*axis+.25f*tap(4871+ch*107));
        }
        head=(head+1)&32767;
        echo[2*i]=(1.f-skyBlend+.42f*city)*wall[0]+blockWet*arrivals[2*i];echo[2*i+1]=(1.f-skyBlend+.42f*city)*wall[1]+blockWet*arrivals[2*i+1];
        if(!renderLate)continue;
        float excite=diffuse*(.90f*send+.15f*(wall[0]+wall[1]));
        sizeMix+=0.00014667f*(sizeTarget-sizeMix);
        float l,r,longL,longR;
        room.tick(excite*(1-sizeMix),l,r);
        if (sdkLate) {
            lateInput[i]=excite*(.4f+.6f*sizeMix);
            l*=.6f;r*=.6f;
            longL=longR=0;
        } else longRoom.tick(excite*sizeMix,longL,longR);
        l+=longL;r+=longR;
        // Reinforce the bass already present in the late return.
        bassReturn[0]+=0.02347161f*(l-bassReturn[0]);
        bassReturn[1]+=0.02347161f*(r-bassReturn[1]);
        l+=.50f*covered*bassReturn[0];
        r+=.50f*covered*bassReturn[1];
        wetBlock[i*2]=l;
        wetBlock[i*2+1]=r;
    }
    if (renderLate && sdkLate) steam.process(lateInput,lateOutput,frames,duration*decayEnvelope*.001f,covered,soft,lowTime,highTime);
    for (int i=0;i<frames;i++) {
        for (int ch=0;ch<2;ch++) {
            auto& sample=wetBlock[2*i+ch];
            if(!std::isfinite(lateOutput[i])){lateOutput[i]=0;invalid=true;}
            sample+=lateOutput[i];
            hallBass[ch]+=0.02144876f*(sample-hallBass[ch]);
            sample+=(hall*.80f+.60f*city)*hallBass[ch];
            for(int b=0;b<2;b++){
                auto& x=b==0?echo[2*i+ch]:sample;
                x=tone[b][ch].tick(x);
                low[b][ch]+=0.35335057f*(x-low[b][ch]);
                x=low[b][ch]+high*(x-low[b][ch]);
            }
        }
    }
    for(int ch=0;ch<2;ch++){
        float excitation[frames],returned[frames]{};
        for(int i=0;i<frames;i++){
            unsigned at=(tapHead+i)&16383;
            float earlyReturn=.34f*stretchedTap(taps[ch],at,16383,Room::scaled(735),i)+.24f*stretchedTap(taps[ch],at,16383,Room::scaled(1821),i);
            taps[ch][at]=roomIn[2*i+ch]*blockWet;
            excitation[i]=.55f*taps[ch][(at-Room::scaled(384))&16383];
            echo[2*i+ch]+=(1.f-skyBlend+.42f*city)*earlyReturn;
        }
        if(!renderLate)continue;
        if(!light && emit[ch].effect)emit[ch].process(excitation,returned,frames,emitterSeconds,.8f,soft,lowTime,highTime);
        else{
            emitterFallback[ch].setDecay(int(1000.f*emitterSeconds));
            for(int i=0;i<frames;i++){float l,r;emitterFallback[ch].tick(excitation[i],l,r);returned[i]=.5f*(l+r);}
        }
        for(int i=0;i<frames;i++){
            if(!std::isfinite(returned[i])){returned[i]=0;invalid=true;}
            lateLow[ch]+=0.22671555f*(returned[i]-lateLow[ch]);
            wetBlock[2*i+ch]+=lateLow[ch]+0.32f*(returned[i]-lateLow[ch]);
        }
    }
    for(int i=0;i<frames;i++){
      reverbEnabled+=std::clamp(reverbTarget-reverbEnabled,-1.f/frames,1.f/frames);
      echoEnabled+=std::clamp(echoTarget-echoEnabled,-1.f/frames,1.f/frames);
      for(int ch=0;ch<2;ch++){
        int at=2*i+ch;
        const unsigned pos=(delayHead+i)&16383;
        auto delayedSample=[&](int bus,float sample,int offset,int oldOffset){
            auto& line=delayed[bus][ch];
            line[pos]=sample;
            float value=line[(pos-offset)&16383];
            if(offset==oldOffset)return value;
            float old=line[(pos-oldOffset)&16383];
            return old+(value-old)*float(i+1)/frames;
        };
        float earlySample=delayedSample(0,echo[at],echoOffset,lastEchoDelay);
        float lateSample=delayedSample(1,wetBlock[at],lateOffset,lastPreDelay);
        float reflected=renderEarly?diffusion[ch].echo(equalizer[0][ch].sample(earlySample,settings[0])):0.f;
        float tail=renderLate?equalizer[1][ch].sample(lateSample,settings[1]):0.f;
        wetBlock[at]=echoEnabled*reflected+reverbEnabled*urbanGain*tail;
    }
    }
    if(renderLate && !reverbTarget){
        reverbEnabled=0;
        steam.clear<frames>(false);
        for(auto& e:emit)e.clear<frames>(false);
        for(auto& r:emitterFallback)r.clear();
        room.clear();longRoom.clear();
        std::fill_n(lateLow,2,0.f);std::fill_n(hallBass,2,0.f);std::fill_n(bassReturn,2,0.f);
        std::memset(delayed[1],0,sizeof delayed[1]);
        for(auto& eq:equalizer[1])eq.clear();
    }
    if(renderEarly && !echoTarget){
        echoEnabled=0;
        for(auto& channel:diffusion)channel={};
        std::memset(delayed[0],0,sizeof delayed[0]);
        for(auto& eq:equalizer[0])eq.clear();
    }
    lastStretch=stretch;lastEchoDelay=echoOffset;lastPreDelay=lateOffset;
    delayHead=(delayHead+frames)&16383;
    tapHead=(tapHead+frames)&16383;
    const auto medium=immersion::settings(immersion::listener.load());
    for(unsigned i=0;i<frames;i+=immersion::block)
        listenerWater[Player].process(wetBlock.data()+2*i,medium);
    if(invalid || !validReturn(wetBlock.data(),wetBlock.size())){
        invalid=true;++invalidBlocks;
    }
    if(limiter.process(wetBlock,out) && logging.load())++limitedBlocks;
}
