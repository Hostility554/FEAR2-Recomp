#pragma once
#include "funcs.h"
// Restrict to the save writer. Loading still uses the original verifier.
int fear2_save_checksum(X86* c);
static inline void checksum_save_or_original(X86* c) {
    if (rd32(c->esp)==0x439249u && fear2_save_checksum(c)) return;
    f_0060AC94(c);
}
#define f_0060AC94 checksum_save_or_original

// The bit writer flushes one complete word at this site. All transitions
// between backing nodes are handled by the original allocator.
int fear2_stream_word(X86* c);
static inline void stream_word_or_original(X86* c) {
    if (rd32(c->esp)==0x438D37u && fear2_stream_word(c)) return;
    f_00409B4B(c);
}
#define f_00409B4B stream_word_or_original
