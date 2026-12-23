"""Native trail loop (gameclient 1044A720) must match the lifted blocks bit for bit."""
from pathlib import Path
import tempfile, subprocess, sys
root = Path(__file__).resolve().parents[2]
header = root / 'runtime/include/recomp/trail_native.h'
code = r"""
#define TRAIL_REFERENCE
#include "recomp/x86.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#define MEM 0x400000u
static unsigned char mem[MEM], mem2[MEM];
uint8_t* recomp_mem = mem;
#include "recomp/trail_native.h"
static unsigned seed = 12345;
static unsigned rnd(void) { seed = seed * 1664525u + 1013904223u; return seed >> 8; }
static float rf(void) { return (float)((int)(rnd() % 20001) - 10000) / (float)(1 + rnd() % 997); }
int main(void) {
    unsigned runs = 0, iters = 0, flushes = 0;
    for (int t = 0; t < 3000; ++t) {
        memset(mem, 0, MEM);
        X86 a; memset(&a, 0, sizeof a);
        a.esp = 0x100000u; a.edi = 0x200000u; a.ebx = 0x300000u + 8; a.esi = 0x380000u + 0x74;
        a.ebp = rnd(); a.eax = rnd(); a.ecx = rnd(); a.edx = rnd();
        for (unsigned o = 0; o < 0x100; o += 4) { float f = rf(); memcpy(mem + a.esp + o, &f, 4); }
        for (unsigned o = 0; o < 0x80; o += 4) { float f = rf(); memcpy(mem + a.edi + o, &f, 4); }
        for (unsigned o = 0; o < 0x4000; o += 4) { float f = rf(); memcpy(mem + 0x300000u + o, &f, 4); }
        const unsigned points = 1 + rnd() % 60, start = rnd() % points;
        const unsigned room = (t % 4 == 0) ? 1 + rnd() % 8 : 1000;   /* some runs hit the flush exit */
        memcpy(mem + a.edi + 0x40, &points, 4);
        memcpy(mem + a.esp + 0x1C, &start, 4);
        memcpy(mem + a.esp + 0x18, &room, 4);
        unsigned v14 = rnd() % 3; memcpy(mem + a.esp + 0x14, &v14, 4);
        a.ftop = rnd() & 7;
        for (int k = 0; k < 8; ++k) a.st[k] = rf();
        X86 b = a; memcpy(mem2, mem, MEM);
        recomp_mem = mem; const int ra = trail_loop_reference(&a);
        recomp_mem = mem2; const int rb = trail_loop_native(&b);
        if (ra != rb || memcmp(&a, &b, sizeof a) || memcmp(mem, mem2, MEM)) {
            printf("FAIL run %d ra=%d rb=%d regs=%d mem=%d\n", t, ra, rb, memcmp(&a,&b,sizeof a)!=0, memcmp(mem,mem2,MEM)!=0);
            for (int k = 0; k < 8; ++k) if (memcmp(&a.st[k], &b.st[k], 8)) printf(" st[%d] %g vs %g\n", k, a.st[k], b.st[k]);
            return 1;
        }
        ++runs; flushes += !ra; iters += (b.esi - (0x380000u + 0x74)) / 0x3C;
    }
    printf("PASS %u trail runs, %u vertex steps, %u flush exits: native == lifted\n", runs, iters, flushes);
    return 0;
}
"""
with tempfile.TemporaryDirectory(dir=root / 'build') as tmp:
    d = Path(tmp)
    (d / 'test.c').write_text(code)
    subprocess.run(['gcc', '-O2', '-std=gnu11', '-ffp-contract=off', f'-I{root}/runtime/include', 'test.c', '-lm', '-o', 'test.exe'], cwd=d, check=True, env={**__import__('os').environ, 'TMP': str(d), 'TEMP': str(d), 'TMPDIR': str(d)})
    subprocess.run([d / 'test.exe'], cwd=d, check=True)
