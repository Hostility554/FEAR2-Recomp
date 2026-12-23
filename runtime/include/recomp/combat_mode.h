#pragma once
#include <atomic>
namespace combat {
// Single input writer. The generation detects even an off/on pair within a window.
inline std::atomic<unsigned> state{3};
inline unsigned mode() { return state.load(std::memory_order_relaxed); }
inline bool native() { return mode() & 1; }
inline bool profile() { return mode() & 2; }
inline void configure(bool physics, bool detailed) {
    const unsigned old=mode(), bits=unsigned(physics) | (unsigned(detailed)<<1);
    if ((old&3)!=bits) state.store(((old+4)&~3u)|bits,std::memory_order_relaxed);
}
}
