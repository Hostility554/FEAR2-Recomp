#pragma once
#include "recomp/x86.h"

// Four-lane contact transforms. Access guest memory through the ordered
// accessors and keep all live SSE results for the following lifted block.
typedef float Contact4 __attribute__((vector_size(16)));
static inline Contact4 contact_load(uint32_t addr) {
    XMM v=rd128(addr);
    Contact4 out; memcpy(&out,&v,16); return out;
}
static inline XMM contact_xmm(Contact4 v) {
    XMM out; memcpy(&out,&v,16); return out;
}
static inline Contact4 contact_product(Contact4 a, Contact4 b) {
    // Round each SSE product before add/sub even on FMA-capable targets.
    Contact4 p=a*b;
#if defined(__aarch64__)
    __asm__("" : "+w"(p));
#endif
    return p;
}

// 42CD00. Quaternion product, including the guest's exact reduction order.
static inline Contact4 contact_quat(Contact4 a, Contact4 b, X86* c) {
    const Contact4 byzx=__builtin_shufflevector(b,b,1,2,0,3);
    const Contact4 cross=contact_product(__builtin_shufflevector(a,a,1,2,0,3),
                                        __builtin_shufflevector(b,b,2,0,1,3))-
                         contact_product(__builtin_shufflevector(a,a,2,0,1,3),byzx);
    const Contact4 xyz=contact_product(__builtin_shufflevector(b,b,3,3,3,3),a)+
        (contact_product(__builtin_shufflevector(a,a,3,3,3,3),b)+cross);
    const Contact4 ab=contact_product(a,b);
    const float sum=ab[2]+(ab[1]+ab[0]);
    const Contact4 dot={sum,sum,sum,sum}, delta=ab-dot;
    const Contact4 result=__builtin_shufflevector(xyz,delta,0,1,2,7);
    if (c) {
        c->xmm[0]=contact_xmm(delta);
        c->xmm[1]=contact_xmm(__builtin_shufflevector(xyz,delta,2,6,3,7));
        c->xmm[2]=contact_xmm(dot);
        c->xmm[3]=contact_xmm(result);
        c->xmm[4]=contact_xmm(byzx);
    }
    return result;
}
static inline int contact_rotation(X86* c) {
    const Contact4 b=contact_load(rd32(c->esp+8));
    c->eax=rd32(c->esp+4);
    contact_quat(contact_load(c->eax),b,c);
    wr128(c->ecx,c->xmm[3]);
    c->esp+=12;
    return 1;
}

// 655450. The backwards walk and final translation load permit in-place use.
static inline void contact_matrix(uint32_t left,uint32_t right,uint32_t dst,X86* c) {
    const Contact4 x=contact_load(left),y=contact_load(left+16),z=contact_load(left+32);
    Contact4 last,tail;
    for (int i=48;i>=0;i-=16) {
        const Contact4 row=contact_load(right+i);
        tail=contact_product(__builtin_shufflevector(row,row,2,2,2,2),z);
        last=(contact_product(__builtin_shufflevector(row,row,0,0,0,0),x)+
              contact_product(__builtin_shufflevector(row,row,1,1,1,1),y))+tail;
        wr128(dst+i,contact_xmm(last));
    }
    const Contact4 offset=contact_load(left+48),translated=contact_load(dst+48);
    wr128(dst+48,contact_xmm(offset+translated));
    if (!c) return;
    c->xmm[0]=contact_xmm(offset+translated); c->xmm[1]=contact_xmm(translated);
    c->xmm[2]=contact_xmm(y); c->xmm[3]=contact_xmm(z);
    c->xmm[4]=contact_xmm(last); c->xmm[5]=contact_xmm(tail);
}
static inline int contact_transform(X86* c) {
    const uint32_t right=rd32(c->esp+8);
    contact_matrix(rd32(c->esp+4),right,c->ecx,c);
    c->edx=0xffffffffu; c->eax=right-16;
    c->esp+=12;
    return 1;
}

