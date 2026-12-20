#pragma once
#include <vector>
#include "recomp/sha256.h"
#include "../d3d9/shader_bytecode.h"

namespace d3d9 {
// Temporary fill light for the opaque skinned base pass. Match both stages:
// the same emissive PS also draws the world. Never touch cutouts or lighting
// passes. Keep the original HDR/bloom alpha, including the emissive map.
inline std::vector<uint32_t> skinned_ambient(const uint8_t* vs, size_t vs_bytes,
                                             const uint8_t* ps, size_t ps_bytes) {
    if (vs_bytes != 2216 || ps_bytes != 388 ||
        recomp::sha256_hex(vs, vs_bytes) != "a9656de3ba8b1ab2098681ce5dad2175e50220abab9d1dd25e74f79f3335d577" ||
        recomp::sha256_hex(ps, ps_bytes) != "6ad7ea4df1809223ca7d88297e9924d4af40b35b59f8253ed78146ca59ada5f2")
        return {};
    std::vector<uint32_t> code(ps_bytes / 4);
    std::memcpy(code.data(), ps, ps_bytes);
    // ps_2_0. Offsets from END include END itself. Insert backwards so
    // indices into the original instruction stream stay valid.
    const auto n = code.size();
    code.insert(code.begin() + n - 4, {
        0x03000005, 0x80070002, 0x80e40002, 0xa0000002, // mul r2.rgb, r2, c2.x
        0x0300000b, 0x80070001, 0x80e40001, 0x80e40002  // max r1.rgb, r1, r2
    });
    code.insert(code.begin() + n - 28, {
        0x0200001f, 0x90000000, 0xa00f0801,             // dcl_2d s1
        0x03000042, 0x800f0002, 0xb0e40000, 0xa0e40801  // texld r2, t0, s1
    });
    code.insert(code.begin() + n - 34, {
        0x05000051, 0xa00f0002, 0x3e4ccccd, 0, 0, 0    // def c2, 0.2, 0, 0, 0
    });
    if (shader_bytecode_size(code.data(), code.size()) != code.size() * 4) return {};
    return code;
}
} // namespace d3d9
