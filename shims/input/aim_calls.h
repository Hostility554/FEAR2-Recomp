// Force-included only for the Switch GameClient character, camera and fire translation
// units. Direct lifted calls bypass the runtime's indirect dispatch hooks.
#pragma once
#include "funcs.h"
void fear2_pad_camera(X86* c, uint32_t manager);
void fear2_pad_shot_event(unsigned event, uint32_t value);
void fear2_pad_register(X86* c);

// The PC build shares this ret 8 stub with unrelated methods. Only replace
// the call following the character's hostile-to-local-player check.
static inline void pad_register_target(X86* c) {
    if (rd32(c->esp) == 0x1033671Au) fear2_pad_register(c);
    f_104116F0(c);
}

static inline void pad_update_view(X86* c) {
    const uint32_t caller = rd32(c->esp), manager = c->ecx, camera = rd32(c->esp+4);
    f_103ABE90(c);
    if (caller == 0x103CA143u && camera) fear2_pad_camera(c, manager);
}
static inline void pad_choose_target(X86* c) {
    const uint32_t caller = rd32(c->esp);
    f_103AD580(c);
    if (caller == 0x1042CE64u) fear2_pad_shot_event(0, c->eax);
}
static inline void pad_blend_shot(X86* c) {
    const uint32_t caller = rd32(c->esp);
    f_10472D40(c);
    if (caller == 0x1042CFACu) fear2_pad_shot_event(1, (uint32_t)(100.0 * ST(0) + 0.5));
}
#define f_103ABE90 pad_update_view
#define f_103AD580 pad_choose_target
#define f_10472D40 pad_blend_shot
#define f_104116F0 pad_register_target
