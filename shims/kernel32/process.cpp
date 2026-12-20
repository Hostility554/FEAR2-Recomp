// kernel32: process, modules, environment, system information, time.
#include <unistd.h>
#if defined(__SWITCH__)
#include "../../platform/platform.h"
#endif
#include "../win_compat.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <thread>

#include "../shim.h"
#include "../../platform/platform.h"
#include "../vfs.h"

using namespace shim;

namespace {

const std::string kExePath = std::string(vfs::kInstallDir) + "\\FEAR2.exe";
const std::string& guest_command_line() {
    static const std::string line = [] {
        std::string result = "\"" + kExePath + "\"";
        // The game's shipped example_benchmark.xml documents this native mode.
        // Opt-in only; the normal launcher, settings and save flow are unchanged.
        if (const char* file = std::getenv("FEAR2_BENCHMARK_FILE"); file && *file) {
            if (std::strlen(file) > 512 || std::strpbrk(file, "\"\r\n"))
                rt::fatal("Invalid benchmark filename");
            result += " -benchmark \"" + std::string(file) + "\"";
        }
        return result;
    }();
    return line;
}

// Module handles for DLLs we provide: base addresses that never hold memory.
struct Module {
    const char* name;
    uint32_t handle;
};
const Module kModules[] = {
    {"kernel32.dll", 0x7C800000}, {"user32.dll", 0x7E410000}, {"gdi32.dll", 0x77F10000},
    {"advapi32.dll", 0x77DD0000}, {"ntdll.dll", 0x7C900000}, {"ole32.dll", 0x774E0000},
    {"oleaut32.dll", 0x77120000}, {"shell32.dll", 0x7C9C0000}, {"shlwapi.dll", 0x77F60000},
    {"version.dll", 0x77C00000}, {"winmm.dll", 0x76B40000}, {"ws2_32.dll", 0x71AB0000},
    {"d3d9.dll", 0x4FDD0000}, {"d3dx9_42.dll", 0x3FE00000}, {"d3dcompiler_42.dll", 0x3F700000},
    {"xinput1_3.dll", 0x6B000000}, {"dinput8.dll", 0x6F000000}, {"dsound.dll", 0x73F10000},
    {"openal32.dll", 0x6E000000}, {"binkw32.dll", 0x6D000000}, {"xlive.dll", 0x6C000000},
    {"ddraw.dll", 0x73760000}, {"imagehlp.dll", 0x76C90000}, {"crypt32.dll", 0x77AA0000},
    {"wintrust.dll", 0x76C30000}, {"dbghelp.dll", 0x59A60000}, {"psapi.dll", 0x76BF0000}, {"vorbisfile.dll", 0x6A000000},
    {"d3d11.dll", 0x69800000}, {"dxgi.dll", 0x69900000},
};

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) { return std::tolower(ch); });
    return s;
}

std::string module_key(const char* name) {
    std::string n = lower(name ? name : "");
    if (const size_t s = n.find_last_of("\\/"); s != std::string::npos) n = n.substr(s + 1);
    if (n.find('.') == std::string::npos) n += ".dll";
    return n;
}

const Module* find_module(const std::string& key) {
    for (const Module& m : kModules)
        if (key == m.name) return &m;
    return nullptr;
}

const Module* module_by_handle(uint32_t h) {
    for (const Module& m : kModules)
        if (m.handle == h) return &m;
    return nullptr;
}

