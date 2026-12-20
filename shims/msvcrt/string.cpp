// msvcr80.dll's "secure CRT" string functions (the _s suffix: destination
// size is always passed, matching how FEAR2.exe was built), plus the plain
// C buffer functions that come up alongside them.
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <strings.h>

#include "../guest_printf.h"
#include "../guest_scan.h"
#include "../shim.h"

CDECL(msvcr80, memset) {
    std::memset(rt::host_ptr(a[0]), int32_t(a[1]), a[2]);
    return a[0];
}
CDECL(msvcr80, memcpy) {
    std::memcpy(rt::host_ptr(a[0]), rt::host_ptr(a[1]), a[2]);
    return a[0];
}
CDECL(msvcr80, memmove) {
    std::memmove(rt::host_ptr(a[0]), rt::host_ptr(a[1]), a[2]);
    return a[0];
}
// int _ismbblead(unsigned int c): true if c is the lead byte of a multi-byte
// character in the current ANSI codepage. We only ever run with a
// single-byte codepage (no East-Asian MBCS support), so no byte is ever one.
CDECL(msvcr80, _ismbblead) { return 0; }

CDECL(msvcr80, strncmp) {
    return uint32_t(int32_t(std::strncmp(rt::host_str(a[0]), rt::host_str(a[1]), a[2])));
}
CDECL(msvcr80, _stricmp) {
    return uint32_t(int32_t(strcasecmp(rt::host_str(a[0]), rt::host_str(a[1]))));
}
CDECL(msvcr80, _strnicmp) {
    return uint32_t(int32_t(strncasecmp(rt::host_str(a[0]), rt::host_str(a[1]), a[2])));
}

namespace {
// A counted source may end at a page boundary with no NUL.
uint32_t bounded_len(uint32_t s, uint32_t limit) {
    uint32_t n = 0;
    while (n < limit && rd8(s + n)) ++n;
    return n;
}
uint32_t guest_strlen(uint32_t s) {
    uint32_t n = 0;
    while (rd8(s + n)) ++n;
    return n;
}
uint32_t guest_wcslen(uint32_t s) {
    uint32_t n = 0;
    while (rd16(s + 2 * n)) ++n;
    return n;
}
}  // namespace

// errno_t strcpy_s(char* dest, size_t destSize, const char* src): copies
// src (with its null terminator) into dest if it fits in destSize, else
// truncates dest to an empty string and reports ERANGE, matching the real
// CRT's documented failure behavior (no invalid-parameter abort handler here).
CDECL(msvcr80, strcpy_s) {
    const uint32_t dest = a[0], dest_size = a[1], src = a[2];
    if (!dest || !dest_size) return 22;  // EINVAL
    if (!src) {
        wr8(dest, 0);
        return 22;
    }
    const uint32_t len = guest_strlen(src);
    if (len >= dest_size) {
        wr8(dest, 0);
        return 34;  // ERANGE
    }
    for (uint32_t i = 0; i <= len; ++i) wr8(dest + i, rd8(src + i));
    return 0;
}

// errno_t strncat_s(char* dest, size_t destSize, const char* src, size_t
// count): appends up to count characters of src onto dest's existing
// content, nul-terminating within destSize. count may be the _TRUNCATE
// sentinel ((size_t)-1), same meaning as strncpy_s below.
CDECL(msvcr80, strncat_s) {
    constexpr uint32_t kTruncate = 0xFFFFFFFFu;
    const uint32_t dest = a[0], dest_size = a[1], src = a[2], count = a[3];
    if (!dest || !dest_size) return 22;  // EINVAL
    const uint32_t dest_len = bounded_len(dest, dest_size);
    if (dest_len == dest_size || (!src && count)) {
        wr8(dest, 0);
        return 22;
    }
    if (!count) return 0;
    const uint32_t room = dest_size - dest_len;
    uint32_t append_len = bounded_len(src, count < room ? count : room);
    bool truncated = false;
    if (append_len == room) {
        if (count != kTruncate) {
            wr8(dest, 0);
            return 34;  // ERANGE
        }
        append_len = dest_size - 1 - dest_len;
        truncated = true;
    }
    for (uint32_t i = 0; i < append_len; ++i) wr8(dest + dest_len + i, rd8(src + i));
    wr8(dest + dest_len + append_len, 0);
    return truncated ? 80 : 0;  // STRUNCATE
}

