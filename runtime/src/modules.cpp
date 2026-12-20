// Descriptors for the satellite engine DLL modules and the cross-module
// import link step.
//
// FEAR2.exe calls directly into three Lithtech engine satellite DLLs
// (GameDatabase.dll, LTMemory.dll, StringEditRuntime.dll) through their
// single exported factory functions. Each is lifted separately with
// `recomp lift --module <name>` (so its generated globals don't collide with
// the main exe's or each other's) and rebased offline with tools/pe_rebase.py
// to a non-overlapping guest base (all three share the same 0x10000000
// preferred base on disk). Once every module is loaded, link_cross_module_imports()
// rewrites the main exe's IAT thunks for these three DLLs to call the
// satellite's lifted code directly -- no host shim stands in for them.
//
// Deliberately NOT part of recomp_runtime (see runtime/CMakeLists.txt): this
// file is only compiled into the final `fear2` target, once the satellite
// DLLs' generated code exists to satisfy these externs. recomp_runtime and
// its own load_image()/main_module() (loader.cpp) stay usable by the lifter
// tests and the Switch 2 probe with no game code linked in at all.
#include <cstring>
#include <initializer_list>

#include "recomp/host.h"

// One block per satellite DLL, lifted with --module <name>: generated/src/table.c,
// imports.c, image_info.c and exports.c emit exactly these suffixed names.
#define RECOMP_DECLARE_MODULE(suf)                             \
    extern "C" {                                               \
    extern const RecompFnEntry recomp_fn_table_##suf[];         \
    extern const uint32_t recomp_fn_count_##suf;                \
    extern const RecompImport recomp_import_table_##suf[];      \
    extern const uint32_t recomp_import_count_##suf;            \
    extern const RecompImageInfo recomp_image_info_##suf;       \
    extern const RecompExport recomp_export_table_##suf[];      \
    extern const uint32_t recomp_export_count_##suf;            \
    }

RECOMP_DECLARE_MODULE(gamedatabase)
RECOMP_DECLARE_MODULE(ltmemory)
RECOMP_DECLARE_MODULE(stringeditruntime)
RECOMP_DECLARE_MODULE(gameclient)
RECOMP_DECLARE_MODULE(gameserver)
RECOMP_DECLARE_MODULE(clientfx)
#undef RECOMP_DECLARE_MODULE

