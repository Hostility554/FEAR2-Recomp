// msvcp80.dll's std::basic_string<char>/<wchar_t> and std::allocator<char>,
// the first C++ STL ABI surface this project needs: GameClient.dll (unlike
// FEAR2.exe's own more C-style Lithtech core) uses std::string directly and
// extensively. Mangled C++ names can't be token-pasted into an identifier by
// STDCALL/CDECL, so these shims use MANGLED() or MANGLED_CDECL() with the lifter's own
// already-sanitized weak-stub identifier (read off generated imports.c)
// passed in directly -- see shim.h's own comment on that macro.
//
// Layout matched here is MSVC 2005's (VC8) release ABI, 32-bit:
//   offset 0:  _Alval  (std::allocator member, 4 bytes with padding -- VC8
//                        stores it as a member, not an empty base)
//   offset 4:  _Bx     (16 bytes: either the inline SSO buffer, or -- once
//                        the string outgrows it -- a heap pointer in the
//                        first 4 bytes)
//   offset 20: _Mysize (uint32, current length, not counting the terminator)
//   offset 24: _Myres  (uint32, current capacity, not counting the
//                        terminator; <= the SSO threshold means the string
//                        is still using the inline buffer)
// Total 28 bytes. Verified against GameClient's own inlined code (e.g.
// 0x1047129C: string at esi+0x34, `cmp [esi+0x4C], 0x10` then data at
// [edi+4]). The earlier 24-byte layout made every shimmed string read/write
// 4 bytes off, so names built by the shim came back empty to inlined game
// code (weapon muzzle socket -> shots fired from the origin).
// This has to be bit-exact: unlike iostream-style classes, compiled
// game code inlines its own reads of these fields directly (size(), c_str()
// for the SSO case, etc.) instead of calling into msvcp80.dll for them, so
// getting the layout right matters even though we provide every exported
// function too.
#include <algorithm>
#include <cstring>
#include <vector>

#include "../shim.h"