// char* strtok_s(char* str, const char* delim, char** context): tokenizes
// str in place (null-terminating each token) on any byte in delim, threading
// position through *context across calls (str==NULL continues from there)
// instead of plain strtok's single hidden static, so nested/concurrent
// tokenizers don't stomp each other.
CDECL(msvcr80, strtok_s) {
    const uint32_t str = a[0], delim = a[1], ctx_ptr = a[2];
    uint32_t s = str ? str : rd32(ctx_ptr);
    auto is_delim = [&](uint8_t ch) {
        for (uint32_t i = 0; rd8(delim + i); ++i)
            if (rd8(delim + i) == ch) return true;
        return false;
    };
    while (rd8(s) && is_delim(rd8(s))) ++s;
    if (!rd8(s)) {
        wr32(ctx_ptr, s);
        return 0;
    }
    const uint32_t tok = s;
    while (rd8(s) && !is_delim(rd8(s))) ++s;
    if (rd8(s)) {
        wr8(s, 0);
        ++s;
    }
    wr32(ctx_ptr, s);
    return tok;
}

// errno_t strncpy_s(char* dest, size_t destSize, const char* src, size_t count):
// like strcpy_s but copies at most `count` characters of src. count may be
// the _TRUNCATE sentinel ((size_t)-1), meaning "copy as much as fits in
// destSize and truncate safely instead of failing" -- the exact call this
// was found from uses that sentinel, so it has to be handled correctly, not
// just the plain bounded case.
CDECL(msvcr80, strncpy_s) {
    constexpr uint32_t kTruncate = 0xFFFFFFFFu;
    const uint32_t dest = a[0], dest_size = a[1], src = a[2], count = a[3];
    if (!dest || !dest_size) return 22;  // EINVAL
    if (!src || !count) {
        wr8(dest, 0);
        return count ? 22 : 0;
    }
    uint32_t copy_len = bounded_len(src, count < dest_size ? count : dest_size);
    bool truncated = false;
    if (copy_len >= dest_size) {
        if (count != kTruncate) {
            wr8(dest, 0);
            return 34;  // ERANGE
        }
        copy_len = dest_size - 1;
        truncated = true;
    }
    for (uint32_t i = 0; i < copy_len; ++i) wr8(dest + i, rd8(src + i));
    wr8(dest + copy_len, 0);
    return truncated ? 80 : 0;  // STRUNCATE
}

