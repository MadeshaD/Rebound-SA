// Every backend feeds this stage once, as normalized mono samples.
// The native dry path and all host-owned effects remain outside these buses.
template<class ReadSample>
void mixReflections(ReturnVoice& v,MixBuses buses,const Response& r,ArrivalQueue& queue,
                    const IPLCoordinateSpace3& camera,bool resync,float metres,float sourceGain,
                    float emitted,float emittedDb,float voiceDb,bool engine,bool dialogue,bool ambient,
                    ReadSample sample){
    auto paths=r.paths;
    const int stretch=echoStretch.load();
    for(auto& bounce:paths.wall){
        if(bounce.gain>0 && magnitude(bounce.bearing)>.5f){
            auto dir=audioVector(bounce.bearing),right=camera.right;
            bounce.pan=std::clamp(dir.x*right.x+dir.y*right.y+dir.z*right.z,-1.f,1.f);
        }
        bounce.delay=(bounce.delay*stretch+50)/100;
    }
    paths.entryEcho.delay=(paths.entryEcho.delay*stretch+50)/100;
    float highBand=airAbsorption?std::pow(10.f,-std::min(15.f,.09f*metres)/20.f):1.f;
    float distanceMix=std::clamp((metres-12.f)/88.f,0.f,1.f);
    sourceGain*=returnGain(.01f*coverPercent.load(),r.roof,metres,farGainDb.load(),emitted,r.access);
    // Recover return energy only when both endpoints have overhead cover.
    const float unboostedGain=sourceGain;
    sourceGain*=1.f+1.55f*corridorAmount.load()*r.roof;
    sourceGain*=std::pow(10.f,.05f*tunnelBoostDb.load()*r.surface);
    // Engine loops already sustain the room. Limit the extra tunnel gain for them.
    if(engine)sourceGain=std::min(sourceGain,unboostedGain*1.12f);
    if(dialogue)sourceGain*=speechMix.load();
    float quietFloor=quietFloorGain.load();
    float gain=r.send*sourceGain;
    float recover=tunnelRecoveryDb(metres,r.connection,farGainDb.load(),
                                   emittedDb,voiceDb);
    float localGain=sourceGain*r.local*std::pow(10.f,.05f*recover);
    // Distant traffic and ambient banks can excite a quiet directional bed even on open streets.
    float ambientSend=buses.fieldMono && ambient ?
        .12f*distanceMix*sourceGain*r.send : 0.f;
    if(buses.fieldMono)ambientSend+=sourceGain*r.farSend;
    float fieldTarget=buses.fieldMono?fieldDistanceGain(metres,float(fieldRadius.load())):0.f;
    // The output block already crossfades on synchronization. Start the room
    // send at its measured level so its slower tracking filter preserves attacks.
    if(resync)v.roomGain=localGain;
    // Keep the measured delay fixed between geometry updates. Smoothing a
    // moving read offset would pitch-shift sustained notes such as horns.
    const float coverageBefore=v.bounceCoverage;
    constexpr float follow=.064493f; // 8 ms block, 120 ms time constant
    const bool measured=paths.wall[0].gain>0 || paths.wall[1].gain>0;
    v.bounceCoverage=resync?float(measured):coverageBefore+follow*(float(measured)-coverageBefore);
    for(unsigned side=0;side<2;side++){
        auto& path=paths.wall[side];
        const auto& old=v.lastPaths.wall[side];
        float target=path.gain;
        if(target==0.f)path=old;
        if(old.gain>0.f)path.pan=old.pan+follow*(path.pan-old.pan);
        path.gain=resync?target:old.gain+follow*(target-old.gain);
        if(target==0.f && path.gain<.0001f)path={};
        v.nearWall[side].update(path,v.looping,resync || stretch!=v.wallStretch,stretch);
    }
    v.wallStretch=stretch;
    if(resync){
        v.pan=r.pan;
        v.roomPan=std::clamp(r.pan+r.wallOffset,-1.f,1.f);
    }
    const bool hasEarly=measured || v.lastPaths.wall[0].gain>0 || v.lastPaths.wall[1].gain>0 ||
                        paths.entryEcho.gain>0 || v.lastPaths.entryEcho.gain>0;
    auto before=v.lastBus;
    float panTarget=r.pan;
    const float wallOffset=r.wallOffset;
    float edgeFilter=.87f-.66f*r.shadow;
    for (int i=0;i<frames;i++) {
        float raw=sample(i);
        v.airLow+=0.35335057f*(raw-v.airLow);
        raw=v.airLow+highBand*(raw-v.airLow);
        float intensity=std::abs(raw)*emitted;
        v.envelope+=(intensity-v.envelope)*(intensity>v.envelope?0.01606469f:0.00025335f);
        raw*=quietFloor+(1.f-quietFloor)*std::min(1.f,v.envelope*3.f);
        v.roomGain+=0.00040004f*(localGain-v.roomGain);
        v.gain+=(gain-v.gain)*0.01673689f;
        float value=v.gain*raw;
        v.shade+=edgeFilter*(value-v.shade);
        v.pan+=0.00066678f*(panTarget-v.pan);
        float roomSample=raw*v.roomGain;
        v.roomPan+=0.00066678f*(std::clamp(v.pan+wallOffset,-1.f,1.f)-v.roomPan);
        v.lastBus={v.shade,v.shade*v.pan,
                   roomSample*(1-.85f*v.roomPan),roomSample*(1+.85f*v.roomPan)};
        if(resync && i<128)for(unsigned k=0;k<before.size();++k)
            v.lastBus[k]=before[k]+(v.lastBus[k]-before[k])*((i+1)/128.f);
        float t=float(i+1)/frames;
        if(hasEarly){
            float earlySample=raw*sourceGain;
            auto add=[&](const Arrival& old,const Arrival& now){
                if(resync || (old.delay==now.delay && old.pan==now.pan && old.gain==now.gain)){
                    queue.add(i,now,earlySample);
                    return;
                }
                queue.add(i,old,earlySample*(1.f-t));
                queue.add(i,now,earlySample*t);
            };
            for(unsigned side=0;side<2;++side)add(v.lastPaths.wall[side],paths.wall[side]);
            add(v.lastPaths.entryEcho,paths.entryEcho);
        }
        float replaced=resync?v.bounceCoverage:coverageBefore+t*(v.bounceCoverage-coverageBefore);
        auto bus=v.lastBus;bus[0]*=1.f-replaced;bus[1]*=1.f-replaced;
        buses.add(i,bus);
        if(buses.fieldMono){
            v.fieldLevel+=0.00066678f*(fieldTarget-v.fieldLevel);
            v.ambientGain+=0.00066678f*(ambientSend-v.ambientGain);
            float value=v.fieldLevel*(.5f*(v.lastBus[2]+v.lastBus[3])+v.ambientGain*raw);
            if(resync && i<128)value=v.lastAmbient+(value-v.lastAmbient)*(i+1)/128.f;
            buses.fieldMono[i]=value;
            if(i==frames-1)v.lastAmbient=value;
        }
    }
    v.lastPaths=paths;
}
