"""Compare specialized inner calls against unmodified lifted functions."""
from pathlib import Path
import tempfile, subprocess, re
root=Path(__file__).resolve().parents[2]
code=r"""
#include "recomp/update_loops.h"
#include "recomp/contact_math.h"
#include "recomp/ops.h"
#include <stdlib.h>
#include <assert.h>
#include <stdio.h>
static unsigned char mem[0x10500000];
uint8_t* recomp_mem=mem;
void imp_msvcr80__invalid_parameter_noinfo(X86*c){abort();} void f_005663F0(X86*c){abort();}
void f_005A3FA0(X86*c){abort();} void f_005A3CF0(X86*c){abort();}
void f_103F5C60(X86*c){abort();} void f_103F4DA0(X86*c){abort();}
void f_103F3D40(X86*c){abort();}
void f_0056C060(X86*c){abort();}
void imp_msvcr80__CIsqrt(X86*c){ST(0)=sqrt(ST(0));c->eax=0;c->esp+=4;}
void recomp_call(X86*c,uint32_t t){abort();}
void recomp_div_error(X86*c,uint32_t a){abort();}
void recomp_trap(X86*c,uint32_t a,const char* why){abort();}
"""
for a in "538710 5786D0 6197F7 41E868 435305 62405F 624131 622EE2 624149 623969 6235D1 41770E".split():
    code+="void f_00"+a+"(X86*c){abort();}\n"
for i,seq in [(53,"6528E0"),(15,"46D384"),(50,"622E04 622E1A 622DEE 622F30 623160 623143 623283 62364E 62378A 623991 62409C 624217 6244CA 624555 62456B 6232FF 6249C6 624A43 624A91"),
              (12,"458894"),(6,"42473E 424751"),(50,"628204"),(1,"40AE04 40B385 40B644"),(50,"628EA2 627886"),(51,"62C112")]:
    s=(root/'generated'/f'src/gen_{i:04d}.c').read_text()
    for a in seq.split():
        match=re.search(r'void f_00'+a+r'\(X86\* c\) \{.*?\n\}',s,re.S)
        assert match,a
        b=match[0]
        # Skip host exception registration only. Guest FS and stack are exercised.
        if 'RecompFrame fr_' in b:
            b=b[:b.index('    static const uint32_t labels_')]+b[b.index('L_00'+a+':;'):]
        code+=b+'\n'
for i,addr in [(35,'00566F70'),(39,'005A68E0'),(39,'005A6ED0'),(48,'0061C92C'),(15,'0046D362'),(46,'0060C2DF'),(18,'103F4030'),(18,'103F3CB0'),(18,'103F60F0'),(48,'00618DCC'),
               (50,'00622E62'),(49,'00621381'),(50,'00624BA2'),(49,'00620CE4'),
               (47,'00611322'),(47,'0061135C'),(19,'104006D0'),(19,'10400700'),(39,'005A3E50'),(39,'005A5C50'),(39,'005A4070'),(36,'00579FA0'),(39,'005A4550'),(39,'005A69A0'),(36,'0056C610'),(50,'00622E3C'),(0,'00404BF5'),(53,'00652906'),(11,'00451D05')]:
    path='generated-modules/gameclient' if i in (18,19) else 'generated'
    s=(root/path/'src'/f'gen_{i:04d}.c').read_text()
    b=re.search(r'void f_'+addr+r'\(X86\* c\) \{.*?\n\}',s,re.S)[0]
    if i==39 and addr.endswith('68E0'):
        b=b[:b.index('L_005A68EE:;')]+'abort();\n'+b[b.index('L_005A6965:;'):b.index('L_005A6967:;')]+'\n}'
    code+=b+'\n'
for chunk,addrs in [(15,"103B8F70"),(19,"10401240 10400730 10400760"),(10,"10377190")]:
    src=(root/'generated-modules/gameclient'/f'src/gen_{chunk:04d}.c').read_text()
    for a in addrs.split():
        code+=re.search(r'void f_'+a+r'\(X86\* c\) \{.*?\n\}',src,re.S)[0]+'\n'
