#pragma once
#include "recomp/frame_leaves.h"

// Full slot walks at 103814A0 and 103814E0. Re-read the cursor and
// end after every live callback. Preserve its return PC for guest unwinding.
static inline void client_walk(X86* c,int effects,void (*active)(X86*)) {
    const uint32_t offset=effects ? 0x60 : 0x58;
    for (;;) {
        c->eax=rd32(c->esp+offset);
        if (c->eax==c->edi && rd32(c->esp+offset+4)==c->edi) return;
        c->edx=rd32(c->eax);
        c->ecx=rd32(c->edx+0x12c);
        push32(c,effects ? 0x103814fbu : 0x103814bbu);
        if (!(effects ? client_idle_effect(c) : client_idle_handle(c))) active(c);
        c->ecx=c->esp+offset;
        push32(c,effects ? 0x10381504u : 0x103814c4u);
        client_next(c);
    }
}

// 40C794 selects a four- or six-component representation. Stage all
// components before writing, as the guest also accepts overlapping data.
static inline int object_shape(X86* c,int six) {
    if (c->df) return 0;
    const uint32_t src=rd32(c->esp+4), dst=c->ecx;
    const unsigned count=six ? 6 : 4;
    float values[6];
    for (unsigned i=0;i<count;++i) values[i]=(float)(double)rdf32(src+4*i);
    for (unsigned i=0;i<count;++i) wrf32(dst+4*i,values[i]);
    wr8(dst+27,six ? rd8(dst+27)&127u : rd8(dst+27)|128u);
    if (six) {
        c->eax=dst;
        c->ecx=c->esp-28;
    }
    c->esp+=8;
    return 1;
}
static inline int shape_four(X86* c){return object_shape(c,0);}
static inline int shape_six(X86* c){return object_shape(c,1);}

// 4202B6, through 420324. Leave the guest frame and local bounds live
// for virtual notifications. Each coordinate rounds once to float.
static inline void update_bounds(X86* c) {
    push32(c,c->ebp);
    c->ebp=c->esp;
    c->esp-=24;
    const uint32_t src=rd32(c->ebp+8), obj=c->ecx;
    push32(c,c->esi);
    c->esi=obj;
    for (unsigned i=0;i<28;i+=4) wrf32(obj+20+i,(float)(double)rdf32(src+i));
    const uint32_t low=c->ebp-24, high=c->ebp-12;
    for (unsigned i=0;i<12;i+=4) {
        const double center=rdf32(obj+20+i), radius=rdf32(obj+100+i);
        wrf32(high+i,(float)(radius+center));
        wrf32(low+i,(float)(center-radius));
    }
    for (unsigned i=0;i<24;i+=4) wrf32(obj+72+i,rdf32(low+i));
    c->eax=high;
    c->ecx=obj;
}

// 425152, the stable insertion-sort base case for 628D2C. Retain
// unsigned key order and the last displaced payload in EDX.
static inline int scene_sort_pairs(X86* c) {
    const uint32_t lo=rd32(c->esp+4), hi=rd32(c->esp+8);
    if (hi<=lo || hi-lo>32*8 || ((hi-lo)&7) || !lo) return 0;
    for (uint32_t i=lo+8;i<hi;i+=8) {
        const uint32_t key=rd32(i), value=rd32(i+4);
        uint32_t pos=i;
        while (pos>lo) {
            const uint32_t old=rd32(pos-8);
            if (old<=key) break;
            wr32(pos,old);
            c->edx=rd32(pos-4);
            wr32(pos+4,c->edx);
            pos-=8;
        }
        wr32(pos,key);
        wr32(pos+4,value);
        c->ecx=pos;
        c->eax=value;
    }
    c->esp+=4;
    return 1;
}

// 419057 is shared between scene setup and checkpoint dirty-field tests.
// Match the lifted x87 stack's intermediate single-precision stores.
static inline int within_radius(X86* c) {
    const uint32_t lhs=c->ecx, rhs=rd32(c->esp+4);
    const double x=(float)((double)rdf32(lhs)-rdf32(rhs));
    const double y=(float)((double)rdf32(lhs+4)-rdf32(rhs+4));
    const double z=(float)((double)rdf32(lhs+8)-rdf32(rhs+8));
    const double r=rdf32(c->esp+8);
    const float distance=(float)((x*x+y*y)+z*z), limit=(float)(r*r);
    wrf32(c->esp+4,limit);
    fcom_sw(c,limit,distance);
    c->eax=!(c->fsw&0x100);
    c->esp+=12;
    return 1;
}
static inline void snapshot_length(X86* c) {
    const uint32_t stream=rd32(c->ecx);
    c->edx=stream ? rd32(stream+12) : 0;
    c->eax=rd32(c->ecx+8)+c->edx;
    c->esp+=4;
}

