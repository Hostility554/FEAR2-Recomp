"""Compare Switch collision specializations with the unmodified lifted C."""
from pathlib import Path
import re, subprocess, tempfile
root=Path(__file__).resolve().parents[2]
def extract(n,addr,fast=False):
    folder="build/switch2/collision" if fast else "generated/src"
    # Extract the instrumented pre-versioning body before slicing labels.
    path=root/folder/f"gen_{n:04d}.c"
    s=(path.with_suffix('.c.base') if fast else path).read_text()
    return re.search(r'void f_'+addr+r'\(X86\* c\) \{.*?\n\}',s,re.S)[0]+'\n'
code=r'''
#include "recomp/collision_fast.h"
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <assert.h>
static uint8_t mem[0x700000];
uint8_t* recomp_mem=mem;
int fear2_native_collision(void){return 1;}
static unsigned stop, split;
'''
for n,a in [(0,"00404BF5"),(1,"00407912"),(0,"004051F7"),(3,"00415650")]:
    code+=extract(n,a)
code+=extract(4,'0041D44F')
code+=r'''
static uint8_t args[160];
static X86 at_dispatch;
void f_00652906(X86* c){ ST(0)=sqrt(ST(0)); c->eax=0; c->esp+=4; }
void f_0041D5CE(X86* c){
    at_dispatch=*c;
    memcpy(args,mem+c->esp,sizeof args);
    c->esp+=4;
}
'''
for fn in ['0041D380','0041D40E','0041D42F']: code+=extract(4,fn)
for fast in [False,True]:
    tag='fast' if fast else 'ref'
    for i,addr,name in [(4,'0041D88C','ray_setup'),(0,'00405C5C','position'),(23,'004A7B90','islands')]:
        chunk=extract(i,addr,fast)
        assert not fast or 'fear2_native_collision()' in chunk
        code+=chunk.replace('f_'+addr,tag+'_'+name)
    code+=extract(3,"00418369",fast).replace("f_00418369",tag+"_object")
    for name,label in [('00445D5B','bounds_overlap'),('00445E23','sphere_box')]:
        test=extract(10,name,fast)
        assert not fast or label in test
        code+=test.replace('f_'+name,tag+'_'+label)
    poly=extract(4,'0041D478',fast)
    assert not fast or 'polygon_miss' in poly
    poly=poly[:poly.index("L_0041D4CC:;")]+"L_0041D4CC:;split=1;return;\n"+poly[poly.index("L_0041D5C4:;"):poly.index("L_0041D5CA:;")]+"}\n"
    code+=poly.replace("f_0041D478",tag+"_polygon")
    # Observe the last plane before entering the unchanged split/leaf code.
    s=extract(4,"0041D5CE",fast)
    s=s[:s.index("L_0041D687:;")]+"split=1;stop=c->esi;return;\n"+s[s.index("L_0041D829:;"):]
    s=s[:s.index("L_0041D855:;")]+"stop=c->esi;split=0;return;}\n"
    code+=s.replace("f_0041D5CE",tag+"_bsp")
