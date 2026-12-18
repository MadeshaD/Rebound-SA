#pragma once
#include <algorithm>
#include <cmath>
#include "phonon.h"

inline float sdkGain(float value){
    return std::isfinite(value)?std::clamp(value,0.f,1.f):1.f;
}

inline IPLDirectEffectParams sdkDirectParams(float visibility,const float transmission[3],
                                              unsigned rate){
    IPLDirectEffectParams params{};
    params.occlusion=sdkGain(visibility);
    int flags=IPL_DIRECTEFFECTFLAGS_APPLYOCCLUSION|IPL_DIRECTEFFECTFLAGS_APPLYTRANSMISSION;
    // AirPath already applies atmospheric losses at the source rate.
    params.transmissionType=rate<24000?IPL_TRANSMISSIONTYPE_FREQINDEPENDENT:IPL_TRANSMISSIONTYPE_FREQDEPENDENT;
    for(int band=0;band<3;band++)params.transmission[band]=sdkGain(transmission[band]);
    params.flags=static_cast<IPLDirectEffectFlags>(flags);
    return params;
}
