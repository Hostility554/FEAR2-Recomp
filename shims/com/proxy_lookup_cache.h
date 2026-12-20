#pragma once
#include <array>
#include <cstdint>
#include <cstddef>

// Per-thread cache only. The owner publishes a new generation when a proxy is
// retired, and fills a miss while holding the same mutex as its object registry.
// This cache neither owns objects nor changes COM reference-counting rules.
template <typename Pointer, std::size_t Slots = 64>
class ProxyLookupCache {
    static_assert(Slots && !(Slots & (Slots - 1)));
    static constexpr std::size_t Ways = Slots < 4 ? Slots : 4;
    static constexpr std::size_t Sets = Slots / Ways;
    // Retirement already advances one epoch for the entire set. Store it
    // once, with the four keys and pointers together in one 64-byte line.
    struct alignas(64) Set {
        std::array<uint32_t,Ways> keys{};
        std::array<Pointer,Ways> hosts{};
        uint64_t generation=0;
        uint8_t next=0;
    };
    static_assert(sizeof(Set)==64);
    std::array<Set,Sets> sets{};
    mutable uint64_t hits = 0, misses = 0;
public:
    static constexpr std::size_t set_count = Sets;
    static constexpr std::size_t index(uint32_t guest) {
        // Low-bit masking preserved allocator strides: proxies separated by
        // 1024 bytes all evicted one another in the former64-slot direct map.
        // Use the high product bits and four ways without enlarging the table.
        const uint32_t hash = (guest >> 4) * 0x9E3779B1u;
        return std::size_t((uint64_t(hash) * Sets) >> 32);
    }
    Pointer find(uint32_t guest, uint64_t generation) const {
        const auto& set=sets[index(guest)];
        if (guest && set.generation==generation) {
            for (std::size_t i=0;i<Ways;++i) {
                if (set.keys[i]==guest) {
                    ++hits;
                    return set.hosts[i];
                }
            }
        }
        ++misses;
        return nullptr;
    }
    void put(uint32_t guest, uint64_t generation, Pointer host) {
        auto& set=sets[index(guest)];
        if (set.generation!=generation) {
            set.keys.fill(0);
            set.generation=generation;
            set.next=0;
        }
        if (!guest) return;
        std::size_t vacant=Ways;
        for (std::size_t i=0;i<Ways;++i) {
            if (set.keys[i]==guest) { vacant=i; break; }
            if (!set.keys[i] && vacant==Ways) vacant=i;
        }
        if (vacant==Ways) {
            if (!host) return;
            vacant=set.next;
            set.next=uint8_t((set.next+1)%Ways);
        }
        set.hosts[vacant]=host;
        set.keys[vacant]=host ? guest : 0;
    }
    // Called on the owning thread only; no shared per-call counter contention.
    std::array<uint64_t, 2> take_statistics() const {
        const std::array<uint64_t, 2> result{hits, misses};
        hits = misses = 0;
        return result;
    }
};
