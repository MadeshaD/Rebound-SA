// Worker-owned fallback for reflections only. The original game client has
// priority and is the only path capable of processing the entire game mix.
class SharedOutput {
    IAudioClient* client{};
    IAudioRenderClient* render{};
    HANDLE event{};
    UINT32 capacity{},goal{};
    bool running{};
public:
    ~SharedOutput(){close();}
    void close(){
        if(client && running)client->Stop();
        if(render){render->Release();render=nullptr;}
        if(client){client->Release();client=nullptr;}
        if(event){CloseHandle(event);event=nullptr;}
        running=false;
    }
    explicit operator bool()const{return render!=nullptr;}
    bool open(unsigned target){
        close();
        IMMDeviceEnumerator* enumerator{};
        auto hr=CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_INPROC_SERVER,
            __uuidof(IMMDeviceEnumerator),reinterpret_cast<void**>(&enumerator));
        if(FAILED(hr))return false;
        IMMDevice* device{};
        hr=enumerator->GetDefaultAudioEndpoint(eRender,eMultimedia,&device);
        enumerator->Release();
        if(FAILED(hr))return false;
        hr=device->Activate(__uuidof(IAudioClient),CLSCTX_INPROC_SERVER,nullptr,reinterpret_cast<void**>(&client));
        device->Release();
        if(FAILED(hr))return false;
        WAVEFORMATEX fmt{WAVE_FORMAT_IEEE_FLOAT,2,Room::rate,Room::rate*8,8,32,0};
        constexpr DWORD flags=AUDCLNT_STREAMFLAGS_EVENTCALLBACK|AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM|
            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        goal=target;
        REFERENCE_TIME duration=10000000LL*(target+Room::frames)/Room::rate;
        event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        if(!event || FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,flags,duration,0,&fmt,nullptr)) ||
           FAILED(client->GetBufferSize(&capacity)) || capacity<Room::frames ||
           FAILED(client->SetEventHandle(event)) ||
           FAILED(client->GetService(__uuidof(IAudioRenderClient),reinterpret_cast<void**>(&render)))){
            close();return false;
        }
        return true;
    }
    HRESULT space(UINT32& queued){
        if(goal!=gameOutput::targetFrames())return S_FALSE;
        auto hr=client->GetCurrentPadding(&queued);
        if(FAILED(hr) || queued>capacity)return E_FAIL;
        if(queued<goal && capacity-queued>=Room::frames)return S_OK;
        WaitForSingleObject(event,16);return E_PENDING;
    }
    bool write(const float* world,const float* player,unsigned queued){
        BYTE* data{};
        if(FAILED(render->GetBuffer(Room::frames,&data)))return false;
        auto dst=reinterpret_cast<float*>(data);
        for(int i=0;i<2*Room::frames;++i)dst[i]=world[i]+player[i];
        if(FAILED(render->ReleaseBuffer(Room::frames,0)))return false;
        if(!running && (queued+Room::frames>=goal || queued+2*Room::frames>capacity)){
            if(FAILED(client->Start()))return false;
            running=true;
        }
        return true;
    }
};
