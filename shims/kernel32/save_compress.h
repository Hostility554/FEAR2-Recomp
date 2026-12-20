#pragma once
#include "funcs.h"
// ICompress::Compress calls the lifted zlib compress() directly, bypassing
// the import bridge. Restrict acceleration to the save preparation caller.
int fear2_compress_save(X86* c);
static inline void compress_save_or_original(X86* c) {
    if (rd32(c->esp)==0x40FC40u && rd32(c->ebp+4)==0x4394E3u && fear2_compress_save(c)) return;
    f_00532CAA(c);
}
#define f_00532CAA compress_save_or_original
