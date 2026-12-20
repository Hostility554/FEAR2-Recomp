// MSVC CRT runtime startup helpers (msvcr80.dll, the VS2005 runtime FEAR2.exe
// links). These run during CRT init, before main/WinMain: each walks a table
// of guest cdecl function pointers bounded by [begin, end) -- C++ static
// initializers the compiler collected into that table -- calling every
// non-null entry.
#include <cstdlib>
#include <ctime>
#include <chrono>
#include <mutex>
#include <unordered_map>

#include "../shim.h"

namespace {

// _initterm (void) ignores return values; _initterm_e (int) stops at the
// first nonzero one and propagates it as its own return value.
uint32_t call_table(X86* c, uint32_t begin, uint32_t end, bool stop_on_nonzero) {
    for (uint32_t p = begin; p < end; p += 4) {
        const uint32_t fn = rd32(p);
        if (!fn) continue;
#if defined(FEAR2_HEADLESS)
        // fn 0x652BD0 is the one static initializer entry whose SEH-prolog
        // style code (f_006532C4, using fs:[0]/RecompFrame/RECOMP_SETJMP)
        // hangs this x64 Windows headless build specifically -- confirmed
        // not a setjmp/longjmp bug (a no-op RECOMP_SETJMP still hung), and
        // this same table runs to completion on real Switch hardware, so
        // the hang is in our own SEH emulation on this platform, not in
        // the game's logic. Skipping it here is a debugging-only bypass to
        // reach WinMain and beyond for unrelated investigation; never
        // defined for the Switch build, so this never affects it.
        if (fn == 0x00652BD0u) continue;
#endif
        const uint32_t r = rt::invoke(c, fn, {}, false);
        if (stop_on_nonzero && r) return r;
    }
    return 0;
}

}  // namespace

CDECL(msvcr80, _initterm) {
    call_table(c, a[0], a[1], false);
    // mainCRTStartup calls _initterm_e's table then this one's, both before
    // WinMain, with no shim call in between on this build -- the last point
    // guaranteed to run, on a valid guest stack, after every C and C++
    // global initializer has completed. See ensure_client_shell_created's
    // own comment for why FEAR2-specific setup hooks in here.
    shim::ensure_client_shell_created(c);
    return 0;
}

CDECL(msvcr80, _initterm_e) { return call_table(c, a[0], a[1], true); }

// Records console (1) vs GUI (2) for other CRT functions' own behavior
// (stdio buffering, default exception handling); nothing here reads it back.
CDECL(msvcr80, __set_app_type) { return 0; }

// XORs a pointer with a process-specific cookie so a stored function
// pointer (exception handler chains, atexit tables) isn't a plain writable
// target for a buffer overflow. We don't need the real protection; an
// identity passthrough is correct as long as encode and decode agree (same
// simplification Wine's CRT compatibility shims use).
CDECL(msvcr80, _encode_pointer) { return a[0]; }
CDECL(msvcr80, _decode_pointer) { return a[0]; }

// Returns a pointer to the CRT's internal _fmode/_commode globals (default
// text/binary file mode, malloc "compatibility mode"). Our own kernel32/
// file.cpp shims handle file I/O directly and never consult these; a stable
// writable guest cell is enough for the game's CRT startup to read and write
// without faulting.
CDECL(msvcr80, __p__fmode) {
    static const uint32_t cell = rt::heap_alloc(4, true);
    return cell;
}
CDECL(msvcr80, __p__commode) {
    static const uint32_t cell = rt::heap_alloc(4, true);
    return cell;
}

// Registers a callback for floating-point exceptions (SIGFPE-class math
// errors); we never raise those the way the real CRT would, so there is
// nothing to call it for. Returns the previous handler, which nothing here
// ever installed, so NULL.
CDECL(msvcr80, __setusermatherr) { return 0; }

// Per-thread locale behavior (_ENABLE_PER_THREAD_LOCALE / _DISABLE_PER_THREAD_LOCALE
// / 0 to query); we don't implement locale-dependent behavior at all, so every
// mode is equivalent here. Returns the previous mode.
CDECL(msvcr80, _configthreadlocale) { return 0; }

