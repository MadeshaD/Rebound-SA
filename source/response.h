#pragma once
#include <array>
#include "early_geometry.h"
// Geometry is published by the game thread. The mixer copies it once per block.
struct Response {
    EarlyPaths paths{};
    Vec direction{};
    float metres{},pan{},shadow{},roof{},surface{},outdoor{},wallOffset{},connection{};
    float send{},local{},access{},farSend{};
    float visibility=1.f,transmission[3]{1,1,1};
    int eq{};
    float gain(unsigned k)const{return visibility+(1.f-visibility)*transmission[k];}
};
struct ReturnVoice {
    EarlyPaths lastPaths{};
    NearWallDelay nearWall[2]{};
    int wallStretch{};
    float airLow{},envelope{};
    float fieldLevel{},ambientGain{},lastAmbient{};
    std::array<float,4> lastBus{};
    float gain{};
    float pan{},roomPan{},shade{},roomGain{};
    float bounceCoverage{};
    bool looping{};
};
struct MixBuses {
    float *mono,*side,*room,*fieldMono;
    void add(int i,const std::array<float,4>& v,float gain=1.f){

        mono[i]+=v[0]*gain;side[i]+=v[1]*gain;
        room[2*i]+=v[2]*gain;room[2*i+1]+=v[3]*gain;
    }
    void fade(std::array<float,4>& last){
        for(int i=0;i<128;i++)add(i,last,1.f-(i+1)/128.f);
        last={};
    }
};