// Game\GameClient.dll and Game\GameServer.dll: Lithtech's actual client/
// server game-logic modules, never statically imported by FEAR2.exe --
// loaded (and their cross-module imports resolved) lazily on first
// LoadLibraryA, the same way the three satellite DLLs are loaded up front
// in platform/sdl/sdl_main.cpp, just deferred to whenever the game actually
// asks for them. The handle returned is the module's own guest image base,
// matching real Windows (HMODULE == load address) and letting GetProcAddress
// recognize it below without a separate handle table.
const rt::RecompModule* lifted_module_for(const std::string& key) {
    if (key == "gamedatabase.dll") return &rt::gamedatabase_module();
    if (key == "ltmemory.dll") return &rt::ltmemory_module();
    if (key == "stringeditruntime.dll") return &rt::stringeditruntime_module();
    if (key == "gameclient.dll") return &rt::gameclient_module();
    if (key == "gameserver.dll") return &rt::gameserver_module();
if (key == "clientfx.fxd") return &rt::clientfx_module();
    return nullptr;
}
uint32_t load_lifted_module(X86* c, const std::string& key, const rt::RecompModule& mod) {
    if (const rt::RecompModule* already = rt::find_module(mod.name)) {
        rt::log("LoadLibraryA(%s): reusing already-loaded %s at 0x%08X", key.c_str(), mod.name, already->info->image_base);
        return already->info->image_base;
    }
    const std::string rebased_name = std::string(mod.name) + ".rebased.dll";
    std::string err;
    if (!rt::load_module(vfs::host_path("Game\\" + rebased_name), mod, err)) {
        rt::log("LoadLibraryA: failed to load %s (%s)", rebased_name.c_str(), err.c_str());
        return 0;
    }
    rt::link_cross_module_imports(mod);
    // Real LoadLibrary runs the module's CRT startup (static C++ constructors,
    // then DllMain) before returning. Skipping this left modules like
    // GameClient.dll unable to register their exported interfaces (e.g.
    // IClientShell.Default) against FEAR2.exe's named-interface table, which
    // stays null forever and fails client-shell init with LT_INVALIDSHELLDLL.
    constexpr uint32_t kDllProcessAttach = 1;
    rt::log("load_lifted_module: invoking %s entry 0x%08X (base 0x%08X)", mod.name, mod.info->entry, mod.info->image_base);
    const uint32_t entry_ret = rt::invoke(c, mod.info->entry, {mod.info->image_base, kDllProcessAttach, 0}, true);
    rt::log("load_lifted_module: %s entry returned %u", mod.name, entry_ret);
    return mod.info->image_base;
}

uint64_t now_filetime() {
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    return uint64_t(ns / 100) + 116444736000000000ull;
}

void write_systemtime(uint32_t d, const std::tm& t, int ms) {
    wr16(d + 0, uint16_t(t.tm_year + 1900));
    wr16(d + 2, uint16_t(t.tm_mon + 1));
    wr16(d + 4, uint16_t(t.tm_wday));
    wr16(d + 6, uint16_t(t.tm_mday));
    wr16(d + 8, uint16_t(t.tm_hour));
    wr16(d + 10, uint16_t(t.tm_min));
    wr16(d + 12, uint16_t(t.tm_sec));
    wr16(d + 14, uint16_t(ms));
}

void systemtime_now(uint32_t d, bool local) {
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    const int ms = int(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
    std::tm t{};
    if (local) localtime_r(&tt, &t);
    else gmtime_r(&tt, &t);
    write_systemtime(d, t, ms);
}

uint32_t g_env_a = 0, g_env_w = 0;
uint32_t g_cmd_a = 0, g_cmd_w = 0;
uint32_t g_exception_filter = 0;

uint32_t processor_count() {
    // The game picks workerMap{2,4,8}Core.xml from this; cap at 8.
    if (const char* e = std::getenv("FEAR2_CPUS")) return std::clamp<uint32_t>(uint32_t(std::atoi(e)), 1, 8);
    const unsigned n = std::thread::hardware_concurrency();
    return std::clamp<uint32_t>(n ? n : 4, 1, 8);
}

}  // namespace