namespace {

constexpr uint32_t kBxBytes = 16;
constexpr uint32_t kBxOffset = 4;     // _Bx follows the 4-byte allocator member
constexpr uint32_t kObjectBytes = 28;

uint32_t sso_cap(uint32_t elem) { return kBxBytes / elem - 1; }

// _Bx: inline buffer, or the heap pointer in its first 4 bytes.
uint32_t str_bx(uint32_t t) { return t + kBxOffset; }
uint32_t str_heap(uint32_t t) { return rd32(str_bx(t)); }
void str_set_heap(uint32_t t, uint32_t p) { wr32(str_bx(t), p); }
uint32_t str_mysize(uint32_t t) { return rd32(t + kBxOffset + 16); }
uint32_t str_myres(uint32_t t) { return rd32(t + kBxOffset + 20); }
void str_set_mysize(uint32_t t, uint32_t n) { wr32(t + kBxOffset + 16, n); }
void str_set_myres(uint32_t t, uint32_t n) { wr32(t + kBxOffset + 20, n); }

// Guest address of the string's character buffer: the inline buffer while
// still in SSO, or the heap pointer stored in _Bx once it has grown past that.
uint32_t str_data(uint32_t t, uint32_t elem) { return str_myres(t) <= sso_cap(elem) ? str_bx(t) : str_heap(t); }

uint32_t elem_get(uint32_t addr, uint32_t i, uint32_t elem) { return elem == 1 ? rd8(addr + i) : rd16(addr + i * 2); }
void elem_set(uint32_t addr, uint32_t i, uint32_t v, uint32_t elem) {
    if (elem == 1) wr8(addr + i, uint8_t(v));
    else wr16(addr + i * 2, uint16_t(v));
}

uint32_t cstr_len(uint32_t s, uint32_t elem) {
    uint32_t n = 0;
    while (elem_get(s, n, elem)) ++n;
    return n;
}
uint32_t guest_strlen_c(uint32_t s) { return cstr_len(s, 1); }

// Releases any heap buffer and resets to an empty SSO string.
void str_tidy(uint32_t t, uint32_t elem) {
    if (str_myres(t) > sso_cap(elem)) rt::heap_free(str_heap(t));
    elem_set(str_bx(t), 0, 0, elem);
    str_set_mysize(t, 0);
    str_set_myres(t, sso_cap(elem));
}

// Ensures room for `len` elements (not counting the terminator), freeing any
// existing heap buffer first. Returns the (possibly new) data address;
// leaves _Mysize for the caller to set once the content is actually copied.
uint32_t str_reserve(uint32_t t, uint32_t elem, uint32_t len) {
    const uint32_t old_myres = str_myres(t);
    if (len <= sso_cap(elem)) {
        if (old_myres > sso_cap(elem)) rt::heap_free(str_heap(t));
        str_set_myres(t, sso_cap(elem));
        return str_bx(t);
    }
    const uint32_t buf = rt::heap_alloc((len + 1) * elem);
    if (old_myres > sso_cap(elem)) rt::heap_free(str_heap(t));
    str_set_heap(t, buf);
    str_set_myres(t, len);
    return buf;
}

// Copies `len` elements from a guest address into the string (growing/
// shrinking storage as needed), null-terminates, and sets _Mysize.
void str_assign_from_guest(uint32_t t, uint32_t elem, uint32_t src, uint32_t len) {
    // assign(data()+offset, n) may alias the buffer freed by reserve.
    const uint32_t base = str_data(t, elem);
    if (src >= base && src - base <= str_mysize(t) * elem && len <= str_myres(t)) {
        if (len) std::memmove(rt::host_ptr(base), rt::host_ptr(src), len * elem);
        elem_set(base, len, 0, elem);
        str_set_mysize(t, len);
        return;
    }
    const uint32_t dst = str_reserve(t, elem, len);
    if (dst != src) for (uint32_t i = 0; i < len; ++i) elem_set(dst, i, elem_get(src, i, elem), elem);
    elem_set(dst, len, 0, elem);
    str_set_mysize(t, len);
}

// Appends `len` elements from a guest address onto the string's existing
// content.
void str_append_from_guest(uint32_t t, uint32_t elem, uint32_t src, uint32_t len) {
    const uint32_t old_len = str_mysize(t);
    const uint32_t old_data = str_data(t, elem);
    // Snapshot before growing invalidates it (str_reserve may move/free the buffer).
    const bool alias = src >= old_data && src - old_data <= old_len * elem;
    std::vector<uint32_t> tmp(old_len + (alias ? len : 0));
    if (alias) for (uint32_t i = 0; i < len; ++i) tmp[old_len+i] = elem_get(src, i, elem);
    for (uint32_t i = 0; i < old_len; ++i) tmp[i] = elem_get(old_data, i, elem);
    const uint32_t dst = str_reserve(t, elem, old_len + len);
    for (uint32_t i = 0; i < old_len; ++i) elem_set(dst, i, tmp[i], elem);
    for (uint32_t i = 0; i < len; ++i) elem_set(dst, old_len + i, alias ? tmp[old_len+i] : elem_get(src, i, elem), elem);
    elem_set(dst, old_len + len, 0, elem);
    str_set_mysize(t, old_len + len);
}

constexpr uint32_t kNpos = 0xFFFFFFFFu;

// find(needle starting at src, searching from `from`); search_len bytes
// long (a single character when search_len==1).
uint32_t str_find(uint32_t t, uint32_t elem, uint32_t src, uint32_t search_len, uint32_t from) {
    const uint32_t hay = str_data(t, elem), n = str_mysize(t);
    if (search_len == 0) return from <= n ? from : kNpos;
    if (from >= n || search_len > n - from) return kNpos;
    for (uint32_t i = from; i + search_len <= n; ++i) {
        uint32_t j = 0;
        for (; j < search_len; ++j)
            if (elem_get(hay, i + j, elem) != elem_get(src, j, elem)) break;
        if (j == search_len) return i;
    }
    return kNpos;
}

uint32_t str_rfind(uint32_t t, uint32_t elem, uint32_t src, uint32_t search_len, uint32_t from) {
    const uint32_t hay = str_data(t, elem), n = str_mysize(t);
    if (search_len == 0) return std::min(from, n);
    if (search_len > n) return kNpos;
    const uint32_t last_start = std::min(from, n - search_len);
    for (uint32_t i = last_start + 1; i-- > 0;) {
        uint32_t j = 0;
        for (; j < search_len; ++j)
            if (elem_get(hay, i + j, elem) != elem_get(src, j, elem)) break;
        if (j == search_len) return i;
    }
    return kNpos;
}

uint32_t str_find_last_of(uint32_t t, uint32_t elem, uint32_t ch, uint32_t from) {
    const uint32_t hay = str_data(t, elem), n = str_mysize(t);
    if (n == 0) return kNpos;
    for (uint32_t i = std::min(from, n - 1) + 1; i-- > 0;)
        if (elem_get(hay, i, elem) == ch) return i;
    return kNpos;
}

}  // namespace