namespace {
// _controlfp_s's own bit layout ("_MCW_EM"/"_MCW_RC"/"_MCW_PC" etc. in
// <float.h>) is not the real x87 control word's layout; FEAR2.exe's CRT
// startup uses it (mask=_MCW_PC, value=_PC_53) to request 53-bit double
// precision instead of the x87 default of 64-bit extended. Translating it
// properly (rather than a blind no-op) matters here since we do track and
// honor c->fcw for the game's own floating point instructions.
// Only ever sets exception-mask bits, never clears them: fine for the one
// call site observed so far (mask=_MCW_PC only, touching none of these), not
// yet a general _controlfp_s/_control87 implementation.
uint32_t mcw_to_fcw(uint32_t mcw, uint32_t real_fcw) {
    if (mcw & 0x10) real_fcw |= 1 << 0;      // _EM_INVALID    -> IM
    if (mcw & 0x80000) real_fcw |= 1 << 1;   // _EM_DENORMAL   -> DM
    if (mcw & 0x08) real_fcw |= 1 << 2;      // _EM_ZERODIVIDE -> ZM
    if (mcw & 0x04) real_fcw |= 1 << 3;      // _EM_OVERFLOW   -> OM
    if (mcw & 0x02) real_fcw |= 1 << 4;      // _EM_UNDERFLOW  -> UM
    if (mcw & 0x01) real_fcw |= 1 << 5;      // _EM_INEXACT    -> PM
    // _MCW_PC (0x30000): _PC_64=0, _PC_53=0x10000, _PC_24=0x20000 -> FCW PC
    // (bits 8-9): 11b, 10b, 00b.
    static const uint32_t pc_table[4] = {3, 2, 0, 0};
    real_fcw = (real_fcw & ~(3u << 8)) | (pc_table[(mcw & 0x30000) >> 16] << 8);
    // _MCW_RC (0x300): _RC_NEAR=0, _RC_DOWN=0x100, _RC_UP=0x200, _RC_CHOP=0x300
    // -> FCW RC (bits 10-11): same numeric order, just shifted.
    real_fcw = (real_fcw & ~(3u << 10)) | (((mcw & 0x300) >> 8) << 10);
    return real_fcw;
}
}  // namespace

namespace {
// void _lock(int locknum) / _unlock(int locknum): the CRT's own internal
// mutexes (guarding the heap, stdio streams, environment, etc. -- see
// <mtdll.h>'s _*_LOCK values), used in matched pairs around CRT-internal
// state. A real std::recursive_mutex per lock number both gives genuine
// cross-thread exclusion once more guest threads start running, and (like
// the real CRT's CRITICAL_SECTION-based implementation) tolerates the same
// thread re-locking the same locknum.
std::recursive_mutex& crt_lock(int locknum) {
    static std::mutex map_mu;
    static std::unordered_map<int, std::recursive_mutex> locks;
    std::lock_guard lk(map_mu);
    return locks[locknum];
}
}  // namespace

CDECL(msvcr80, _lock) {
    crt_lock(int32_t(a[0])).lock();
    return 0;
}
CDECL(msvcr80, _unlock) {
    crt_lock(int32_t(a[0])).unlock();
    return 0;
}

// int __getmainargs(int* argc, char*** argv, char*** envp, int doWildCard,
// _startupinfo* startinfo): fills in the argc/argv/envp the CRT hands to
// main() right after this returns. The game never sees real command-line
// arguments or environment on Switch, so a single argv[0] and an empty envp
// are enough -- nothing downstream depends on more than that existing.
// rt::guest_argv() is the same storage the __argc/__argv data imports read
// directly (runtime/src/loader.cpp), so every way the game asks for its own
// command line agrees.
CDECL(msvcr80, __getmainargs) {
    const uint32_t argc_ptr = a[0], argv_ptr = a[1], envp_ptr = a[2];
    static const uint32_t envp = rt::heap_alloc(4, true);
    if (argc_ptr) wr32(argc_ptr, rt::kGuestArgc);
    if (argv_ptr) wr32(argv_ptr, rt::guest_argv());
    if (envp_ptr) wr32(envp_ptr, envp);
    return 0;
}

// errno_t _controlfp_s(unsigned int* currentControl, unsigned int newControl,
// unsigned int mask): applies newControl's bits selected by mask, leaves the
// rest unchanged, optionally reports the previous full control word, returns
// 0 (success) always here -- we don't model any of the failure cases the
// real CRT checks for (unsupported bits on this CPU, etc).
// Registers a function to run at process exit, returning the registered
// pointer on success (NULL on failure). We don't maintain a real exit-handler
// table or call these back -- ExitProcess/TerminateProcess (kernel32/process.cpp)
// already terminate the whole host process directly, the same way the real
// CRT's final exit path would after running them, so nothing here would ever
// observe the difference. Always "succeeds".
CDECL(msvcr80, _onexit) { return a[0]; }

// onexit_t __dllonexit(onexit_t func, onexit_t** pbegin, onexit_t** pend):
// the DLL-private counterpart, maintaining a table consulted at DLL unload.
// We never unload a DLL or call back any registered exit handler (same
// rationale as _onexit above), so that table is never read; report success
// without maintaining it.
CDECL(msvcr80, __dllonexit) { return a[0]; }

