#pragma once
#include "funcs.h"
// Limit to measured translation units. Keep the ordered guest accessors
// and the same stack updates as push32/pop32 in x86.h.
static inline __attribute__((always_inline)) void frame_push(X86* c,uint32_t v) {
    c->esp-=4;
    wr32(c->esp,v);
}
static inline __attribute__((always_inline)) uint32_t frame_pop(X86* c) {
    const uint32_t v=rd32(c->esp);
    c->esp+=4;
    return v;
}
#define push32 frame_push
#define pop32 frame_pop

#ifdef FEAR2_PHYSICS_INLINE
// The first query takes the full shim, which checks the trace setting
// after env.txt has been loaded. Preserve LastError and stdcall cleanup.
extern unsigned char fear2_tls_direct;
static inline __attribute__((always_inline)) void physics_tls(X86* c) {
    const uint32_t i=rd32(c->esp+4);
    if (__builtin_expect(i>=64 || !c->fs_base ||
                         !__atomic_load_n(&fear2_tls_direct,__ATOMIC_RELAXED),0)) {
        imp_kernel32_TlsGetValue(c);
        return;
    }
    wr32(c->fs_base+0x34,0);
    c->eax=rd32(c->fs_base+0xE10+4*i);
    c->esp+=8;
}
#define imp_kernel32_TlsGetValue physics_tls
#endif