// Wide (wchar_t, 2 bytes/unit) counterparts of strcpy_s/strncpy_s above --
// same semantics, operating on rd16/wr16 instead of rd8/wr8, and destSize
// here is in wchar_t units (not bytes), same as the real CRT.
CDECL(msvcr80, wcscpy_s) {
    const uint32_t dest = a[0], dest_size = a[1], src = a[2];
    if (!dest || !dest_size) return 22;  // EINVAL
    if (!src) {
        wr16(dest, 0);
        return 22;
    }
    const uint32_t len = guest_wcslen(src);
    if (len >= dest_size) {
        wr16(dest, 0);
        return 34;  // ERANGE
    }
    for (uint32_t i = 0; i <= len; ++i) wr16(dest + 2 * i, rd16(src + 2 * i));
    return 0;
}
CDECL(msvcr80, wcsncpy_s) {
    constexpr uint32_t kTruncate = 0xFFFFFFFFu;
    const uint32_t dest = a[0], dest_size = a[1], src = a[2], count = a[3];
    if (!dest || !dest_size) return 22;  // EINVAL
    if (!count || !src) {
        wr16(dest, 0);
        return count ? 22 : 0;
    }
    uint32_t copy_len = 0;
    while (copy_len < count && copy_len < dest_size && rd16(src + 2 * copy_len)) ++copy_len;
    bool truncated = false;
    if (copy_len >= dest_size) {
        if (count != kTruncate) {
            wr16(dest, 0);
            return 34;  // ERANGE
        }
        copy_len = dest_size - 1;
        truncated = true;
    }
    for (uint32_t i = 0; i < copy_len; ++i) wr16(dest + 2 * i, rd16(src + 2 * i));
    wr16(dest + 2 * copy_len, 0);
    return truncated ? 80 : 0;  // STRUNCATE
}
CDECL(msvcr80, strchr) {
    const uint32_t s = a[0];
    const uint8_t ch = uint8_t(a[1]);
    for (uint32_t i = 0;; ++i) {
        const uint8_t v = rd8(s + i);
        if (v == ch) return s + i;
        if (!v) return 0;
    }
}
CDECL(msvcr80, strstr) {
    const uint32_t s = a[0], sub = a[1];
    const uint32_t sub_len = guest_strlen(sub);
    if (sub_len == 0) return s;
    for (uint32_t i = 0; rd8(s + i); ++i) {
        uint32_t j = 0;
        for (; j < sub_len; ++j)
            if (rd8(s + i + j) != rd8(sub + j)) break;
        if (j == sub_len) return s + i;
    }
    return 0;
}
CDECL(msvcr80, strpbrk) {
    const uint32_t s = a[0], accept = a[1];
    for (uint32_t i = 0; rd8(s + i); ++i)
        for (uint32_t j = 0; rd8(accept + j); ++j)
            if (rd8(s + i) == rd8(accept + j)) return s + i;
    return 0;
}
// long strtol(const char* s, char** endptr, int base) / unsigned long
// strtoul(...): parse via the host CRT (same semantics), then translate the
// host endptr back to a guest address by the same byte offset from s --
// avoids needing a host-pointer-to-guest-address reverse lookup.
CDECL(msvcr80, strtol) {
    const char* s = a.str(0);
    char* end = nullptr;
    const long v = std::strtol(s, &end, int32_t(a[2]));
    if (a[1]) wr32(a[1], a[0] + uint32_t(end - s));
    return uint32_t(v);
}
CDECL(msvcr80, strtoul) {
    const char* s = a.str(0);
    char* end = nullptr;
    const unsigned long v = std::strtoul(s, &end, int32_t(a[2]));
    if (a[1]) wr32(a[1], a[0] + uint32_t(end - s));
    return uint32_t(v);
}
CDECL(msvcr80, atoi) { return uint32_t(std::atoi(a.str(0))); }
CDECL(msvcr80, atol) { return uint32_t(std::atol(a.str(0))); }
// double atof(const char* s): returns through ST(0), the plain cdecl
// double-return ABI (see math.cpp's arg_f64 comment for the argument side
// of this convention; atof only needs the return half).
CDECL(msvcr80, atof) {
    fpush(c, std::atof(a.str(0)));
    return 0;
}

CDECL(msvcr80, isalnum) { return std::isalnum(int32_t(a[0])) ? 1u : 0u; }
CDECL(msvcr80, isalpha) { return std::isalpha(int32_t(a[0])) ? 1u : 0u; }
CDECL(msvcr80, isdigit) { return std::isdigit(int32_t(a[0])) ? 1u : 0u; }
CDECL(msvcr80, isspace) { return std::isspace(int32_t(a[0])) ? 1u : 0u; }
CDECL(msvcr80, isxdigit) { return std::isxdigit(int32_t(a[0])) ? 1u : 0u; }
CDECL(msvcr80, iswalpha) { return std::iswalpha(std::wint_t(a[0])) ? 1u : 0u; }
CDECL(msvcr80, tolower) { return uint32_t(std::tolower(int32_t(a[0]))); }
CDECL(msvcr80, toupper) { return uint32_t(std::toupper(int32_t(a[0]))); }
CDECL(msvcr80, towlower) { return uint32_t(std::towlower(std::wint_t(a[0]))); }
CDECL(msvcr80, towupper) { return uint32_t(std::towupper(std::wint_t(a[0]))); }
CDECL(msvcr80, iswalnum) { return std::iswalnum(std::wint_t(a[0])) ? 1u : 0u; }
// int iswascii(wint_t c): true if c is a 7-bit ASCII code point -- not a
// locale-dependent ctype test like the others here, just a range check.
CDECL(msvcr80, iswascii) { return a[0] < 0x80u ? 1u : 0u; }
CDECL(msvcr80, iswcntrl) { return std::iswcntrl(std::wint_t(a[0])) ? 1u : 0u; }
CDECL(msvcr80, iswspace) { return std::iswspace(std::wint_t(a[0])) ? 1u : 0u; }