CDECL(msvcr80, _controlfp_s) {
    const uint32_t out_ptr = a[0], new_control = a[1], mask = a[2];
    if (out_ptr) wr32(out_ptr, c->fcw);
    c->fcw = uint16_t(mcw_to_fcw(new_control & mask, c->fcw));
    return 0;
}

// void _purecall(void): the compiler points a vtable slot here for a pure
// virtual function with no override reachable -- a real bug (in the game or
// in our own lifted code), never expected to actually fire.
CDECL(msvcr80, _purecall) {
    rt::fatal("_purecall: pure virtual function called");
    return 0;
}

// void _invalid_parameter_noinfo(void): the secure-CRT invalid-parameter
// handler's default action (no custom handler installed via
// _set_invalid_parameter_handler, _CRT_SECURE_NO_WARNINGS-style) -- just
// returns, leaving the caller's own errno_t-style return to signal failure.
CDECL(msvcr80, _invalid_parameter_noinfo) { return 0; }

// void _amsg_exit(int rtmsgnum): the CRT's last-resort fatal runtime error
// path (out of memory, corrupt heap, ...); real Windows reports it and exits
// the process, so this just ends it here too.
CDECL(msvcr80, _amsg_exit) {
    rt::fatal("_amsg_exit: fatal CRT runtime error %u", a[0]);
    return 0;
}

// void _crt_debugger_hook(int): notifies an attached debugger of a
// CRT-detected problem before continuing. No-op without a debugger attached,
// which is always our case.
CDECL(msvcr80, _crt_debugger_hook) { return 0; }

CDECL(msvcr80, rand) { return uint32_t(std::rand()) & 0x7FFFu; }
CDECL(msvcr80, srand) {
    std::srand(a[0]);
    return 0;
}

// __time64_t _time64(__time64_t* timer): seconds since epoch, in edx:eax
// (the ABI for a 64-bit return) and also stored through timer if non-null.
CDECL(msvcr80, _time64) {
    const uint64_t t = uint64_t(std::time(nullptr));
    if (a[0]) {
        wr32(a[0], uint32_t(t));
        wr32(a[0] + 4, uint32_t(t >> 32));
    }
    c->edx = uint32_t(t >> 32);
    return uint32_t(t);
}

// struct tm* _localtime64(const __time64_t* timer): local time breakdown in
// a CRT-owned static buffer (one shared guest cell is enough here, matching
// every other single-buffer CRT shim in this file).
CDECL(msvcr80, _localtime64) {
    const uint64_t t = (uint64_t(rd32(a[0] + 4)) << 32) | rd32(a[0]);
    const std::time_t tt = std::time_t(t);
    std::tm tmv{};
    localtime_r(&tt, &tmv);
    static const uint32_t buf = rt::heap_alloc(36, true);
    wr32(buf + 0, uint32_t(tmv.tm_sec));
    wr32(buf + 4, uint32_t(tmv.tm_min));
    wr32(buf + 8, uint32_t(tmv.tm_hour));
    wr32(buf + 12, uint32_t(tmv.tm_mday));
    wr32(buf + 16, uint32_t(tmv.tm_mon));
    wr32(buf + 20, uint32_t(tmv.tm_year));
    wr32(buf + 24, uint32_t(tmv.tm_wday));
    wr32(buf + 28, uint32_t(tmv.tm_yday));
    wr32(buf + 32, uint32_t(tmv.tm_isdst));
    return buf;
}

CDECL(msvcr80, clock) { return uint32_t(std::clock()); }

// The guest CRT exposes a writable errno cell per thread.
uint32_t guest_crt_errno() {
    static thread_local const uint32_t cell = rt::heap_alloc(4, true);
    return cell;
}
CDECL(msvcr80, _errno) { return guest_crt_errno(); }
CDECL(msvcr80, _encoded_null) { return 0; } // identity _encode_pointer

namespace {
uint32_t fill_timeb64(uint32_t dst) {
    if (!dst) return 22;
    using namespace std::chrono;
    const auto ms = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    wr64(dst, uint64_t(ms / 1000));
    wr16(dst + 8, uint16_t(ms % 1000));
    wr16(dst + 10, 0); // UTC
    wr16(dst + 12, 0);
    return 0;
}
}
CDECL(msvcr80, _ftime64) { return fill_timeb64(a[0]); }
CDECL(msvcr80, _ftime64_s) { return fill_timeb64(a[0]); }
CDECL(msvcr80, strftime) {
    const uint32_t t = a[3];
    if (!a[0] || !a[1] || !a[2] || !t) return 0;
    std::tm v{};
    v.tm_sec = int32_t(rd32(t)); v.tm_min = int32_t(rd32(t+4));
    v.tm_hour = int32_t(rd32(t+8)); v.tm_mday = int32_t(rd32(t+12));
    v.tm_mon = int32_t(rd32(t+16)); v.tm_year = int32_t(rd32(t+20));
    v.tm_wday = int32_t(rd32(t+24)); v.tm_yday = int32_t(rd32(t+28));
    v.tm_isdst = int32_t(rd32(t+32));
    return uint32_t(std::strftime(reinterpret_cast<char*>(rt::host_ptr(a[0])), a[1], a.str(2), &v));
}

