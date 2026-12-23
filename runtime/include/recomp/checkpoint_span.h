#pragma once
#include <atomic>
namespace rt {
#if defined(__SWITCH__) && defined(__SWITCH2__)
const std::atomic<uint8_t>* checkpoint_pages();
#endif
inline bool checkpoint_span(uint32_t a,uint32_t n) {
#if defined(__SWITCH__) && defined(__SWITCH2__)
    if (a>=65536 && n && n<=65536u-(a&65535u)) {
        static const auto* const pages=checkpoint_pages();
        return pages[a>>16].load(std::memory_order_acquire)!=0;
    }
#endif
    return guest_span_backed(a,n);
}
}
