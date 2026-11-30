// All queries and position transforms run on the game thread.
struct ExternalPath {float low=1,high=1;};
ExternalPath externalPath(Vec pos,RouteState& state){
    auto d=difference(pos,listener);
    float metres=magnitude(d);
    if(!directOcclusion || !(metres>.05f && metres<sourceRadius)){state={};return {};}
    int budget=64;
    float bands[3]={.035f,.035f,.035f};
    auto trace=[&](Vec a,Vec dir,float range){--budget;return distance(a,dir,range);};
    measureDirect(state,pos,d,metres,.85f,false,budget,bands,trace);
    Vec right=read<Vec>(0xB6F028+0x974);
    state.pan=std::clamp(dot3(unit(d),right),-1.f,1.f);
    findRoute(state,pos,d,metres,right,budget,trace);
    float detour=state.shadow>.001f?state.route/state.shadow:0.f;
    auto gain=[&](int k){return 1.f-state.shadow+state.shadow*blockedTransfer(sdkGain(bands[k]),detour,k);};
    return {gain(0),gain(2)};
}
Vec routedPosition(Vec pos,const RouteState& state){
    if(state.route<=0)return pos;
    auto direct=difference(pos,listener),edge=difference(state.entry,listener);
    float radius=magnitude(direct);
    if(magnitude(edge)<.1f)return pos;
    Vec blend=advance(advance({},direct,1-state.shadow),unit(edge),state.shadow*radius);
    return magnitude(blend)>.01f?advance(listener,unit(blend),radius):pos;
}
RouteState parkedRoute{};
uintptr_t parkedOwner{};
DWORD nextRadioProbe{};
void updateRadioOwner(uintptr_t settings,uintptr_t occupied,bool broadcasting,DWORD now){
    // s_pVehicleAudioSettingsForRadio points into the active owner's vehicle audio entity.
    constexpr uintptr_t vehicleAudio=0x138, radioSettings=0x80;
    uintptr_t car=settings>vehicleAudio+radioSettings?settings-vehicleAudio-radioSettings:0;
    if(!car || car==occupied || !broadcasting || !livePhysical(car) || (read<BYTE>(car+0x36)&7)!=2 ||
       read<uintptr_t>(car+vehicleAudio+4)!=car){
        parkedRoute={};directfx::parkedPan=0;directfx::parkedBlend=0;parkedOwner=0;directfx::parkedLow=1;directfx::parkedHigh=1;return;
    }
    if(car!=parkedOwner || LONG(now-nextRadioProbe)>=0){
        if(car!=parkedOwner)parkedRoute={};
        parkedOwner=car;nextRadioProbe=now+100;
        auto matrix=read<uintptr_t>(car+0x14);
        auto pos=read<Vec>(matrix?matrix+0x30:car+4);
        pos.z+=.65f;
        auto response=externalPath(pos,parkedRoute);
        directfx::parkedLow=response.low;directfx::parkedHigh=response.high;
    }
    // Use the same listener-space entry point as GTA's routed hardware voices.
    // The stereo processor already blends direct and routed audio by shadow.
    bool routed=parkedRoute.route>0;
    directfx::parkedPan=routed?unit(gameAudioPosition(parkedRoute.entry)).x:0.f;
    directfx::parkedBlend=routed?parkedRoute.shadow:0.f;
}
void parkedRadio(bool active,DWORD now){
    uintptr_t settings=active?read<uintptr_t>(0xB6B99C):0;
    uintptr_t occupied=settings?reinterpret_cast<uintptr_t(__cdecl*)(int,bool)>(0x56E0D0)(-1,false):0;
    bool broadcasting=settings && reinterpret_cast<bool(__thiscall*)(uintptr_t)>(0x4E8350)(0x8CB6F8);
    updateRadioOwner(settings,occupied,broadcasting,now);
}
