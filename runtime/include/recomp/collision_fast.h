#pragma once
#include "recomp/x86.h"
int fear2_native_collision(void);

// Keep each original float store and the order of the x87 double operations.
// The guest consumes the low result byte, status word and the two stack slots.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC push_options
#pragma GCC optimize ("fp-contract=off")
#endif
// 4A7B90: signed maximum workspace request, in reverse island order.
// Keep the guest's 32-bit wrap and final scratch registers.
static inline void island_workspace(X86* c) {
    uint32_t i=rd32(c->ecx+44)-1, best=0;
    if ((int32_t)i>=0) {
        const uint32_t table=rd32(c->ecx+40);
        do {
            const uint32_t obj=rd32(table+4*i);
            const uint32_t blocks=rd32(obj+76);
            const uint32_t items=rd32(obj+20);
            const uint32_t base=rd32(obj+12);
            c->ecx=base+4*(items+32*blocks)+168;
            if ((int32_t)c->ecx>(int32_t)best) best=c->ecx;
        } while ((int32_t)--i>=0);
    }
    c->edx=i; c->eax=best; c->esp+=4;
}

// 405C5C: compare only until the first mismatch. Preserve x87 status,
// including the unordered case which the guest parity branch rejects.
static inline void same_position(X86* c) {
    c->edx=rd32(c->esp+4);
    c->eax=1;
    for (unsigned off=0;off<12;off+=4) {
        const double b=rdf32(c->edx+off);
        const double a=rdf32(c->ecx+off);
        fcom_sw(c,a,b);
        if (a!=b) { c->eax=0; break; }
    }
    c->esp+=8;
}

// 41D89C: prepare the exact double vectors and arguments for 41D5CE.
// Leave degenerate rays and non-finite inputs to the original sqrt path.
static inline int prepare_bsp_ray(X86* c) {
    const uint32_t bp=c->ebp, a=rd32(bp+12), b=rd32(bp+16);
    double start[3],end[3],d[3];
    for (unsigned i=0;i<3;++i) start[i]=rdf32(a+4*i);
    for (unsigned i=0;i<3;++i) {
        end[i]=rdf32(b+4*i);
        d[i]=end[i]-start[i];
    }
    const double len2=(d[1]*d[1]+d[0]*d[0])+d[2]*d[2];
    if (!(len2>0) || !isfinite(len2)) return 0;
    const double scale=1.0/sqrt(len2);
    const uint32_t unit=bp-96, delta=bp-72, args=unit-52;
    for (unsigned i=0;i<3;++i) {
        wrf64(bp-48+8*i,start[i]); wrf64(bp-24+8*i,end[i]);
        wrf64(delta+8*i,d[i]); wrf64(unit+8*i,d[i]*scale);
        wrf64(args+8*i,start[i]); wrf64(args+24+8*i,end[i]);
    }
    wr32(unit-4,unit);
    wr32(args-4,rd32(bp+20)); wr32(args-8,rd32(bp+8));
    c->eax=args; c->ecx=delta; c->esp=args-8;
    return 1;
}

static int object_ray_test(X86* c) {
    const uint32_t sp=c->esp, ray=rd32(sp+4), obj=rd32(sp+8);
    const double x=rdf32(obj+20), y=rdf32(obj+24), z=rdf32(obj+28);
    const double dx=rdf32(ray), dy=rdf32(ray+4), dz=rdf32(ray+8);
    const float dot=(float)((y*dy+x*dx)+z*dz);
    const double t=(float)((double)dot-rdf32(ray+16));
    const double r=rdf32(obj+96);
    const double end=(float)((double)rdf32(ray+12)+r);
    if (!isfinite(t) || !isfinite(r) || !isfinite(end)) return 0;
    const int behind=-r>t;
    if (behind || end<t) {
        fpush(c,t);
        fcom_sw(c,behind ? -r : end,t);
        c->eax=((obj+20)&0xffff0000u) | (fstsw(c)&0xff00u);
        fpop(c);
        c->ecx=ray;
    } else {
        const uint32_t origin=rd32(ray+24);
        const double a=(float)((double)rdf32(origin)+(float)(dx*t));
        const double b=(float)((double)rdf32(origin+4)+(float)(dy*t));
        const double d=(float)((double)rdf32(origin+8)+(float)(dz*t));
        const double u=(float)(a-x), v=(float)(b-y), w=(float)(d-z);
        const double square=(float)((v*v+u*u)+w*w);
        if (!isfinite(square)) return 0;
        fcom_sw(c,r*r,square);
        c->eax=r*r>square;
        c->ecx=sp-40;
    }
    wrf32(sp+4,(float)(behind?t:end));
    wrf32(sp+8,(float)r);
    c->esp=sp+4;
    return 1;
}