code+=r'''
static unsigned seed=7;
static float rnd(void){ seed=1664525*seed+1013904223; return (int)(seed>>8)/65536.f-128.f; }
static void compare(X86 a,X86 b){
    // Popped x87 temporaries are dead; live registers and status must match.
    memset(a.st,0,sizeof a.st);memset(b.st,0,sizeof b.st);
    assert(!memcmp(&a,&b,sizeof a));
}
int main(void){
    for(unsigned n=0;n<50000;++n){
        X86 state={0};state.esp=60000;state.ecx=1000;state.edx=654;state.ftop=n%8;
        state.fsw=n;state.eax=901;
        wr32(1044,n%32);wr32(1040,2000);
        for(unsigned k=0;k<n%32;++k){
            unsigned obj=2400+100*k;
            wr32(2000+4*k,obj);rnd();wr32(obj+12,seed);
            rnd();wr32(obj+20,seed);rnd();wr32(obj+76,seed);
        }
        X86 x=state,y=state;
        ref_islands(&x);fast_islands(&y);compare(x,y);
        wr32(state.esp+4,1200);
        for(unsigned k=0;k<3;++k){
            float v=rnd();wrf32(1000+4*k,v);wrf32(1200+4*k,k==n%5?rnd():v);
        }
        if(n%17==0)wrf32(1000,NAN);
        x=y=state;ref_position(&x);fast_position(&y);compare(x,y);
        wr32(state.esp+4,8000);wr32(state.esp+8,1000);
        wr32(state.esp+12,1200);wr32(state.esp+16,3000);
        for(unsigned k=0;k<3;++k)wrf32(1000+4*k,n%29?rnd():rdf32(1200+4*k));
        x=y=state;
        ref_ray_setup(&x);X86 original=at_dispatch;
        uint8_t expected[160];memcpy(expected,args,sizeof args);
        memset(mem+state.esp-164,0xcd,160);
        fast_ray_setup(&y);compare(original,at_dispatch);compare(x,y);
        assert(!memcmp(expected,args,sizeof args));
    }
    puts("PASS 50000 each of workspace, object position, BSP ray setup");
    X86 c={0}; c.esp=0x58000; c.ebp=0x48000;
    const unsigned ray=0x10000,obj=0x20000,origin=0x30000;
    for(unsigned i=0;i<80000;i++) {
        c.eax=0xabcd1234; c.ftop=i&7; c.fsw=i;
        for(unsigned j=0;j<12;j+=4) {
            float lo=rnd(), hi=lo+fabsf(rnd());
            wrf32(ray+j,lo);wrf32(ray+j+12,hi);
            wrf32(obj+j,i%7?rnd():hi);wrf32(obj+j+12,i%7?rnd():hi+1);
        }
        wr32(c.esp+4,ray);c.ecx=obj;
        X86 a=c,b=c;
        ref_bounds_overlap(&a);fast_bounds_overlap(&b);compare(a,b);
        wr32(c.esp+8,obj);
        a=c;b=c;ref_sphere_box(&a);
        unsigned radius=rd32(c.esp+8);wr32(c.esp+8,obj);
        fast_sphere_box(&b);assert(rd32(c.esp+8)==radius);compare(a,b);
    }
    puts("PASS 160000 spatial bounds queries");
    unsigned hit=0,miss=0;
    for(unsigned i=0;i<100000;i++){
        c.ftop=i&7; c.fsw=(uint16_t)i;
        for(unsigned j=0;j<3;j++){
            wrf32(ray+4*j,rnd()/128);wrf32(obj+20+j*4,rnd());wrf32(origin+4*j,rnd());
        }
        wrf32(ray+12,fabsf(rnd()));wrf32(ray+16,rnd());wr32(ray+24,origin);wrf32(obj+96,fabsf(rnd()));
        if(i%8==0){
            for(unsigned j=0;j<3;j++){wrf32(ray+4*j,j==0);wrf32(origin+j*4,0);}
            wrf32(ray+16,0);wrf32(ray+12,10);wrf32(obj+20,(i%3)*5);
            wrf32(obj+24,1);wrf32(obj+28,0);wrf32(obj+96,i%16?1:nextafterf(1,2));
        }
        X86 a=c,b=c;
        wr32(c.esp+4,ray);wr32(c.esp+8,obj);ref_object(&a);
        uint64_t args=rd64(c.esp+4);
        wr32(c.esp+4,ray);wr32(c.esp+8,obj);fast_object(&b);
        assert(rd64(c.esp+4)==args);
        compare(a,b);
        if(a.eax&255)hit++;else miss++;
    }
    assert(hit && miss);
    printf("PASS 100000 object tests including tangency: %u accepted %u rejected\n",hit,miss);
    unsigned accepted=0;
    for(unsigned i=0;i<40000;i++){
        const unsigned poly=0x25000, point=0x37000;
        for(unsigned j=0;j<3;j++){
            wrf32(poly+8+4*j,rnd());wrf64(point+8*j,rnd());
        }
        wrf32(poly+20,2*fabsf(rnd()));
        wr32(c.esp+4,poly);wr32(c.esp+8,point);
        X86 a=c,b=c;
        split=0;ref_polygon(&a);unsigned pass=split, radius=rd32(c.esp+4);
        wr32(c.esp+4,poly);
        split=0;fast_polygon(&b);
        assert(split==pass && radius==rd32(c.esp+4));
        compare(a,b);accepted+=pass;
    }
    assert(accepted && accepted<40000);
    printf("PASS 40000 polygon tests, %u passed to edge loop\n",accepted);
    const unsigned nodes=0x12000;
    wrf64(0x66e4e0,0.);wrf64(0x671f50,-0.);
    unsigned splits=0;
    for(unsigned i=0;i<30000;i++){
        wr32(c.esp+4,nodes);
        for(unsigned j=0;j<3;j++){
            double a=rnd(),b=a+(i%2?rnd()/12.:0.);
            wrf64(c.esp+12+8*j,a);wrf64(c.esp+36+8*j,b);
        }
        for(unsigned j=0;j<32;j++){
            unsigned p=0x20000+64*j;
            wr32(nodes+8*j,p);wr32(nodes+8*j+4,j>=30?0x60000002:2);
            wr32(p+28,p+32);wrf32(p+24,rnd());
            for(unsigned k=0;k<3;k++)wrf32(p+32+k*4,rnd()/128);
        }
        X86 a=c,b=c;
        ref_bsp(&a);unsigned last=stop, cross=split;
        fast_bsp(&b);assert(last==stop && cross==split);compare(a,b);splits+=cross;
    }
    assert(splits && splits<30000);
    printf("PASS 30000 plane walks including %u splits\n",splits);
    if(getenv("BENCH_COLLISION")){
        void (*volatile paths[])(X86*)={ref_object,fast_object,ref_bsp,fast_bsp};
        for(unsigned k=0;k<4;k++){
            unsigned total=0;
            struct timespec a,b; clock_gettime(CLOCK_MONOTONIC,&a);
            for(unsigned j=0;j<2000000;j++){
                X86 run=c;
                if(k<2){
                    wr32(c.esp+4,ray);wr32(c.esp+8,obj);
                    wrf32(obj+24,(j%128)/2.f);
                }else{
                    wr32(c.esp+4,nodes);
                    wrf64(c.esp+12,(double)(j%64));wrf64(c.esp+36,(double)(j%64));
                }
                paths[k](&run);total+=run.eax+run.esi;
            }
            clock_gettime(CLOCK_MONOTONIC,&b);
            printf("host path %u: %.2f ms checksum %u\n",k,1000.*(b.tv_sec-a.tv_sec)+1e-6*(b.tv_nsec-a.tv_nsec),total);
        }
    }
}
'''
with tempfile.TemporaryDirectory(dir=root/'build') as tmp:
    d=Path(tmp)
    (d/'collision.c').write_text(code)
    subprocess.run(['gcc','-std=gnu11','-O2','-ffp-contract=off','-I../../runtime/include','collision.c','-lm','-o','collision.exe'],cwd=d,check=True)
    subprocess.run([d/'collision.exe'],cwd=d,check=True)