// ---- process and modules ----
STDCALL(kernel32, GetCommandLineA, 0) {
    if (!g_cmd_a) g_cmd_a = rt::guest_strdup(guest_command_line());
    return g_cmd_a;
}
STDCALL(kernel32, GetCommandLineW, 0) {
    if (!g_cmd_w) {
        const std::string& line = guest_command_line();
        g_cmd_w = rt::heap_alloc(uint32_t(line.size() * 2 + 2));
        copy_out_w(g_cmd_w, uint32_t(line.size() + 1), line);
    }
    return g_cmd_w;
}
STDCALL(kernel32, GetModuleHandleA, 1) {
    if (!a[0]) return recomp_image_info.image_base;
    const std::string key = module_key(a.str(0));
    if (key == "FEAR2.exe") return recomp_image_info.image_base;
    if (const Module* m = find_module(key)) return m->handle;
    // GetModuleHandle never loads a module itself, unlike LoadLibrary -- only
    // recognize gameclient/gameserver here if load_lifted_module() (below)
    // already loaded it.
    if (const rt::RecompModule* lm = lifted_module_for(key)) {
        if (const rt::RecompModule* loaded = rt::find_module(lm->name)) return loaded->info->image_base;
    }
    set_last_error(ERROR_MOD_NOT_FOUND);
    return 0;
}
STDCALL(kernel32, GetModuleFileNameA, 3) {
    if (a[0] && a[0] != recomp_image_info.image_base) {
        if (const Module* m = module_by_handle(a[0])) return copy_out(a[1], a[2], std::string("C:\\Windows\\system32\\") + m->name);
        return 0;
    }
    return copy_out(a[1], a[2], kExePath);
}
STDCALL(kernel32, GetModuleFileNameW, 3) { return copy_out_w(a[1], a[2], kExePath); }
STDCALL(kernel32, LoadLibraryA, 1) {
    const std::string key = module_key(a.str(0));
    // Refusing these makes the game select its D3D9 renderer; the DX11 path
    // (FEAR2_RENDERER=dx11) gets d3d11.dll and dxgi.dll from shims/d3d11.
    const bool dx11 = platform::renderer() == platform::Renderer::DX11;
    if ((!dx11 && (key == "d3d11.dll" || key == "dxgi.dll")) || key == "d3d10.dll" || key == "d3d10_1.dll") {
        rt::log("LoadLibraryA(%s): refused (D3D9 renderer)", a.str(0));
        set_last_error(ERROR_MOD_NOT_FOUND);
        return 0;
    }
    if (const Module* m = find_module(key)) return m->handle;
    if (const rt::RecompModule* lm = lifted_module_for(key)) {
        const uint32_t h = load_lifted_module(c, key, *lm);
        if (!h) set_last_error(ERROR_MOD_NOT_FOUND);
        return h;
    }
    rt::log("LoadLibraryA(%s): not available", a.str(0));
    set_last_error(ERROR_MOD_NOT_FOUND);
    return 0;
}
STDCALL(kernel32, FreeLibrary, 1) { return 1; }
STDCALL(kernel32, GetProcAddress, 2) {
    const Module* m = module_by_handle(a[0]);
    const bool by_ordinal = a[1] < 0x10000;
    const char* name = by_ordinal ? nullptr : a.str(1);
    uint32_t r = 0;
    const char* mod_name = nullptr;
    if (m) {
        mod_name = m->name;
        r = resolve_export(m->name, name, uint16_t(a[1]));
    } else {
        static const char* const kLiftedModuleKeys[] = {
            "gamedatabase.dll", "ltmemory.dll", "stringeditruntime.dll",
            "gameclient.dll", "gameserver.dll", "clientfx.fxd",
        };
        for (const char* key : kLiftedModuleKeys) {
            const rt::RecompModule* known = lifted_module_for(key);
            if (!known) continue;
            const rt::RecompModule* loaded = rt::find_module(known->name);
            if (!loaded || loaded->info->image_base != a[0]) continue;
            mod_name = loaded->name;
            r = rt::find_module_export(*loaded, name, uint16_t(a[1]));
            break;
        }
    }
    if (!r) {
        rt::log("GetProcAddress(%s, %s): not found", mod_name ? mod_name : "?", name ? name : "#ordinal");
        set_last_error(ERROR_PROC_NOT_FOUND);
    }
    return r;
}// int MulDiv(int number, int numerator, int denominator): (number *
// numerator) / denominator, rounded to the nearest integer, computed in
// 64-bit to match the real function's overflow behavior for the
// intermediate product.
STDCALL(kernel32, MulDiv, 3) {
    const int64_t num = int64_t(int32_t(a[0])) * int64_t(int32_t(a[1]));
    const int32_t den = int32_t(a[2]);
    if (den == 0) return uint32_t(-1);
    const int64_t q = num / den, r = num % den;
    int64_t result = q;
    if (std::llabs(r) * 2 >= std::llabs(int64_t(den))) result += (num < 0) != (den < 0) ? -1 : 1;
    return uint32_t(int32_t(result));
}
// BOOL DisableThreadLibraryCalls(HMODULE): opts a DLL out of
// DLL_THREAD_ATTACH/DETACH notifications. We never deliver those
// notifications to any lifted module's entry point in the first place
// (only DLL_PROCESS_ATTACH, in load_lifted_module above), so there's
// nothing for this to actually disable.
STDCALL(kernel32, DisableThreadLibraryCalls, 1) { return 1; }
STDCALL(kernel32, GetCurrentProcess, 0) { return kCurrentProcess; }
STDCALL(kernel32, GetCurrentProcessId, 0) { return 0x10; }
STDCALL(kernel32, OpenProcess, 3) { return a[2] == 0x10 ? kCurrentProcess : 0; }  // only our own process
STDCALL(kernel32, GetExitCodeProcess, 2) { return 0; }
STDCALL(kernel32, CreateProcessA, 10) {
    rt::log("CreateProcessA(%s, %s) not supported", a.str(0) ? a.str(0) : "", a.str(1) ? a.str(1) : "");
    set_last_error(ERROR_NOT_SUPPORTED);
    return 0;
}
STDCALL(kernel32, CreateProcessW, 10) {
    set_last_error(ERROR_NOT_SUPPORTED);
    return 0;
}
STDCALL(kernel32, ExitProcess, 1) {
    rt::log("ExitProcess(%u)", a[0]);
    std::fflush(nullptr);
#if defined(__SWITCH__)
    platform::exit_process(a[0]);
#else
    std::_Exit(int(a[0]));
#endif
}
// void exit(int status): the CRT's own process-exit entry point. Real exit()
// runs atexit handlers first, but nothing here ever registers one that does
// anything _onexit wouldn't already have no-op'd (see its own comment in
// shims/msvcrt/crt_init.cpp), so this is just ExitProcess under another name.
CDECL(msvcr80, exit) {
    rt::log("exit(%u)", a[0]);
    std::fflush(nullptr);
#if defined(__SWITCH__)
    platform::exit_process(a[0]);
#else
    std::_Exit(int(a[0]));
#endif
}
// void _exit(int status): exit()'s more abrupt sibling -- skips atexit
// handlers entirely. We don't model those either way, so this is identical
// to exit() above in practice.
CDECL(msvcr80, _exit) {
    rt::log("_exit(%u)", a[0]);
    std::fflush(nullptr);
#if defined(__SWITCH__)
    platform::exit_process(a[0]);
#else
    std::_Exit(int(a[0]));
#endif
}
// void _cexit(void): runs C-level termination (flushing stdio) WITHOUT
// ending the process, unlike _exit/exit above. Nothing here registers
// atexit-style cleanup beyond that flush.
CDECL(msvcr80, _cexit) {
    std::fflush(nullptr);
    return 0;
}
STDCALL(kernel32, TerminateProcess, 2) {
    rt::log("TerminateProcess(%u)", a[1]);
    // The CRT ends here on an invalid parameter (0xC000000D) or abort: the code
    // addresses on the guest stack name the game functions on the way in.
    std::string chain;
    for (uint32_t k = 0; k < 256; ++k) {
        const uint32_t v = rd32(c->esp + 4 * k);
        if (v < 0x00401000 || v >= 0x01280000) continue;  // .text
        char s[24];
        std::snprintf(s, sizeof s, " +%X:%08X", 4 * k, v);
        chain += s;
    }
    rt::log("TerminateProcess: return addresses on the guest stack:%s", chain.c_str());
    std::fflush(nullptr);
#if defined(__SWITCH__)
    platform::exit_process(a[1]);
#else
    std::_Exit(int(a[1]));
#endif
}
STDCALL(kernel32, FatalAppExitA, 2) { rt::fatal("FatalAppExitA: %s", a.str(1)); }
STDCALL(kernel32, GetStartupInfoA, 1) {
    std::memset(rt::host_ptr(a[0]), 0, 68);
    wr32(a[0], 68);
    return 0;
}
STDCALL(kernel32, GetProcessAffinityMask, 3) {
    const uint32_t mask = (1u << processor_count()) - 1;
    wr32(a[1], mask);
    wr32(a[2], mask);
    return 1;
}
STDCALL(kernel32, SetProcessAffinityMask, 2) { return 1; }
STDCALL(kernel32, SetThreadAffinityMask, 2) { return 1; }
STDCALL(kernel32, SetThreadIdealProcessor, 2) { return 0; }
STDCALL(kernel32, SetThreadPriority, 2) { return 1; }
STDCALL(kernel32, GetThreadPriority, 1) { return 0; }
STDCALL(kernel32, SetThreadExecutionState, 1) { return 0x80000000; }

