// Backend callbacks supply only mono source audio. Rebound never returns
// a second dry signal. Each renderer owns one history per live voice.
struct ExternalBlock {
    Response response{};
    float pcm[frames]{};
    float volume{},emitted{};
    bool restart{},loop{};
};

Response externalResponse(Source& emitter,Vec pos,DWORD now){
    emitter.pos=emitter.geometry.position=pos;
    if(!emitter.checked)emitter.checked=now-180;
    int budget=72,bounces=24;
    auto r=measureSource(emitter,now,budget,bounces);
    if(!directOcclusion)emitter.route=0;
    return r;
}