// unsigned int _controlfp(unsigned int new_ctrl, unsigned int mask): the
// older non-"_s" sibling of _controlfp_s above -- same FCW translation,
// returning the (approximated, in MCW terms) new control word instead of
// taking an out-pointer for the previous one.
CDECL(msvcr80, _controlfp) {
    c->fcw = uint16_t(mcw_to_fcw(a[0] & a[1], c->fcw));
    return a[0] & a[1];
}

// __int64 _atoi64(const char* s): parsed via the host CRT, returned in
// edx:eax (the 64-bit return ABI, see vorbisfile.cpp's ov_pcm_total for the
// same pattern).
CDECL(msvcr80, _atoi64) {
    const int64_t v = std::atoll(a.str(0));
    c->edx = uint32_t(uint64_t(v) >> 32);
    return uint32_t(uint64_t(v));
}

namespace {
uint32_t write_tm(const std::tm& tmv) {
    static const uint32_t buf = rt::heap_alloc(36, true);
    wr32(buf + 0, uint32_t(tmv.tm_sec));
    wr32(buf + 4, uint32_t(tmv.tm_min));
    wr32(buf + 8, uint32_t(tmv.tm_hour));
    wr32(buf + 12, uint32_t(tmv.tm_mday));
    wr32(buf + 16, uint32_t(tmv.tm_mon));
    wr32(buf + 20, uint32_t(tmv.tm_year));
    wr32(buf + 24, uint32_t(tmv.tm_wday));
    wr32(buf + 28, uint32_t(tmv.tm_yday));
    wr32(buf + 32, uint32_t(tmv.tm_isdst));
    return buf;
}
uint64_t read_time64(uint32_t p) { return (uint64_t(rd32(p + 4)) << 32) | rd32(p); }
}  // namespace

// struct tm* _gmtime64(const __time64_t*): UTC counterpart of _localtime64.
CDECL(msvcr80, _gmtime64) {
    const std::time_t tt = std::time_t(read_time64(a[0]));
    std::tm tmv{};
    gmtime_r(&tt, &tmv);
    return write_tm(tmv);
}
// char* _ctime64(const __time64_t*): fixed 26-byte "Www Mmm dd hh:mm:ss
// yyyy\n\0" string in a CRT-owned static buffer, same single-shared-cell
// approach as the other single-buffer CRT shims in this file.
CDECL(msvcr80, _ctime64) {
    const std::time_t tt = std::time_t(read_time64(a[0]));
    static const uint32_t buf = rt::heap_alloc(26, true);
    char tmp[26];
    ctime_r(&tt, tmp);
    for (uint32_t i = 0; i < 26; ++i) wr8(buf + i, uint8_t(tmp[i]));
    return buf;
}
// __time64_t _mktime64(struct tm*): normalizes *timeptr in place (as
// std::mktime does) and returns the resulting calendar time in edx:eax.
CDECL(msvcr80, _mktime64) {
    const uint32_t tp = a[0];
    std::tm tmv{};
    tmv.tm_sec = int32_t(rd32(tp + 0));
    tmv.tm_min = int32_t(rd32(tp + 4));
    tmv.tm_hour = int32_t(rd32(tp + 8));
    tmv.tm_mday = int32_t(rd32(tp + 12));
    tmv.tm_mon = int32_t(rd32(tp + 16));
    tmv.tm_year = int32_t(rd32(tp + 20));
    tmv.tm_isdst = int32_t(rd32(tp + 32));
    const std::time_t tt = std::mktime(&tmv);
    wr32(tp + 0, uint32_t(tmv.tm_sec));
    wr32(tp + 4, uint32_t(tmv.tm_min));
    wr32(tp + 8, uint32_t(tmv.tm_hour));
    wr32(tp + 12, uint32_t(tmv.tm_mday));
    wr32(tp + 16, uint32_t(tmv.tm_mon));
    wr32(tp + 20, uint32_t(tmv.tm_year));
    wr32(tp + 24, uint32_t(tmv.tm_wday));
    wr32(tp + 28, uint32_t(tmv.tm_yday));
    const uint64_t t = uint64_t(tt);
    c->edx = uint32_t(t >> 32);
    return uint32_t(t);
}
