#pragma once
#include "recomp/x86.h"

// Leaf calls only. The caller has already pushed the return PC. On a
// declined shortcut leave the CPU untouched for the original slow path.
static inline int frame_stack_slot(X86* c) {
    const uint32_t obj=c->ecx, count=rd32(obj+108), i=rd32(c->esp+4);
    if (i>=count) return 0;
    c->eax=rd32(obj+104)+16*(count-1-i);
    c->ecx=i; c->esp+=8;
    return 1;
}
static inline int frame_scalar_release(X86* c) {
    const uint32_t type=rd8(c->ecx)-5u;
    if (type<=4) return 0; // Keep refcounts, destructors and callbacks.
    c->eax=type; c->esp+=4;
    return 1;
}
static inline int frame_block_slot(X86* c) {
    const uint32_t top=rd32(c->ecx+32), blocks=rd32(c->ecx+24)+8;
    const uint32_t i=top-rd32(c->esp+4);
    const uint32_t end=rd32(blocks), begin=rd32(blocks+4);
    const uint32_t last=((int32_t)(end-begin)>>4)+32u*(rd32(blocks+20)-1);
    c->eax=0; c->edx=i; c->ecx=blocks;
    if (i<=last) {
        c->ecx=rd32(blocks+16);
        c->eax=c->edx=rd32(c->ecx+4*(i>>5))+16*(i&31);
    }
    c->esp+=8;
    return 1;
}
static inline int frame_list_size(X86* c) {
    const uint32_t base=rd32(c->ecx+4);
    c->edx=base; c->eax=base ? (uint32_t)((int32_t)(rd32(c->ecx+8)-base)>>2) : 0;
    c->esp+=4;
    return 1;
}
static inline int frame_list_item(X86* c) {
    const uint32_t index=rd32(c->esp+4), base=rd32(c->ecx+4);
    if (!base) return 0;
    const uint32_t end=rd32(c->ecx+8);
    if (end<base || index>=(end-base)/4) return 0;
    c->eax=rd32(c->ecx+4)+4*index;
    c->edx=base; c->esp+=8;
    return 1;
}
static inline int frame_copy_four(X86* c) {
    const uint32_t dst=c->ecx,src=rd32(c->esp+4);
    // Preserve the guest's load/store order even for overlapping vectors.
    for (unsigned i=0;i<16;i+=4) wrf32(dst+i,(float)(double)rdf32(src+i));
    c->eax=dst; c->ecx=src; c->esp+=8;
    return 1;
}
static inline int frame_inactive_channel(X86* c) {
    if (rd8(c->ecx+68)) {
        // 10381310 queries eight channels. Keep active channel callbacks
        // and malformed ranges on the lifted path.
        const uint32_t base=rd32(c->ecx+56);
        if (!base) c->eax=0;
        else {
            const uint32_t end=rd32(c->ecx+60);
            if (end<base || end-base>0x7fffffffu || (end-base)%12) return 0;
            const uint32_t count=(end-base)/12, index=rd32(c->esp+4);
            if (index<count) return 0;
            c->ecx=end-base;c->eax=c->edx=count;
        }
    }
    fpush(c,0.0); c->esp+=8;
    return 1;
}

