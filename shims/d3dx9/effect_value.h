#pragma once
#include <cstdint>
#include <memory>
#include <vector>

namespace d3d9 {
// D3D9 pixel samplers have 16 slots. A null texture is a real binding.
// Preserve the less common high-numbered vertex sampler registers too.
struct BoundTextures {
    uint32_t slots[16]{};
    unsigned valid = 0;
    struct Entry { uint32_t reg, texture; };
    std::vector<Entry> extra;
    void clear() { valid = 0; extra.clear(); }
    bool unchanged(uint32_t reg, uint32_t texture) {
        if (reg < 16) {
            const unsigned bit = 1u << reg;
            if ((valid & bit) && slots[reg] == texture) return true;
            valid |= bit;
            slots[reg] = texture;
        } else {
            for (auto& e : extra) if (e.reg == reg) {
                if (e.texture == texture) return true;
                e.texture = texture;
                return false;
            }
            extra.push_back({reg, texture});
        }
        return false;
    }
};

// Accessed under g_effect_mu. Effects keep their own initializers until the
// first write to this pool/name pair. Partial writes retain the other bytes.
struct SharedValue {
    std::vector<uint8_t> bytes;
    bool written = false;
};

struct EffectValue {
    std::vector<uint8_t> value;
    std::shared_ptr<SharedValue> shared;

    const std::vector<uint8_t>& read_value() const {
        return shared && shared->written ? shared->bytes : value;
    }
    std::vector<uint8_t>& edit_value() {
        if (!shared) return value;
        if (!shared->written) {
            shared->bytes = value;
            shared->written = true;
        }
        return shared->bytes;
    }
};
} // namespace d3d9