CDECL(msvcr80, wcschr) {
    const uint32_t s = a[0];
    const uint16_t ch = uint16_t(a[1]);
    for (uint32_t i = 0;; i += 2) {
        const uint16_t v = rd16(s + i);
        if (v == ch) return s + i;
        if (!v) return 0;
    }
}
// int _wcsicmp(const wchar_t* a, const wchar_t* b): case-insensitive wide
// compare, done directly on UTF-16 code units (no UTF-8 round trip needed,
// unlike the guest_wformat path elsewhere in this file).
CDECL(msvcr80, _wcsicmp) {
    uint32_t sa = a[0], sb = a[1];
    for (;;) {
        const uint16_t ca = uint16_t(std::towupper(rd16(sa))), cb = uint16_t(std::towupper(rd16(sb)));
        if (ca != cb) return uint32_t(int32_t(ca) - int32_t(cb));
        if (!ca) return 0;
        sa += 2;
        sb += 2;
    }
}

// errno_t memmove_s(void* dest, size_t destSize, const void* src, size_t
// count): bounds-checked memmove -- EINVAL if count can't fit in destSize.
CDECL(msvcr80, memmove_s) {
    const uint32_t dest = a[0], dest_size = a[1], src = a[2], count = a[3];
    if (count == 0) return 0;
    if (!dest || !src || count > dest_size) return 22;  // EINVAL
    std::memmove(rt::host_ptr(dest), rt::host_ptr(src), count);
    return 0;
}

CDECL(msvcr80, strrchr) {
    const uint32_t s = a[0];
    const uint8_t ch = uint8_t(a[1]);
    uint32_t last = 0;
    for (uint32_t i = 0;; ++i) {
        const uint8_t v = rd8(s + i);
        if (v == ch) last = s + i;
        if (!v) return last;
    }
}
CDECL(msvcr80, strspn) {
    const uint32_t s = a[0], accept = a[1];
    uint32_t n = 0;
    for (; rd8(s + n); ++n) {
        bool found = false;
        for (uint32_t j = 0; rd8(accept + j); ++j)
            if (rd8(s + n) == rd8(accept + j)) { found = true; break; }
        if (!found) break;
    }
    return n;
}
CDECL(msvcr80, strcspn) {
    const uint32_t s = a[0], reject = a[1];
    uint32_t n = 0;
    for (; rd8(s + n); ++n) {
        bool found = false;
        for (uint32_t j = 0; rd8(reject + j); ++j)
            if (rd8(s + n) == rd8(reject + j)) { found = true; break; }
        if (found) break;
    }
    return n;
}
// char* strncat(char* dest, const char* src, size_t count): plain (non-_s)
// CRT function -- no destSize to check, caller's responsibility, matching
// real behavior exactly.
CDECL(msvcr80, strncat) {
    const uint32_t dest = a[0], src = a[1], count = a[2];
    const uint32_t dest_len = guest_strlen(dest);
    uint32_t i = 0;
    for (; i < count && rd8(src + i); ++i) wr8(dest + dest_len + i, rd8(src + i));
    wr8(dest + dest_len + i, 0);
    return dest;
}
CDECL(msvcr80, strncpy) {
    const uint32_t dest = a[0], src = a[1], count = a[2];
    uint32_t i = 0;
    for (; i < count && rd8(src + i); ++i) wr8(dest + i, rd8(src + i));
    for (; i < count; ++i) wr8(dest + i, 0);
    return dest;
}
// errno_t strcat_s(char* dest, size_t destSize, const char* src): bounds-
// checked append, same error convention as strcpy_s/strncat_s above.
CDECL(msvcr80, strcat_s) {
    const uint32_t dest = a[0], dest_size = a[1], src = a[2];
    if (!dest || !dest_size) return 22;  // EINVAL
    const uint32_t dest_len = guest_strlen(dest);
    const uint32_t src_len = src ? guest_strlen(src) : 0;
    if (dest_len + src_len >= dest_size) {
        wr8(dest, 0);
        return 34;  // ERANGE
    }
    for (uint32_t i = 0; i <= src_len; ++i) wr8(dest + dest_len + i, rd8(src + i));
    return 0;
}
// char* _strlwr(char* s): lowercases in place, returns s.
CDECL(msvcr80, _strlwr) {
    for (uint32_t i = 0; rd8(a[0] + i); ++i) wr8(a[0] + i, uint8_t(std::tolower(rd8(a[0] + i))));
    return a[0];
}
// int _mbscmp(const unsigned char* a, const unsigned char* b): multibyte
// compare -- we only ever run with a single-byte codepage (see _ismbblead
// above), so this is exactly strcmp.
CDECL(msvcr80, _mbscmp) {
    uint32_t sa = a[0], sb = a[1];
    for (;;) {
        const uint8_t ca = rd8(sa), cb = rd8(sb);
        if (ca != cb) return uint32_t(int32_t(ca) - int32_t(cb));
        if (!ca) return 0;
        ++sa;
        ++sb;
    }
}
// double strtod(const char* s, char** endptr): same host-parse-then-
// translate-endptr shape as strtol/strtoul above, returned through ST(0)
// (the plain cdecl double-return ABI).
CDECL(msvcr80, strtod) {
    const char* s = a.str(0);
    char* end = nullptr;
    const double v = std::strtod(s, &end);
    if (a[1]) wr32(a[1], a[0] + uint32_t(end - s));
    fpush(c, v);
    return 0;
}

