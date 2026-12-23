"""Draw-submit dedupe (00626D73, cmake/combat_probes.cmake chunk 0050 + runtime fear2_draw_skip) must
leave every draw with exactly the device state the original code produces, while skipping
redundant SetVertexDeclaration / SetStreamSource / SetIndices calls."""
from pathlib import Path
import os, re, subprocess, tempfile
root = Path(__file__).resolve().parents[2]
src = (root / 'generated/src/gen_0050.c').read_text()
fn = re.search(r'void f_00626D73\(X86\* c\) \{.*?\n\}', src, re.S)[0]
hooked = fn.replace('void f_00626D73(', 'void hooked_00626D73(')
for at, which, nxt in (("00626D85", 0, "00626D96"), ("00626D96", 1, "00626DAD"), ("00626DAD", 2, "00626DBE")):
    block = f"    /* {at}: "
    assert block in hooked
    hooked = hooked.replace(block, f"L_{at}:;\n    if (fear2_draw_skip(c,{which})) goto L_{nxt};\n{block}", 1)
hooked = hooked.replace("    /* 00626DBE: ", "L_00626DBE:;\n    /* 00626DBE: ", 1)
hooked = hooked.replace("    /* 00626DE0: ", "L_00626DE0:;\n    fear2_draw_done();\n    /* 00626DE0: ", 1)
cpu = (root / 'runtime/src/cpu.cpp').read_text()
a = cpu.index('namespace {\nuint32_t dd_dev=0')
b = cpu.index('extern "C" int fear2_vm_enter(uint32_t esp) {')
skip = cpu[a:b]
code = r'''
#include "recomp/x86.h"
#include "recomp/experiments.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
static unsigned char mem[0x800000];
uint8_t* recomp_mem = mem;
extern "C" { unsigned fear2_experiment_bits = 0; unsigned fear2_geom_gen = 0; }
struct Dev { uint32_t decl=0, vb=0, stride=0, ib=0; unsigned sets=0; };
static Dev dev;
struct Draw { uint32_t decl, vb, stride, ib, a[6]; };
static std::vector<Draw> draws;
enum : uint32_t { T_DECL=0x00100010, T_SS=0x00100020, T_IB=0x00100030, T_DIP=0x00100040 };
extern "C" void recomp_call(X86* c, uint32_t t) {
    auto arg=[&](int i){ return rd32(c->esp+4+4*i); };   // [esp]=ret, [esp+4]=this
    if (t==T_DECL) { dev.decl=arg(1); ++dev.sets; __atomic_fetch_add(&fear2_geom_gen,1u,__ATOMIC_RELAXED); c->eax=0; c->esp+=4*3; }
    else if (t==T_SS) { if (arg(1)==0) { dev.vb=arg(2); dev.stride=arg(4); } ++dev.sets; __atomic_fetch_add(&fear2_geom_gen,1u,__ATOMIC_RELAXED); c->eax=0; c->esp+=4*6; }
    else if (t==T_IB) { dev.ib=arg(1); ++dev.sets; __atomic_fetch_add(&fear2_geom_gen,1u,__ATOMIC_RELAXED); c->eax=0; c->esp+=4*3; }
    else if (t==T_DIP) { Draw d{dev.decl,dev.vb,dev.stride,dev.ib,{arg(1),arg(2),arg(3),arg(4),arg(5),arg(6)}}; draws.push_back(d); c->eax=0; c->esp+=4*8; }
    else { std::printf("bad call %08X\n", t); std::abort(); }
}
extern "C" void recomp_div_error(X86*, uint32_t) { std::abort(); }
''' + skip.replace('namespace {', 'namespace {', 1) + '\n' + fn + '\n' + hooked + r'''
static unsigned seed=7;
static unsigned rnd(){ seed=seed*1664525u+1013904223u; return seed>>8; }
int main() {
    // Device object at 0x200000 with vtable 0x201000; global device pointer at 0x0072E118.
    wr32(0x0072E118u, 0x200000); wr32(0x200000, 0x201000);
    wr32(0x201000+0x15C, T_DECL); wr32(0x201000+0x190, T_SS); wr32(0x201000+0x1A0, T_IB); wr32(0x201000+0x148, T_DIP);
    // Format table at 0x210000 (8 bytes per entry: stride, decl); renderer objects at 0x220000+.
    for (int i=0;i<4;++i) { wr32(0x210000+8*i, 16+4*i); wr32(0x210000+8*i+4, 0x5000+0x10*i); }
    unsigned total_sets[2]={}, skipped=0;
    for (int mode=0; mode<2; ++mode) {
        std::vector<Draw> ref;
        for (int pass=0; pass<2; ++pass) {               // pass 0 original, pass 1 hooked
            seed=1234+mode; dev=Dev{}; draws.clear(); fear2_geom_gen=0;
            fear2_experiment_bits = (pass==1 && mode==1) ? (1u<<FEAR2_EXP_DRAW_DEDUPE) : 0;
            for (int n=0;n<20000;++n) {
                const uint32_t obj=0x220000+0x40*(rnd()%3);
                wr32(obj, 0x210000); wr32(obj+0x10, 0x7000+0x100*(rnd()%2)); wr32(obj+0x14, 0x8000+0x100*(rnd()%2));
                const uint32_t item=0x230000;
                wr32(item, rnd()%5000); wr32(item+4, rnd()%300); wr16(item+0xC, rnd()%10); wr8(item+0x12, rnd()%2);
                if (rnd()%10==0) {                        // someone else changes geometry state
                    dev.vb=0xDEAD; dev.ib=0xBEEF; dev.decl=0xF00D; __atomic_fetch_add(&fear2_geom_gen,1u,__ATOMIC_RELAXED);
                }
                if (rnd()%50==0) __atomic_fetch_add(&fear2_geom_gen,1u,__ATOMIC_RELAXED);   // Present / state block
                X86 c{}; c.esp=0x400000; c.ecx=obj;
                c.esp-=4; wr32(c.esp, rnd()%800);         // arg3 primcount
                c.esp-=4; wr32(c.esp, rnd()%2000);        // arg2 numvertices
                c.esp-=4; wr32(c.esp, item);              // arg1 item
                c.esp-=4; wr32(c.esp, 0xCAFE0000);        // return address
                const uint32_t esp0=c.esp;
                if (pass==0) f_00626D73(&c); else hooked_00626D73(&c);
                if (c.esp!=esp0+16) { std::printf("stack imbalance %d\n", int(c.esp-esp0)); return 1; }
            }
            total_sets[pass]=dev.sets;
            if (pass==0) ref=draws;
            else {
                if (ref.size()!=draws.size() || std::memcmp(ref.data(), draws.data(), ref.size()*sizeof(Draw))) {
                    std::printf("FAIL mode %d: draw state differs\n", mode); return 1;
                }
            }
        }
        if (mode==1) skipped=total_sets[0]-total_sets[1];
        else if (total_sets[0]!=total_sets[1]) { std::printf("FAIL: experiment off must not skip\n"); return 1; }
    }
    std::printf("PASS 20000 draws x2 modes: identical device state at every draw; dedupe skipped %u of %u setter calls\n", skipped, total_sets[0]);
    return 0;
}
'''
with tempfile.TemporaryDirectory(dir=root / 'build') as tmp:
    d = Path(tmp)
    (d / 't.cpp').write_text(code)
    env = {**os.environ, 'TMP': str(d), 'TEMP': str(d)}
    subprocess.run(['g++', '-O1', '-std=gnu++17', '-fpermissive', '-w', f'-I{root}/runtime/include', 't.cpp', '-o', 't.exe'], cwd=d, check=True, env=env)
    subprocess.run([d / 't.exe'], cwd=d, check=True)