// ---- environment ----
STDCALL(kernel32, GetEnvironmentStrings, 0) {
    if (!g_env_a) g_env_a = rt::heap_alloc(16, true);
    return g_env_a;
}
STDCALL(kernel32, GetEnvironmentStringsW, 0) {
    if (!g_env_w) g_env_w = rt::heap_alloc(16, true);
    return g_env_w;
}
STDCALL(kernel32, FreeEnvironmentStringsA, 1) { return 1; }
STDCALL(kernel32, FreeEnvironmentStringsW, 1) { return 1; }
STDCALL(kernel32, GetEnvironmentVariableA, 3) {
    set_last_error(ERROR_ENVVAR_NOT_FOUND);
    return 0;
}
STDCALL(kernel32, GetEnvironmentVariableW, 3) {
    set_last_error(ERROR_ENVVAR_NOT_FOUND);
    return 0;
}
STDCALL(kernel32, SetEnvironmentVariableA, 2) { return 1; }
STDCALL(kernel32, ExpandEnvironmentStringsA, 3) {
    const std::string s = a.str(0);
    if (a[2] > s.size()) copy_out(a[1], a[2], s);
    return uint32_t(s.size() + 1);
}
STDCALL(kernel32, GetComputerNameA, 2) {
    const uint32_t n = copy_out(a[0], rd32(a[1]), "FEAR2PC");
    wr32(a[1], n);
    return 1;
}
STDCALL(kernel32, GetComputerNameExA, 3) {
    const uint32_t n = copy_out(a[1], rd32(a[2]), "FEAR2PC");
    wr32(a[2], n);
    return 1;
}