// ==== std::allocator<char> (stateless -- our own heap directly) ====
MANGLED(imp_msvcp80___0__allocator_D_std__QAE_XZ, msvcp80, "??0?$allocator@D@std@@QAE@XZ", 267, 0) { return c->ecx; }
MANGLED(imp_msvcp80___0__allocator_D_std__QAE_ABV01__Z, msvcp80, "??0?$allocator@D@std@@QAE@ABV01@@Z", 266, 1) {
    return c->ecx;
}
MANGLED(imp_msvcp80__allocate___allocator_D_std__QAEPADI_Z, msvcp80, "?allocate@?$allocator@D@std@@QAEPADI@Z", 1510,
        1) {
    return rt::heap_alloc(a[0]);
}
MANGLED(imp_msvcp80__deallocate___allocator_D_std__QAEXPADI_Z, msvcp80, "?deallocate@?$allocator@D@std@@QAEXPADI@Z",
        1669, 2) {
    rt::heap_free(a[0]);
    return 0;
}
MANGLED(imp_msvcp80__max_size___allocator_D_std__QBEIXZ, msvcp80, "?max_size@?$allocator@D@std@@QBEIXZ", 2425, 0) {
    return 0xFFFFFFFFu;
}

// ==== std::basic_string<char> ====
MANGLED(imp_msvcp80___0__basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAE_XZ, msvcp80,
        "??0?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE@XZ", 382, 0) {
    str_set_myres(c->ecx, sso_cap(1));
    str_set_mysize(c->ecx, 0);
    wr8(str_bx(c->ecx), 0);
    return c->ecx;
}
MANGLED(imp_msvcp80___0__basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAE_PBD_Z, msvcp80,
        "??0?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE@PBD@Z", 377, 1) {
    str_set_myres(c->ecx, sso_cap(1));
    str_set_mysize(c->ecx, 0);
    str_assign_from_guest(c->ecx, 1, a[0], guest_strlen_c(a[0]));
    return c->ecx;
}
MANGLED(imp_msvcp80___0__basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAE_ABV01__Z, msvcp80,
        "??0?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE@ABV01@@Z", 370, 1) {
    str_set_myres(c->ecx, sso_cap(1));
    str_set_mysize(c->ecx, 0);
    str_assign_from_guest(c->ecx, 1, str_data(a[0], 1), str_mysize(a[0]));
    return c->ecx;
}
MANGLED(imp_msvcp80___1__basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAE_XZ, msvcp80,
        "??1?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE@XZ", 606, 0) {
    if (str_myres(c->ecx) > sso_cap(1)) rt::heap_free(str_heap(c->ecx));
    return 0;
}
MANGLED(imp_msvcp80___4__basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAEAAV01_ABV01__Z, msvcp80,
        "??4?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV01@ABV01@@Z", 690, 1) {
    if (c->ecx != a[0]) str_assign_from_guest(c->ecx, 1, str_data(a[0], 1), str_mysize(a[0]));
    return c->ecx;
}
MANGLED(imp_msvcp80___4__basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAEAAV01_PBD_Z, msvcp80,
        "??4?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV01@PBD@Z", 692, 1) {
    str_assign_from_guest(c->ecx, 1, a[0], guest_strlen_c(a[0]));
    return c->ecx;
}
MANGLED(imp_msvcp80___4__basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAEAAV01_D_Z, msvcp80,
        "??4?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV01@D@Z", 691, 1) {
    const uint32_t dst = str_reserve(c->ecx, 1, 1);
    wr8(dst, uint8_t(a[0]));
    wr8(dst + 1, 0);
    str_set_mysize(c->ecx, 1);
    return c->ecx;
}
MANGLED(imp_msvcp80___A__basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAEAADI_Z, msvcp80,
        "??A?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAADI@Z", 840, 1) {
    return str_data(c->ecx, 1) + a[0];
}
MANGLED(imp_msvcp80___Y__basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAEAAV01_ABV01__Z, msvcp80,
        "??Y?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV01@ABV01@@Z", 860, 1) {
    str_append_from_guest(c->ecx, 1, str_data(a[0], 1), str_mysize(a[0]));
    return c->ecx;
}
MANGLED(imp_msvcp80___Y__basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAEAAV01_PBD_Z, msvcp80,
        "??Y?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV01@PBD@Z", 862, 1) {
    str_append_from_guest(c->ecx, 1, a[0], guest_strlen_c(a[0]));
    return c->ecx;
}
MANGLED(imp_msvcp80___Y__basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAEAAV01_D_Z, msvcp80,
        "??Y?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV01@D@Z", 861, 1) {
    const uint8_t ch = uint8_t(a[0]);
    const uint32_t old_len = str_mysize(c->ecx);
    const uint32_t dst = str_reserve(c->ecx, 1, old_len + 1);
    wr8(dst + old_len, ch);
    wr8(dst + old_len + 1, 0);
    str_set_mysize(c->ecx, old_len + 1);
    return c->ecx;
}
MANGLED(imp_msvcp80__append___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAEAAV12_PBD_Z, msvcp80,
        "?append@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV12@PBD@Z", 1521, 1) {
    str_append_from_guest(c->ecx, 1, a[0], guest_strlen_c(a[0]));
    return c->ecx;
}
MANGLED(imp_msvcp80__append___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAEAAV12_PBDI_Z, msvcp80,
        "?append@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV12@PBDI@Z", 1522, 2) {
    str_append_from_guest(c->ecx, 1, a[0], a[1]);
    return c->ecx;
}
MANGLED(imp_msvcp80__assign___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAEAAV12_PBD_Z, msvcp80,
        "?assign@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV12@PBD@Z", 1542, 1) {
    str_assign_from_guest(c->ecx, 1, a[0], guest_strlen_c(a[0]));
    return c->ecx;
}
MANGLED(imp_msvcp80__assign___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAEAAV12_PBDI_Z, msvcp80,
        "?assign@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV12@PBDI@Z", 1543, 2) {
    str_assign_from_guest(c->ecx, 1, a[0], a[1]);
    return c->ecx;
}
MANGLED(imp_msvcp80__c_str___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QBEPBDXZ, msvcp80,
        "?c_str@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBEPBDXZ", 1581, 0) {
    return str_data(c->ecx, 1);
}
MANGLED(imp_msvcp80__clear___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAEXXZ, msvcp80,
        "?clear@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEXXZ", 1597, 0) {
    str_tidy(c->ecx, 1);
    return 0;
}
MANGLED(imp_msvcp80__length___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QBEIXZ, msvcp80,
        "?length@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBEIXZ", 2385, 0) {
    return str_mysize(c->ecx);
}
MANGLED(imp_msvcp80__size___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QBEIXZ, msvcp80,
        "?size@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBEIXZ", 2918, 0) {
    return str_mysize(c->ecx);
}
MANGLED(imp_msvcp80__reserve___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAEXI_Z, msvcp80,
        "?reserve@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEXI@Z", 2777, 1) {
    if (a[0] > str_myres(c->ecx)) {
        const uint32_t len = str_mysize(c->ecx);
        const uint32_t old_data = str_data(c->ecx, 1);
        std::vector<uint8_t> tmp(len);
        for (uint32_t i = 0; i < len; ++i) tmp[i] = uint8_t(elem_get(old_data, i, 1));
        const uint32_t dst = str_reserve(c->ecx, 1, a[0]);
        for (uint32_t i = 0; i < len; ++i) elem_set(dst, i, tmp[i], 1);
        elem_set(dst, len, 0, 1);
        str_set_mysize(c->ecx, len);
    }
    return 0;
}
MANGLED(imp_msvcp80__resize___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAEXI_Z, msvcp80,
        "?resize@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEXI@Z", 2781, 1) {
    const uint32_t old_len = str_mysize(c->ecx);
    const uint32_t new_len = a[0];
    if (new_len <= old_len) {
        str_set_mysize(c->ecx, new_len);
        elem_set(str_data(c->ecx, 1), new_len, 0, 1);
        return 0;
    }
    const uint32_t old_data = str_data(c->ecx, 1);
    std::vector<uint8_t> tmp(old_len);
    for (uint32_t i = 0; i < old_len; ++i) tmp[i] = uint8_t(elem_get(old_data, i, 1));
    const uint32_t dst = str_reserve(c->ecx, 1, new_len);
    for (uint32_t i = 0; i < old_len; ++i) elem_set(dst, i, tmp[i], 1);
    for (uint32_t i = old_len; i < new_len; ++i) elem_set(dst, i, 0, 1);
    elem_set(dst, new_len, 0, 1);
    str_set_mysize(c->ecx, new_len);
    return 0;
}
MANGLED(imp_msvcp80__swap___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAEXAAV12__Z, msvcp80,
        "?swap@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEXAAV12@@Z", 2970, 1) {
    uint8_t tmp[kObjectBytes];
    std::memcpy(tmp, rt::host_ptr(c->ecx), kObjectBytes);
    std::memcpy(rt::host_ptr(c->ecx), rt::host_ptr(a[0]), kObjectBytes);
    std::memcpy(rt::host_ptr(a[0]), tmp, kObjectBytes);
    return 0;
}
MANGLED(imp_msvcp80__find___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QBEIDI_Z, msvcp80,
        "?find@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBEIDI@Z", 2013, 2) {
    const uint8_t ch = uint8_t(a[0]);
    const uint32_t hay = str_data(c->ecx, 1), n = str_mysize(c->ecx);
    for (uint32_t i = a[1]; i < n; ++i)
        if (rd8(hay + i) == ch) return i;
    return kNpos;
}
MANGLED(imp_msvcp80__find___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QBEIPBDI_Z, msvcp80,
        "?find@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBEIPBDI@Z", 2014, 2) {
    return str_find(c->ecx, 1, a[0], guest_strlen_c(a[0]), a[1]);
}
MANGLED(imp_msvcp80__find_last_of___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QBEIDI_Z, msvcp80,
        "?find_last_of@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBEIDI@Z", 2064, 2) {
    return str_find_last_of(c->ecx, 1, a[0], a[1]);
}
MANGLED(imp_msvcp80__rfind___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QBEIDI_Z, msvcp80,
        "?rfind@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBEIDI@Z", 2788, 2) {
    const uint8_t ch = uint8_t(a[0]);
    const uint32_t hay = str_data(c->ecx, 1), n = str_mysize(c->ecx);
    if (n == 0) return kNpos;
    for (uint32_t i = std::min(a[1], n - 1) + 1; i-- > 0;)
        if (rd8(hay + i) == ch) return i;
    return kNpos;
}
MANGLED(imp_msvcp80__rfind___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QBEIPBDI_Z, msvcp80,
        "?rfind@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBEIPBDI@Z", 2789, 2) {
    return str_rfind(c->ecx, 1, a[0], guest_strlen_c(a[0]), a[1]);
}
MANGLED(imp_msvcp80__rfind___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QBEIPBDII_Z, msvcp80,
        "?rfind@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBEIPBDII@Z", 2790, 3) {
    return str_rfind(c->ecx, 1, a[0], a[2], a[1]);
}

