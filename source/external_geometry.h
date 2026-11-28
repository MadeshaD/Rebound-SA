// Only called from the main game thread, after the listener measurement.
struct ExternalPath {float low=1,high=1;};
ExternalPath externalPath(Vec position){
    ExternalPath p;
    float metres=magnitude(difference(position,listener));
    if(!directOcclusion || !live::started || !(metres>.15f && metres<sourceRadius))return p;
    int budget=16;
    auto path=live::query(position,metres>1.5f,.65f,budget);
    float visibility=sdkGain(path.occlusion);
    p.low=visibility+(1-visibility)*sdkGain(path.transmission[0]);
    p.high=visibility+(1-visibility)*sdkGain(path.transmission[2]);
    return p;
}
uintptr_t parkedOwner{};
DWORD nextRadioProbe{};
void updateRadioOwner(uintptr_t settings,uintptr_t occupied,bool broadcasting,DWORD now){
    // s_pVehicleAudioSettingsForRadio points into the active owner's vehicle audio entity.
    constexpr uintptr_t vehicleAudio=0x138, radioSettings=0x80;
    uintptr_t car=settings>vehicleAudio+radioSettings?settings-vehicleAudio-radioSettings:0;
    if(!car || car==occupied || !broadcasting || !livePhysical(car) || (read<BYTE>(car+0x36)&7)!=2 ||
       read<uintptr_t>(car+vehicleAudio+4)!=car){
        parkedOwner=0;directfx::parkedLow=1;directfx::parkedHigh=1;return;
    }
    if(car==parkedOwner && LONG(now-nextRadioProbe)<0)return;
    parkedOwner=car;nextRadioProbe=now+100;
    auto matrix=read<uintptr_t>(car+0x14);
    auto pos=read<Vec>(matrix?matrix+0x30:car+4);
    pos.z+=.65f;
    auto response=externalPath(pos);
    directfx::parkedLow=response.low;directfx::parkedHigh=response.high;
}
void parkedRadio(bool active,DWORD now){
    uintptr_t settings=active?read<uintptr_t>(0xB6B99C):0;
    uintptr_t occupied=settings?reinterpret_cast<uintptr_t(__cdecl*)(int,bool)>(0x56E0D0)(-1,false):0;
    bool broadcasting=settings && reinterpret_cast<bool(__thiscall*)(uintptr_t)>(0x4E8350)(0x8CB6F8);
    updateRadioOwner(settings,occupied,broadcasting,now);
}
