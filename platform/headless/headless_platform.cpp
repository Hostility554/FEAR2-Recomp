// Minimal platform:: implementation for the headless debug harness: no real
// window, renderer, audio device or cloud sync -- just enough that shims
// calling into platform:: (chiefly user32.cpp's window functions) link and
// return something harmless. This target exists purely to run FEAR2's
// lifted code under a native debugger while bringing it up; it is not a
// real platform and never will render or play anything.
#include "../platform.h"

namespace platform {

Window create_window(int, int, const char*) { return reinterpret_cast<Window>(0x1); }
void destroy_window(Window) {}
void set_window_size(Window, int, int) {}
void show_window(Window, bool) {}
void drawable_size(Window, int* width, int* height) {
    if (width) *width = 1280;
    if (height) *height = 720;
}
void set_fullscreen(Window, bool) {}

Renderer renderer() { return Renderer::DX9; }
void* metal_layer(Window) { return nullptr; }

void display_size(int* width, int* height) {
    if (width) *width = 1280;
    if (height) *height = 720;
}
const std::vector<DisplayMode>& display_modes() {
    static const std::vector<DisplayMode> modes = {{1280, 720, 60, 1.0f}};
    return modes;
}

bool prompt_text(const std::string&, const std::string&, const std::string&, std::string&) { return false; }

void gpu_checkpoint() {}
void set_game_paused(bool) {}

void cloud_saves_start(const std::string&) {}
void cloud_saves_flush() {}

void metalfx_init() {}
bool metalfx_supported() { return false; }
bool metalfx_enabled() { return false; }
void set_metalfx_enabled(bool) {}

bool choose_folder(const std::string&, std::string&) { return false; }
int choose(const std::string&, const std::string&, const std::string&, const std::string&) { return 0; }
void set_app_icon(const std::string&) {}

}  // namespace platform
