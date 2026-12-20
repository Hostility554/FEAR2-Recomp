#pragma once
#include "funcs.h"
// Only the server translation unit containing the checkpoint sequence.
// Identify the two virtual methods between header and first payload write.
void fear2_checkpoint_call(X86* c, uint32_t target, uint32_t caller);
static inline void checkpoint_dispatch(X86* c, uint32_t target) {
    const uint32_t caller=rd32(c->esp);
    if (__builtin_expect(caller==0x106EACFDu || caller==0x106EAD1Du,0))
        fear2_checkpoint_call(c,target,caller);
    else
        recomp_call(c,target);
}
#define recomp_call checkpoint_dispatch
