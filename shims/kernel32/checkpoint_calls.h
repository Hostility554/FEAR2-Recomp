#pragma once
#include "funcs.h"
// 4192F0 advances this by 8 and tail-calls 438CE5. A declined
// shortcut restores the input and uses the original dispatch.
int fear2_server_bits(X86*);
// Identify the two virtual methods between header and first payload write.
void fear2_checkpoint_call(X86* c, uint32_t target, uint32_t caller);
static inline void checkpoint_dispatch(X86* c, uint32_t target) {
    if (__builtin_expect(target==0x4192F0u,0)) {
        const uint32_t original=c->ecx;
        c->ecx+=8;
        if (fear2_server_bits(c)) return;
        c->ecx=original;
    }
#ifdef FEAR2_CHECKPOINT_SEQUENCE
    const uint32_t caller=rd32(c->esp);
    if (__builtin_expect(caller==0x106EB820u || caller==0x106EACFDu || caller==0x106EAD1Du,0))
        fear2_checkpoint_call(c,target,caller);
    else
#endif
        recomp_call(c,target);
}
#define recomp_call checkpoint_dispatch

#ifdef FEAR2_SAVE_COMPONENTS
// Save message 8 at 1070EE20 routes through 1070E970 and 10661B20.
// Time its five nonempty component calls without logging during the save.
void fear2_save_component(X86*,unsigned,void (*)(X86*));
#define f_10637510(c) fear2_save_component(c,0,f_10637510)
#define f_10792EB0(c) fear2_save_component(c,1,f_10792EB0)
#define f_106868C0(c) fear2_save_component(c,2,f_106868C0)
#define f_106E0AD0(c) fear2_save_component(c,3,f_106E0AD0)
#define f_10723450(c) fear2_save_component(c,4,f_10723450)
#endif
