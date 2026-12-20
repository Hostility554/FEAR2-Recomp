// msvcr80.dll's own heap entry points. LTMemory.dll bootstraps its own pools
// through these before anything else in the engine can allocate, so they
// have to be a real, freeable guest heap (rt::heap_alloc/heap_free/
// heap_realloc), not a bump allocator -- callers here do call free() on
// what they get back.
#include "../shim.h"

CDECL(msvcr80, malloc) {
    return rt::heap_alloc(a[0]);
}

// CRT-internal wrapper malloc() calls through in release builds; same heap.
CDECL(msvcr80, _malloc_crt) {
    return rt::heap_alloc(a[0]);
}

CDECL(msvcr80, free) {
    rt::heap_free(a[0]);
    return 0;
}

CDECL(msvcr80, calloc) {
    const uint64_t bytes = uint64_t(a[0]) * uint64_t(a[1]);
    if (bytes > 0xFFFFFFFFull) return 0;  // overflow: real CRT calloc fails the same way
    return rt::heap_alloc(uint32_t(bytes), true);
}

CDECL(msvcr80, realloc) {
    return rt::heap_realloc(a[0], a[1]);
}

// void* _aligned_malloc(size_t size, size_t alignment): over-allocates and
// carves out an aligned address within the block, storing the real
// heap_alloc() pointer in the 4 bytes just before the one returned, so
// _aligned_free can recover it -- unconditionally, even when alignment is
// already <= 16 (what heap_alloc's own payload already guarantees), so
// _aligned_free has one consistent way to find the real block regardless of
// what alignment the matching _aligned_malloc call used.
CDECL(msvcr80, _aligned_malloc) {
    const uint32_t size = a[0];
    const uint32_t alignment = a[1] < 4 ? 4 : a[1];
    if (!a[1] || (a[1] & (a[1]-1)) || uint64_t(size)+alignment+4 > UINT32_MAX) return 0;
    const uint32_t raw = rt::heap_alloc(size + alignment + 4);
    if (!raw) return 0;
    const uint32_t aligned = (raw + 4 + alignment - 1) & ~(alignment - 1);
    wr32(aligned - 4, raw);
    return aligned;
}

CDECL(msvcr80, _aligned_free) {
    if (a[0] >= 4 && rt::guest_span_backed(a[0]-4, 4)) rt::heap_free(rd32(a[0] - 4));
    return 0;
}