// 10380F40 walks four view slots. Keep all active bits, including the
// upper bytes of the last descriptor pointer, as in 10401240.
static inline int view_enabled(X86* c) {
    const uint32_t d=rd32(c->ecx+0xfc);
    c->eax=(d&~255u)|rd8(d+0x2c8);
    c->esp+=4;
    return 1;
}
static inline int any_view_enabled(X86* c) {
    const uint32_t first=c->ecx+4;
    if (first<c->ecx || first+16<first) return 0;
    uint32_t flags=0;
    for (unsigned i=0;i<4;++i) {
        const uint32_t view=rd32(first+4*i);
        if (!view) continue;
        c->ecx=view;
        const uint32_t d=rd32(view+0xfc);
        c->eax=d;
        flags|=rd8(d+0x2c8);
    }
    c->eax=(c->eax&~255u)|flags;
    c->esp+=4;
    return 1;
}
static inline int view_reverse_begin(X86* c) {
    const uint32_t it=c->ecx, end=rd32(c->esp+8), start=rd32(c->esp+4);
    if (end>start || ((start-end)&3) || start-end>16) return 0;
    wr32(it,start); wr32(it+4,end);
    uint32_t p=start;
    while (p>end) {
        p-=4;
        if (rd32(p)) break;
        wr32(it,p);
    }
    c->eax=it; c->ecx=p; c->edx=end; c->esp+=12;
    return 1;
}
static inline int view_reverse_next(X86* c) {
    const uint32_t it=c->ecx, start=rd32(it), end=rd32(it+4);
    if (start<=end || ((start-end)&3) || start-end>16) return 0;
    uint32_t p=start-4;
    wr32(it,p);
    while (p>end) {
        p-=4;
        if (rd32(p)) break;
        wr32(it,p); c->edx=p;
    }
    c->eax=it; c->ecx=p; c->esp+=4;
    return 1;
}

// 103805D0 -> 10377190. Only touch fields set by the guest, including
// its four individual flag bytes. Read tuning constants from live memory.
static inline int view_defaults(X86* c) {
    const uint32_t d=c->ecx;
    wrf32(d+60,1); wr32(d+56,1);
    wrf32(d+64,rdf32(0x104C2458)); wr8(d+52,0);
    wrf32(d+68,rdf32(0x104CA190)); wr8(d+72,0);
    wrf32(d+76,rdf32(0x104CE074)); wrf32(d+80,1);
    wrf32(d+84,0); wrf32(d+88,1); wrf32(d+92,rdf32(0x104CE070));
    wrf32(d+96,0); wrf32(d+100,1);
    wr8(d+104,0); wrf32(d+108,rdf32(0x104C9664)); wr8(d+105,0);
    wr8(d+106,0); wrf32(d+112,rdf32(0x104C1BE8)); wr8(d+107,0);
    wrf32(d+116,0); wrf32(d+120,1);
    wr8(d,0);
    for (unsigned i=4;i<=28;i+=4) wr32(d+i,0);
    wr32(d+44,2); wrf32(d+32,rdf32(0x104CE0EC));
    wr32(d+48,2); wrf32(d+36,rdf32(0x104CA108)); wrf32(d+40,1);
    c->eax=d; c->ecx=2; c->esp+=4;
    return 1;
}

// 41AD8C scratch vector, from the call at 41AE59 up to 41AE76.
// The two message callbacks have already run. The guest retains allocation,
// all stream ownership, and every write to the checkpoint itself.
static inline int snapshot_scratch(X86* c) {
    const uint32_t v=c->ecx, n=rd32(c->esp+4);
    const uint32_t base=rd32(v+4), end=rd32(v+8), cap=rd32(v+12);
    if (!base || end<base || cap<end || n>cap-base || c->ebx || rd8(c->esp+8) ||
        (base<v+16 && cap>v) || (base<c->ebp+16 && cap>c->esp-128)) return 0;
    const uint32_t next=base+n;
    if (next>end) memset(RECOMP_MEM(end),0,next-end);
    if (next!=end) wr32(v+8,next);
    wr32(c->ebp+8,n ? base : 0);
    c->edx=base; c->ecx=n ? base : 1; c->eax=n ? base : 1;
    c->esp+=12;
    return 1;
}

