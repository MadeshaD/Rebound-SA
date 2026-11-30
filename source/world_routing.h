// Game-thread geometry shared by native channels and external audio backends.
Vec trail[16]{};
unsigned trailHead{},trailCount{};
template<class TraceSegment>
void measureDirect(RouteState& src,Vec pos,Vec d,float metres,float emitterRadius,bool unobstructed,
                   int& budget,float (&materialBands)[3],TraceSegment trace){
    if(unobstructed){src.shadow=0.f;}else if(live::started && metres>.05f){
        auto result=live::query(pos,metres>1.5f,emitterRadius,budget);
        src.shadow=1.f-sdkGain(result.occlusion);
        std::copy_n(result.transmission,3,materialBands);
    }else if(metres>1.5f) {
        // Sample the projected source disc. Keep both ray endpoints on
        // their own side of thin occluders near the listener.
        float xy=std::hypot(d.x,d.y);
        Vec side=xy>.001f?Vec{-d.y/xy,d.x/xy,0}:Vec{1,0,0};
        Vec up{-side.y*d.z/metres,side.x*d.z/metres,xy/metres};
        int blocked=0;
        for(auto uv : {std::pair<float,float>{0,0},{1,0},{-1,0},{0,1},{0,-1}}){
            Vec ray{d.x+emitterRadius*(side.x*uv.first+up.x*uv.second),
                    d.y+emitterRadius*(side.y*uv.first+up.y*uv.second),
                    d.z+emitterRadius*up.z*uv.second};
            float len=magnitude(ray);
            blocked+=trace(listener,{ray.x/len,ray.y/len,ray.z/len},len)<len-.06f;
        }
        src.shadow=blocked*.2f;
    } else src.shadow=obstruction(listener,pos,trace);
    tracingDirect=false; // Subsequent rays measure the surrounding geometry.
    if(src.shadow==0.f){src.haveVisible=true;src.lastVisible=listener;}
}

template<class TraceSegment>
bool findRoute(RouteState& src,Vec pos,Vec d,float metres,Vec right,int& budget,TraceSegment trace){
    float horizontal=std::hypot(d.x,d.y);
    src.route=0;
    if(src.shadow>.05f && metres<.5f*sourceRadius && horizontal>.3f){
        Vec unit{d.x/metres,d.y/metres,d.z/metres};
        Vec side{-d.y/horizontal,d.x/horizontal,0};
        Hit nearFace{},farFace{};
        void* nearObject{};void* farObject{};
        budget-=2;
        bool hitNear=castRay(listener,pos,nearFace,nearObject);
        bool hitFar=castRay(pos,listener,farFace,farObject);
        float nearHit=hitNear?dot3(difference(nearFace.point,listener),unit):metres;
        float farHit=hitFar?dot3(difference(farFace.point,listener),unit):0.f;
        float entry=std::max(0.f,std::min(nearHit,farHit)-.45f);
        float exit=std::min(metres,std::max(nearHit,farHit)+.45f);
        bool narrowDetour=false;
        auto bend=[&](float at,float offset){
            return Vec{listener.x+unit.x*at+side.x*offset,
                       listener.y+unit.y*at+side.y*offset,listener.z+unit.z*at};
        };
        auto clear=[&](Vec a,Vec b,bool waypoint){
            Vec delta{b.x-a.x,b.y-a.y,b.z-a.z};float len=magnitude(delta);
            if(len<.005f)return true;
            // A bend exactly on a thin wall is not an opening. Probe beyond
            // intermediate vertices, while allowing an emitter on a surface.
            float margin=waypoint?.03f:0.f;
            return trace(a,{delta.x/len,delta.y/len,delta.z/len},len+margin)>=len+margin-.025f;
        };
        // A T junction often has a shorter L-shaped route than a symmetric detour.
        // Use the shortest verified polyline, including the final leg to the emitter.
        float best=1e9f,bestPan=src.pan,bestExtra=0;
        auto length=[](Vec a,Vec b){return magnitude({a.x-b.x,a.y-b.y,a.z-b.z});};
        Vec chosenA{},chosenB{};
        auto consider=[&](Vec a,Vec b,bool narrow){
            float first=length(a,listener);
            float total=first+length(a,b)+length(b,pos);
            if(budget<3 || first<.15f || total>=best || !clear(listener,a,true) || !clear(a,b,true) || !clear(b,pos,false))return;
            chosenA=a;chosenB=b;best=total;bestExtra=std::max(0.f,total-metres);
            bestPan=std::clamp(((a.x-listener.x)*right.x+(a.y-listener.y)*right.y+
                                (a.z-listener.z)*right.z)/first,-1.f,1.f);
            narrowDetour=narrow;
        };
        if(src.haveRoute)consider(src.entry,src.exit,false);
        Vec edge{};
        if(hitNear && hitFar && outsideCorner(nearFace.point,nearFace.normal,farFace.point,farFace.normal,listener,pos,edge))
            consider(edge,edge,false);
        if(src.haveVisible)consider(src.lastVisible,src.lastVisible,false);
        // Narrow posts: search both nearby edges before spending rays on player history.
        for(float offset:{.55f,-.55f,1.2f,-1.2f}){
            Vec a=bend(entry,offset),b=bend(exit,offset);
            consider(a,b,exit-entry<3.5f);
        }
        if(src.haveVisible && length(src.lastVisible,pos)<150){
            for(unsigned age : {2u,4u,7u,11u,15u}){
                if(age>=trailCount)break;
                Vec waypoint=trail[(trailHead+15-age)%16];
                consider(waypoint,src.lastVisible,false);
            }
        }
        // An opening under a raised panel or over a low barrier can be vertical.
        for(float dz : {-.8f,1.1f}){
            Vec a=bend(entry,0),b=bend(exit,0);a.z+=dz;b.z+=dz;
            consider(a,b,true);
        }
        float midZ=(listener.z+pos.z)*.5f;
        for(Vec corner : {Vec{pos.x,listener.y,midZ},Vec{listener.x,pos.y,midZ}})
            consider(corner,corner,false);
        for(float offset : {1.f,-1.f,2.5f,-2.5f,6.f,-6.f,14.f,-14.f,26.f,-26.f}){
            consider(bend(entry,offset),bend(exit,offset),std::abs(offset)<=2.5f && exit-entry<3.5f);
            Vec corner=bend(.5f*(entry+exit),offset);consider(corner,corner,false);
        }
        if(best<1e9f){
            src.haveRoute=true;src.entry=chosenA;src.exit=chosenB;
            float reach=1.f/(1.f+.09f*bestExtra);
            src.pan+=src.shadow*(bestPan-src.pan);
            src.route=.9f*src.shadow*reach;
            return narrowDetour;
        }
    }
    return false;
}