// ---- system information ----
STDCALL(kernel32, GetVersion, 0) { return (7601u << 16) | (1u << 8) | 6u; }  // Windows 7 SP1
STDCALL(kernel32, GetVersionExA, 1) {
    const uint32_t v = a[0];
    const uint32_t size = rd32(v);
    std::memset(rt::host_ptr(v + 4), 0, size > 4 ? size - 4 : 0);
    wr32(v + 4, 6);
    wr32(v + 8, 1);
    wr32(v + 12, 7601);
    wr32(v + 16, 2);  // VER_PLATFORM_WIN32_NT
    copy_out(v + 20, 128, "Service Pack 1");
    if (size >= 156) {
        wr16(v + 148, 1);  // wServicePackMajor
        wr8(v + 154, 1);   // wProductType = VER_NT_WORKSTATION
    }
    return 1;
}
static void fill_system_info(uint32_t d) {
    std::memset(rt::host_ptr(d), 0, 36);
    wr32(d + 4, rt::kPage);
    wr32(d + 8, 0x10000);
    wr32(d + 12, 0x7FFEFFFF);
    wr32(d + 16, (1u << processor_count()) - 1);
    wr32(d + 20, processor_count());
    wr32(d + 24, 586);
    wr32(d + 28, rt::kGranularity);
    wr16(d + 32, 6);
}
STDCALL(kernel32, GetSystemInfo, 1) {
    fill_system_info(a[0]);
    return 0;
}
STDCALL(kernel32, GetNativeSystemInfo, 1) {
    fill_system_info(a[0]);
    return 0;
}
STDCALL(kernel32, IsProcessorFeaturePresent, 1) {
    switch (a[0]) {
        case 0:   // PF_FLOATING_POINT_PRECISION_ERRATA
        case 1:   // PF_FLOATING_POINT_EMULATED
            return 0;
        case 3:   // PF_MMX_INSTRUCTIONS_AVAILABLE
        case 6:   // PF_XMMI_INSTRUCTIONS_AVAILABLE (SSE)
        case 8:   // PF_RDTSC_INSTRUCTION_AVAILABLE
        case 10:  // PF_XMMI64_INSTRUCTIONS_AVAILABLE (SSE2)
            return 1;
        default: return 0;
    }
}
STDCALL(kernel32, IsDebuggerPresent, 0) { return 0; }
STDCALL(kernel32, DebugBreak, 0) {
    rt::log("DebugBreak ignored (caller 0x%08X)", rd32(c->esp));
    return 0;
}
STDCALL(kernel32, OutputDebugStringA, 1) {
    std::string s = a.str(0) ? a.str(0) : "";
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    rt::log("ODS: %s", s.c_str());
    return 0;
}
STDCALL(kernel32, FormatMessageA, 7) {
    const std::string s = "Error " + std::to_string(a[2]);
    if (a[0] & 0x100) {  // FORMAT_MESSAGE_ALLOCATE_BUFFER
        wr32(a[4], rt::guest_strdup(s));
        return uint32_t(s.size());
    }
    return copy_out(a[4], a[5], s);
}