// ==== std::basic_string<wchar_t> (a smaller subset -- only what's imported) ====
MANGLED(imp_msvcp80___0__basic_string__WU__char_traits__W_std__V__allocator__W_2__std__QAE_XZ, msvcp80,
        "??0?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QAE@XZ", 408, 0) {
    str_set_myres(c->ecx, sso_cap(2));
    str_set_mysize(c->ecx, 0);
    wr16(str_bx(c->ecx), 0);
    return c->ecx;
}
MANGLED(imp_msvcp80___0__basic_string__WU__char_traits__W_std__V__allocator__W_2__std__QAE_PB_W_Z, msvcp80,
        "??0?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QAE@PB_W@Z", 403, 1) {
    str_set_myres(c->ecx, sso_cap(2));
    str_set_mysize(c->ecx, 0);
    str_assign_from_guest(c->ecx, 2, a[0], cstr_len(a[0], 2));
    return c->ecx;
}
MANGLED(imp_msvcp80___0__basic_string__WU__char_traits__W_std__V__allocator__W_2__std__QAE_ABV01__Z, msvcp80,
        "??0?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QAE@ABV01@@Z", 396, 1) {
    str_set_myres(c->ecx, sso_cap(2));
    str_set_mysize(c->ecx, 0);
    str_assign_from_guest(c->ecx, 2, str_data(a[0], 2), str_mysize(a[0]));
    return c->ecx;
}
MANGLED(imp_msvcp80___1__basic_string__WU__char_traits__W_std__V__allocator__W_2__std__QAE_XZ, msvcp80,
        "??1?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QAE@XZ", 608, 0) {
    if (str_myres(c->ecx) > sso_cap(2)) rt::heap_free(str_heap(c->ecx));
    return 0;
}
MANGLED(imp_msvcp80___4__basic_string__WU__char_traits__W_std__V__allocator__W_2__std__QAEAAV01_ABV01__Z, msvcp80,
        "??4?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QAEAAV01@ABV01@@Z", 696, 1) {
    if (c->ecx != a[0]) str_assign_from_guest(c->ecx, 2, str_data(a[0], 2), str_mysize(a[0]));
    return c->ecx;
}
MANGLED(imp_msvcp80___4__basic_string__WU__char_traits__W_std__V__allocator__W_2__std__QAEAAV01_PB_W_Z, msvcp80,
        "??4?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QAEAAV01@PB_W@Z", 697, 1) {
    str_assign_from_guest(c->ecx, 2, a[0], cstr_len(a[0], 2));
    return c->ecx;
}
MANGLED(imp_msvcp80___A__basic_string__WU__char_traits__W_std__V__allocator__W_2__std__QAEAA_WI_Z, msvcp80,
        "??A?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QAEAA_WI@Z", 848, 1) {
    return str_data(c->ecx, 2) + a[0] * 2;
}
MANGLED(imp_msvcp80__c_str___basic_string__WU__char_traits__W_std__V__allocator__W_2__std__QBEPB_WXZ, msvcp80,
        "?c_str@?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QBEPB_WXZ", 1583, 0) {
    return str_data(c->ecx, 2);
}
MANGLED(imp_msvcp80__clear___basic_string__WU__char_traits__W_std__V__allocator__W_2__std__QAEXXZ, msvcp80,
        "?clear@?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QAEXXZ", 1599, 0) {
    str_tidy(c->ecx, 2);
    return 0;
}
MANGLED(imp_msvcp80__resize___basic_string__WU__char_traits__W_std__V__allocator__W_2__std__QAEXI_Z, msvcp80,
        "?resize@?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QAEXI@Z", 2785, 1) {
    const uint32_t old_len = str_mysize(c->ecx);
    const uint32_t new_len = a[0];
    if (new_len <= old_len) {
        str_set_mysize(c->ecx, new_len);
        elem_set(str_data(c->ecx, 2), new_len, 0, 2);
        return 0;
    }
    const uint32_t old_data = str_data(c->ecx, 2);
    std::vector<uint16_t> tmp(old_len);
    for (uint32_t i = 0; i < old_len; ++i) tmp[i] = uint16_t(elem_get(old_data, i, 2));
    const uint32_t dst = str_reserve(c->ecx, 2, new_len);
    for (uint32_t i = 0; i < old_len; ++i) elem_set(dst, i, tmp[i], 2);
    for (uint32_t i = old_len; i < new_len; ++i) elem_set(dst, i, 0, 2);
    elem_set(dst, new_len, 0, 2);
    str_set_mysize(c->ecx, new_len);
    return 0;
}
MANGLED(imp_msvcp80__swap___basic_string__WU__char_traits__W_std__V__allocator__W_2__std__QAEXAAV12__Z, msvcp80,
        "?swap@?$basic_string@_WU?$char_traits@_W@std@@V?$allocator@_W@2@@std@@QAEXAAV12@@Z", 2972, 1) {
    uint8_t tmp[kObjectBytes];
    std::memcpy(tmp, rt::host_ptr(c->ecx), kObjectBytes);
    std::memcpy(rt::host_ptr(c->ecx), rt::host_ptr(a[0]), kObjectBytes);
    std::memcpy(rt::host_ptr(a[0]), tmp, kObjectBytes);
    return 0;
}

