"""Compare the ordinary stream append with the actual generated guest functions."""
from pathlib import Path
import re, subprocess, tempfile
root = Path(__file__).resolve().parents[2]
code = r'''
#include "recomp/host.h"
#include "recomp/ops.h"
#include "stream_word.h"
#include <cassert>
#include <cstring>
#include <cstdio>
static uint8_t buf[65536];
uint8_t* recomp_mem=buf;
namespace rt { bool guest_span_backed(uint32_t a,uint32_t n){return a && uint64_t(a)+n<=sizeof(buf);} }
void f_00408EC7(X86*) { std::abort(); }
void imp_kernel32_EnterCriticalSection(X86* c) {
    assert(rd32(c->esp+4)==1020);
    c->eax=0; c->esp+=8;
}
void imp_kernel32_LeaveCriticalSection(X86* c) { imp_kernel32_EnterCriticalSection(c); }
'''
for addr, file in [('00401E82',0),('0040996F',1),('00409B4B',1)]:
    text=(root/f'generated/src/gen_{file:04d}.c').read_text()
    code+=re.search(r'void f_'+addr+r'\(X86\* c\) \{.*?\n\}', text,re.S)[0]+'\n'
code+=r'''
int main(){
    uint8_t original[4096],expected[4096];
    uint32_t seed=777;
    for(unsigned i=0;i<60000;i++){
        X86 c{}; c.ecx=1000; c.esp=16000; c.edx=123; c.ebp=12345;
        c.esi=44; c.edi=55; c.ebx=66;
        seed=1664525*seed+1013904223;
        wr32(1000,2000);wr32(1004,2000);wr32(1012,~seed);
        wr32(2004,i%60);wr32(c.esp+4,seed);wr32(c.esp+8,32);
        X86 ref=c;
        memcpy(original,buf,sizeof(original));
        f_00409B4B(&ref);
        memcpy(expected,buf,sizeof(expected));
        memcpy(buf,original,sizeof(original));
        assert(append_stream_word(&c));
        assert(!memcmp(&ref,&c,sizeof(c)));
        assert(!memcmp(expected,buf,sizeof(expected)));
    }
    X86 c{};c.ecx=1000;c.esp=16000;
    for(auto count:{60u,61u,~0u}){
        wr32(2004,count);
        memcpy(original,buf,sizeof(original));
        assert(!append_stream_word(&c) && c.esp==16000 && c.ecx==1000);
        assert(!memcmp(original,buf,sizeof(original)));
    }
    wr32(1000,0);assert(!append_stream_word(&c));
    puts("PASS 60000 guest stream writes and allocation fallbacks");
}
'''
with tempfile.TemporaryDirectory(dir=root/'build') as work:
    d=Path(work)
    (d/'word.cpp').write_text(code)
    subprocess.run(['g++','-std=gnu++20','-O2','-I../../runtime/include','-I../../shims/kernel32','word.cpp','-o','word.exe'],cwd=d,check=True)
    subprocess.run([d/'word.exe'],cwd=d,check=True)
