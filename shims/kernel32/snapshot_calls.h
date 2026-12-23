#pragma once
#include "recomp/frame_inline.h"
int fear2_snapshot_bits(X86*);
static inline void pack_snapshot_bits(X86* c) {
    if (!fear2_snapshot_bits(c)) f_00438CE5(c);
}
#define f_00438CE5 pack_snapshot_bits

#ifdef FEAR2_SNAPSHOT_OBJECTS
int fear2_snapshot_write(X86*);
int fear2_snapshot_vector(X86*);
static inline void save_vector(X86* c) {
    if (!fear2_snapshot_vector(c)) f_00404D72(c);
}
#define f_00404D72 save_vector
int fear2_snapshot_prefix(X86*);
int fear2_private_message(X86*);
static inline void read_snapshot(X86* c) {
    const uint32_t caller=rd32(c->esp);
    if ((caller==0x41966Au || caller==0x41AF0Du) && fear2_snapshot_prefix(c)) return;
    f_00438B3F(c);
}
static inline void snapshot_call(X86* c,uint32_t target) {
    if (target==0x4384CFu && fear2_snapshot_write(c)) return;
    recomp_call(c,target);
}
#define f_00438B3F read_snapshot
#define recomp_call snapshot_call
#endif
