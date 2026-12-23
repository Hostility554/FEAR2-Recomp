"""Compare snapshot shortcuts with the original lifted reader, writer and packer."""
from pathlib import Path
import re, subprocess, tempfile
root=Path(__file__).resolve().parents[2]
code=r'''
#include "recomp/host.h"
#include "recomp/ops.h"
#include <algorithm>
#include <cstring>
#include <cassert>
#include <cstdio>
#include "snapshot_fast.h"
#include "stream_word.h"
static uint8_t buf[0x680000], before[12288], expected[12288];
uint8_t* recomp_mem=buf;
namespace rt { bool guest_span_backed(uint32_t a,uint32_t n){return a && uint64_t(a)+n<=sizeof(buf);} }
void f_00408EC7(X86*) { abort(); }
void f_00438937(X86*) { abort(); }
void f_00407BD9(X86*) { abort(); }
void f_0041E863(X86*) { abort(); }
void f_0041E868(X86*) { abort(); }
void f_00439196(X86*) { abort(); }
void f_0043911D(X86*) { abort(); }
void imp_kernel32_EnterCriticalSection(X86* c) {c->eax=0; c->esp+=8;}
void imp_kernel32_LeaveCriticalSection(X86* c) {c->eax=0; c->esp+=8;}
void f_0065296A(X86* c){
    c->eax=rd32(c->esp+4);
    memcpy(buf+c->eax,buf+rd32(c->esp+8),rd32(c->esp+12));
    c->esp+=4;
}
'''
for file,names in [(0,['00401E82']),(1,['0040996F','00409B4B']),
                   (8,['0043884F','00438A70','00438B3F','00438CE5','00438ECA','00439093','004384CF']),(4,['004192F0','00419311','0041934F'])]:
    text=(root/f'generated/src/gen_{file:04d}.c').read_text()
    for name in names:
        code+=re.search(r'void f_'+name+r'\(X86\* c\) \{.*?\n\}',text,re.S)[0]+'\n'
code+=r'''
static uint32_t observed[4];
extern "C" void recomp_call(X86* c,uint32_t target) {
    if (target==0x4192f0){assert(c->ecx==992);f_004192F0(c);return;}
    if (target==0x4384cf){ f_004384CF(c);return; }
    assert(target==0x106ABCDE && c->eax==target && c->ecx==1000);
    for(unsigned i=0;i<4;i++)observed[i]=rd32(c->esp+4*i);
    assert(c->edx==observed[2]);
    c->eax=123;c->edx=456;c->esp+=16;
}
'''
server=(root/'generated-modules/gameserver/src/gen_0021.c').read_text()
for name in ['10713440','10713480']:
    code+=re.search(r'void f_'+name+r'\(X86\* c\) \{.*?\n\}',server,re.S)[0]+'\n'
