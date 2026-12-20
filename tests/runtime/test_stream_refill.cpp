// Fixture for test_stream_refill.py. The fake decoder supplies an identifiable
// byte pattern for each block, with a short final block and a slow output sink.
#include "guest_com.h"
#include "audio/pcm_mixer.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <unordered_map>
using namespace shim;
static uint8_t memory[0x800000]{};
uint8_t* recomp_mem=memory;
constexpr unsigned ctx=0x10000, voice=0x20000, stack=0x30000, fmt=0x40000, block=4096;
constexpr unsigned kSOk=0,kEInvalidArg=1;
extern "C" {
void f_00605496(X86*); void f_006055E5(X86*); void f_006080DB(X86*);
}
namespace rt {
void log(const char*,...) {}
bool guest_span_backed(unsigned a,unsigned n) { return a && uint64_t(a)+n<=sizeof memory; }
VmInfo vm_query(unsigned) {return {0,0,sizeof memory,true,false};}
recomp_fn lookup(unsigned a) {assert(a==0x605496);return f_00605496;}
unsigned invoke(X86* c,unsigned addr,std::initializer_list<unsigned> args,bool pops) {
    assert(pops);
    auto sp=c->esp;
    for(auto it=std::rbegin(args);it!=std::rend(args);++it) push32(c,*it);
    push32(c,kReturnSentinel); lookup(addr)(c); assert(c->esp==sp);
    return c->eax;
}
}
using SDL_AudioFormat=int;
enum { SDL_AUDIO_UNKNOWN,SDL_AUDIO_U8,SDL_AUDIO_S16LE,SDL_AUDIO_F32LE };
struct SDL_AudioSpec {int format,channels,freq;} g_device_spec;
struct SDL_AudioStream {std::deque<unsigned char> q;} sink;
int SDL_GetAudioStreamQueued(SDL_AudioStream* s){return s->q.size();}
void SDL_ClearAudioStream(SDL_AudioStream* s){s->q.clear();}
void SDL_FlushAudioStream(SDL_AudioStream*){}
bool SDL_PutAudioStreamData(SDL_AudioStream* s,const void* input,int n){
    auto* b=static_cast<const uint8_t*>(input);
    s->q.insert(s->q.end(),b,b+n); return true;
}
SDL_AudioStream* SDL_CreateAudioStream(SDL_AudioSpec*,SDL_AudioSpec*){return &sink;}
bool shared_device(){return true;}
const char* SDL_GetError(){return "";}
void SDL_SetAudioStreamGain(SDL_AudioStream*,float){}
struct AudioCommand {enum Op {Resume};};
void queue_audio(AudioCommand::Op,SDL_AudioStream*){}
unsigned allocate_voice(const Args& a,unsigned,unsigned){wr32(a[1],voice);return 0;}
#define SDLCALL
#include "voice.inc"

void recomp_call(X86* c,unsigned a) {
    if(a==1) COM_FN<1,get_state>(c);
    else { assert(a==2); COM_FN<2,submit_buffer>(c); assert(!c->eax); }
}
static unsigned next=2;
extern "C" void f_00608028(X86* c) {
    const Args a{c};
    const unsigned size=next==10 ? 512 : block;
    assert(next<=10 && a[2]==block);
    memset(rt::host_ptr(a[1]),next,size);
    wr8(a[3],next==10); wr32(a[4],size);
    ++next; c->esp+=24;
}
int main(int argc,char** argv){
    pcm::Mixer bus;
    const bool mix=argc>1 && !std::strcmp(argv[1],"mixer");
    if (mix) mix_bus=&bus;
    g_device_spec.freq=22050;
    auto request=[&](float* out,int bytes) {
        mix_request(&bus,&sink,bytes,bytes);
        assert(sink.q.size()==size_t(bytes));
        auto dst=reinterpret_cast<uint8_t*>(out);
        for (int i=0;i<bytes;++i) { dst[i]=sink.q.front(); sink.q.pop_front(); }
    };
    const bool legacy=std::getenv("FEAR2_DISABLE_STREAM_REFILL");
    X86 cpu{}; auto c=&cpu; c->esp=stack;
    wr16(fmt,1); wr16(fmt+2,1); wr32(fmt+4,22050); wr16(fmt+12,2); wr16(fmt+14,16);
    wr32(0x72DB24,0x68F918); wr32(0x68F918+16,0x605496);
    wr32(stack+8,ctx+0xdc); wr32(stack+12,fmt); wr32(stack+24,0x72DB24);
    assert(create_voice(c,{c})==0);
    wr32(voice,0x50000); wr32(0x5005c,1); wr32(0x5004c,2);
    wr32(ctx+0x118,block); wr32(ctx+0x134,1); wr32(ctx+0x13c,~0u);
    wr32(ctx+0x144,0x60000); wr32(ctx+0x148,0x61000);
    memset(rt::host_ptr(0x60000),1,block);
    wr32(stack+4,voice); wr32(stack+8,0x70000);
    wr32(0x70004,block); wr32(0x70008,0x60000); wr32(0x70020,ctx);
    assert(submit_buffer(c,{c})==0);
    if (mix) {
        auto& v=sources.at(voice);
        assert(v.channel && !v.stream);
        v.channel->start(true);
    }
    unsigned played=0;
    for(;;) {
        c->ecx=ctx; push32(c,0); f_006055E5(c); assert(c->esp==stack);
        if(!(c->eax&255))break;
        c->ecx=ctx; push32(c,0); push32(c,0); f_006080DB(c);
        assert(c->esp==stack);
        if (mix) {
            float samples[256]{};
            request(samples,sizeof(samples));
            for (auto x:samples) assert(x==(1+played/block)*257/32768.f);
            played+=256;
            continue;
        }
        assert(!sink.q.empty() && sink.q.size()<=2*block);
        for(int i=0;i<256;++i) {
            assert(!sink.q.empty() && sink.q.front()==1+played/block);
            sink.q.pop_front(); ++played;
        }
    }
    assert(played==(legacy ? 2*block : 9*block+512));
    assert(sources.at(voice).completions==(legacy?0:10));
    assert(sources.at(voice).ends.empty());
    assert(submit_buffer(c,{c})==0);
    assert(flush_voice(c,{c})==0 && sink.q.empty() && sources.at(voice).ends.empty());
    if (mix) {
        float samples[2048]{};
        request(samples,sizeof(samples));
        for (auto x:samples) assert(x==0);
        wrf32(stack+8,1.25f);
        assert(set_frequency_ratio(c,{c})==0 && sources.at(voice).channel->ratio==1.25f);
    }
    printf("PASS: %s %s played %u bytes in order\n",mix?"pull mixer":"SDL",legacy?"legacy cutoff":"stream refill",played);
}
