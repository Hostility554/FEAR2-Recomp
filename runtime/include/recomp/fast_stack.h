#pragma once
#include "recomp/x86.h"
#include "recomp/performance_mode.h"

// Only immediate offsets into a thread's guest stack. Keep the same guest
// memory (address-taken locals and calls must still see the bytes).
#define STACK_ACCESS(B,T) \
static inline T local_rd##B(uint32_t a) { T v; memcpy(&v,RECOMP_MEM(a),sizeof v); return v; } \
static inline void local_wr##B(uint32_t a,T v) { memcpy(RECOMP_MEM(a),&v,sizeof v); }
STACK_ACCESS(8,uint8_t)
STACK_ACCESS(16,uint16_t)
STACK_ACCESS(32,uint32_t)
STACK_ACCESS(64,uint64_t)
STACK_ACCESS(128,XMM)
STACK_ACCESS(f32,float)
STACK_ACCESS(f64,double)
#undef STACK_ACCESS
static inline void local_push32(X86* c,uint32_t v) {
    c->esp-=4;
    local_wr32(c->esp,v);
}
static inline uint32_t local_pop32(X86* c) {
    uint32_t v=local_rd32(c->esp);
    c->esp+=4;
    return v;
}
typedef float frame_v4f __attribute__((vector_size(16)));
static inline __attribute__((always_inline)) void frame_store_push(uint32_t* sp,uint32_t value) {
    *sp-=4;
    local_wr32(*sp,value);
}
static inline __attribute__((always_inline)) uint32_t frame_load_pop(uint32_t* sp) {
    uint32_t value=local_rd32(*sp);
    *sp+=4;
    return value;
}
// 006278E1 rejects quality 3 (off) and light.minQuality > quality.
// Restrict only the renderer's temporary argument, never scene data.
static inline uint32_t fear2_light_quality(uint32_t quality,uint32_t light) {
    if (fear2_perf_mode()!=2 || (quality!=1 && quality!=2)) return quality;
    unsigned tag=rd8(light+0x102);
    __atomic_fetch_add(&fear2_light_tests,1u,__ATOMIC_RELAXED);
    if (tag && tag<=quality)
        __atomic_fetch_add(&fear2_light_filtered,1u,__ATOMIC_RELAXED);
    return 0;
}
