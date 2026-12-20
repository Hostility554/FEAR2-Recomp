// Input formats used by FEAR2.exe and its client, server and database DLLs.
// Decode each x86 destination individually. Guest pointers are 32-bit offsets,
// never native variadic arguments, even when the host has a similar CRT.
#pragma once
#include "shim.h"
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace shim {
inline uint32_t scan_text(const Args& a, const char* input, const char* fmt, bool secure) {
    if (!input || !fmt) return UINT32_MAX;
    const char* cur = input;
    int arg = 2;
    uint32_t count = 0;
    auto space = [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; };
    auto end_input = [&] { return count ? count : UINT32_MAX; };
    while (*fmt) {
        if (space(*fmt)) {
            ++fmt;
            while (space(*cur)) ++cur;
            continue;
        }
        if (*fmt != '%' || fmt[1] == '%') {
            if (*fmt == '%') ++fmt;
            if (!*cur) return end_input();
            if (*cur++ != *fmt++) return count;
            continue;
        }
        ++fmt;
        unsigned width = 0;
        while (*fmt >= '0' && *fmt <= '9') {
            if (width > 6553) return count;
            width = width * 10 + (*fmt++ - '0');
        }
        const char kind = *fmt++;
        if (!kind || !std::strchr("nfsdiuxX", kind) || (secure && kind == 'n')) return count;
        if (kind != 'n') {
            while (space(*cur)) ++cur;
            if (!*cur) return end_input();
        }
        const uint32_t dst = a[arg++];
        if (kind == 's') {
            // GameServer 10643D2F supplies three 256-byte buffers.
            const uint32_t capacity = secure ? a[arg++] : 256u;
            uint32_t n = 0;
            while ((!width || n < width) && cur[n] && !space(cur[n])) {
                if (++n >= capacity) return count;
            }
            if (!rt::guest_span_backed(dst, n+1)) return count;
            std::memmove(rt::host_ptr(dst), cur, n);
            wr8(dst+n, 0);
            cur += n;
        } else {
            if (!rt::guest_span_backed(dst, 4)) return count;
            if (kind == 'n') {
                wr32(dst, uint32_t(cur-input));
                continue; // %n is not counted as an assignment
            }
            // Bound adjacent fields such as %8x%8x without consuming the next field.
            const char* start = cur;
            std::string field;
            if (width) {
                while (field.size() < width && cur[field.size()]) field += cur[field.size()];
                start = field.c_str();
            }
            char* end = nullptr;
            if (kind == 'f') {
                const float value = std::strtof(start, &end);
                if (end == start) return count;
                wrf32(dst, value);
            } else {
                const int base = kind == 'i' ? 0 : (kind == 'x' || kind == 'X') ? 16 : 10;
                const auto value = std::strtoull(start, &end, base);
                if (end == start) return count;
                wr32(dst, uint32_t(value));
            }
            cur += end-start;
        }
        ++count;
    }
    return count;
}

// Only two file formats are used. Keep the stream position and trailing
// whitespace behavior of fscanf without forwarding an arbitrary format.
inline uint32_t scan_file(FILE* file, const char* fmt, uint32_t dst) {
    if (!file || !fmt || !rt::guest_span_backed(dst,4)) return UINT32_MAX;
    int value = 0, n;
    if (!std::strcmp(fmt, "%d]\n")) n = std::fscanf(file, "%d]\n", &value);
    else if (!std::strcmp(fmt, "%d\n")) n = std::fscanf(file, "%d\n", &value);
    else return 0;
    if (n == 1) wr32(dst, uint32_t(value));
    return uint32_t(n);
}
} // namespace shim