for chunk,addrs in [(7,"42CD00"),(54,"655450 655500 654AA0 6553F0"),(1,"40C4B8 40C715 40C748"),(3,"418F51 419057"),(5,"42015D"),
                    (50,"62821B"),(3,"416473"),(50,"628304"),(6,"425152")]:
    src=(root/'generated'/f'src/gen_{chunk:04d}.c').read_text()
    for a in addrs.split():
        code+=re.search(r'void f_00'+a+r'\(X86\* c\) \{.*?\n\}',src,re.S)[0]+'\n'
s=(root/'generated/src/gen_0050.c').read_text()
code+='static void ref_group(X86*c){uint32_t fa,fb,fr,cf,pf,af,zf,sf,of;\n'
code+=s[s.index('L_006247B1:;'):s.index('L_00624858:;')]+'L_00624858:; if(rd32(c->ebp-40)!=rd32(c->ebp-48))goto L_006247B1;}\n'
code+='static void ref_unlit(X86*c){uint32_t fa,fb,fr,cf,pf,af,zf,sf,of;\n'
code+=s[s.index('L_00628F88:;'):s.index('    /* 00628F9B:')]+'abort();\n'
code+=s[s.index('L_00628FF4:;'):s.index('L_00629008:;')]+'if(!c->eax)goto L_00628F88;}\n'
s=(root/'generated/src/gen_0029.c').read_text()
code+='static void ref_motion(X86*c){\n'+s[s.index('L_0050271F:;'):s.index('    /* 005027A8:')]+'}\n'
s=(root/'generated/src/gen_0027.c').read_text()
code+='static void ref_reverse(X86*c){uint32_t fa,fb;\n'+s[s.index('L_004EE144:;'):s.index('L_004EE174:;')]+'}\n'
s=(root/'generated/src/gen_0028.c').read_text()
code+='static void ref_prepare(X86*c){\n'+s[s.index('L_004FDA42:;'):s.index('    /* 004FDB62:')]+'}\n'
code+='static void ref_adjust(X86*c){uint32_t fa,fb;\n'+s[s.index('L_004FE3C4:;'):s.index('L_004FE3F4:;')]+'}\n'
s=(root/'generated/src/gen_0005.c').read_text()
code+=s[s.index('void f_004202B6(X86* c) {'):s.index('    /* 00420324:')]+'}\n'
code+=r"""
static int effects;
static void live(X86*c) {
    assert(rd32(c->esp)==(effects?0x103814fbu:0x103814bbu));
    wr32(6000,rd32(6000)*31+c->ecx);
    if(c->ecx==4000)wr32(2012,0); // callback removes a later slot
    c->edx=7;c->eax=42;c->esp+=4;
}
static void ref_handle(X86*c){if(rd32(c->ecx+48)) live(c);else f_103F3CB0(c);}
static void ref_effect(X86*c){if(rd8(c->ecx+69)||rd8(c->ecx+70)) live(c);else f_103F60F0(c);}
static int fast_walk(X86*c){client_walk(c,effects,live);return 1;}
"""
s=(root/'generated-modules/gameclient/src/gen_0011.c').read_text()
for i,(start,end) in enumerate([('103814A0','103814C6'),('103814E0','10381506')]):
    part=s[s.index('L_'+start+':;'):s.index('L_'+end+':;')]
    code+='static void ref_walk'+str(i)+'(X86*c){uint32_t fa,fb;\n'
    code+=part.replace('f_103F3CB0(c)','ref_handle(c)').replace('f_103F60F0(c)','ref_effect(c)')
    code+='L_'+end+':; }\n'
