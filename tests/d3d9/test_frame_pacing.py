"""Check the production query override against a mock guest stack."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
src = (root / "shims/d3d9/bridge.cpp").read_text()
start = src.index("void dev_create_query(X86* c) {")
body = src[start:src.index("OVERRIDE(IDirect3DDevice9, CreateQuery", start)]
code = r"""
#include <cassert>
#include <cstdlib>
#include <cstdint>
struct X86 { uint32_t esp=32, eax=0; };
static uint32_t mem[64];
uint32_t rd32(uint32_t p) { return mem[p/4]; }
void wr32(uint32_t p, uint32_t v) { mem[p/4]=v; }
struct Args {
    X86* c;
    uint32_t operator[](int i) const { return rd32(c->esp+4*(i+1)); }
};
constexpr uint32_t D3DQUERYTYPE_EVENT=8, D3DERR_NOTAVAILABLE=0x8876086a;
namespace rt { void log(const char*) {} }
struct IDirect3DDevice9 { void CreateQuery(); };
template<typename T,T M> struct BridgeImpl {
    static void call(X86* c) { c->esp+=16; c->eax=123; }
};
""" + body + r"""
void check(uint32_t pc, uint32_t type, uint32_t out, bool skip) {
    X86 c;
    wr32(32,pc); wr32(36,0x1234); wr32(40,type); wr32(44,out);
    wr32(0,77); wr32(128,99);
    dev_create_query(&c);
    assert(c.esp==48 && rd32(0)==77);
    assert(c.eax==(skip ? D3DERR_NOTAVAILABLE : 123));
    assert(rd32(128)==(skip ? 0 : 99));
}
int main(int argc,char**) {
    check(0x60DA57,8,128,argc==1);
    check(0x60DA57,8,0,false);
    check(0x60DA57,9,128,false);
    check(0x60DA58,8,128,false);
}
"""
with tempfile.TemporaryDirectory(dir=root / "build") as temp:
    path = Path(temp)
    (path / "test.cpp").write_text(code)
    subprocess.run(["g++", "-O2", "-std=gnu++17", "test.cpp", "-o", "test.exe"],
                   cwd=path, check=True)
    env = os.environ.copy()
    env.pop("FEAR2_KEEP_FRAME_QUERY", None)
    subprocess.run([path / "test.exe"], cwd=path, env=env, check=True)
    env["FEAR2_KEEP_FRAME_QUERY"] = "1"
    subprocess.run([path / "test.exe", "keep"], cwd=path, env=env, check=True)
print("PASS frame event site, type, null output, stack and opt-out")
