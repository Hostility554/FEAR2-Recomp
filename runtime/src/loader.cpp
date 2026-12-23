// Maps a module (the main exe, or a satellite engine DLL) into guest memory
// at its lifted base, checks it is the exact build the code was generated
// from, and points every IAT slot at a dispatchable thunk address for its
// shim. See runtime/src/modules.cpp for the RecompModule descriptors and the
// cross-module import linking that replaces some of those shim thunks with
// another module's lifted code directly.
#include <cstring>
#include <fstream>
#include <vector>

#include "recomp/host.h"
#include "recomp/startup_trace.h"
#include "recomp/sha256.h"

#if defined(__SWITCH2__)
// The main executable is loaded before guest workers start. Check the
// original thunk in register-indirect physics calls, never a patched IAT.
extern "C" { uint32_t fear2_physics_tls_thunk=0; }
#endif
namespace rt {

uint32_t guest_argv() {
    static const uint32_t v = [] {
        const uint32_t arr = heap_alloc(8, true);
        wr32(arr, guest_strdup("FEAR2.exe"));
        return arr;
    }();
    return v;
}

uint32_t guest_acmdln() {
    static const uint32_t s = guest_strdup("FEAR2.exe");
    return s;
}

namespace {

// A handful of msvcr80.dll "imports" are not functions at all: the compiler
// reads their IAT slot's stored value directly as a data pointer (no call
// instruction), then dereferences it (e.g. `mov eax,[iat]; mov eax,[eax]` for
// `_adjust_fdiv`, the legacy Pentium-FDIV-bug compensation flag, or
// `mov edx,[iat]; push [edx]` for `__argc`/`__argv`). Every other import gets
// a dispatch thunk in its IAT slot -- a logical key our function lookup
// recognizes, backed by no real memory at all -- so treating one of these
// the same way means the game dereferences an address in the unbacked thunk
// region and faults on ordinary guest memory access, not through any
// shimmed call we could log or report missing. Give these a real guest
// memory cell instead, holding the same value __getmainargs hands out.
bool data_import_value(const char* dll, const char* name, uint32_t& value) {
    if (!std::strcmp(dll, "msvcr80.dll")) {
        if (!std::strcmp(name, "_adjust_fdiv")) {
            value = 0;  // no FDIV compensation needed
            return true;
        }
        if (!std::strcmp(name, "__argc")) {
            value = kGuestArgc;
            return true;
        }
        if (!std::strcmp(name, "__argv")) {
            value = guest_argv();
            return true;
        }
        if (!std::strcmp(name, "_acmdln")) {
            value = guest_acmdln();
            return true;
        }
        return false;
    }
    if (!std::strcmp(dll, "msvcp80.dll")) {
        // std::basic_string<...>::npos, a static const size_t data member
        // (same IAT-slot-as-data pattern as msvcr80's _adjust_fdiv above),
        // not a function -- (size_t)-1, the usual "no match" sentinel.
        if (!std::strcmp(name, "?npos@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@2IB") ||
            !std::strcmp(name, "?npos@?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@2IB")) {
            value = 0xFFFFFFFFu;
            return true;
        }
        return false;
    }
    return false;
}

}  // namespace

bool load_module(const std::string& path, const RecompModule& module, std::string& error) {
    const char* tag = module.name[0] ? module.name : "exe";
    startup_trace("image.open.begin");
    std::ifstream in(path, std::ios::binary);
    startup_trace("image.open.end",in?1:0);
    if (!in) {
        error = "cannot open " + path;
        return false;
    }
    std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    startup_trace("image.read.end",0,file.size());
    const std::string sha = recomp::sha256_hex(file.data(), file.size());
    startup_trace("image.hash.end",sha==module.info->sha256?1:0);
    if (sha != module.info->sha256) {
        error = std::string(tag) + " does not match the recompiled build (sha256 " + sha + ")";
        return false;
    }

    auto u16 = [&](size_t o) { uint16_t v; std::memcpy(&v, file.data() + o, 2); return v; };
    auto u32 = [&](size_t o) { uint32_t v; std::memcpy(&v, file.data() + o, 4); return v; };
    const uint32_t pe = u32(0x3C);
    const uint16_t nsec = u16(pe + 6), opt_size = u16(pe + 20);
    const size_t opt = pe + 24;
    const uint32_t base = u32(opt + 28), size = u32(opt + 56), hdr_size = u32(opt + 60);
    if (base != module.info->image_base || size != module.info->image_size) {
        error = std::string(tag) + ": unexpected image layout";
        return false;
    }
    startup_trace("image.commit.begin",base,size);
    if (vm_alloc(base, size, true) != base) {
        error = std::string(tag) + ": image range is not available";
        return false;
    }
    startup_trace("image.commit.end",base,size);
    std::memcpy(host_ptr(base), file.data(), hdr_size);
    for (uint16_t i = 0; i < nsec; ++i) {
        const size_t s = opt + opt_size + i * 40;
        const uint32_t vsize = u32(s + 8), rva = u32(s + 12), raw = u32(s + 16), ptr = u32(s + 20);
        const uint32_t n = std::min(raw, vsize ? vsize : raw);
        if (ptr + uint64_t(n) <= file.size()) std::memcpy(host_ptr(base + rva), file.data() + ptr, n);
    }

    const uint32_t thunk_base = alloc_import_thunks(module.import_count);
    for (uint32_t i = 0; i < module.import_count; ++i) {
        const RecompImport& imp = module.import_table[i];
        uint32_t data_value;
        if (data_import_value(imp.dll, imp.name, data_value)) {
            const uint32_t cell = heap_alloc(4, true);
            wr32(cell, data_value);
            wr32(imp.iat, cell);
            continue;
        }
        const uint32_t thunk = thunk_base + i * 16;
        wr32(imp.iat, thunk);
        register_thunk(thunk, imp.fn);
#if defined(__SWITCH2__)
        if (imp.iat==0x66D19Cu && imp.name && !std::strcmp(imp.name,"TlsGetValue"))
            fear2_physics_tls_thunk=thunk;
#endif
    }
    register_module(module);
    startup_trace("image.ready",base,size);
    log("loaded %s %s (%u imports)", tag, path.c_str(), module.import_count);
    return true;
}

const RecompModule& main_module() {
    static const RecompModule m{"", &recomp_image_info, recomp_fn_table, recomp_fn_count,
                                 recomp_import_table, recomp_import_count, nullptr, 0};
    return m;
}

bool load_image(const std::string& exe_path, std::string& error) {
    return load_module(exe_path, main_module(), error);
}

}  // namespace rt