// ==== free comparison operators (cdecl: no `this`, both args on the stack) ====
namespace {
bool str_eq_cstr(uint32_t str_addr, uint32_t cstr) {
    const uint32_t n = str_mysize(str_addr), hay = str_data(str_addr, 1);
    if (cstr_len(cstr, 1) != n) return false;
    for (uint32_t i = 0; i < n; ++i)
        if (rd8(hay + i) != rd8(cstr + i)) return false;
    return true;
}
bool str_eq_str(uint32_t a_addr, uint32_t b_addr) {
    const uint32_t n = str_mysize(a_addr);
    if (str_mysize(b_addr) != n) return false;
    const uint32_t ha = str_data(a_addr, 1), hb = str_data(b_addr, 1);
    for (uint32_t i = 0; i < n; ++i)
        if (rd8(ha + i) != rd8(hb + i)) return false;
    return true;
}
bool str_less_str(uint32_t a_addr, uint32_t b_addr) {
    const uint32_t na = str_mysize(a_addr), nb = str_mysize(b_addr);
    const uint32_t ha = str_data(a_addr, 1), hb = str_data(b_addr, 1);
    const uint32_t n = std::min(na, nb);
    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t ca = rd8(ha + i), cb = rd8(hb + i);
        if (ca != cb) return ca < cb;
    }
    return na < nb;
}
}  // namespace

