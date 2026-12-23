#pragma once
#include <atomic>
// Live visual switches shared by the Quick Settings panel (input thread)
// and the D3DX layer (render thread). Relaxed reads; one writer.
namespace visual {
// Motion blur stopgap bypass. Off = feed the current clip matrix as the
// previous one (zero velocity). Loaded from FEAR2_MOTION_BLUR on Switch 2.
inline std::atomic<bool> motion_blur{false};
}
