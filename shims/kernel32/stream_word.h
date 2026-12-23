#pragma once
#include "recomp/checkpoint_span.h"
// 00409B4B -> 0040996F, called with one 32-bit word. The caller owns
// the same recursive mutex as the guest critical section throughout.
// Return false before modifying anything if a node must be allocated.
inline bool append_raw_word(uint32_t stream, uint32_t word) {
    if (!rd32(stream)) return false;
    const uint32_t node=rd32(stream+4);
    if (!rt::checkpoint_span(node,252)) return false;
    const uint32_t used=rd32(node+4);
    if (used>=60) return false; // word 61 also links the next node
    wr32(stream+12,rd32(stream+12)+32);
    wr32(node+8+4*used,word);
    wr32(node+4,used+1);
    return true;
}
inline bool append_stream_word(X86* c) {
    const uint32_t word=rd32(c->esp+4);
    if (!append_raw_word(c->ecx,word)) return false;
    c->ecx=word;
    c->eax=1;
    c->esp+=12;
    return true;
}
