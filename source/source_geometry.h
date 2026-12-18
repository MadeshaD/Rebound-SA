// Only the game thread traces the world. The mixer gets a complete snapshot.
Response measureSource(Source& src,DWORD now,int& budget,int& bounceBudget){
    Response response{};
    float elapsed=.001f*std::min<DWORD>(now-src.checked,500);
    src.checked=now;
    TraceScope traceScope(src.geometry);
    Vec pos=src.pos;
    Vec d{pos.x-listener.x,pos.y-listener.y,pos.z-listener.z};
    float metres=magnitude(d);
    const bool returns=reflectionsOn();
    if(!std::isfinite(metres) || (!returns && !directOcclusion)){
        static_cast<RouteState&>(src)={};src.targetLoss=0;
        if(std::isfinite(metres))response.metres=metres;
        return response;
    }
    auto& paths=response.paths;
    WallReturns wallsFound{};
    src.route=0;

    float visibility=1.f;
    float materialBands[3]={.035f,.035f,.035f};
    if (!(metres<sourceRadius)) {
        static_cast<RouteState&>(src)={};
        src.entrance=src.connection=src.surface=src.send=src.roomSend=src.targetLoss=0.f;
        if(returns && useField && metres<fieldRadius.load()){
            Vec direction=unit(d);
            if(distance(listener,direction,metres)>=metres-.06f){
                float nearWall=std::min({distance(pos,{1,0,0},40),distance(pos,{-1,0,0},40),
                    distance(pos,{0,1,0},40),distance(pos,{0,-1,0},40)});
                response.farSend=.12f+.5f*(1.f-nearWall/40.f);
                response.direction=direction;
            }
        }
    }
    else {
        auto trace=[&](Vec o,Vec dir,float range){--budget;return distance(o,dir,range);};
        float transmitted=.035f, highRatio=1.f;
        const float emitterRadius=src.geometry.floorImpact?.14f:.85f;
        measureDirect(src,pos,d,metres,emitterRadius,src.event==entryExitDoor,budget,materialBands,trace);
        if(src.event!=entryExitDoor && metres>.05f){
            visibility=1.f-src.shadow;
            transmitted=std::clamp((materialBands[0]+materialBands[1]+materialBands[2])/3.f,.001f,1.f);
            float broadband=visibility+src.shadow*transmitted;
            highRatio=std::clamp((visibility+src.shadow*materialBands[2])/broadband,.12f,1.f);
        }
        Vec right=read<Vec>(0xB6F028+0x974);
        src.pan=std::clamp((d.x*right.x+d.y*right.y+d.z*right.z)/std::max(metres,1.f),-1.f,1.f);
        bool narrow=findRoute(src,pos,d,metres,right,budget,trace);
        src.targetLoss=-20.f*std::log10(std::max(.001f,1-src.shadow+src.shadow*transmitted));
        if(narrow)src.targetLoss*=.3f;
        if(src.route>0){
            float direct=std::pow(10.f,-src.targetLoss/20.f);
            src.targetLoss=-20.f*std::log10(std::min(1.f,std::hypot(direct,src.route)));
        }
        if(directOcclusion && src.shadow>0.f){
            response.visibility=visibility;
            float detour=src.shadow>.001f?src.route/src.shadow:0.f;
            for(int k=0;k<3;++k)response.transmission[k]=blockedTransfer(sdkGain(materialBands[k]),detour,k);
        }
        response.eq=directOcclusion?int(-2000.f*std::log10(highRatio)*(1-src.route)):0;
        if(!returns){response.metres=metres;response.pan=src.pan;response.shadow=src.shadow;return response;}
        // Measure confinement at the emitter, including open streets with facing walls.
        float wallReturn=0.f,ceilingReturn=0.f;
        Vec directionMoment{};float wallEnergy=0.f;
        SurfacePlane facades[8]{};unsigned facadeCount=0;
        auto surfaceProbe=[&](Vec direction,float range,float& strongest){
            SurfacePlane plane{};
            --budget;
            bool hit=castRay(pos,advance(pos,direction,range),plane.hit,plane.entity);
            float metres=hit?std::clamp(dot3(difference(plane.hit.point,pos),direction),0.f,range):range;
            unsigned char material=hit?plane.hit.material:0;
            float response=surfaceReturn(metres,range,live::surface(material)->absorption[1]);
            if(direction.z==0 && response>0)facades[facadeCount++]=plane;
            strongest=std::max(strongest,response);
            if(direction.z==0 && response>0){
                float energy=response*response;
                Vec point=advance(pos,direction,metres);
                directionMoment=advance(directionMoment,unit(difference(point,listener)),energy);
                wallEnergy+=energy;
            }
            return metres;
        };
        float ceiling=surfaceProbe({0,0,1},probeRadius,ceilingReturn);
        float roof=roofProximity(ceiling);
        float east=surfaceProbe({1,0,0},40,wallReturn);
        float widthX=east+surfaceProbe({-1,0,0},40,wallReturn);
        float north=surfaceProbe({0,1,0},40,wallReturn);
        float widthY=north+surfaceProbe({0,-1,0},40,wallReturn);
        if(ceiling>=probeRadius-.2f){
            for(float x:{-.7071068f,.7071068f})for(float y:{-.7071068f,.7071068f})
                surfaceProbe({x,y,0},40,wallReturn);
        }
        float walls=std::clamp((56.f-std::min(widthX,widthY))/44.f,0.f,1.f);
        if(ceiling<probeRadius-.2f){
            float shared=largeRoomAmount.load()*std::clamp(1.f-metres/probeRadius,0.f,1.f);
            roof=std::max(roof,shared);
            walls=std::max(walls,shared);
        }
        response.roof=roof;
        float localRoom=walls*(.52f+.48f*roof)*(1.f-enclosedAmount.load()*(1.f-entranceLeak));
        // Some material-transmitted energy still excites the indirect field when the
        // budgeted corner search misses. The room path is an energy envelope.
        float transfer=(1.f-src.shadow)+src.shadow*std::sqrt(transmitted);
        if(src.route>0)transfer+=(1.f-transfer)*src.route/(.9f*src.shadow);
        // Single outdoor facade: validate both legs even when the listener has no nearby walls.
        float openPath=(1.f-roof)*(1.f-enclosedAmount.load());
        if(openPath>.01f && facadeCount){
            auto reflected=firstBounce(pos,metres,right,bounceBudget,facades,facadeCount);
            // Allow a weaker scattered return from a visible patch when
            // the specular point is beyond the edge of a finite facade.
            if(reflected.peak()==0 && bounceBudget>0){
                for(unsigned j=0;j<facadeCount && bounceBudget>0;j++){
                    auto& face=facades[j].hit;
                    Vec incoming=difference(face.point,listener);
                    float leg=magnitude(incoming), sourceLeg=magnitude(difference(face.point,pos));
                    if(leg<.1f || dot3(difference(pos,face.point),face.normal)*dot3(difference(listener,face.point),face.normal)<=0)continue;
                    --bounceBudget;
                    if(distance(listener,unit(incoming),leg)<leg-.12f)continue;
                    float gain=.36f*surfaceReturn(sourceLeg,40,live::surface(face.material)->absorption[1]);
                    auto patch=arrival(leg+sourceLeg,metres,gain,dot3(unit(incoming),right));
                    patch.bearing=unit(incoming);
                    reflected.include(patch);
                }
            }
            for(auto path:reflected.side){
                path.gain*=openPath*(.35f+.65f*wallReturn);
                localRoom=std::max(localRoom,.42f*path.gain/.44f);
                wallsFound.include(path);
            }
        }
        // Preserve a single wall's level while sharing it across both arrivals.
        float total=wallsFound.side[0].gain+wallsFound.side[1].gain;
        if(total>0.f){
            for(unsigned side=0;side<2;side++){
                paths.wall[side]=wallsFound.side[side];
                paths.wall[side].gain*=wallsFound.peak()/total;
            }
        }
        float coupling=0.f; Vec mouthDirection{};
        const NearbySpace* selected=nullptr;
        const NearbySpace* second=nullptr;float secondGain=0;
        float sourceLeg,earLeg;
        for(const auto& candidate:neighbours){
            if(candidate.strength<=0)continue;
            float a=magnitude(difference(candidate.point,pos)),b=magnitude(difference(candidate.point,listener));
            float strength=candidate.strength*(1.f-enclosedAmount.load()*entranceLeak)/
                           (1.f+.024f*(a+b));
            if(b>48.f || a>75.f)continue;
            if(strength>coupling){
                second=selected;secondGain=coupling;
                selected=&candidate;coupling=strength;
            }else if(strength>secondGain){second=&candidate;secondGain=strength;}
        }
        for(int attempt=0;selected && attempt<2;attempt++){
            sourceLeg=magnitude(difference(selected->point,pos));
            earLeg=magnitude(difference(selected->point,listener));
            mouthDirection=unit(difference(selected->point,listener));
            if(trace(listener,mouthDirection,earLeg)<earLeg-.08f ||
               trace(pos,unit(difference(selected->point,pos)),sourceLeg)<sourceLeg-.08f){
                selected=second;coupling=attempt==0?secondGain:0.f;continue;
            }
            paths.entryEcho=arrival(sourceLeg+earLeg+4.f,metres,.63f*coupling,dot3(right,mouthDirection));
            break;
        }
        Vec arrival=src.route>0 ? Vec{src.entry.x-listener.x,src.entry.y-listener.y,src.entry.z-listener.z} : d;
        Vec sourceDirection=unit(arrival);
        float reflectionMix=wallReturn*std::clamp(1.f-src.shadow,0.f,1.f);
        Vec wallDirection=wallEnergy>.001f?advance({},directionMoment,1.f/wallEnergy):sourceDirection;
        Vec fieldDirection=advance(sourceDirection,difference(wallDirection,sourceDirection),reflectionMix);
        float mouthShare=coupling/(localRoom+coupling+.001f);
        response.direction=advance(fieldDirection,difference(mouthDirection,fieldDirection),mouthShare);
        auto follow=[elapsed](float old,float target){
            float tau=target<old?.32f:.09f;
            return old+(target-old)*(1.f-std::exp(-elapsed/tau));
        };
        src.entrance=follow(src.entrance,std::min(1.f,1.f-src.shadow+src.route));
        float access=std::clamp(1.f-src.shadow+src.route,0.f,1.f);
        float connected=0.f;
        if(metres>12.f && roof*walls>.05f && access>.05f && enclosedAmount.load()>.05f){
            Vec middle=advance(listener,d,.5f);
            float midRoof=trace(middle,{0,0,1},probeRadius);
            connected=enclosedAmount.load()*roof*walls*access*
                std::clamp((probeRadius-midRoof)/(.2f*probeRadius),0.f,1.f);
        }
        src.connection=follow(src.connection,connected);
        response.outdoor=openPath*wallReturn*float(wallsFound.peak()>0);
        float wallPan=wallEnergy>.001f?dot3(directionMoment,right)/wallEnergy:src.pan;
        float roomPan=src.pan+(wallPan-src.pan)*wallReturn*access;
        response.wallOffset=roomPan+mouthShare*(dot3(right,mouthDirection)-roomPan)-src.pan;
        src.surface=follow(src.surface,tunnelWeight(wallReturn,ceilingReturn,roof*walls,enclosedAmount.load()));
        src.roomSend=follow(src.roomSend,std::max(localRoom*transfer,coupling));
        src.send=follow(src.send,transfer*(1.f-.45f*localRoom));

    }
    response.metres=metres;
    response.pan=src.pan;response.shadow=src.shadow;
    response.access=src.entrance;response.connection=src.connection;
    response.surface=src.surface;response.local=src.roomSend;response.send=src.send;
    return response;
}
