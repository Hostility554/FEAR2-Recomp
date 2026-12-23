# Exercise the save shim with production zlib and an independent reader.
import os, subprocess as sp, tempfile, zlib
from pathlib import Path
root=Path(__file__).resolve().parents[2]
source=r"""
#include "recomp/host.h"
#include <cstdio>
#include <cassert>
#include <initializer_list>
static uint8_t data[0x740000];
uint8_t* recomp_mem=data;
namespace rt { bool guest_span_backed(uint32_t a,uint32_t n){return a && uint64_t(a)+n<=sizeof(data);} }
extern "C" int fear2_compress_save(X86*);
extern "C" int fear2_save_checksum(X86*);
int main(int argc,char**argv){
    X86 c{}; c.esp=64; c.ebp=128;
    wr32(68,70000); wr32(72,148); wr32(76,256); wr32(80,65536);
    for(unsigned i=0;i<65536;i++) data[256+i]=i%251;
    wr32(148,1);
    assert(!fear2_compress_save(&c) && c.esp==64 && rd32(148)==1);
    wr32(148,65536); wr32(68,512);
    assert(!fear2_compress_save(&c) && c.esp==64);
    wr32(68,70000); wr32(148,argc>2?600:65536);
    assert(fear2_compress_save(&c) && c.esp==68 && c.eax==0);
    FILE* f=fopen(argv[1],"wb"); assert(f);
    assert(fwrite(data+70000,1,rd32(148),f)==rd32(148)); fclose(f);
    c.esp=64; wr32(68,256); wr32(72,65536);
    assert(!fear2_save_checksum(&c) && c.esp==64);
    for(unsigned i=0;i<256;i++){
        unsigned v=i;
        for(int j=0;j<8;j++) v=(v>>1)^((v&1)?0xedb88320u:0u);
        wr32(0x72DC58+4*i,v);
    }
    for(unsigned len: {1u,7u,8u,9u,65535u,65536u}){
        c.esp=64; wr32(72,len);
        unsigned v=~0u;
        for(unsigned i=0;i<len;i++) v=(v>>8)^rd32(0x72DC58+4*((data[256+i]^v)&255));
        assert(fear2_save_checksum(&c) && c.eax==~v && c.esp==68);
    }
}
"""
with tempfile.TemporaryDirectory(dir=root/'build') as temp:
    d=Path(temp)
    (d/'test.cpp').write_text(source)
    files=['adler32','crc32','compress','deflate','trees','zutil']
    sp.run(['gcc','-O2','-DZ_PREFIX','-c',*['../../third_party/zlib-1.3.1/'+n+'.c' for n in files]],cwd=d,check=True)
    sp.run(['g++','-O2','-std=gnu++20','-I','../../runtime/include','test.cpp','../../shims/kernel32/save_compress.cpp',*[x.name for x in d.glob('*.o')],'-o','test.exe'],cwd=d,check=True)
    for mode in ['fast','default','bounded']:
        env=os.environ.copy()
        env.pop('FEAR2_DEFAULT_SAVE_LEVEL',None)
        if mode=='default':env['FEAR2_DEFAULT_SAVE_LEVEL']='1'
        sp.run([d/'test.exe','saved.bin']+(['limit'] if mode=='bounded' else []),cwd=d,env=env,check=True)
        b=(d/'saved.bin').read_bytes()
        assert zlib.decompress(b)==bytes(i%251 for i in range(65536))
        print(mode,len(b))
        if mode=='fast':assert len(b)>600
        if mode=='bounded':assert len(b)<=600
