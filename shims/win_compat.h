// POSIX functions MinGW doesn't provide, needed only by the native headless
// debug harness (platform/headless) -- every real target (Switch, Apple) is
// POSIX already. Included, not relied on implicitly, so callers stay
// obviously portable.
#pragma once
#if defined(_WIN32)
#include <direct.h>
#include <ctime>

inline std::tm* localtime_r(const std::time_t* t, std::tm* r) {
    localtime_s(r, t);
    return r;
}
inline std::tm* gmtime_r(const std::time_t* t, std::tm* r) {
    gmtime_s(r, t);
    return r;
}
inline int mkdir(const char* path, int) { return ::_mkdir(path); }
#endif