// ---- errors and exceptions ----
STDCALL(kernel32, GetLastError, 0) { return last_error(); }
STDCALL(kernel32, SetLastError, 1) {
    set_last_error(a[0]);
    return 0;
}
STDCALL(kernel32, SetUnhandledExceptionFilter, 1) {
    const uint32_t prev = g_exception_filter;
    g_exception_filter = a[0];
    return prev;
}
STDCALL(kernel32, UnhandledExceptionFilter, 1) { return 1; }  // EXCEPTION_EXECUTE_HANDLER

// ---- time ----
STDCALL(kernel32, GetTickCount, 0) {
    return uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
STDCALL(kernel32, QueryPerformanceFrequency, 1) {
    wr64(a[0], 10000000);
    return 1;
}
STDCALL(kernel32, QueryPerformanceCounter, 1) {
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    wr64(a[0], uint64_t(ns / 100));
    return 1;
}
STDCALL(kernel32, GetSystemTimeAsFileTime, 1) {
    wr64(a[0], now_filetime());
    return 0;
}
STDCALL(kernel32, GetSystemTime, 1) {
    systemtime_now(a[0], false);
    return 0;
}
STDCALL(kernel32, GetLocalTime, 1) {
    systemtime_now(a[0], true);
    return 0;
}
STDCALL(kernel32, FileTimeToLocalFileTime, 2) {
    wr64(a[1], rd64(a[0]));
    return 1;
}
STDCALL(kernel32, FileTimeToSystemTime, 2) {
    const uint64_t ft = rd64(a[0]);
    const std::time_t tt = std::time_t(ft / 10000000ull - 11644473600ull);
    std::tm t{};
    gmtime_r(&tt, &t);
    write_systemtime(a[1], t, int((ft / 10000) % 1000));
    return 1;
}
STDCALL(kernel32, GetTimeZoneInformation, 1) {
    std::memset(rt::host_ptr(a[0]), 0, 172);
    return 0;  // TIME_ZONE_ID_UNKNOWN
}

// ---- structured exceptions ----
STDCALL(kernel32, RaiseException, 4) {
    if (a[0] == 0x406D1388) return 0;  // MSVC SetThreadName: only meaningful to debuggers
    rt::raise_exception(c, a[0], a[1], a[2], a[3]);
    return c->eax;
}
STDCALL(kernel32, RtlUnwind, 4) {
    rt::rtl_unwind(c, a[0], a[2], a[3]);
    return a[3];
}