// 41D5DD: follow consecutive interior planes when both endpoints are
// strictly on one side. The guest still processes terminal flags, splits,
// callbacks and on-plane cases, including the original direction bias.
static int advance_ray_nodes(X86* c) {
    const uint32_t p=c->ebp;
    const double ax=rdf64(p+16), ay=rdf64(p+24), az=rdf64(p+32);
    const double bx=rdf64(p+40), by=rdf64(p+48), bz=rdf64(p+56);
    const double front=rdf64(0x66E4E0), back=rdf64(0x671F50);
    uint32_t node=c->esi;
    for (;;) {
        const uint32_t plane=rd32(node), normal=rd32(plane+28);
        const double x=rdf32(normal),y=rdf32(normal+4),z=rdf32(normal+8);
        const double distance=rdf32(plane+24);
        const double a=((ay*y+ax*x)+az*z)-distance;
        const double b=((by*y+bx*x)+bz*z)-distance;
        const uint32_t links=rd32(node+4);
        if (a>front && b>front) {
            if (links&0x20000000u) {
                c->esi=node; fcom_sw(c,a,front); return 1;
            }
            if (!(links&0x1ffffffu)) break;
            node+=(links&0x1ffffffu)*8;
        } else if (a<back && b<back) {
            if (links&0x40000000u) {
                c->esi=node; c->ecx=plane; fcom_sw(c,a,back); return -1;
            }
            node+=8;
        } else break;
    }
    c->esi=node;
    return 0;
}

// 41D478 rejects a candidate polygon outside its bounding sphere.
// Only shortcut definite misses. The original edge loop handles contacts.
static int polygon_miss(X86* c) {
    const uint32_t sp=c->esp, poly=rd32(sp+4), point=rd32(sp+8);
    const double x=(double)rdf32(poly+8)-rdf64(point);
    const double y=(double)rdf32(poly+12)-rdf64(point+8);
    const double z=(double)rdf32(poly+16)-rdf64(point+16);
    const double dist=(x*x+y*y)+z*z;
    const double r=rdf32(poly+20), limit=(float)(r*r);
    if (!(limit<dist) || !isfinite(dist)) return 0;
    wrf32(sp+4,(float)limit);
    fcom_sw(c,limit,dist);
    c->eax=(point&0xffff0000u)|(fstsw(c)&0xff00u);
    c->ecx=sp-84;
    c->esp=sp+4;
    return 1;
}
// 445D5B rejects touching faces and preserves the final x87 comparison.
static void bounds_overlap(X86* c) {
    const uint32_t a=c->ecx,b=rd32(c->esp+4);
    int hit=1;
    c->edx=b;
    for(unsigned j=0;j<6;j++){
        unsigned off=(j%3)*4;
        double x=rdf32(b+off+(j<3?12:0)),y=rdf32(a+off+(j<3?0:12));
        fcom_sw(c,x,y);
        if(j<3 ? x<=y : x>=y){hit=0;break;}
    }
    SET_LO16(c->eax,(fstsw(c)&0xff00u)|hit);
    c->esp+=8;
}

// 445E23 rounds the running distance after each dimension.
static void sphere_box(X86* c) {
    const uint32_t box=rd32(c->esp+4),s=rd32(c->esp+8);
    const double r=rdf32(s+12),limit=(float)(r*r);
    wrf32(c->esp+8,(float)limit);
    double sum=0;
    int hit=1;
    c->ecx=s;
    for(unsigned j=0;j<12;j+=4) {
        c->edx=box+j;
        const double x=rdf32(s+j),lo=rdf32(box+j),hi=rdf32(box+j+12);
        const double bound=lo>x?lo:hi;
        fcom_sw(c,bound,x);
        if(lo>x || hi<x) {
            const double d=(float)(x-bound);
            sum=(float)(d*d+sum);
            fcom_sw(c,limit,sum);
            if(limit<sum){hit=0;break;}
        }
        c->ecx+=4;
    }
    SET_LO16(c->eax,(fstsw(c)&0xff00u)|hit);
    c->esp+=4;
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC pop_options
#endif
