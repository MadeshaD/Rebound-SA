// Simulate WASAPI's shared-mode contract, including partial failures and
// device loss. This does not open or emulate a Windows audio device.
#include "../room.h"
#include <cassert>
#include <cstdint>
#include <algorithm>
using DWORD=uint32_t;
using UINT32=uint32_t;
using HRESULT=int;
using BYTE=unsigned char;
using REFERENCE_TIME=int64_t;
using HANDLE=void*;
#define __uuidof(T) 0
#define FAILED(x) ((x)<0)
enum {FALSE=0,CLSCTX_INPROC_SERVER=1,eRender=0,eMultimedia=1,WAVE_FORMAT_IEEE_FLOAT=3,
      AUDCLNT_SHAREMODE_SHARED=0,AUDCLNT_STREAMFLAGS_EVENTCALLBACK=1,
      AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM=2,AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY=4,
      S_OK=0,S_FALSE=1,E_FAIL=-1,E_PENDING=-2};
namespace gameOutput{
unsigned goal=4*Room::frames;
unsigned targetFrames(){return goal;}
}
struct WAVEFORMATEX {unsigned tag,channels,rate,bytes,align,bits,extra;};
int references{},starts{},stops{},waits{},events{};
unsigned padding{};
bool lost{},failService{};
HANDLE CreateEventW(void*,int,int,void*){++events;return &events;}
void CloseHandle(HANDLE){--events;}
void WaitForSingleObject(HANDLE,int){++waits;}
struct Object {
    void Release(){assert(references>0);--references;}
    int give(void** out){++references;*out=this;return S_OK;}
};
struct IAudioRenderClient:Object {
    float block[Room::frames*2]{};
    int GetBuffer(unsigned n,BYTE** p){
        assert(n==Room::frames);*p=reinterpret_cast<BYTE*>(block);return S_OK;
    }
    int ReleaseBuffer(unsigned n,int flags){assert(!flags);padding+=n;return S_OK;}
} sink;
struct IAudioClient:Object {
    int Initialize(int mode,DWORD flags,REFERENCE_TIME duration,int period,WAVEFORMATEX* f,void*){
        assert(mode==0 && flags==7 && period==0 && duration>0);
        assert(f->tag==3 && f->channels==2 && f->rate==48000 && f->align==8);
        padding=0;return S_OK;
    }
    int GetBufferSize(UINT32* n){*n=gameOutput::goal+Room::frames;return S_OK;}
    int SetEventHandle(HANDLE h){assert(h);return S_OK;}
    int GetService(int,void** p){return failService?E_FAIL:sink.give(p);}
    int GetCurrentPadding(UINT32* n){*n=padding;return lost?E_FAIL:S_OK;}
    int Start(){++starts;return S_OK;}
    int Stop(){++stops;return S_OK;}
} endpoint;
struct IMMDevice:Object {
    int Activate(int,int,void*,void** p){return endpoint.give(p);}
} output;
struct IMMDeviceEnumerator:Object {
    int GetDefaultAudioEndpoint(int,int,IMMDevice** d){*d=&output;++references;return S_OK;}
} devices;
int CoCreateInstance(int,void*,int,int,void** p){return devices.give(p);}
#include "../shared_output.h"
int main(){
    SharedOutput fallback;unsigned queued=0;
    failService=true;
    assert(!fallback.open(gameOutput::goal) && !fallback && !events && !references);
    failService=false;
    assert(fallback.open(gameOutput::goal));
    float a[Room::frames*2]{},b[Room::frames*2]{};
    a[61]=.125f;b[61]=.0625f;
    for(int i=0;i<4;i++){
        assert(!starts && fallback.space(queued)==S_OK);
        assert(fallback.write(a,b,queued));assert(sink.block[61]==.1875f);
    }
    assert(starts==1 && fallback.space(queued)==E_PENDING && waits==1);
    padding-=Room::frames;
    assert(fallback.space(queued)==S_OK && queued==Room::frames*3);
    lost=true;assert(fallback.space(queued)==E_FAIL);
    fallback.close();assert(stops==1 && !references && !events);
    lost=false;
    assert(fallback.open(gameOutput::goal));
    gameOutput::goal=Room::frames*2;
    assert(fallback.space(queued)==S_FALSE);fallback.close();
    assert(!references && !events);
}