// 6249C6/624A43/624A91 overwrite 38 of 40 bytes from 62456B. Construct the
// final record once, preserving the two untouched guest scratch bytes.
// Growth, aliases and exceptional x87 scratch loads take the original path.
enum SceneRoute { SCENE_FULL, SCENE_SIMPLE, SCENE_MATERIAL };
static inline int scene_submit(X86* c,enum SceneRoute route) {
    const int simple=route==SCENE_SIMPLE,material=route==SCENE_MATERIAL;
    const uint32_t sp=c->esp, q=c->ecx;
    if (sp<88 || !c->fs_base) return 0;
    uint32_t item,mesh=0,part=0;
    if (material) {
        const uint32_t instance=rd32(sp+4);
        mesh=rd32(rd32(instance)+8);
        if (!mesh) return 0; // 6232FF needs a full lookup
        part=rd32(mesh+8)+rd32(sp+8)*24;
        item=rd32(sp+24);
        if (!item) item=rd32(rd32(instance+4)+4u*rd16(part+16));
    } else item=rd32(sp+(simple?4:28));
    if (!item) return 0;
    const uint32_t base=rd32(q+4),end=rd32(q+8),limit=rd32(q+12);
    const uint32_t src=sp-(material?88:simple?80:76);
    if (!base || end<base || limit<end || limit-end<40 || limit-base>0x7fffffffu ||
        (end-base)%40 || (limit-end)%40 || end-q<16u || q-end<40u ||
        end-src<124u || src-end<40u || q-src<124u || src-q<16u ||
        (rd32(src+28)&0x7f800000u)==0x7f800000u) return 0;
    const uint32_t last=simple?0xffffffffu:rd32(sp+32);
    wr32(end,0); wr32(end+4,item);
    wr32(end+8,rd32(sp+(simple?8:12)));
    wr32(end+12,route==SCENE_FULL?rd32(sp+16):0);
    wr32(end+16,material?mesh:simple?0:rd32(sp+4));
    wr32(end+20,material?part:simple?0:rd32(sp+8));
    wr16(end+24,rd16(src+24));
    wr8(end+26,rd8(sp+(material?20:simple?16:24)));
    wr8(end+27,rd8(sp+(material?16:simple?12:20)));
    wr32(end+28,0); wr32(end+32,material?rd32(sp+28):0); wr32(end+36,last);
    wr32(q+8,end+40);
    if (simple) wr32(sp+4,last);
    c->eax=end; c->ecx=last; c->edx=0;
    c->esp+=simple?20:36;
    return 1;
}
static inline int scene_submit_full(X86* c) {return scene_submit(c,SCENE_FULL);}
static inline int scene_submit_simple(X86* c) {return scene_submit(c,SCENE_SIMPLE);}
static inline int scene_submit_material(X86* c) {return scene_submit(c,SCENE_MATERIAL);}
static inline int scene_cached_material(X86* c) {
    const uint32_t cached=rd32(c->ecx+8);
    if (!cached) return 0;
    c->eax=cached; c->esp+=4;
    return 1;
}

// 62476E material pass. Collapse six checked iterator reads per record.
// The grouping order, 16-bit next indices and first-use lists are guest data.
// Stop before any record outside the two local bucket heads.
static inline int scene_group_materials(X86* c) {
    const uint32_t bp=c->ebp,it=bp-44,v=rd32(it),end=rd32(bp-48);
    uint32_t p=rd32(it+4);
    if (!v || rd32(bp-52)!=v || p>=end || (end-p)%40 || end>rd32(v+8)) return 0;
    const uint32_t first=p,pass=rd32(bp+8);
    for (;p!=end;p+=40) {
        const uint32_t slot=rd8(p+26);
        if (slot>1) break;
        const uint32_t mesh=rd32(p+4),mat=rd32(mesh+24);
        const uint32_t active=rd32(mat+24+4*(18*slot+pass));
        wr32(bp-24,mat); wr32(bp-32,p);
        wr32(p,active?mat:0);
        c->edi=slot; c->esi=mesh;
        if (!active) {
            wr32(bp-12,rd32(bp-12)+1);
        } else {
            const uint32_t entry=mesh+8+8*slot;
            const uint16_t last=rd16(entry+4);
            wr16(p+24,last);
            wr16(entry+6,rd16(entry+6)+1);
            wr16(entry+4,rd16(bp-4));
            if (last==0xffff) {
                const uint32_t group=mat+8*slot;
                c->edx=rd32(group+4);
                if (!c->edx) {
                    const uint32_t head=bp-60+4*slot;
                    c->edi=rd32(head);
                    wr32(group,c->edi); wr32(head,group);
                }
                wr32(entry,c->edx); wr32(group+4,entry);
            }
            c->esi=entry; c->ebx=rd32(bp-20);
        }
        wr32(bp-4,rd32(bp-4)+1);
    }
    if (p==first) return 0;
    wr32(it+4,p); c->eax=it; c->ecx=p-40;
    return 1;
}