// Checked vector cursors in the four scene queues. Bad or end cursors
// retain the lifted CRT invalid-parameter behavior.
static inline int scene_cursor_init(X86* c) {
    const uint32_t dst=c->ecx,p=rd32(c->esp+4),v=rd32(c->esp+8);
    if (!v || dst-v<12u || v-dst<8u || rd32(v+4)>p || p>rd32(v+8)) return 0;
    wr32(dst,v); wr32(dst+4,p); c->eax=dst;c->esp+=12;
    return 1;
}
static inline int scene_cursor_access(X86* c,int step) {
    const uint32_t it=c->ecx,v=rd32(it);
    if (!v) return 0;
    const uint32_t p=rd32(it+4);
    if (p>=rd32(v+8)) return 0;
    c->ecx=p;
    if (step) { wr32(it+4,rd32(it+4)+4); c->eax=it; }
    else c->eax=rd32(it+4);
    c->esp+=4;
    return 1;
}
static inline int scene_cursor_get(X86* c) {return scene_cursor_access(c,0);}
static inline int scene_cursor_next(X86* c) {return scene_cursor_access(c,1);}
static inline int scene_cursor_equal(X86* c) {
    const uint32_t v=rd32(c->ecx),other=rd32(c->esp+4);
    if (!v || v!=rd32(other)) return 0;
    const uint32_t p=rd32(c->ecx+4);
    c->eax=p==rd32(other+4);c->esp+=8;
    return 1;
}
static inline int scene_flags(X86* c) {
    const uint32_t item=rd32(c->esp+8);
    const uint32_t flags=rd32(rd32(item));
    c->ecx=item;c->eax=rd32(c->esp+4);
    if (flags&0x800) {
        c->edx=rd32(item+12);c->ecx=rd32(item+16);
        wr32(c->eax,c->edx);wr32(c->eax+4,c->ecx);
    } else {
        wr32(c->eax,0);wr32(c->eax+4,0);
    }
    c->esp+=4;return 1;
}
// Four 60-byte records, leaving the word at +12 intact in each.
static inline int scene_reset_four(X86* c) {
    const uint32_t base=c->ecx;
    for (unsigned i=0;i<4;i++) {
        const uint32_t a=base+i*60;
        wr32(a,0);wr32(a+4,0);wr32(a+8,0);
        for(unsigned j=16;j<32;j+=4)wr32(a+j,0);
        wrf32(a+32,rdf32(0x66EAB8u));
        wr32(a+36,0x3f800000);wr32(a+40,0);wr32(a+44,0);
        wr32(a+48,0);wr32(a+52,0x3f800000);wr32(a+56,0);
    }
    c->eax=base;c->ecx=base+180;c->esp+=4;
    return 1;
}
// Client sparse pointer iteration. Keep every published cursor advance.
static inline int client_begin(X86* c) {
    const uint32_t it=c->ecx,end=rd32(c->esp+8);
    uint32_t p=rd32(c->esp+4);
    wr32(it,p);wr32(it+4,end);
    if (p<end) {
        p=rd32(it);
        while(!rd32(p)) { p+=4;wr32(it,p);if (p>=end) break; }
    }
    c->eax=it;c->ecx=p;c->edx=end;c->esp+=12;return 1;
}
static inline int client_next(X86* c) {
    const uint32_t it=c->ecx;
    wr32(it,rd32(it)+4);
    uint32_t p=rd32(it);
    while(p<rd32(it+4) && !rd32(p)) { p+=4;c->edx=p;wr32(it,p); }
    c->eax=it;c->ecx=p;c->esp+=4;return 1;
}
static inline int ui_value_compare(X86* c) {
    const uint32_t arg=rd32(c->esp+4);
    if (!arg) c->eax=rd32(c->ecx)!=0;
    else {
        c->ecx=rd32(c->ecx);c->edx=c->ecx!=rd32(arg);
        c->eax=(arg&0xffffff00u)|c->edx;
    }
    c->esp+=8;return 1;
}
static inline int ui_null_value(X86* c) {
    if(rd32(c->esp+4)) return 0;
    wr8(c->ecx,6);wr32(c->ecx+4,0);
    c->eax=c->ecx;c->esp+=8;return 1;
}

