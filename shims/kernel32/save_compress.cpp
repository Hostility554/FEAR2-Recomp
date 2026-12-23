#include "recomp/host.h"
#include <cstdlib>
#define Z_PREFIX
#include "../../third_party/zlib-1.3.1/zlib.h"

extern "C" int fear2_compress_save(X86* c) {
    static const bool original=std::getenv("FEAR2_ORIGINAL_SAVE_COMPRESSION")!=nullptr;
    if (original || !rt::guest_span_backed(c->esp,20)) return 0;
    const uint32_t out=rd32(c->esp+4), sizePtr=rd32(c->esp+8);
    const uint32_t in=rd32(c->esp+12), bytes=rd32(c->esp+16);
    if (sizePtr!=c->ebp+20 || !rt::guest_span_backed(sizePtr,4)) return 0;
    const uint32_t capacity=rd32(sizePtr);
    if (!rt::guest_span_backed(in,bytes) || !rt::guest_span_backed(out,capacity) ||
        (uint64_t(in)+bytes>out && uint64_t(out)+capacity>in)) return 0;
    // Keep the zlib wrapper and the game's per-block output limit. Fast
    // deflate can produce larger blocks, so retry the previous level if full.
    // If compression fails the original can retry from the untouched input.
    uLongf written=capacity;
    static const bool normal=std::getenv("FEAR2_DEFAULT_SAVE_LEVEL")!=nullptr;
    if (normal || compress2(RECOMP_MEM(out),&written,RECOMP_MEM(in),bytes,Z_BEST_SPEED)!=Z_OK) {
        written=capacity;
        if (compress(RECOMP_MEM(out),&written,RECOMP_MEM(in),bytes)!=Z_OK) return 0;
    }
    wr32(sizePtr,uint32_t(written));
    c->eax=0;
    c->esp+=4;
    return 1;
}

// 0060AC94 starts with all ones, updates via the guest table, then
// complements the result. Verify the entire table before using zlib.
extern "C" int fear2_save_checksum(X86* c) {
    static const bool original=std::getenv("FEAR2_ORIGINAL_SAVE_COMPRESSION")!=nullptr;
    constexpr uint32_t table=0x72DC58u;
    if (original || !rt::guest_span_backed(c->esp,12) ||
        !rt::guest_span_backed(table,1024)) return 0;
    const uint32_t data=rd32(c->esp+4), size=rd32(c->esp+8);
    if (!size || !rt::guest_span_backed(data,size)) return 0;
    const auto* expected=get_crc_table();
    for (unsigned i=0; i<256; ++i)
        if (rd32(table+4*i)!=expected[i]) return 0;
    c->eax=uint32_t(crc32(0,RECOMP_MEM(data),size));
    c->ecx=size;
    c->edx=255;
    c->esp+=4;
    return 1;
}
