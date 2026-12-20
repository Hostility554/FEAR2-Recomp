"""Run the production draw gate against ordinary, capture and failure cases."""
from pathlib import Path
import subprocess
import tempfile
root=Path(__file__).resolve().parents[2]
src=(root/"shims/d3d9/bridge.cpp").read_text()
body=src[src.index("template<class Draw>\ninline uint32_t submit_draw"):src.index("void dev_draw_primitive_up(X86* c) {")]
code=r"""
#include <cassert>
#include <initializer_list>
#include <cstdint>
#include <cstdio>
struct IDirect3DDevice9 {};
constexpr uint32_t D3DERR_INVALIDCALL=0x8876086c;
bool dump=false;
int calls=0,stage=0;
bool dumping_frame(){ return dump; }
void dump_note_draw(IDirect3DDevice9*,const char*,uint32_t t,uint32_t n) {
    assert(stage==0 && t==4 && n==123); stage=1;
}
struct DumpDrawProbe {
    DumpDrawProbe(IDirect3DDevice9*) { assert(stage==1); stage=2; }
    void after() { assert(stage==3); stage=4; }
};
""" + body + r"""
int main(){
    IDirect3DDevice9 dev;
    for (int active=0;active<=1;++active) {
        dump=active;
        for (uint32_t result : {0u,0x80004005u}) {
            calls=stage=0;
            auto draw=[&]{ assert(stage==(dump?2:0)); ++calls; stage=3; return result; };
            assert(submit_draw(nullptr,"DIP",4,123,draw)==D3DERR_INVALIDCALL);
            assert(!calls && stage==0);
            assert(submit_draw(&dev,"DIP",4,123,draw)==result);
            assert(calls==1 && stage==(dump?4:3));
        }
    }
    puts("PASS: one draw per submission, capture order, invalid devices and errors");
}
"""
with tempfile.TemporaryDirectory(dir=root/"build") as tmp:
    d=Path(tmp)
    (d/"draw.cpp").write_text(code)
    subprocess.run(["g++","-std=c++17","-O2","draw.cpp","-o","draw.exe"],cwd=d,check=True)
    subprocess.run([d/"draw.exe"],cwd=d,check=True)
