// Observe ordinary imports from the audio backend regardless of the client ASI name.
// Call through the original export. Leave entries owned by another hook untouched.
namespace externalAudio {
template<class T> bool bind(T& target,HMODULE dll,const char* name){
    FARPROC symbol=GetProcAddress(dll,name);
    static_assert(sizeof(target)==sizeof(symbol));
    std::memcpy(&target,&symbol,sizeof(target));return symbol!=nullptr;
}
struct Entry {FARPROC original,wrapper;};
template<class T> Entry entry(T target,T wrapped){
    Entry e{};memcpy(&e.original,&target,sizeof(target));memcpy(&e.wrapper,&wrapped,sizeof(wrapped));return e;
}
Entry hooks[15]{};
HMODULE al{},bass{};
unsigned installed{};
bool pin(HMODULE mod){
    HMODULE keep{};
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                              reinterpret_cast<LPCWSTR>(mod),&keep)!=FALSE;
}
void discover(){
    if(!bass)if(HMODULE mod=GetModuleHandleW(L"bass.dll")){
        using namespace bass3d;
        if(pin(mod)){
            bass=mod;
            bind(apply3D,mod,"BASS_Apply3D");
            bind(factors,mod,"BASS_Get3DFactors");bind(available,mod,"BASS_ChannelGetData");
            bind(setDspEx,mod,"BASS_ChannelSetDSPEx");bind(removeSync,mod,"BASS_ChannelRemoveSync");
            if(bind(position,mod,"BASS_ChannelSet3DPosition") && bind(getInfo,mod,"BASS_ChannelGetInfo") &&
               bind(getAttribute,mod,"BASS_ChannelGetAttribute") && bind(getConfig,mod,"BASS_GetConfig") &&
               bind(attributes3d,mod,"BASS_ChannelGet3DAttributes") && bind(setDsp,mod,"BASS_ChannelSetDSP") && bind(setSync,mod,"BASS_ChannelSetSync") &&
               bind(channelLock,mod,"BASS_ChannelLock") && bind(active,mod,"BASS_ChannelIsActive"))
                hooks[0]=entry(position,observe);
        }
    }
    if(!al)if(HMODULE mod=GetModuleHandleW(L"OpenAL32.dll")){
        using namespace al3d;
        if(pin(mod)){
            al=mod;
            bool ok=bind(set3F,mod,"alSource3f") && bind(context,mod,"alcGetCurrentContext") && bind(device,mod,"alcGetContextsDevice") &&
                bind(extension,mod,"alcIsExtensionPresent") &&
                bind(isSource,mod,"alIsSource") && bind(getBufferI,mod,"alGetBufferi") &&
                bind(gen,mod,"alGenSources") && bind(al3d::remove,mod,"alDeleteSources") &&
                bind(al3d::play,mod,"alSourcePlay") && bind(sourceI,mod,"alSourcei") && bind(getF,mod,"alGetSourcef") &&
                bind(getI,mod,"alGetSourcei") && bind(get3F,mod,"alGetSource3f") &&
                bind(bufferData,mod,"alBufferData") && bind(deleteBuffers,mod,"alDeleteBuffers") &&
                bind(getListenerF,mod,"alGetListenerf") && bind(getInteger,mod,"alGetInteger") &&
                bind(destroy,mod,"alcDestroyContext");
            if(!ok){context=nullptr;return;}
            if(!(bind(isFilter,mod,"alIsFilter") && bind(getFilterI,mod,"alGetFilteri") && bind(getFilterF,mod,"alGetFilterf") &&
                 bind(filterI,mod,"alFilteri") && bind(filterF,mod,"alFilterf") &&
                 bind(genFilters,mod,"alGenFilters")))genFilters=nullptr;
            hooks[1]=entry(gen,generated);hooks[2]=entry(al3d::remove,deleted);hooks[3]=entry(al3d::play,played);
            hooks[4]=entry(sourceI,assigned);hooks[5]=entry(bufferData,uploaded);hooks[6]=entry(destroy,destroyed);
            hooks[7]=entry(set3F,positioned);
            if(bind(setFV,mod,"alSourcefv"))hooks[8]=entry(setFV,positionedVector);
            hooks[9]=entry(deleteBuffers,deletedBuffers);
            if(bind(queueBuffers,mod,"alSourceQueueBuffers") && bind(unqueueBuffers,mod,"alSourceUnqueueBuffers")){
                hooks[10]=entry(queueBuffers,queued);hooks[11]=entry(unqueueBuffers,unqueued);
            }
            if(bind(al3d::stop,mod,"alSourceStop"))hooks[12]=entry(al3d::stop,stopped);
            if(bind(pauseSource,mod,"alSourcePause"))hooks[13]=entry(pauseSource,paused);
            if(bind(rewindSource,mod,"alSourceRewind"))hooks[14]=entry(rewindSource,rewound);
        }
    }
}
void inspect(HMODULE module){
    auto base=reinterpret_cast<BYTE*>(module);
    auto dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if(dos->e_magic!=IMAGE_DOS_SIGNATURE)return;
    auto pe=reinterpret_cast<const IMAGE_NT_HEADERS*>(base+dos->e_lfanew);
    if(pe->Signature!=IMAGE_NT_SIGNATURE)return;
    auto dir=pe->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    const DWORD bytes=pe->OptionalHeader.SizeOfImage;
    if(!dir.VirtualAddress || dir.VirtualAddress>=bytes || dir.Size>bytes-dir.VirtualAddress)return;
    auto imports=reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base+dir.VirtualAddress);
    for(unsigned i=0;i<dir.Size/sizeof(*imports) && imports[i].Name;i++){
        if(imports[i].Name>=bytes || !imports[i].FirstThunk || imports[i].FirstThunk>=bytes)continue;
        auto name=reinterpret_cast<const char*>(base+imports[i].Name);
        if(!memchr(name,0,std::min<DWORD>(bytes-imports[i].Name,32)))continue;
        if(_stricmp(name,"bass.dll") && _stricmp(name,"openal32.dll"))continue;
        auto slots=reinterpret_cast<void**>(base+imports[i].FirstThunk);
        size_t count=(bytes-imports[i].FirstThunk)/sizeof(*slots);
        for(;count && *slots;--count,++slots)for(auto h:hooks)if(h.original && *slots==reinterpret_cast<void*>(h.original)){
            DWORD old{},ignored{};
            if(VirtualProtect(slots,sizeof(*slots),PAGE_READWRITE,&old)){
                if(InterlockedCompareExchangePointer(slots,reinterpret_cast<void*>(h.wrapper),
                    reinterpret_cast<void*>(h.original))==reinterpret_cast<void*>(h.original))++installed;
                VirtualProtect(slots,sizeof(*slots),old,&ignored);
            }
            break;
        }
    }
}
void scan(DWORD now){
    static DWORD last{};
    if(last && now-last<2500)return;
    last=now;discover();
    if(!al && !bass)return;
    HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPMODULE,GetCurrentProcessId());
    if(snapshot==INVALID_HANDLE_VALUE)return;
    MODULEENTRY32W m{};m.dwSize=sizeof(m);
    if(Module32FirstW(snapshot,&m))do{
        HMODULE module{};
        if(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,reinterpret_cast<LPCWSTR>(m.modBaseAddr),&module)){
            inspect(module);FreeLibrary(module);
        }
    }while(Module32NextW(snapshot,&m));
    CloseHandle(snapshot);
}
}