MANGLED_CDECL(imp_msvcp80_____8DU__char_traits_D_std__V__allocator_D_1__std__YA_NABV__basic_string_DU__char_traits_D_std__V__allocator_D_2__0_PBD_Z,
        msvcp80,
        "??$?8DU?$char_traits@D@std@@V?$allocator@D@1@@std@@YA_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@0@PBD@Z",
        45) {
    return str_eq_cstr(a[0], a[1]) ? 1 : 0;
}
MANGLED_CDECL(imp_msvcp80_____9DU__char_traits_D_std__V__allocator_D_1__std__YA_NABV__basic_string_DU__char_traits_D_std__V__allocator_D_2__0_0_Z,
        msvcp80,
        "??$?9DU?$char_traits@D@std@@V?$allocator@D@1@@std@@YA_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@0@0@Z",
        62) {
    return str_eq_str(a[0], a[1]) ? 0 : 1;
}
MANGLED_CDECL(imp_msvcp80_____9DU__char_traits_D_std__V__allocator_D_1__std__YA_NPBDABV__basic_string_DU__char_traits_D_std__V__allocator_D_2__0__Z,
        msvcp80,
        "??$?9DU?$char_traits@D@std@@V?$allocator@D@1@@std@@YA_NPBDABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@0@@Z",
        64) {
    return str_eq_cstr(a[1], a[0]) ? 0 : 1;
}
MANGLED_CDECL(imp_msvcp80_____MDU__char_traits_D_std__V__allocator_D_1__std__YA_NABV__basic_string_DU__char_traits_D_std__V__allocator_D_2__0_0_Z,
        msvcp80,
        "??$?MDU?$char_traits@D@std@@V?$allocator@D@1@@std@@YA_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@0@0@Z",
        137) {
    return str_less_str(a[0], a[1]) ? 1 : 0;
}

