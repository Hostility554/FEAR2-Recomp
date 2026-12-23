from pathlib import Path
import re,subprocess,tempfile
root=Path(__file__).resolve().parents[2]
cpu=(root/'runtime/src/cpu.cpp').read_text()
tls=(root/'shims/kernel32/sync.cpp').read_text()
code=r'''
#include <cstdint>
#include <ctime>
#include <cassert>
#include <cstdio>
#include <initializer_list>
#define __SWITCH2__ 1
#include <cstdlib>
unsigned char fear2_tls_direct=0;
namespace shim { bool trace_enabled(){return false;} }
uint64_t ticks, freq=19200000;
uint64_t armGetSystemTickFreq(){return freq;}
uint64_t armGetSystemTick(){return ticks;}
namespace rt {uint32_t current_teb(){return 8192;}}
struct X86 {uint32_t fs_base,esp,eax;};
uint32_t mem[8192];
uint32_t rd32(uint32_t a){return mem[a/4];}
void wr32(uint32_t a,uint32_t v){mem[a/4]=v;}
'''
code+=re.search(r'uint64_t recomp_rdtsc\(void\) \{.*?\n\}',cpu,re.S)[0]
code+='\nuint32_t read_tls(X86* c, uint32_t* a) '+re.search(r'STDCALL\(kernel32, TlsGetValue, 1\) (\{.*?\n\})',tls,re.S)[1]
code+=r'''
int fallback=0;
void imp_kernel32_TlsGetValue(X86* c){
    ++fallback;
    uint32_t i=rd32(c->esp+4);
    c->eax=read_tls(c,&i);c->esp+=8;
}
#define FEAR2_PHYSICS_INLINE
'''
code+=(root/'runtime/include/recomp/frame_inline.h').read_text().split('#include "funcs.h"')[1]
code+=r'''
int main(){
    X86 ctx{4096,20000,0};
    for(unsigned i=0;i<65;i++){
        frame_push(&ctx,i);frame_push(&ctx,123);
        wr32(4096+0x34,99);wr32(4096+0xe10+i*4,55+i);
        physics_tls(&ctx);
        assert(ctx.esp==20000 && ctx.eax==(i==64?0:55+i));
        assert(rd32(4096+0x34)==(i==64?99:0));
    }
    assert(fallback==2);
    frame_push(&ctx,42);assert(frame_pop(&ctx)==42 && ctx.esp==20000);
    for(auto t:{0ull,19200000ull,30000000000000000ull,60000000000000000ull}){
        for(ticks=t;ticks<t+10000;ticks++)
            assert(recomp_rdtsc()==(uint64_t)((__uint128_t)ticks*1000000000/19200000));
    }
    for(auto base:{0u,4096u}){
        X86 c{base};
        auto teb=base?base:8192;
        for(unsigned i=0;i<65;i++){
            wr32(teb+0x34,123);
            wr32(teb+0xe10+4*i,456+i);
            assert(read_tls(&c,&i)==(i==64?0:456+i));
            assert(rd32(teb+0x34)==(i==64?123:0));
        }
    }
    puts("PASS: tick conversion including long uptime, TLS slot and error semantics");
}
'''
with tempfile.TemporaryDirectory() as work:
    d=Path(work)
    (d/'run.cpp').write_text(code)
    subprocess.run(['g++','-O2','run.cpp','-o','run.exe'],cwd=d,check=True)
    subprocess.run([d/'run.exe'],cwd=d,check=True)