// 62456B: resize by one only when the 40-byte queue has spare capacity.
// Preserve the lifted resize argument (including the unused bytes) from
// 624555's guest stack frame, not host stack memory. The original handles
// reallocation. 622E1A leaves the division remainder in EDX.
static inline int scene_append_record(X86* c) {
    const uint32_t q=c->ecx,base=rd32(q+4),end=rd32(q+8),limit=rd32(q+12);
    if (!base || end<base || limit<end || limit-end<40 || limit-base>0x7fffffffu ||
        (end-base)%40 || (limit-end)%40 || c->esp<64 || !c->fs_base) return 0;
    const uint32_t src=c->esp-64;
    if (end-src<64u || src-end<40u || end-q<16u || q-end<40u) return 0;
    if ((rd32(src+28)&0x7f800000u)==0x7f800000u) return 0;
    for(unsigned i=0;i<40;i+=4) wr32(end+i,rd32(src+i));
    wr32(q+8,end+40);
    c->eax=end;c->ecx=40;c->edx=0;c->esp+=4;
    return 1;
}
// 628EA2 -> 40B644 -> 40B385 -> 40AE04 -> 628204.
// The original temporarily links an SEH record and restores the chain.
static inline int scene_append_pair(X86* c) {
    const uint32_t q=c->ecx,base=rd32(q+4),end=rd32(q+8),limit=rd32(q+12);
    if (!base || end<base || limit<end || limit-end<8 || limit-base>0x7fffffffu ||
        ((end-base)|(limit-end))%8 || !c->fs_base) return 0;
    const uint32_t src=rd32(c->esp+4);
    if (!src || end-q<16u || q-end<8u) return 0;
    c->edx=rd32(src);wr32(end,c->edx);wr32(end+4,rd32(src+4));
    c->ecx=rd32(c->fs_base);c->eax=end+8;wr32(q+8,end+8);
    c->esp+=8;return 1;
}
static inline int scene_records_size(X86* c) {
    const uint32_t base=rd32(c->ecx+4);
    if(!base) { c->eax=0; c->edx=0; }
    else {
        const int32_t bytes=(int32_t)(rd32(c->ecx+8)-base);
        c->ecx=40;c->eax=bytes/40;c->edx=bytes%40;
    }
    c->esp+=4;return 1;
}
static inline int scene_color(X86* c,int tint) {
    const uint32_t sp=c->esp,out=rd32(sp+4),src=rd32(sp+8);
    const double k=rdf64(0x6736A8u), amount=rdf32(sp+12);
    const float scale=(float)(tint ? (amount*k)*k : amount*k);
    const uint32_t x=rd8(src+6),y=rd8(src+5),z=rd8(src+4);
    const uint32_t a=tint ? rd8(src+255) : 1;
    const uint32_t b=tint ? rd8(src+256) : 1;
    const uint32_t d=tint ? rd8(src+257) : 1;
    wrf32(sp+8,scale);
    wrf32(out,(float)((double)(x*a)*scale));
    wrf32(out+4,(float)((double)(y*b)*scale));
    wrf32(out+8,(float)((double)(z*d)*scale));
    c->eax=out;c->ecx=y;c->esp+=4;return 1;
}
static inline int scene_light_color(X86* c){return scene_color(c,0);}
static inline int scene_tinted_color(X86* c){return scene_color(c,1);}
static inline int scene_cursor_next_pair(X86* c) {
    const uint32_t it=c->ecx,v=rd32(it);
    if (!v) return 0;
    const uint32_t p=rd32(it+4);
    if(p>=rd32(v+8)) return 0;
    c->ecx=p;wr32(it+4,rd32(it+4)+8);c->eax=it;c->esp+=4;
    return 1;
}

// 10381310 visits both lists in order. Only elide the callback prologues
// whose complete bodies are inactive. Live callbacks may mutate later slots.
static inline int client_idle_handle(X86* c) {
    if (rd32(c->ecx+0x30)) return 0;
    c->eax=0; c->esp+=4; return 1;
}
static inline int client_idle_effect(X86* c) {
    if (rd8(c->ecx+0x45) || rd8(c->ecx+0x46)) return 0;
    c->esp+=4; return 1;
}

static inline int scene_material_slot(X86* c) {
    const uint32_t index=18u*rd32(c->esp+4)+rd32(c->esp+8);
    c->eax=rd32(c->ecx+24+4*index) ? c->ecx : 0;
    c->esp+=12; return 1;
}

// 62B894: fuse the checked get/advance/equality sequence across runs
// rejected by each pass. Stop before any submission, which can change
// the queue. Re-enter the lifted compare with the last advance's state.
static inline int scene_skip_filtered(X86* c,unsigned pass,uint32_t pc) {
    const uint32_t it=c->ebp-8, v=rd32(it);
    if (!v || v!=rd32(it-8)) return 0;
    const uint32_t first=rd32(it+4), end=rd32(it-4);
    if (first>=end || ((end-first)&3) || end>rd32(v+8)) return 0;
    uint32_t p=first;
    for (;p!=end;p+=4) {
        const uint32_t item=rd32(p);
        if (pass==0 ? !rd8(item+31) : pass==1 ? (rd8(item+4)&4) : !(rd8(item+27)&16)) break;
        if (pass==1) c->edi=item;
    }
    if (p==first) return 0;
    wr32(it+4,p);
    wr32(c->esp-4,pc);
    c->eax=it; c->ecx=p-4;
    return 1;
}