text=(root/'generated/src/gen_0000.c').read_text()
code+=re.search(r'void f_00404D72\(X86\* c\) \{.*?\n\}',text,re.S)[0]+'\n'
code+=r'''
static bool useServer=true;
int fear2_server_bits(X86* c){return useServer && snapshot::pack(c,append_raw_word);}
'''
code+=(root/'shims/kernel32/checkpoint_calls.h').read_text().split('#include "funcs.h"')[1]
code+=r'''
#undef recomp_call
template<class Original,class Fast>
void compare(X86 c, Original original, Fast fast) {
    memcpy(before,buf,sizeof(before));
    X86 ref=c;
    uint8_t args[12]; memcpy(args,buf+c.esp,12);
    original(&ref);
    memcpy(buf+c.esp,args,12);
    memcpy(expected,buf,sizeof(expected));
    memcpy(buf,before,sizeof(before));
    fast(&c);
    assert(!memcmp(buf,expected,sizeof(expected)));
    assert(!memcmp(&c,&ref,sizeof(c)));
}
int main(){
    X86 c{}; c.esp=40000; c.ecx=1000; c.ebp=655; c.edx=909;
    wr32(1000,2000);wr32(2004,0x106ABCDE);
    for(unsigned i=0;i<8192;i++){
        wr32(c.esp+4,3000+i);wr32(c.esp+8,i*2654435761u);
        const auto target=i%2?0x10713440u:0x10713480u;
        X86 a=c,b=c;
        (i%2?f_10713440:f_10713480)(&a);
        uint32_t expectedArgs[4];memcpy(expectedArgs,observed,sizeof observed);
        memset(buf+c.esp-16,0,16);
        assert(snapshot::forward_message(&b,target,recomp_call)==0x106ABCDEu);
        if(memcmp(expectedArgs,observed,sizeof observed)){for(unsigned k=0;k<4;k++)fprintf(stderr,"%u %x vs %x\n",i,expectedArgs[k],observed[k]);abort();}
        memset(a.st,0,sizeof a.st);memset(b.st,0,sizeof b.st);
        assert(!memcmp(&a,&b,sizeof a));
    }
    bool fallback=false;
    assert(!snapshot::forward_message(&c,42,[&](X86*,uint32_t t){fallback=t==42;}));
    assert(fallback);
    puts("PASS 8192 checkpoint message and dispatch comparisons plus fallback");
    for(unsigned i=0;i<32;i++)for(unsigned n=1;n<=32;n++){
        wr32(1000,2000); wr32(1004,0xbef13246u); wr32(1008,i);
        wr32(2000,3000); wr32(2004,3000); wr32(3004,1);
        wr32(c.esp+4,n*0x137ac829u);wr32(c.esp+8,n);
        for(int enabled=0;enabled<2;++enabled){
            useServer=enabled;
            c.ecx=992;wr32(1004,0xbef13246u);wr32(1008,i);
            compare(c,f_004192F0,[](X86* p){checkpoint_dispatch(p,0x4192f0);});
        }
        c.ecx=1000;wr32(1004,0xbef13246u);wr32(1008,i);
        compare(c,f_00438CE5,[](X86* p){assert(snapshot::pack(p,append_raw_word));});
    }
    puts("PASS 2048 server bit dispatch and fallback comparisons");
    for(unsigned i=0;i<32;i++)for(unsigned n=0;n<129;n++) {
        c.ecx=992;wr32(1000,2000);wr32(1004,0xa529ef8bu);wr32(1008,i);
        wr32(2000,3000);wr32(2004,3000);wr32(3004,1);
        for(unsigned k=0;k<128;k++)wr8(4096+k,1+(k*123+n)%255);
        if(n<128)wr8(4096+n,0);
        wr32(c.esp+4,n==128?0:4096);
        compare(c,f_00419311,[](X86* p){assert(snapshot::pack_fields(p,false,snapshot::append_group));});
        wr32(1004,0xf203614u);wr32(1008,i);wr32(3004,1);
        wr8(4166,n&1);wr16(4288,n*121);
        compare(c,f_0041934F,[](X86* p){assert(snapshot::pack_fields(p,true,snapshot::append_group));});
    }
    wr32(c.esp+4,4096);memset(buf+4096,1,128);wr32(1008,21);
    assert(!snapshot::pack_fields(&c,false,snapshot::append_group));
    wr8(4104,0);wr32(3004,59);
    memcpy(before,buf,sizeof before);
    assert(!snapshot::pack_fields(&c,false,snapshot::append_group));
    assert(!memcmp(before,buf,sizeof before));
    c.ecx=1000;
    puts("PASS 8256 packed checkpoint strings and references plus rollback");
    for(unsigned i=0;i<4;i++){
        unsigned node=2000+i*256;
        wr32(node,i==3?0:node+256);wr32(node+4,61);
        for(unsigned k=0;k<61;k++)wr32(node+8+4*k,0xa123deffu*(i*61+k+1));
    }
    for(unsigned n=1;n<=4*61*32;n++){
        wr32(1004,0);wr32(1008,n);wr32(1012,0);
        wr32(1016,2000);wr32(1020,0);wr32(1024,rd32(2008));
        wr32(c.esp+4,4096);wr32(c.esp+8,n);
        memset(buf+4096,0xab,1024);
        compare(c,f_00438B3F,[](X86* p){snapshot::prefix(p);assert(snapshot::finish(p));});
    }
    // 41AEC6 consumes a private reader clone. The caller discards AX/CX.
    X86 msg=c;msg.ebp=msg.esp+132;msg.ecx=msg.ebp-84;
    wr32(msg.esp,0x41aec6);wr32(msg.esp+4,4096);
    wr32(msg.ecx,1500);wr32(msg.ecx+4,0);wr32(msg.ecx+12,0);
    wr32(msg.ecx+16,2000);wr32(msg.ecx+20,0);wr32(msg.ecx+24,rd32(2008));
    wr32(1500,2000);wr32(1508,1);wr8(1544,0);wr32(2000,0);
    for(unsigned n=1;n<=61*32;n++){
        wr32(msg.esp+8,n);wr32(msg.ecx+8,n);wr32(1512,n);wr32(2004,(n+31)/32);
        memset(buf+4096,0xab,256);
        compare(msg,[](X86* p){
            const auto r=p->ecx;
            memcpy(buf+12000,buf+r,28);
            p->ecx=12000;
            f_00438B3F(p);
            memset(buf+12000,0,28);
            p->ecx=r;
            p->eax=0;
        },[](X86* p){assert(snapshot::private_message(p));p->eax=0;});
    }
    wr32(1508,2);assert(!snapshot::private_message(&msg));wr32(1508,1);
    wr8(1544,1);assert(!snapshot::private_message(&msg));wr8(1544,0);
    wr32(2000,2256);assert(!snapshot::private_message(&msg));wr32(2000,0);
    wr32(msg.esp+4,2008);assert(!snapshot::private_message(&msg));
    puts("PASS 1952 private message byte and cursor comparisons plus fallback");
    wr32(1000,0x674430);wr32(1004,2000);
    wr32(2000,7000);wr32(2012,7000);wr32(7000,2048);
    for(unsigned n=1;n<=1024;n++){
        wr32(1016,0xffffff80);wr32(1020,9);
        wr32(2004,7012);wr32(c.esp+4,4096);wr32(c.esp+8,n);
        memset(buf+7012,0,1024);
        compare(c,f_004384CF,[](X86* p){assert(snapshot::write(p));});
    }
    wr32(2004,7012);wr32(c.esp+8,2036);assert(!snapshot::write(&c));
    assert(rd32(2004)==7012);
    wr32(0x674434,0x4384cf);wr32(c.esp+4,1000);wr32(c.esp+8,4096);
    for(unsigned n=0;n<=256;n++){
        wr32(2004,7012+n);wr32(1016,0xffffffffu-n);wr32(1020,25);
        compare(c,f_00404D72,[](X86* p){assert(snapshot::write_vector(p));});
    }
    wr32(2004,9036);assert(!snapshot::write_vector(&c));assert(rd32(2004)==9036);
    wr32(2004,7012);wr32(c.esp+8,1000);assert(!snapshot::write_vector(&c));
    puts("PASS snapshot pack, multi-node reads, partial tails, writes and rollover");
}
'''
with tempfile.TemporaryDirectory(dir=root/'build') as work:
    d=Path(work)
    (d/'snap.cpp').write_text(code)
    subprocess.run(['g++','-std=gnu++20','-O2','-I../../runtime/include','-I../../shims/kernel32','snap.cpp','-o','snap.exe'],cwd=d,check=True)
    subprocess.run([d/'snap.exe'],cwd=d,check=True)

    # Exercise the Switch bitmap path independently of host guest memory.
    (d/'pages.cpp').write_text(r'''
#include <cstdint>
#include <initializer_list>
#include <cassert>
#include <atomic>
namespace rt {
std::atomic<uint8_t> bitmap[65536]{};
const std::atomic<uint8_t>* checkpoint_pages(){return bitmap;}
bool guest_span_backed(uint32_t a,uint32_t n){
    uint64_t end=uint64_t(a)+n;
    if(a<65536 || !n || end>(1ull<<32)) return false;
    for(unsigned i=a>>16;i<=(end-1)>>16;++i) if(!bitmap[i]) return false;
    return true;
}
}
#define __SWITCH__ 1
#define __SWITCH2__ 1
#include "recomp/checkpoint_span.h"
int main(){
    using namespace rt;
    for(unsigned i=0;i<65536;i++)bitmap[i]=i%3!=1;
    for(uint32_t i=0;i<65536;i++)
        for(uint32_t offset:{0u,1u,65532u,65535u})
            for(uint32_t n:{0u,1u,4u,252u,65536u,65537u,0xffffffffu}){
                auto a=(i<<16)+offset;
                assert(checkpoint_span(a,n)==guest_span_backed(a,n));
            }
    assert(!checkpoint_span(65536,4)); bitmap[1]=1;assert(checkpoint_span(65536,4));
}
''')
    subprocess.run(['g++','-std=gnu++20','-O2','-I../../runtime/include','pages.cpp','-o','pages.exe'],cwd=d,check=True)
    subprocess.run([d/'pages.exe'],cwd=d,check=True)
    print('PASS Switch checkpoint bitmap boundaries, overflow and mapping changes')
