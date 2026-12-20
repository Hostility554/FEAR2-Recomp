// Small X3DAudio 1.5 implementation for the game's spatial-audio setup.
// The game routes final output through its XAudio2/OpenAL paths; these helpers
// provide stable DSP defaults and channel matrices without platform audio APIs.
#include <algorithm>
#include <cstring>

#include "../shim.h"

namespace {

constexpr uint32_t kHandleSize = 20;
constexpr uint32_t kCalculateMatrix = 0x00000001;
constexpr uint32_t kCalculateDelay = 0x00000002;

void store_float(uint32_t address, float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    wr32(address, bits);
}

}  // namespace

// HRESULT CDECL X3DAudioInitialize(SpeakerChannelMask, SpeedOfSound, Handle)
CDECL(x3daudio1_5, X3DAudioInitialize) {
    const uint32_t handle = a[2];
    if (handle) {
        std::memset(rt::host_ptr(handle), 0, kHandleSize);
        wr32(handle, a[0]);
        wr32(handle + 4, a[1]);
        wr32(handle + 8, 0x58444131u);  // private initialized marker
    }
    return 0;
}

// void CDECL X3DAudioCalculate(Handle, Listener, Emitter, Flags, DSPSettings)
CDECL(x3daudio1_5, X3DAudioCalculate) {
    const uint32_t dsp = a[4];
    if (!dsp) return 0;

    const uint32_t matrix = rd32(dsp);
    const uint32_t delays = rd32(dsp + 4);
    const uint32_t src_count = std::min(rd32(dsp + 8), 8u);
    const uint32_t dst_count = std::min(rd32(dsp + 12), 8u);
    const uint32_t flags = a[3];

    if ((flags & kCalculateMatrix) && matrix && src_count && dst_count) {
        std::memset(rt::host_ptr(matrix), 0, src_count * dst_count * sizeof(float));
        if (src_count == 1 && dst_count == 6) {
            // The caller initializes a 5.1 speaker mask (FL, FR, FC, LFE, BL, BR).
            store_float(matrix + 2 * sizeof(float), 1.0f);
        } else if (src_count == 1 && dst_count == 2) {
            store_float(matrix, 0.70710678f);
            store_float(matrix + sizeof(float), 0.70710678f);
        } else {
            for (uint32_t channel = 0; channel < std::min(src_count, dst_count); ++channel)
                store_float(matrix + (channel * src_count + channel) * sizeof(float), 1.0f);
        }
    }
    if ((flags & kCalculateDelay) && delays && dst_count)
        std::memset(rt::host_ptr(delays), 0, dst_count * sizeof(float));

    // X3DAUDIO_DSP_SETTINGS ends with eight float outputs after its two
    // pointers and two channel counts. Keep unused effects neutral.
    store_float(dsp + 16, 1.0f);  // direct LPF
    store_float(dsp + 20, 1.0f);  // reverb LPF
    store_float(dsp + 24, 0.0f);  // reverb send
    store_float(dsp + 28, 1.0f);  // Doppler factor
    store_float(dsp + 32, 0.0f);  // emitter/listener angle
    store_float(dsp + 36, 0.0f);  // distance; position data is not used by this fallback
    store_float(dsp + 40, 0.0f);
    store_float(dsp + 44, 0.0f);
    return 0;
}