// 4FDA42..4FDB62. Only the last SIMD register values escape to the
// collision callback. Keep the original TLS markers and callback outside.
static inline int contact_prepare(X86* c) {
    const uint32_t p=c->esp,bp=c->ebp,obj=rd32(bp+8),shape=rd32(obj),m=shape+48;
    wr32(p+24,shape);
    contact_matrix(rd32(obj+8),m,p+48,NULL);
    const uint32_t tr=rd32(obj+8);
    wr128(p+112,rd128(tr+64));
    wr128(p+128,rd128(tr+80));
    const Contact4 b=contact_load(shape+32);
    wr128(p+144,contact_xmm(contact_quat(contact_load(tr+96),b,NULL)));
    wr128(p+160,contact_xmm(contact_quat(contact_load(tr+112),b,NULL)));

    const Contact4 d=contact_load(tr+128)-contact_load(m+48);
    const Contact4 x=contact_load(m),y=contact_load(m+16),z=contact_load(m+32);
    const Contact4 col0={x[0],y[0],z[0],z[1]},col1={x[1],y[1],z[1],z[3]};
    const Contact4 col2={x[2],y[2],z[2],z[3]};
    const Contact4 px=contact_product(__builtin_shufflevector(d,d,0,0,0,0),col0);
    const Contact4 py=contact_product(__builtin_shufflevector(d,d,1,1,1,1),col1);
    const Contact4 pz=contact_product(col2,__builtin_shufflevector(d,d,2,2,2,2));
    c->xmm[1]=contact_xmm(px); c->xmm[2]=contact_xmm((py+px)+pz);
    c->xmm[3]=contact_xmm(pz); c->xmm[4]=contact_xmm(col0); c->xmm[5]=contact_xmm(z);
    wr128(p+176,c->xmm[2]);
    wr128(p+192,rd128(tr+144));
    c->xmm[0]=(XMM){.u={rd32(tr+160),0,0,0}};
    wr32(p+36,p+48); wr32(p+208,c->xmm[0].u[0]); wr32(p+40,obj);
    const uint32_t info=rd32(shape+20);
    c->ecx=rd32(rd32(p+44)+12);
    push32(c,rd32(bp+20)); push32(c,rd32(bp+16));
    wr32(p+28,info);
    push32(c,rd32(bp+12)); wr32(p+32,0);
    c->edx=rd32(rd32(c->ecx)+24);
    c->eax=p+28; c->ebx=obj; c->edi=m; c->esi=tr;
    push32(c,c->eax);
    return 1;
}

// 4FE3C4. The caller has already checked that the contact list is nonempty.
static inline int contact_adjust(X86* c) {
    do {
        const uint32_t p=c->edi;
        const Contact4 v=contact_load(p+16);
        const Contact4 delta=contact_product(__builtin_shufflevector(v,v,3,3,3,3),v);
        c->xmm[2]=contact_xmm(delta+contact_load(p));
        wr128(p,c->xmm[2]);
        c->xmm[1]=rd128(0x673E60u);
        c->xmm[0]=contact_xmm(v);
        for(unsigned i=0;i<4;i++) c->xmm[0].u[i]^=c->xmm[1].u[i];
        wr128(p+16,c->xmm[0]);
        c->edi+=48;
    } while(c->edi<rd32(c->esi));
    return 1;
}