// wchar_t* wcsstr(const wchar_t* str, const wchar_t* substr): first
// occurrence of substr in str, or NULL. Plain, non-"_s" CRT function (no
// destination buffer, so no truncation/error-code semantics to match).
CDECL(msvcr80, wcsstr) {
    const uint32_t str = a[0], sub = a[1];
    const uint32_t sub_len = guest_wcslen(sub);
    if (sub_len == 0) return str;
    for (uint32_t i = 0; rd16(str + 2 * i); ++i) {
        uint32_t j = 0;
        for (; j < sub_len; ++j)
            if (rd16(str + 2 * (i + j)) != rd16(sub + 2 * j)) break;
        if (j == sub_len) return str + 2 * i;
    }
    return 0;
}

// int _vsnprintf_s(char* buffer, size_t sizeOfBuffer, size_t count,
// const char* format, va_list argptr): formats into buffer, writing at most
// count chars (or sizeOfBuffer-1 for count == _TRUNCATE (-1)) plus a null
// terminator, never overflowing sizeOfBuffer. Returns the number of chars
// written (excluding the terminator), or -1 if the result was truncated.
CDECL(msvcr80, _vsnprintf_s) {
    const uint32_t buf = a[0], bufsize = a[1], count = a[2];
    const std::string s = shim::guest_format(a.str(3), a[4]);
    const uint32_t cap = (count == 0xFFFFFFFFu || count >= bufsize) ? bufsize : count + 1;
    const uint32_t written = shim::copy_out(buf, cap, s);
    return written < s.size() ? uint32_t(-1) : written;
}

// int _vsnwprintf_s(wchar_t* buffer, size_t sizeOfBuffer, size_t count,
// const wchar_t* format, va_list argptr): same shape as _vsnprintf_s, but
// both the format string and the output are UTF-16, and %s/%S swap meaning
// (see guest_wformat).
CDECL(msvcr80, _vsnwprintf_s) {
    const uint32_t buf = a[0], bufsize = a[1], count = a[2];
    const std::string fmt_utf8 = shim::from_utf16(a[3]);
    const std::string s = shim::guest_wformat(fmt_utf8.c_str(), a[4]);
    const std::u16string w = shim::to_utf16(s);
    const uint32_t cap = (count == 0xFFFFFFFFu || count >= bufsize) ? bufsize : count + 1;
    const uint32_t written = shim::copy_out_w(buf, cap, s);
    return written < w.size() ? uint32_t(-1) : written;
}


