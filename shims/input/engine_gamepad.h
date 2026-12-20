#pragma once
// Native gamepad for FEAR 2's engine input (see engine_gamepad.cpp).
#include <cstdint>

namespace shim {
struct EnginePadState {
    uint16_t buttons = 0;                  // XInput button bits
    float lt = 0, rt = 0;                  // triggers 0..1
    float lx = 0, ly = 0, rx = 0, ry = 0;  // sticks -1..1, Y up
    bool connected = false;
    bool use = false, reload = false;      // resolved hold/tap on Switch Y
};
// Only suppress platform events for bindings actually polled by CLTInput.
struct EnginePadRoutes {
    uint32_t mask = 0;
    bool handles(uint32_t pc_id) const;
};
EnginePadRoutes set_engine_pad_state(const EnginePadState& s);
// CLTInput reports enabled actions even with both sticks at rest.
bool engine_pad_gameplay();
// Once, after the modules are loaded and linked: hooks CLTInput init.
void install_engine_gamepad();
float controller_look_scale();
// Diagnostic (FEAR2_TRACE_FIRE): counts server/client IntersectSegment calls
// and hits, logged every 10 s. Safe to call repeatedly; installs once.
void install_intersect_counters();
// Diagnostic: logs ILTRenderer::SetDepthBiasTableEntry calls (first 32).
void install_depth_bias_trace();
}  // namespace shim
