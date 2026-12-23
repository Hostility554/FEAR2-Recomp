"""Check the production texture copy against the old per-pixel path."""
from pathlib import Path
import subprocess, tempfile
root=Path(__file__).resolve().parents[2]
src=(root/'shims/d3dx9/d3dx9.cpp').read_text()
code="""
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>
#include <cstdio>
"""
code+=src[src.index('struct Pixel {'):src.index('struct RectI {')]
code+=src[src.index('static void copy_texture_rows'):src.index('uint32_t load_surface_from_memory')]
code+="""
struct Staging { unsigned rows,slices,row_pitch,slice_pitch,row_bytes; };
"""
bridge=(root/'shims/d3d9/bridge.cpp').read_text()
code+=bridge[bridge.index('void copy_rows('):bridge.index('uint32_t begin_staging(')]
code+="""
int main(){
    for(unsigned v=0;v<65536;v++){
        uint8_t src[]={uint8_t(v),uint8_t(v>>8)},dst[2];
        Pixel p{};
        assert(decode_pixel(23,src,p)&&encode_pixel(23,dst,p));
        assert(!memcmp(dst,src,2));
    }
    for(unsigned fmt:{21,23})for(unsigned mask=0;mask<64;mask++){
        const unsigned w=mask&1?64:17,h=mask&2?32:7,d=mask&4?1:5,b=pixel_bytes(fmt);
        const unsigned sr=w*b+(mask&8?7:0),dr=w*b+(mask&16?5:0);
        const unsigned ss=h*sr+(mask&32?13:0),ds=h*dr+(mask&32?27:0);
        std::vector<uint8_t> input(ss*d+17),dst(ds*d+29,55),ref=dst;
        for(unsigned i=0;i<input.size();i++)input[i]=uint8_t(i*71+(i>>8));
        for(unsigned z=0;z<d;z++)for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++){
            Pixel p{};
            assert(decode_pixel(fmt,input.data()+9+z*ss+y*sr+x*b,p));
            assert(encode_pixel(fmt,ref.data()+13+z*ds+y*dr+x*b,p));
        }
        copy_texture_rows(dst.data()+13,dr,ds,input.data()+9,sr,ss,w*b,h,d);
        assert(ref==dst);
        Staging staging{h,d,sr,ss,w*b};
        std::vector<uint8_t> staged(input.size(),44),expected=staged;
        for(unsigned z=0;z<d;z++)for(unsigned y=0;y<h;y++){
            const size_t pos=9+z*ss+y*sr;
            memcpy(expected.data()+pos,input.data()+pos,w*b);
        }
        copy_rows(staged.data()+9,input.data()+9,staging);
        assert(staged==expected);
    }
    puts("PASS all 65536 RGB565 values and 128 padded/packed texture layouts");
}
"""
with tempfile.TemporaryDirectory(dir=root/'build') as tmp:
    work=Path(tmp)
    (work/'tex.cpp').write_text(code)
    subprocess.run(['g++','-O2','tex.cpp','-o','tex.exe'],cwd=work,check=True)
    subprocess.run([work/'tex.exe'],cwd=work,check=True)