// 628EF7 first pass. Skip only rejected light types. Resume before
// the iterator equality check so a matching light takes the normal path.
static inline int scene_skip_unlit(X86* c) {
    const uint32_t it=c->ebp-12,v=rd32(it),end=rd32(it-12);
    const uint32_t first=rd32(it+4);
    if (!v || rd32(it-16)!=v || first>=end || ((end-first)&3) || end>rd32(v+8)) return 0;
    uint32_t p=first;
    while (p!=end && (rd8(rd32(p)+28)&7)!=3) p+=4;
    if (p==first) return 0;
    wr32(it+4,p);
    c->ecx=it; c->eax=(p==end);
    return 1;
}

// 451D05 -> 404BF5 -> _CIsqrt. Both intermediate vectors and the squared
// length round to guest float before the double-precision square root.
static inline int scene_distance(X86* c) {
    const uint32_t a=c->ecx,b=rd32(c->esp+4);
    const double x=(float)((double)rdf32(a)-rdf32(b));
    const double y=(float)((double)rdf32(a+4)-rdf32(b+4));
    const double z=(float)((double)rdf32(a+8)-rdf32(b+8));
    const float squared=(float)((y*y+x*x)+z*z);
    const float distance=(float)__builtin_sqrt((double)squared);
    wrf32(c->esp+4,distance);
    fpush(c,distance); c->eax=0; c->ecx=c->esp-16; c->esp+=8;
    return 1;
}

// 5A4B70 value stack. Only handle missing/empty entries here. Non-null
// values retain the original type checks, AddRef and virtual callbacks.
static inline int ui_empty_slot(X86* c) {
    const uint32_t obj=c->ecx,dst=rd32(c->esp+4),index=rd32(c->esp+8);
    const uint32_t top=((int32_t)(rd32(obj+136)-rd32(obj+140))>>2)+32u*(rd32(obj+156)-1);
    if (index>top) {
        c->edx=index; wr8(dst,1);
    } else {
        const uint32_t offset=top-index,base=rd32(obj+152);
        const uint32_t block=rd32(base+4*(offset>>5));
        if (rd32(block+4*(offset&31))) return 0;
        c->edx=block; c->ecx=dst;
        wr8(dst,6); wr32(dst+4,0);
    }
    c->eax=dst; c->esp+=12; return 1;
}
static inline int ui_no_listener(X86* c) {
    const uint32_t n=rd32(c->ecx+188);
    if (!n || rd32(rd32(c->ecx+184)+4*(n-1))) return 0;
    c->eax=n; c->ecx=0; c->esp+=12; return 1;
}

// 5A4550 -> 579FA0. Within the normal capacity band the newly
// appended pointer is cleared by resize before the release check.
static inline int ui_push_empty(X86* c) {
    const uint32_t table=c->ecx+184,n=rd32(table+4),capacity=rd32(table+8)&0x3fffffffu;
    if (n>=capacity || n+1<=capacity/2) return 0;
    const uint32_t base=rd32(table),at=base+n*4;
    if (!base || at<base || at-table<12 || table-at<4) return 0;
    wr32(table+4,n+1); wr32(at,0);
    c->edx=c->eax=base; c->ecx=0; c->esp+=4;
    return 1;
}

// 5A69A0. Keep every managed type on the guest path to preserve ownership.
static inline int ui_copy_scalar(X86* c) {
    const uint32_t dst=c->ecx,src=rd32(c->esp+4);
    if (rd8(dst)>=5 || !src) return 0;
    const uint32_t type=rd8(src);
    if (type>=5) return 0;
    const uint32_t target=type<2?0:rd32(0x5a6aa4u+4*(type-2));
    if (type>=2 && target!=0x5a69cf && target!=0x5a69ef && target!=0x5a69fd) return 0;
    wr8(dst,type); c->eax=type-2;
    if (target==0x5a69cf) {
        const uint8_t val=rd8(src+4);
        c->ecx=(dst&0xffffff00u)|val; wr8(dst+4,val);
    } else if (target==0x5a69ef) {
        wrf64(dst+4,rdf64(src+4));
    } else if (target==0x5a69fd) {
        c->edx=rd32(src+4); wr32(dst+4,c->edx);
    }
    c->esp+=8; return 1;
}