// Static char_traits functions are also caller-cleaned.
MANGLED_CDECL(imp_msvcp80__eq_int_type___char_traits_D_std__SA_NABH0_Z, msvcp80,
              "?eq_int_type@?$char_traits@D@std@@SA_NABH0@Z", 1983) {
    return rd32(a[0]) == rd32(a[1]);
}
MANGLED_CDECL(imp_msvcp80__eof___char_traits_D_std__SAHXZ, msvcp80,
              "?eof@?$char_traits@D@std@@SAHXZ", 1957) {
    return 0xFFFFFFFFu;
}
MANGLED_CDECL(imp_msvcp80__length___char_traits_D_std__SAIPBD_Z, msvcp80,
              "?length@?$char_traits@D@std@@SAIPBD@Z", 2388) {
    return guest_strlen_c(a[0]);
}

// Keep capacity and backing storage stable when erasing a path component.
namespace {
void erase_bytes(uint32_t t, uint32_t pos, uint32_t count) {
    const uint32_t size = str_mysize(t);
    if (pos > size) rt::fatal("string erase offset %u exceeds size %u", pos, size);
    const uint32_t n = std::min(count, size - pos);
    if (!n) return;
    auto* at = rt::host_ptr(str_data(t, 1) + pos);
    std::memmove(at, at + n, size - pos - n + 1); // include terminator
    str_set_mysize(t, size - n);
}
uint32_t make_iterator(uint32_t out, uint32_t owner, uint32_t ptr) {
    wr32(out, owner);
    wr32(out + 4, ptr);
    return out;
}
}
MANGLED(imp_msvcp80__erase___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAEAAV12_II_Z, msvcp80,
        "?erase@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAEAAV12@II@Z", 1988, 2) {
    erase_bytes(c->ecx, a[0], a[1]);
    return c->ecx;
}
MANGLED(imp_msvcp80__substr___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QBE_AV12_II_Z, msvcp80,
        "?substr@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QBE?AV12@II@Z", 2964, 3) {
    const uint32_t out = a[0], pos = a[1], size = str_mysize(c->ecx);
    if (pos > size) rt::fatal("substr offset %u exceeds size %u", pos, size);
    str_set_myres(out, sso_cap(1));
    str_set_mysize(out, 0);
    str_assign_from_guest(out, 1, str_data(c->ecx, 1) + pos, std::min(a[2], size - pos));
    return out;
}
MANGLED(imp_msvcp80__begin___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAE_AV___String_iterator_DU__char_traits_D_std__V__allocator_D_2__2_XZ, msvcp80,
        "?begin@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE?AV?$_String_iterator@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ", 1575, 1) {
    return make_iterator(a[0], c->ecx, str_data(c->ecx, 1));
}
MANGLED(imp_msvcp80__end___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAE_AV___String_iterator_DU__char_traits_D_std__V__allocator_D_2__2_XZ, msvcp80,
        "?end@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE?AV?$_String_iterator@DU?$char_traits@D@std@@V?$allocator@D@2@@2@XZ", 1945, 1) {
    return make_iterator(a[0], c->ecx, str_data(c->ecx, 1) + str_mysize(c->ecx));
}
MANGLED(imp_msvcp80__erase___basic_string_DU__char_traits_D_std__V__allocator_D_2__std__QAE_AV___String_iterator_DU__char_traits_D_std__V__allocator_D_2__2_V32_0_Z, msvcp80,
        "?erase@?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@QAE?AV?$_String_iterator@DU?$char_traits@D@std@@V?$allocator@D@2@@2@V32@0@Z", 1986, 5) {
    // GameClient passes hidden result, then two 8-byte checked iterators.
    const uint32_t t = c->ecx, base = str_data(t, 1), first = a[2], last = a[4];
    if (a[1] != t || a[3] != t || first < base || last < first || last - base > str_mysize(t))
        rt::fatal("invalid string iterator range %08X..%08X", first, last);
    erase_bytes(t, first - base, last - first);
    return make_iterator(a[0], t, first);
}
