// Host-side runtime API used by shims and the platform layer (C++ only).
#pragma once

#include <cstdint>
#if defined(__SWITCH__)
#include <atomic>
#endif
#include <functional>
#include <string>

#include "recomp/runtime.h"

namespace rt {

// ---- guest virtual memory (memory.cpp) ----
constexpr uint32_t kPage = 0x1000;
constexpr uint32_t kGranularity = 0x10000;
constexpr uint32_t kThunkBase = 0xFFF00000;  // import thunks (dispatch only, never executed)
constexpr uint32_t kReturnSentinel = 0xFFEFFFF0;  // return address for host -> guest calls

bool mem_init();
// Reserves and commits [addr, addr+size). addr 0 picks a free range. Returns 0 on failure.
uint32_t vm_alloc(uint32_t addr, uint32_t size, bool commit);
bool vm_free(uint32_t addr, uint32_t size, bool release);
// Information about the region containing addr, for VirtualQuery.
struct VmInfo { uint32_t base, alloc_base, size; bool committed, free; };
VmInfo vm_query(uint32_t addr);
bool guest_span_backed(uint32_t addr, uint32_t size);
// Host memory backing committed guest pages (Horizon, where commits are real); 0 elsewhere.
uint64_t committed_bytes();

inline uint8_t* host_ptr(uint32_t a) { return recomp_mem + a; }
inline const char* host_str(uint32_t a) { return a ? reinterpret_cast<const char*>(recomp_mem + a) : nullptr; }
uint32_t guest_strdup(const std::string& s);  // allocated from the runtime heap

// A single, shared argc/argv for the one place the game never sees real
// command-line arguments on Switch: __getmainargs's out-params and the
// __argc/__argv data imports (loader.cpp) both read the same storage here,
// so they can never disagree with each other.
constexpr uint32_t kGuestArgc = 1;
uint32_t guest_argv();  // address of a {argv[0]="FEAR2.exe", NULL} array
uint32_t guest_acmdln();  // address of a "FEAR2.exe" guest string

// ---- guest heap (heap.cpp): used by HeapAlloc/malloc shims ----
uint32_t heap_alloc(uint32_t size, bool zero = false);
void heap_free(uint32_t p);
uint32_t heap_realloc(uint32_t p, uint32_t size);
uint32_t heap_size(uint32_t p);

// ---- image / modules (loader.cpp, modules.cpp) ----
// The main exe's own generated tables (unsuffixed: recomp_fn_table etc.) plus
// its image_info, wrapped once and reused by load_image() and the lookup
// registry alike.
bool load_image(const std::string& exe_path, std::string& error);

// One loaded guest module: the main exe or a satellite engine DLL (Lithtech's
// GameDatabase.dll/LTMemory.dll/StringEditRuntime.dll, lifted separately with
// recomp lift --module <name> so their generated globals don't collide).
// modules.cpp builds one of these per lifted image from its generated tables.
struct RecompModule {
    const char* name = "";  // "" for the main exe; otherwise the --module name used to lift it
    const RecompImageInfo* info = nullptr;
    const RecompFnEntry* fn_table = nullptr;
    uint32_t fn_count = 0;
    const RecompImport* import_table = nullptr;
    uint32_t import_count = 0;
    const RecompExport* export_table = nullptr;  // may be null: no exports
    uint32_t export_count = 0;
};

// The main exe's own module descriptor (unsuffixed generated globals).
const RecompModule& main_module();
// A satellite DLL's descriptor, by its --module name ("gamedatabase", "ltmemory",
// "stringeditruntime"). Declared in modules.cpp, one function per lifted DLL,
// since each refers to that DLL's own suffixed extern globals directly.
const RecompModule& gamedatabase_module();
const RecompModule& ltmemory_module();
const RecompModule& stringeditruntime_module();
// gameclient/gameserver are loaded lazily (LoadLibraryA at runtime, not a
// static import -- see shims/kernel32/process.cpp), but their descriptors
// are the same shape and come from the same lift process as the other three.
const RecompModule& gameclient_module();
const RecompModule& gameserver_module();
const RecompModule& clientfx_module();

// Maps a module's file at its image_info's base, checks the SHA-256 matches
// what was lifted, and points every IAT slot at a dispatchable thunk for its
// shim (or, after link_cross_module_imports(), at another module's lifted
// export directly). Every loaded module must stay registered (lookup() and
// recomp_call() search across all of them), so this also registers it.
bool load_module(const std::string& path, const RecompModule& module, std::string& error);
// Makes a module's lifted functions visible to lookup()/recomp_call() without
// mapping a file. load_module() calls this; load_image() does too, for the
// main exe, since it still uses its own historical loading path in loader.cpp.
void register_module(const RecompModule& module);
// Finds a previously registered module by its --module name ("" = main exe).
const RecompModule* find_module(const std::string& name);
// For every import of `module` whose dll matches a loaded satellite module
// (by file name, case-insensitively) and whose name/ordinal is in that
// module's export table, re-points the import's thunk at the exported
// function's own lifted code instead of its (normally unimplemented) host
// shim. Call once after every satellite DLL is loaded and before entering
// the guest. Imports with no matching loaded module or export are left alone
// -- they still dispatch to shims/ or recomp_missing_import as usual.
void link_cross_module_imports(const RecompModule& module);
// Looks up a lifted module's own export by name (ordinal ignored) or by
// ordinal (name == nullptr), returning its guest VA (0 if not found/a
// forwarder). For GetProcAddress against a dynamically loaded module.
uint32_t find_module_export(const RecompModule& m, const char* name, uint16_t ordinal);
// Reserves (uncommitted) the fixed image ranges of the lazily loaded modules
// so the guest heap cannot grow into them before LoadLibraryA maps them.
void reserve_lazy_module_ranges();

// ---- threads (thread.cpp) ----
struct Thread;
X86* current_cpu();
Thread* current_thread();
uint32_t current_thread_id();
X86* create_main_thread();
uint32_t current_teb();
// Starts a guest thread at entry(param) (stdcall). Returns the thread id.
// on_exit runs on the thread after the entry returns or ExitThread is called.
uint32_t start_thread(uint32_t entry, uint32_t param, uint32_t stack_size, bool suspended,
                      std::function<void(uint32_t)> on_exit);
// Decrements the suspend count; returns the previous count or -1.
int resume_thread(uint32_t id);
[[noreturn]] void exit_current_thread(uint32_t code);

// ---- dispatch (dispatch.cpp) ----
recomp_fn lookup(uint32_t addr);
// Calls a guest function from host code: args pushed right to left (stdcall/cdecl
// by `callee_pops`), returns eax.
uint32_t invoke(X86* c, uint32_t addr, std::initializer_list<uint32_t> args, bool callee_pops);
void register_thunk(uint32_t addr, recomp_fn fn);
// Where unknown call targets are appended (for --entries on the next lift).
void set_discovery_log(const std::string& path);
// Allocates a guest address that dispatches to fn (COM vtable slots, callbacks).
uint32_t alloc_thunk(recomp_fn fn);
// Replaces a lifted function for calls that go through dispatch (indirect
// calls: vtables, function pointers). Returns the original lifted function so
// the override can call it. Direct calls between lifted functions are unaffected.
recomp_fn override_function(uint32_t addr, recomp_fn fn);
// Start address of the lifted function containing addr (0 if none) — profiling.
uint32_t containing_function(uint32_t addr);
// Diagnostic: log the next `count` indirect calls from GameClient/GameServer
// into FEAR2.exe (caller, target, ecx, first args, eax result).
void arm_call_trace(int count);
// Reserves `count` contiguous import-thunk slots (16 bytes each) and returns
// the base address; load_image()/load_module() call this once per module so
// several modules' IAT thunks never collide. Shares the kThunkBase region with
// alloc_thunk(), which starts well above any plausible total import count.
uint32_t alloc_import_thunks(uint32_t count);
// Forces this thread's lookup() cache to a known-fresh state instead of
// relying on thread_local zero-initialization. See its definition in
// dispatch.cpp for why a thread not created through the exact runtime hooks
// MinGW's emutls expects can read that thread_local pointer back as
// live-but-garbage instead of null.
void reset_lookup_cache_for_current_thread();

// ---- SEH (seh.cpp) ----
// Called with esp at the RaiseException/RtlUnwind return address.
void raise_exception(X86* c, uint32_t code, uint32_t flags, uint32_t nparams, uint32_t params);
void rtl_unwind(X86* c, uint32_t target_frame, uint32_t record, uint32_t retval);

// ---- misc ----
[[noreturn]] void fatal(const char* fmt, ...);
void install_crash_handler();
void dump_watch();  // watch.cpp  // signal handler with a guest-aware report
void log(const char* fmt, ...);
// In-process sampling profiler (runtime/src/profiler.cpp); logs hot spots every 10 s.
void start_profiler();
#if defined(__SWITCH__)
extern std::atomic<bool> profile_indirect_enabled;
extern thread_local std::atomic<uint64_t> profile_indirect_context;
void profile_register_thread(uint32_t entry, uint32_t guest_id);
void profile_unregister_thread();
#endif
std::string game_dir();
void set_game_dir(const std::string& d);

}  // namespace rt