namespace rt {

#define RECOMP_MODULE_ACCESSOR(fn_ident, suf, literal_name)                                           \
    const RecompModule& fn_ident() {                                                                   \
        static const RecompModule m{literal_name,       &recomp_image_info_##suf,                      \
                                     recomp_fn_table_##suf, recomp_fn_count_##suf,                       \
                                     recomp_import_table_##suf, recomp_import_count_##suf,               \
                                     recomp_export_table_##suf, recomp_export_count_##suf};               \
        return m;                                                                                       \
    }

RECOMP_MODULE_ACCESSOR(gamedatabase_module, gamedatabase, "gamedatabase")
RECOMP_MODULE_ACCESSOR(ltmemory_module, ltmemory, "ltmemory")
RECOMP_MODULE_ACCESSOR(stringeditruntime_module, stringeditruntime, "stringeditruntime")
RECOMP_MODULE_ACCESSOR(gameclient_module, gameclient, "gameclient")
RECOMP_MODULE_ACCESSOR(gameserver_module, gameserver, "gameserver")
RECOMP_MODULE_ACCESSOR(clientfx_module, clientfx, "clientfx")
#undef RECOMP_MODULE_ACCESSOR

namespace {

// imp.dll is already lower-cased by the lifter (e.g. "gamedatabase.dll").
// The matching module's --module name is that filename without ".dll".
std::string module_name_for_dll(const std::string& dll) {
    constexpr char kSuffix[] = ".dll";
    constexpr size_t kSuffixLen = sizeof(kSuffix) - 1;
    if (dll.size() <= kSuffixLen || dll.compare(dll.size() - kSuffixLen, kSuffixLen, kSuffix) != 0) return {};
    return dll.substr(0, dll.size() - kSuffixLen);
}

const RecompExport* find_export_by(const RecompModule& m, const char* name, uint16_t ordinal) {
    for (uint32_t i = 0; i < m.export_count; ++i) {
        const RecompExport& e = m.export_table[i];
        const bool match = !name ? e.ordinal == ordinal : e.name[0] && std::strcmp(name, e.name) == 0;
        if (match) return &e;
    }
    return nullptr;
}

const RecompExport* find_export(const RecompModule& m, const RecompImport& imp) {
    return find_export_by(m, imp.name[0] ? imp.name : nullptr, imp.ordinal);
}

}  // namespace

// For GetProcAddress against a lazily loaded lifted module (gameclient/
// gameserver -- see shims/kernel32/process.cpp): the export's va is already
// the real lifted function's guest address, directly callable the same way
// any other GetProcAddress result is (an indirect call through it dispatches
// via recomp_call/lookup(), which finds it since load_module() registered
// the module's whole fn_table already).
uint32_t find_module_export(const RecompModule& m, const char* name, uint16_t ordinal) {
    const RecompExport* e = find_export_by(m, name, ordinal);
    return e && e->va ? e->va : 0;
}

void reserve_lazy_module_ranges() {
    for (const RecompModule* m : {&gameclient_module(), &gameserver_module(), &clientfx_module()}) {
        const uint32_t base = m->info->image_base, size = m->info->image_size;
        if (vm_alloc(base, size, false) == base) log("reserved %s image range 0x%08X-0x%08X", m->name, base, base + size);
        else log("warning: cannot reserve %s image range 0x%08X-0x%08X", m->name, base, base + size);
    }
}

void link_cross_module_imports(const RecompModule& module) {
    for (uint32_t i = 0; i < module.import_count; ++i) {
        const RecompImport& imp = module.import_table[i];
        const std::string wanted = module_name_for_dll(imp.dll);
        if (wanted.empty()) continue;
        const RecompModule* target = find_module(wanted);
        if (!target || !target->export_table) continue;
        const RecompExport* exp = find_export(*target, imp);
        if (!exp || !exp->va) continue;  // no match, or a forwarder (not supported)
        recomp_fn fn = lookup(exp->va);
        if (!fn) {
            log("link_cross_module_imports: %s!%s (module %s) resolved to 0x%08X, which is not a lifted function",
                imp.dll, imp.name[0] ? imp.name : "(ordinal)", target->name, exp->va);
            continue;
        }
        // load_module() already pointed this slot's IAT entry at a thunk address;
        // only the thunk's target function changes, from the shim to this module's own code.
        register_thunk(rd32(imp.iat), fn);
    }
}

namespace {

// FEAR2.exe, GameDatabase.dll and StringEditRuntime.dll each call these two
// Lithtech factory exports (GetILTMemory, LTGetIDatabaseMgr) as a direct call
// to the generated weak-stub symbol baked in at lift time
// (`imp_<dll>__<mangled-name>(c)`, see generated/src/gen_0004.c), the exact
// same shape an ordinary Win32 import has -- never through an IAT slot.
// link_cross_module_imports()'s runtime thunk patching only ever changes
// what an IAT slot's *thunk* dispatches to, so it has no effect on this call
// shape at all. Override the weak stubs the same way a host-side shim does,
// resolving the target module's already-lifted function once (lazily, since
// module registration order is not fixed) and invoking it with rt::invoke,
// the same primitive a host shim uses to call back into guest code.
uint32_t resolve_factory(const char* module_name, const char* export_name) {
    const RecompModule* target = find_module(module_name);
    if (!target || !target->export_table) fatal("cross-module factory: module '%s' not loaded", module_name);
    for (uint32_t i = 0; i < target->export_count; ++i) {
        const RecompExport& e = target->export_table[i];
        if (e.name && std::strcmp(e.name, export_name) == 0) {
            if (!e.va) fatal("cross-module factory: %s!%s is a forwarder, not supported", module_name, export_name);
            return e.va;
        }
    }
    fatal("cross-module factory: %s!%s not found", module_name, export_name);
}

}  // namespace

extern "C" void imp_ltmemory__GetILTMemory__YAPAVILTMemory__XZ(X86* c) {
    static const uint32_t target = resolve_factory("ltmemory", "?GetILTMemory@@YAPAVILTMemory@@XZ");
    c->eax = invoke(c, target, {}, false);
    c->esp += 4;
}

extern "C" void imp_gamedatabase__LTGetIDatabaseMgr__YAPAVIDatabaseMgr__XZ(X86* c) {
    static const uint32_t target = resolve_factory("gamedatabase", "?LTGetIDatabaseMgr@@YAPAVIDatabaseMgr@@XZ");
    c->eax = invoke(c, target, {}, false);
    c->esp += 4;
}

// GameClient.dll also calls this third LithTech factory export the same way.
extern "C" void imp_gamedatabase__LTGetIDatabaseCreatorMgr__YAPAVIDatabaseCreatorMgr__XZ(X86* c) {
    static const uint32_t target = resolve_factory("gamedatabase", "?LTGetIDatabaseCreatorMgr@@YAPAVIDatabaseCreatorMgr@@XZ");
    c->eax = invoke(c, target, {}, false);
    c->esp += 4;
}

}  // namespace rt