// 655500 (both contact solvers). Preserve the lifted transpose shuffles,
// including their otherwise unused fourth lanes. Re-read after in-place writes.
typedef struct { Contact4 x,y,z; } ContactAxes;
static inline ContactAxes contact_axes(uint32_t a) {
    const Contact4 x=contact_load(a),y=contact_load(a+16),z=contact_load(a+32);
    return (ContactAxes){{x[0],y[0],z[0],z[1]}, {x[1],y[1],z[1],z[3]},
                         {x[2],y[2],z[2],z[3]}};
}
static inline int contact_relative(X86* c) {
    const uint32_t a=rd32(c->esp+4),b=rd32(c->esp+8),out=c->ecx;
    const ContactAxes axes=contact_axes(a);
    for (unsigned i=0;i<48;i+=16) {
        const Contact4 v=contact_load(b+i);
        const Contact4 x=contact_product(__builtin_shufflevector(v,v,0,0,0,0),axes.x);
        const Contact4 y=contact_product(__builtin_shufflevector(v,v,1,1,1,1),axes.y);
        const Contact4 z=contact_product(__builtin_shufflevector(v,v,2,2,2,2),axes.z);
        wr128(out+i,contact_xmm((y+x)+z));
    }
    const Contact4 d=contact_load(b+48)-contact_load(a+48);
    const ContactAxes end=contact_axes(a);
    const Contact4 zz=__builtin_shufflevector(d,d,2,2,2,2);
    const Contact4 px=contact_product(__builtin_shufflevector(d,d,0,0,0,0),end.x);
    const Contact4 py=contact_product(__builtin_shufflevector(d,d,1,1,1,1),end.y);
    const Contact4 pz=contact_product(end.z,zz);
    c->xmm[0]=contact_xmm(zz); c->xmm[1]=contact_xmm(px);
    c->xmm[2]=contact_xmm((py+px)+pz); c->xmm[3]=contact_xmm(pz);
    c->xmm[4]=contact_xmm(end.x); c->xmm[5]=rd128(a+32);
    wr128(out+48,c->xmm[2]);
    c->eax=out+48; c->edx=a; c->esp+=12;
    return 1;
}

// 6553F0 -> 654AA0. The scalar guest transpose needs its original load
// order for aliases. Leave that uncommon case to the guest.
static inline int contact_inverse(X86* c) {
    const uint32_t a=rd32(c->esp+4),out=c->ecx;
    if (a-out<64 || out-a<64) return 0;
    ContactAxes axes=contact_axes(a);
    axes.x[3]=axes.y[3]=axes.z[3]=0;
    wr128(out,contact_xmm(axes.x)); wr128(out+16,contact_xmm(axes.y));
    wr128(out+32,contact_xmm(axes.z));
    XMM d=rd128(a+48),mask=rd128(0x673E80u);
    for(unsigned i=0;i<4;i++) d.u[i]^=mask.u[i];
    Contact4 v; memcpy(&v,&d,16);
    const Contact4 x=contact_product(__builtin_shufflevector(v,v,0,0,0,0),axes.x);
    const Contact4 y=contact_product(__builtin_shufflevector(v,v,1,1,1,1),axes.y);
    const Contact4 z=contact_product(__builtin_shufflevector(v,v,2,2,2,2),axes.z);
    c->xmm[0]=contact_xmm(axes.z); c->xmm[1]=contact_xmm((y+x)+z);
    c->xmm[2]=contact_xmm(z); c->xmm[3]=contact_xmm(axes.x);
    wr128(out+48,c->xmm[1]); c->eax=a; c->esp+=8;
    return 1;
}

// 50271F..5027A8. Keep x87 products in double until each guest float
// store. Only the following comparison decides whether to skip the solver.
static inline int contact_motion(X86* c) {
    const uint32_t a=rd32(rd32(c->ebp+8)+8),b=rd32(rd32(c->ebp+12)+8);
    const double scale=rdf32(c->edi+88);
    const float sa=(float)(scale*rdf32(a+92)),sb=(float)(scale*rdf32(b+92));
    const Contact4 va=contact_load(a+64),wa=contact_load(a+80),vb=contact_load(b+64);
    const Contact4 x=contact_product(va-wa,(Contact4){sa,sa,sa,sa});
    const Contact4 y=contact_product(contact_load(b+80)-vb,(Contact4){sb,sb,sb,sb});
    c->xmm[0]=contact_xmm(y); c->xmm[1]=contact_xmm((Contact4){sb,sb,sb,sb});
    c->xmm[2]=contact_xmm(vb); c->xmm[3]=contact_xmm(x+y);
    wrf32(c->esp+24,sa); wrf32(c->esp+28,sb);
    wr128(c->esp+32,c->xmm[3]);
    const double left=((double)rdf32(a+156)*sa)*rdf32(a+160);
    const double right=((double)rdf32(b+156)*sb)*rdf32(b+160);
    wrf32(c->esp+44,(float)(left+right));
    c->ecx=a; c->eax=b;
    return 1;
}
