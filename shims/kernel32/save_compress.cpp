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
    // Same wrapper, default level, and bounded destination as guest zlib.
    // If compression fails the original can retry from the untouched input.
    uLongf written=capacity;
    if (compress(RECOMP_MEM(out),&written,RECOMP_MEM(in),bytes)!=Z_OK) return 0;
    wr32(sizePtr,uint32_t(written));
    c->eax=0;
    c->esp+=4;
    return 1;
}