code+=r"""
static int bounds(X86*c){update_bounds(c);return 1;}
static int length_fast(X86*c){snapshot_length(c);return 1;}
static void check(X86 state,void (*ref)(X86*),int (*fast)(X86*),int ok){
    X86 a=state,b=state;
    unsigned char before[8192],after[8192];
    memcpy(before,mem,sizeof before);
    unsigned char stack[560];memcpy(stack,mem+a.esp-512,560);if(ok)ref(&a);
    memcpy(after,mem,sizeof after);
    // Ignore only the nested functions' retired stack below the live arguments.
    if(ref==ref_prepare) memcpy(after+state.esp-64,before+state.esp-64,48);
    memcpy(mem+state.esp-512,stack,560);
    memcpy(mem,before,sizeof before);
    assert(fast(&b)==ok);
    for(int k=0;k<8192;k++)if(mem[k]!=after[k]){fprintf(stderr,"memory mismatch %d %u vs %u\n",k,mem[k],after[k]);abort();}
    memset(a.st,0,sizeof a.st);memset(b.st,0,sizeof b.st);
    if(memcmp(&a,&b,sizeof a)) {
        fprintf(stderr,"reg mismatch ref=%p ax=%x/%x cx=%x/%x dx=%x/%x sp=%x/%x\n",ref,a.eax,b.eax,a.ecx,b.ecx,a.edx,b.edx,a.esp,b.esp); abort();
    }
}
static unsigned pass,count;
static int skip(X86*c){return scene_skip_filtered(c,pass,123);}
static void walk(X86*c){
    for(unsigned i=0;i<count;i++){
        c->ecx=c->ebp-8;push32(c,777);f_00622E62(c);
        unsigned obj=rd32(c->eax);
        if(pass==1)c->edi=obj;
        assert(pass==0 ? rd8(obj+31) : pass==1 ? !(rd8(obj+4)&4) : (rd8(obj+27)&16));
        c->ecx=c->ebp-8;push32(c,123);f_00621381(c);
        if(i+1<count){
            c->ecx=c->ebp-8;push32(c,c->ebp-16);push32(c,999);f_00624BA2(c);
            assert(!c->eax);
        }
    }
}
int main(){
    X86 c={0}; c.esp=60000; c.ecx=1024; c.edx=58; c.eax=8;
    for(unsigned n=0;n<4096;n++){
        unsigned i=n%64;
        wr32(c.esp+4,i);wr32(1024+108,54);wr32(1024+104,4000);
        check(c,f_00566F70,frame_stack_slot,i<54);
        wr8(1024,n);check(c,f_005A68E0,frame_scalar_release,(n%256)<5 || (n%256)>9);
        wr32(1056,n%80);wr32(1048,2000);wr32(2008,2048+(n%31)*16);
        wr32(2012,2048);wr32(2028,2);wr32(2024,2400);
        wr32(2400,3100);wr32(2404,3900);
        check(c,f_005A6ED0,frame_block_slot,1);
        wr32(1028,n%3?4000:0);wr32(1032,4200);
        check(c,f_0061C92C,frame_list_size,1);
        check(c,f_0046D362,frame_list_item,(n%3 && i<50));
        wr32(c.esp+4,n%2?1020:1600);
        for(unsigned k=0;k<4;k++)wrf32(rd32(c.esp+4)+k*4,n+k*0.25f);
        check(c,f_0060C2DF,frame_copy_four,1);
        wr8(1092,n%2);c.ftop=n&7;
        wr32(1080,n%3?3200:0);wr32(1084,3224);wr32(c.esp+4,n%4);check(c,f_103F4030,frame_inactive_channel,n%2==0 || n%3==0 || n%4>=2);
        wr32(1604,2048);wr32(1608,2176);
        wr32(c.esp+4,2048+4*i);wr32(c.esp+8,1600);
        check(c,f_0046D384,scene_cursor_init,i<=32);
        wr32(1024,1600);wr32(1028,2048+i*4);
        check(c,f_00622E62,scene_cursor_get,i<32);
        check(c,f_00621381,scene_cursor_next,i<32);
        wr32(1800,n%5?1600:0);wr32(1804,n%2?2048+i*4:4096);
        wr32(c.esp+4,1800);
        check(c,f_00624BA2,scene_cursor_equal,n%5!=0);
        wr32(1600,2400);wr32(2400,n);wr32(1612,n*31);wr32(1616,n*17);
        check(c,f_00620CE4,scene_flags,1);
        wrf32(0x66EAB8u,n*0.5f);memset(mem+1024,0x5a,240);
        check(c,f_0061135C,scene_reset_four,1);
        memset(mem+2048,0,260);wr32(2048+i*4,n);
        wr32(c.esp+4,2048);wr32(c.esp+8,2176);
        check(c,f_104006D0,client_begin,1);
        wr32(1024,2048);wr32(1028,2176);
        check(c,f_10400700,client_next,1);
        wr32(c.esp+4,n%2?1800:0);wr32(1800,n%3?2048:1900);
        check(c,f_005A3E50,ui_value_compare,1);
        check(c,f_005A5C50,ui_null_value,n%2==0);
    }
    puts("PASS 69632 frame helper and fallback checks");
    c.fs_base=640;wr32(640,0xfedccdef);wrf64(0x6736a8,1.0/255);
    for(unsigned n=0;n<2048;n++){
        wr32(1028,3000);wr32(1032,3000+40*(n%64));wr32(1036,3000+40*63);
        for(unsigned k=0;k<10;k++)wr32(c.esp-64+k*4,n*1234567u+k);
        wrf32(c.esp-36,n*1.25f);
        check(c,f_0062456B,scene_append_record,n%64!=63);
        for(unsigned j=1;j<=8;j++)wr32(c.esp+4*j,1000+j*31+n);
        wr32(c.esp-52,n+0x1234);wr32(c.esp-56,n+0xab00);
        wrf32(c.esp-48,n+0.2f);
        wrf32(c.esp-52,n+0.7f);
        wr32(1032,3000+40*(n%64));
        check(c,f_00624A43,scene_submit_full,n%64!=63);
        wr32(1032,3000+40*(n%64));
        check(c,f_00624A91,scene_submit_simple,n%64!=63);
        wr32(1032,3000+40*(n%64));wr32(c.esp+4,1500);wr32(c.esp+8,n%4);
        wr32(1500,1600);wr32(1504,1800);wr32(1608,1900);wr32(1908,2100);
        wr16(2116+24*(n%4),3);wr32(1812,2345);wr32(c.esp+24,n%2?0:3456);
        wr32(c.esp-64,0x7654+n);wrf32(c.esp-60,0.125f);
        check(c,f_006249C6,scene_submit_material,n%64!=63);
        check(c,f_00622E04,scene_records_size,1);
        wr32(1032,3000+40*(n%64));wr32(c.esp+4,2000);wr32(2000,n*4);wr32(2004,n);
        check(c,f_00628EA2,scene_append_pair,n%64!=63);
        wr32(1024,1600);wr32(1608,5500);wr32(1028,3000+n);
        check(c,f_00424751,scene_cursor_next_pair,1);
        wr32(c.esp+8,3000);wrf32(c.esp+12,(float)n/67);
        wr32(3004,n*181777u);wr32(3255,n*171717u);
        check(c,f_00627886,scene_light_color,1);
        wr32(c.esp+8,3000);
        check(c,f_0062C112,scene_tinted_color,1);
    }
    c.ecx=1024;c.ebp=768;
    for(unsigned i=0;i<1024;i++){
        X86 t=c;
        wr32(t.esp+4,1900);
        for(int k=0;k<3;k++){wrf32(1024+4*k,i/117.f+k);wrf32(1900+4*k,i%79-k);}
        check(t,f_00451D05,scene_distance,1);
        wr32(1160,2100);wr32(1164,2080);wr32(1180,1);wr32(1176,1600);wr32(1600,1700);
        wr32(t.esp+4,1900);wr32(t.esp+8,i%8);memset(mem+1700,0,32);
        check(t,f_005A4070,ui_empty_slot,1);
        wr32(1208,1700);wr32(1212,2);wr32(1704,i&1);
        check(t,f_0056C610,ui_no_listener,!(i&1));
        wr32(1208,2200);wr32(1212,i%34);wr32(1216,32);
        check(t,f_005A4550,ui_push_empty,i%34>=16 && i%34<32);
        wr32(0x5a6aa4,0x5a69cf);wr32(0x5a6aa8,0x5a69ef);wr32(0x5a6aac,0x5a69fd);
        wr8(1024,i%7);wr8(1900,i%6);wr32(1904,0x3f800012u+i);
        check(t,f_005A69A0,ui_copy_scalar,i%7<5 && i%6<5);
        const unsigned n=1+i%18;
        wr32(740,1024);wr32(744,2000+n*4);wr32(756,1024);wr32(760,2000);
        wr32(1032,2000+n*4);
        for(unsigned j=0;j<n;j++){wr32(2000+4*j,3000+40*j);wr8(3028+40*j,(i+j)%3);}
        check(t,ref_unlit,scene_skip_unlit,1);
        memset(mem+700,0,92);
        wr32(716,1024);wr32(720,2000+n*40);wr32(724,1024);wr32(728,2000);
        wr32(748,1024);wr32(776,i%18);wr32(1032,2000+n*40);
        memset(mem+3200,0,2100);
        for(unsigned j=0;j<n;j++){
            unsigned item=3200+64*(j%6),mat=4000+256*(j%3),slot=(i+j/3)%2;
            wr32(2004+40*j,item);wr8(2026+40*j,slot);wr32(item+24,mat);
            wr32(mat+24+72*slot+4*(i%18),(i+j)%3);
            wr16(item+12+8*slot,65535);
        }
        check(t,ref_group,scene_group_materials,1);
    }
    puts("PASS 7168 scene grouping, lighting, UI and distance comparisons");
    for(unsigned i=0;i<1024;i++){
        wr32(1072,i%2);check(c,f_103F3CB0,client_idle_handle,!(i%2));
        wr8(1093,i&1);wr8(1094,i&2);check(c,f_103F60F0,client_idle_effect,!(i&3));
        wr32(c.esp+4,i%10);wr32(c.esp+8,i%18);
        wr32(1048+72*(i%10)+4*(i%18),i&1);check(c,f_00618DCC,scene_material_slot,1);
        for(pass=0;pass<3;pass++){
            count=i%33;
            wr32(752,1024);wr32(756,2128);wr32(760,1024);wr32(764,2000);
            wr32(1028,2000);wr32(1032,2128);
            for(unsigned j=0;j<32;j++){
                unsigned obj=3000+40*j;wr32(2000+4*j,obj);
                wr8(obj+31,j<count);wr8(obj+4,j<count?0:4);wr8(obj+27,j<count?16:0);
            }
            check(c,walk,skip,count!=0);
        }
    }
    for(unsigned i=0;i<4096;++i) {
        c.ecx=1024; c.esp=60000;c.fsw=i;
        wr32(1024,i%2?1700:0);wr32(1712,0xffffffffu-i);wr32(1032,2*i);
        check(c,f_00418F51,length_fast,1);
        wr32(c.esp+4,2000);
        for(unsigned k=0;k<7;k++){
            wrf32(2000+4*k,(int)(i*k%71)-32.25f);
            wrf32(1024+4*k,(int)(i*k%113)-48.125f);
            wrf32(1124+4*k,i/7.f);
        }
        wrf32(c.esp+8,i%80);
        if(!(i%7))wr32(2000,0x7fc12345u);
        check(c,f_00419057,within_radius,1);
        wr32(c.esp+4,2000);
        check(c,f_0040C715,shape_four,1);
        check(c,f_0040C748,shape_six,1);
        check(c,f_004202B6,bounds,1);
        unsigned count=1+i%32;
        wr32(c.esp+8,2000+8*count);
        for(unsigned k=0;k<count;++k){
            wr32(2000+8*k,i%2?(i*k%7):((32-k)*1234321u)^0x80000000u);
            wr32(2004+8*k,k);
        }
        check(c,f_00425152,scene_sort_pairs,1);
    }
    for(effects=0;effects<2;++effects) for(unsigned mask=0;mask<256;mask++){
        c.esp=6400;c.edi=2016;
        unsigned it=c.esp+(effects?96:88);
        wr32(it,2000);wr32(it+4,c.edi);wr32(6000,0);
        for(unsigned k=0;k<4;k++){
            wr32(2000+k*4,(!k || (mask&(16<<k))) ? 2700+k*8 : 0);
            wr32(2700+k*8+300,4000+k*128);
            wr32(4000+k*128+48,mask&(1<<k));
            wr8(4000+k*128+69,mask&(1<<k));
            wr8(4000+k*128+70,0);
        }
        check(c,effects?ref_walk1:ref_walk0,fast_walk,1);
        assert(rd32(it)==2016);
    }
    c.esp=60000;c.ebp=60100;c.ebx=0;c.ecx=1024;
    for(unsigned mask=0;mask<256;mask++){
        for(unsigned i=0;i<4;i++) {
            wr32(1028+i*4,(mask&(1<<i))?2000+i*4:0);
            wr32(2000+i*4+252,3000+4*i);
            wr8(3000+4*i+712,(mask&(16<<i))?0x83:0);
        }
        c.eax=0x778899aa;
        check(c,f_10401240,any_view_enabled,1);
        c.ecx=2000;check(c,f_103B8F70,view_enabled,1);
        c.ecx=4000;wr32(c.esp+4,1044);wr32(c.esp+8,1028);
        check(c,f_10400730,view_reverse_begin,1);
        for(unsigned i=1;i<=4;i++){
            wr32(4000,1028+4*i);wr32(4004,1028);
            check(c,f_10400760,view_reverse_next,1);
        }
        memset(mem+1024,mask,124);c.ecx=1024;
        unsigned globals[]={0x104C2458,0x104CA190,0x104CE074,0x104CE070,
                            0x104C9664,0x104C1BE8,0x104CE0EC,0x104CA108};
        for(unsigned i=0;i<8;i++)wrf32(globals[i],i+mask*0.25f);
        check(c,f_10377190,view_defaults,1);
    }
    unsigned seed=123;
    for(unsigned n=0;n<4096;n++) {
        X86 t=c;
        t.ecx=n%3==0?2000:n%3==1?3000:4000;
        wr32(t.esp+4,2000);wr32(t.esp+8,3000);
        for(unsigned i=0;i<16;i++){
            seed=1664525*seed+1013904223;
            wrf32(2000+4*i,(int)seed/911121.f);
            seed=1664525*seed+1013904223;
            wrf32(3000+4*i,(int)seed/1123123.f);
        }
        check(t,f_0042CD00,contact_rotation,1);
        check(t,f_00655450,contact_transform,1);
        check(t,f_00655500,contact_relative,1);
        for(unsigned k=0;k<4;k++)wr32(0x673e80+4*k,k==3?0:0x80000000);
        check(t,f_006553F0,contact_inverse,t.ecx!=2000);
        t.esp=6400;t.ebp=6800;
        wr32(6808,1024);wr32(1024,2000);wr32(1032,3000);
        wr32(6444,4000);wr32(4012,4100);wr32(4100,4200);wr32(4224,123456);
        for(unsigned i=0;i<48;i++){
            seed=1664525*seed+1013904223;wrf32(2000+4*i,(int)seed/1123123.f);
            seed=1664525*seed+1013904223;wrf32(3000+4*i,(int)seed/911121.f);
        }
        check(t,ref_prepare,contact_prepare,1);
        wr32(6812,1200);wr32(1208,2000);t.edi=3000;
        check(t,ref_motion,contact_motion,1);
        t.edi=3000;t.esi=1024;wr32(1024,3000+48*(1+n%4));
        for(unsigned i=0;i<4;i++)wr32(0x673e60+4*i,i<3?0x80000000:0);
        check(t,ref_reverse,contact_adjust,1);
        check(t,ref_adjust,contact_adjust,1);
    }
    puts("PASS 16384 relative, inverse, motion and reversed contact comparisons");
    puts("PASS 8192 contact preparation and adjustment checks, 6144 scene submissions");
    puts("PASS 8192 contact rotations and transforms including in-place outputs");
    puts("PASS 2048 client view, reverse slot traversal and initialization checks");
    for(unsigned old=0;old<=64;old++)for(unsigned n=0;n<=65;n++){
        X86 t=c;
        wr32(1028,2000);wr32(1032,2000+old);wr32(1036,2064);
        memset(mem+2000,0x76,66);wr32(t.esp+4,n);wr32(t.esp+8,0);
        wr32(t.ebp+8,88);
        int ok=snapshot_scratch(&t);
        assert(ok==(n<=64));
        if(!ok){assert(!memcmp(&c,&t,sizeof t)&&rd32(1032)==2000+old&&rd32(t.ebp+8)==88);}
        else {
            assert(rd32(1032)==2000+n&&rd32(t.ebp+8)==(n?2000:0));
            assert(t.edx==2000&&t.ecx==(n?2000:1)&&t.eax==t.ecx&&t.esp==c.esp+12);
        }
        for(unsigned j=0;j<66;j++)assert(rd8(2000+j)==(ok&&j>=old&&j<n?0:0x76));
    }
    puts("PASS 4290 snapshot scratch size, fill, bounds and fallback checks");
    puts("PASS 512 client walks with inactive, active, missing and removed slots");
    puts("PASS 24576 shape, bounds, radius, length and scene sort comparisons");
    puts("PASS 6144 object, material and filtered queue checks");
    puts("PASS 12288 scene queue, light color and cursor checks");
}
"""
with tempfile.TemporaryDirectory(dir=root/'build') as tmp:
    d=Path(tmp)
    (d/'test.c').write_text(code)
    subprocess.run(['gcc','-O2','-std=gnu11','-I../../runtime/include','test.c','-lm','-o','test.exe'],cwd=d,check=True)
    subprocess.run([d/'test.exe'],cwd=d,check=True)
