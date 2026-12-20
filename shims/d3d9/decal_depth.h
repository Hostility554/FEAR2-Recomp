#pragma once
#include "recomp/sha256.h"
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <cmath>

namespace d3d9 {
// Match the actual shader programs once at load time. Additive particles,
// gun geometry and other materials also use the PlayerView bias legitimately.
inline bool world_decal(const uint8_t* vs, size_t nv, const uint8_t* ps, size_t np) {
    if (nv == 1916 && np == 576)
        return recomp::sha256_hex(ps,np) == "3dc5d65d8b1f6628857a50857e2a68a5e6425d950c0ee842728c4fcc612e095a" &&
               recomp::sha256_hex(vs,nv) == "9379ae7705341eabcae981200bbf4089bc0bcb80383e740bd72b89200ef0af55";
    return nv == 1932 && np == 600 &&
           recomp::sha256_hex(ps,np) == "7c43d7500a9ec89d86aa1fbf6e44c8b7ecabb1a7d9fa143a234ffb41f8c95eb3" &&
           recomp::sha256_hex(vs,nv) == "de06623ad6f5057071137118344488b575c6f0ac00480830f44ac5efd78d09a2";
}
enum class DepthPass { None, Decal, Light, Sight, Water, Refraction, Count };

inline bool guard_scene_bias() {
    static const bool enabled = !std::getenv("FEAR2_KEEP_SCENE_BIAS");
    return enabled;
}

// Separate refract_panning pass in pool captures 27526 and 27671.
inline bool pool_refraction(const uint8_t* vs, size_t nv, const uint8_t* ps, size_t np) {
    return nv == 1336 && np == 1472 &&
        recomp::sha256_hex(ps,np) == "c52b5d4d09df2765e2df554a922aac2238d7c4a5d1490a4c7814107d5b933181" &&
        recomp::sha256_hex(vs,nv) == "870b204482d1c26974a9ab1665d3f23e1ace7d2dcfc89ded30e66137a5e55818";
}

// Pool captures 15613 / 15822. Match the environment/normal mapped
// surface, excluding the separate scene refraction pass.
inline bool pool_surface(const uint8_t* vs, size_t nv, const uint8_t* ps, size_t np) {
    return nv == 832 && np == 976 &&
        recomp::sha256_hex(ps,np) == "254b039e488d77bbec82143d86e2c51abe130786772cd33aeb575bc647621ba1" &&
        recomp::sha256_hex(vs,nv) == "78b9371de1e8eb1c826fc9da36c2971d083d7c239361bffd010e1802e890cb8d";
}

// Captures 11289/11426: emissive strip. 23386/23981: point glows,
// streaks and a shared weapon sight. Classify once, outside the draw loop.
inline DepthPass light_pass(const uint8_t* vs, size_t nv, const uint8_t* ps, size_t np) {
    if (nv == 1916 && (np == 712 || np == 1796 || np == 632 || np == 792)) {
        const auto hash = recomp::sha256_hex(ps,np);
        if ((hash == "b6cf04f060e5eb7cb1d91c966fc7de2224f3b00932e752a85271c592c88a791d" ||
             hash == "386e59986b610b0eefaed089a038dbc80112a4da046296dfcc46bd7bfb630093" ||
             hash == "1a4a80e4e9ba4726460862602128d3da115886dda178a6fadb724332a1cd12d7" ||
             hash == "db5d389bcefdcfdc7dc9a6a99b319f6c3f10789798f9b1669a38de9ca0e02559") &&
            recomp::sha256_hex(vs,nv) == "9379ae7705341eabcae981200bbf4089bc0bcb80383e740bd72b89200ef0af55")
            return DepthPass::Light;
    }
    if (nv == 1932 && np == 556 &&
        recomp::sha256_hex(ps,np) == "49a68aa7bdfef737272d91f214367cb26cf9fee6bc50b77af7aaac3d90cf71f0" &&
        recomp::sha256_hex(vs,nv) == "de06623ad6f5057071137118344488b575c6f0ac00480830f44ac5efd78d09a2")
        return DepthPass::Sight;
    return DepthPass::None;
}

// Only the sight shader uses this object-origin heuristic. All seven
// player sights have clip W ~28.5. The biased remote sights are 493..772.
// Leave nearby, missing or malformed transforms alone.
inline bool remote_sight(const void* matrix, size_t bytes) {
    if (!matrix || bytes != 64) return false;
    float w;
    std::memcpy(&w, static_cast<const uint8_t*>(matrix) + 60, sizeof w);
    return std::isfinite(w) && w > 64.f;
}
inline bool world_depth_state(DepthPass pass, uint32_t bias, uint32_t depth, uint32_t write, uint32_t func,
                        uint32_t blend, uint32_t src, uint32_t dst) {
    if (bias != 0xbf000000u || depth != 1 || write || func != 4 || !blend) return false;
    switch (pass) {
        case DepthPass::Refraction: return src == 2 && dst == 1; // ONE / ZERO
        case DepthPass::Water: return src == 5 && dst == 6; // SRCALPHA / INVSRCALPHA
        case DepthPass::Decal: return src == 1 && dst == 3; // ZERO / SRCCOLOR
        case DepthPass::Light: return src == 2 && dst == 2; // ONE / ONE
        case DepthPass::Sight: return src == 5 && dst == 2; // SRCALPHA / ONE
        default: return false;
    }
}
// Non-owning identity only, never dereferenced. The device owns bound shaders.
struct ActiveDepthPass {
    void* pixel = nullptr;
    DepthPass kind = DepthPass::None;
};
// Effect begin, commit, draw and end run on the same rendering thread.
inline thread_local ActiveDepthPass active_depth;
} // namespace d3d9