// A Win32 wchar_t is a UTF-16 code unit. Keep one host byte per ASCII
// unit, stopping at non-ASCII so end pointers retain the original offsets.
uint32_t guest_crt_errno();
namespace {
std::string number_prefix(uint32_t src) {
    std::string s;
    if (src) for (;;) {
        const uint16_t ch = rd16(src);
        if (!ch || ch >= 128) break;
        s += char(ch);
        src += 2;
    }
    return s;
}
}
CDECL(msvcr80, sscanf) {
    return shim::scan_text(a, a.str(0), a.str(1), false);
}
CDECL(msvcr80, sscanf_s) {
    return shim::scan_text(a, a.str(0), a.str(1), true);
}
CDECL(msvcr80, swscanf_s) {
    // 00611660 uses UTF-16 "%f" with a single float destination.
    if (!a[0] || !a[1]) return UINT32_MAX;
    const auto fmt = number_prefix(a[1]);
    if (fmt != "%f") return 0;
    const auto input = number_prefix(a[0]);
    return shim::scan_text(a, input.c_str(), fmt.c_str(), true);
}
CDECL(msvcr80, wcstol) {
    const uint32_t src = a[0], endptr = a[1], base = a[2];
    if (!src || base == 1 || base > 36) {
        if (endptr) wr32(endptr, src);
        wr32(guest_crt_errno(), 22);
        return 0;
    }
    const auto s = number_prefix(src);
    char* end = nullptr;
    const auto value = std::strtoll(s.c_str(), &end, int(base));
    if (endptr) wr32(endptr, src + 2 * uint32_t(end - s.c_str()));
    // MSVC long is 32-bit even on a 64-bit host.
    if (value > INT32_MAX || value < INT32_MIN) {
        wr32(guest_crt_errno(), 34);
        return value < 0 ? 0x80000000u : 0x7fffffffu;
    }
    return uint32_t(value);
}
CDECL(msvcr80, wcstod) {
    const auto s = number_prefix(a[0]);
    char* end = nullptr;
    errno = 0;
    const double v = std::strtod(s.c_str(), &end);
    if (!a[0] || errno == ERANGE) wr32(guest_crt_errno(), a[0] ? 34 : 22);
    if (a[1]) wr32(a[1], a[0] + 2 * uint32_t(end - s.c_str()));
    fpush(c, v);
    return 0;
}
CDECL(msvcr80, wcstok_s) {
    const uint32_t delimiters = a[1], context = a[2];
    if (!context || !delimiters) return 0;
    uint32_t p = a[0] ? a[0] : rd32(context);
    if (!p) return 0;
    auto delim = [&](uint16_t ch) {
        for (uint32_t d = delimiters; rd16(d); d += 2)
            if (rd16(d) == ch) return true;
        return false;
    };
    while (rd16(p) && delim(rd16(p))) p += 2;
    const uint32_t token = p;
    while (rd16(p) && !delim(rd16(p))) p += 2;
    if (rd16(p)) { wr16(p, 0); p += 2; }
    wr32(context, p);
    return token == p ? 0 : token;
}
CDECL(msvcr80, wcsncat_s) {
    const uint32_t dst = a[0], cap = a[1], src = a[2], count = a[3];
    if (!dst || !cap) return 22;
    uint32_t n = 0;
    while (n < cap && rd16(dst + 2*n)) ++n;
    if (n == cap || (!src && count)) { wr16(dst, 0); return 22; }
    for (uint32_t i = 0; i < count; ++i) {
        const uint16_t ch = rd16(src + 2*i);
        if (!ch) break;
        if (n == cap - 1) {
            if (count != UINT32_MAX) { wr16(dst, 0); return 34; }
            wr16(dst + 2*n, 0);
            return 80;
        }
        wr16(dst + 2*n++, ch);
    }
    wr16(dst + 2*n, 0);
    return 0;
}
