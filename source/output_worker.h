DWORD WINAPI worker(void*) {
    // Tiny residuals from long decays can stall floating-point filters.
    // Scope flush-to-zero to this dedicated worker, never the game's thread.
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    MixHealth health;
    SteamReturn steam[2],emit[2][2];
    SoundField field[2];
    if(steam[0].start((pluginDirectory()+L"phonon.dll").c_str(),Room::rate,frames)){
        steam[1].startSibling(steam[0],Room::rate,frames);
        for(int group=0;group<2;group++)if(steam[group].effect){
            field[group].start(steam[group]);
            for(auto& emitter:emit[group])emitter.startSibling(steam[0],Room::rate,frames);
        }
    }
    sdkReverbReady=steam[0].effect!=nullptr;
    fieldReady=field[0].available;hrtfReady=field[0].hrtf!=nullptr;
    if(directfx::ready){
        for(auto& water:emitterWater)water.open(directfx::api,Room::rate,1);
        for(auto& water:listenerWater)water.open(directfx::api,Room::rate,2);
    }
    constexpr int blocks=12;
    gameOutput::auxiliaryThread=GetCurrentThreadId();
    const bool com=SUCCEEDED(CoInitializeEx(nullptr,COINIT_MULTITHREADED));
    SharedOutput fallback;
    WAVEFORMATEX format{WAVE_FORMAT_PCM,2,Room::rate,Room::rate*4,4,16,0};
    HANDLE event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    HWAVEOUT output{};
    WAVEHDR headers[blocks]{};short data[blocks][frames*2]{};
    int prepared=0,index=0;
    DWORD lastOpen=GetTickCount()-1000;
    auto closeFallback=[&](){
        if(!output)return;
        waveOutReset(output);
        for(int i=0;i<prepared;i++)waveOutUnprepareHeader(output,&headers[i],sizeof(WAVEHDR));
        waveOutClose(output);output=nullptr;prepared=0;index=0;
    };
    auto openFallback=[&](){
        if(!event)return false;
        auto error=waveOutOpen(&output,WAVE_MAPPER,&format,reinterpret_cast<DWORD_PTR>(event),0,CALLBACK_EVENT);
        if(error!=MMSYSERR_NOERROR){output=nullptr;outputError=error;return false;}
        for(;prepared<blocks;prepared++){
            auto& hdr=headers[prepared];
            hdr={};hdr.lpData=reinterpret_cast<char*>(data[prepared]);hdr.dwBufferLength=sizeof(data[0]);
            error=waveOutPrepareHeader(output,&hdr,sizeof(hdr));
            if(error!=MMSYSERR_NOERROR){outputError=error;closeFallback();return false;}
        }
        return true;
    };
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_ABOVE_NORMAL);
    ready=true;
    bool usedFallback=false,speechRendering=false;
    DWORD retryShared=0;
    unsigned tail=0;
    for(;;){
        bool shared=gameOutput::live();
        unsigned queued{};
        health.update(GetTickCount(),gameOutput::underruns.load());
        if(health.reserve!=gameOutput::reserveMs.load())gameOutput::reserveMs=health.reserve;
        if(health.reduced!=reduced.load()){
            reduced=health.reduced;
            if(health.reduced)++overloads;
        }
        if(shared){
            if(fallback)fallback.close();
            if(output)closeFallback();
            if(outputMode!=1){outputMode=1;outputError=0;}
            usedFallback=false;
            queued=gameOutput::stems.size();
            if(queued>=gameOutput::fillGoal.load()){
                WaitForSingleObject(gameOutput::demand,16);continue;
            }
        }else{
            DWORD now=GetTickCount();
            if(!output && !fallback){
                AcquireSRWLockExclusive(&voiceLock);
                for(auto& voice:voices)if(voice.player)voice.player->setRoute(false);
                ReleaseSRWLockExclusive(&voiceLock);
                if(now-lastOpen<1000){Sleep(20);continue;}
                lastOpen=now;
                if(com && (!retryShared || LONG(now-retryShared)>=0))fallback.open(gameOutput::targetFrames());
                if(!fallback && !openFallback()){outputMode=0;Sleep(20);continue;}
                outputMode=fallback?2:3;outputError=0;usedFallback=false;
            }
            if(fallback){
                auto hr=fallback.space(queued);
                if(hr==E_PENDING)continue;
                if(hr!=S_OK){
                    fallback.close();outputMode=0;lastOpen=now-1000;
                    if(FAILED(hr))retryShared=now+5000;
                    continue;
                }
            }else{
                for(auto& hdr:headers)if(hdr.dwFlags&WHDR_INQUEUE)queued+=frames;
                if((headers[index].dwFlags&WHDR_INQUEUE) || queued>=gameOutput::targetFrames()){
                    WaitForSingleObject(event,16);continue;
                }
            }
            if(logging && usedFallback && !queued)++queueUnderruns;
        }
        float world[2*frames]{},playerWet[2*frames]{};
        float playerDry[2*frames]{};
        const unsigned generation=sceneGeneration.load();
        const auto state=healthAudio::snapshot();
        const bool protect=shared && gameOutput::hasSDK && !state.bypass && (state.amount>0.f || state.fade<1.f);
        render<false>(world,steam[0],emit[0],field[0],queued,nullptr,false);
        AcquireSRWLockShared(&voiceLock);
        bool speechActive=std::any_of(std::begin(voices),std::end(voices),[](const Voice& v){return v.buffer && v.isPlayer;});
        ReleaseSRWLockShared(&voiceLock);
        if(speechActive){
            float ms=std::max(1600.f,decayMs.load()*.0001f*decayPercent.load()*lowDecayPercent.load()+550.f);
            tail=unsigned(std::min(ms,45000.f)*(Room::rate/1000));
        }
        if(speechActive || tail || speechRendering){
            const bool clear=!speechActive && !tail;
            render<true>(playerWet,steam[1],emit[1],field[1],queued,playerDry,protect,clear);
            speechRendering=!clear;
            if(!speechActive)tail-=std::min<unsigned>(tail,frames);
        }
        if(logging){
            ++rendered;
            for(int i=0;i<frames*2;++i)if(std::abs(world[i])+std::abs(playerWet[i])>1.e-6f){++audible;break;}
        }
        if(generation!=sceneGeneration.load() || shared!=gameOutput::live())continue;
        if(shared){
            Stems packet[frames];
            for(int i=0;i<frames;i++)for(int c=0;c<2;c++){
                packet[i].world[c]=world[2*i+c];
                packet[i].player[c]=playerWet[2*i+c]+playerDry[2*i+c];
            }
            if(!gameOutput::stems.push(packet,frames))++rejected;
        }else if(fallback){
            if(!fallback.write(world,playerWet,queued)){
                fallback.close();outputMode=0;lastOpen=GetTickCount()-1000;retryShared=GetTickCount()+5000;
            }else usedFallback=true;
        }else{
            for(int i=0;i<frames*2;i++)
                data[index][i]=short(std::clamp((world[i]+playerWet[i])*32768.f,-32768.f,32767.f));
            auto error=waveOutWrite(output,&headers[index],sizeof(WAVEHDR));
            if(error!=MMSYSERR_NOERROR){outputMode=0;outputError=error;closeFallback();usedFallback=false;continue;}
            usedFallback=true;index=(index+1)%blocks;
        }
    }

}
