"""Differential tests of real guest instruction runs, including unaligned operands."""
from pathlib import Path
import sys, random, re, subprocess, tempfile
root=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(root/'tools'))
from fast_stack import INSN,lower,register_blocks

rng=random.Random(2019)
blocks=[]
for module,n in [('generated',28),('generated',39),('generated',50),
                 ('generated-modules/gameclient',10),('generated-modules/gameclient',11),
                 ('generated-modules/gameclient',20),('generated-modules/gameserver',27)]:
    src=(root/module/'src'/f'gen_{n:04d}.c').read_text()
    seq=[];end=0;pool=[]
    for m in INSN.finditer(src):
        if m.start()!=end: seq=[]
        end=m.end()
        if re.search(r'goto |return|recomp_(?!parity)|\b(?:call|int|div|idiv|rdtsc|imul|mul|fistp|fist|rep|stos|movs|lock|xchg|fsin|fcos|fsqrt|frndint)\b|[a-zA-Z]\w*\(c[,)]',m[0].replace('push32(','(').replace('pop32(','(').replace('fpush(','(').replace('fpop(','(')):
            seq=[];continue
        seq.append(m[0])
        if len(seq)>=6:
            pool.append(''.join(seq[-12:]))
    blocks+=rng.sample(pool,20)

prog=r"""
#include "recomp/fast_stack.h"
#include <stdio.h>
#include <stdlib.h>
static unsigned char a[16400],b[16400];
uint8_t* recomp_mem;
static unsigned seed=123;
static unsigned rnd(void){return seed=seed*1664525u+1013904223u;}
typedef struct { X86 cpu; uint32_t flags[9]; } State;
static void init(State* state) {
    unsigned char* p=(unsigned char*)state;
    for(unsigned j=0;j<sizeof *state;++j)p[j]=rnd()>>24;
    state->cpu.ftop&=7; state->cpu.host=NULL;
}
"""
for i,block in enumerate(blocks):
    for name,text in [('base',block),('fast',register_blocks(lower(block)))]:
        prog+=f"static void {name}{i}(State* s) {{ X86* c=&s->cpu;\n"
        flags='cf pf af zf sf of fa fb fr'.split()
        prog+=''.join(f'uint32_t {k}=s->flags[{j}];' for j,k in enumerate(flags))+'\n'
        prog+=text
        prog+=''.join(f's->flags[{j}]={k};' for j,k in enumerate(flags))+'}\n'
prog+='int main(void){ State x,y;\n'
for i,block in enumerate(blocks):
    prog+=f"""
    for(unsigned it=0;it<256;++it){{
        init(&x); memcpy(&y,&x,sizeof x);
        for(unsigned j=0;j<sizeof a;++j)a[j]=rnd()>>24;
        memcpy(b,a,sizeof a);
        recomp_mem=a; base{i}(&x);
        recomp_mem=b; fast{i}(&y);
        if(memcmp(&x,&y,sizeof x)||memcmp(a,b,sizeof a)){{
            printf("FAIL block {i} PC {block[7:15]} iteration %u\\n",it); return 1;
        }}
    }}
"""
prog+=f'puts("PASS {len(blocks)*256} real instruction block comparisons");return 0;}}'
with tempfile.TemporaryDirectory(dir=root/'build') as tmp:
    folder=Path(tmp)
    # Map all synthetic guest pointers to an identical small backing window.
    hdr=(root/'runtime/include/recomp/x86.h').read_text()
    assert '(recomp_mem + (uint32_t)(a))' in hdr
    (folder/'recomp').mkdir()
    (folder/'recomp/x86.h').write_text(hdr.replace('(recomp_mem + (uint32_t)(a))','(recomp_mem + ((uint32_t)(a)&16383u))'))
    (folder/'test.c').write_text(prog)
    subprocess.run(['gcc','-std=gnu11','-O2','-DRECOMP_TSO','-ffp-contract=off','-I.','-I../../runtime/include','test.c','-o','test.exe'],cwd=folder,check=True)
    subprocess.run([folder/'test.exe'],cwd=folder,check=True)
