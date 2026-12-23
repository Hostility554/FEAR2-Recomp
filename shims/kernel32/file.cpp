// kernel32: files, directories and paths on top of POSIX, through the VFS.
// Overlapped I/O completes synchronously (pread/pwrite at the requested offset),
// which Windows allows and the game's streaming code handles.
#include <dirent.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include "recomp/stall_ticks.h"
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "../guest_printf.h"
#include "../guest_scan.h"
#include "../shim.h"
#include "../vfs.h"
#include "checkpoint_io.h"

using namespace shim;

#if defined(__SWITCH2__)
namespace rt { std::atomic<uint64_t> save_start_ns{0}; }
#include "snapshot_fast.h"
#include "recomp/combat_mode.h"
#include "recomp/combat_probes.h"
extern snapshot::Counts snapshot_counts;
extern std::atomic<X86*> checkpoint_writer;

namespace {
uint64_t phaseTicks[phase_count],componentTicks[5];
#define PHASE_NAME(a) #a,
constexpr const char* phaseNames[]={SAVE_PHASES(PHASE_NAME)};
bool timeSnapshot=false;
struct SaveCallback { uint64_t ticks; unsigned calls, firstTarget; };
SaveCallback callbacks[2],handlers[128];
bool nativeMessages=false;
void countHandler(uint32_t target,uint64_t ticks) {
    // Bounded, allocation-free. Called by the checkpoint writer only.
    for(unsigned i=0;i<128;i++) {
        auto& h=handlers[((target>>4)+i)&127];
        if (h.calls && h.firstTarget!=target) continue;
        h.firstTarget=target; h.ticks+=ticks; ++h.calls; break;
    }
}
}
extern "C" void fear2_save_callback(X86* c,unsigned caller,unsigned target) {
    if (checkpoint_writer.load(std::memory_order_acquire)!=c) {
        recomp_call(c,target); return;
    }
    const auto t=timeSnapshot ? armGetSystemTick() : 0;
    uint32_t handler=0;
    if (nativeMessages) handler=snapshot::forward_message(c,target,recomp_call);
    else recomp_call(c,target);
    if (!timeSnapshot) return;
    const auto elapsed=armGetSystemTick()-t;
    auto& stat=callbacks[caller==0x41ADDDu ? 0 : 1];
    if (!stat.calls++) stat.firstTarget=target;
    stat.ticks+=elapsed;
    if (handler && caller==0x41AE29u) countHandler(handler,elapsed);
}
extern "C" void fear2_save_component(X86* c,unsigned id,void (*fn)(X86*)) {
    if (checkpoint_writer.load(std::memory_order_acquire)!=c || !timeSnapshot) {
        fn(c); return;
    }
    const auto start=armGetSystemTick();
    fn(c);
    componentTicks[id]+=armGetSystemTick()-start;
}
extern "C" void fear2_save_phase(X86* c,unsigned id,void (*fn)(X86*)) {
    if (checkpoint_writer.load(std::memory_order_acquire)!=c || !timeSnapshot) {
        fn(c);
        return;
    }
    const auto t=armGetSystemTick();
    fn(c);
    phaseTicks[id]+=armGetSystemTick()-t;
}
// Time the server calls without writing to SD between them.
extern "C" void fear2_checkpoint_call(X86* c, uint32_t target, uint32_t caller) {
    if (caller==0x106EB820u) {
        snapshot_counts={};

        const auto settings=combat::mode();
        timeSnapshot=(settings&2)!=0;
        callbacks[0]=callbacks[1]={};
        nativeMessages=!std::getenv("FEAR2_ORIGINAL_SNAPSHOT") && !shim::trace_enabled();
        if (timeSnapshot) std::fill_n(handlers,128,SaveCallback{});
        std::fill_n(phaseTicks,phase_count,0);
        std::fill_n(componentTicks,5,0);
        checkpoint_writer.store(c,std::memory_order_release);
        const auto start=armGetSystemTick();
        recomp_call(c,target);
        const auto elapsed=armGetSystemTick()-start;
        checkpoint_writer.store(nullptr,std::memory_order_relaxed);
        rt::log("save-snapshot: target=%08X ms=%.2f fast-words=%u fields=%u writes=%u bulk-bytes=%u vectors=%u server-direct=%u strings=%u references=%u",target,
                armTicksToNs(elapsed)/1e6,snapshot_counts.words,
                snapshot_counts.fields,snapshot_counts.writes,snapshot_counts.read_bytes,snapshot_counts.vectors,snapshot_counts.direct,
                snapshot_counts.strings,snapshot_counts.references);
        if (timeSnapshot) {
            rt::log("save-callbacks: inside=0041AD8C caller-firstTarget-ms-calls 41ADDD=%08X/%.3f/%u 41AE29=%08X/%.3f/%u",
                    callbacks[0].firstTarget,armTicksToNs(callbacks[0].ticks)/1e6,callbacks[0].calls,
                    callbacks[1].firstTarget,armTicksToNs(callbacks[1].ticks)/1e6,callbacks[1].calls);
            if (nativeMessages) {
                std::partial_sort(handlers,handlers+5,handlers+128,
                    [](const auto& a,const auto& b){return a.ticks>b.ticks;});
                char top[256]={};
                size_t n=0;
                for (unsigned i=0;i<5 && handlers[i].calls;++i) {
                    const auto& h=handlers[i];
                    n+=std::snprintf(top+n,sizeof(top)-n," %08X=%.3f/%u",h.firstTarget,
                                     armTicksToNs(h.ticks)/1e6,h.calls);
                }
                rt::log("save-handlers: caller=41AE29 inclusive-ms/calls%s",top);
            }
            rt::log("save-components: inside=10661B20 ms 10637510=%.3f 10792EB0=%.3f 106868C0=%.3f 106E0AD0=%.3f 10723450=%.3f",
                    armTicksToNs(componentTicks[0])/1e6,armTicksToNs(componentTicks[1])/1e6,
                    armTicksToNs(componentTicks[2])/1e6,armTicksToNs(componentTicks[3])/1e6,
                    armTicksToNs(componentTicks[4])/1e6);
            char detail[384]={};
            size_t used=0;
            uint64_t sum=0;
            for (unsigned i=0;i<phase_count;++i) {
                sum+=phaseTicks[i];
                used+=std::snprintf(detail+used,sizeof(detail)-used," %s=%.3f",phaseNames[i],armTicksToNs(phaseTicks[i])/1e6);
            }
            rt::log("save-phases: native-physics=%u mixed=%u other-ms=%.3f%s",settings&1,
                    unsigned(settings!=combat::mode()),armTicksToNs(elapsed>sum ? elapsed-sum : 0)/1e6,detail);
        }
        return;
    }
    struct Stage { uint64_t ticks; uint32_t target; };
    static thread_local Stage prepare{};
    if (caller==0x106EACFDu)
        rt::save_start_ns.store(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count(),std::memory_order_relaxed);
    const auto begin=armGetSystemTick();
    recomp_call(c,target);
    const auto elapsed=armGetSystemTick()-begin;
    if (caller==0x106EACFDu) {
        prepare={elapsed,target};
    } else {
        rt::log("save-stages: prepare=%08X %.2f ms serialize=%08X %.2f ms",
                prepare.target,armTicksToNs(prepare.ticks)/1e6,target,armTicksToNs(elapsed)/1e6);
        prepare={};
    }
}
#endif

#if defined(__SWITCH2__)
namespace rt { uint64_t current_thread_cpu_ns(); }
#endif

namespace {

struct File : KObject {
    File() : KObject(Kind::File) {}
    ~File() override {
        if (fd >= 0 && fd > 2) {
            if (!drain()) rt::log("checkpoint: final flush failed errno=%d", errno);
            ::close(fd);
        }
#if defined(__SWITCH2__)
        if (save && save->requests) {
            const auto close_tick=armGetSystemTick();
            rt::log("%s: %s bytes=%llu requests=%u writes=%u write-ms=%.2f open-to-first-ms=%.2f first-to-close-ms=%.2f",
                    profile ? "profile-write" : "checkpoint", win.c_str(), (unsigned long long)save->bytes, save->requests, save->writes,
                    armTicksToNs(save->ticks) / 1e6,
                    first_write ? armTicksToNs(first_write - opened) / 1e6 : -1.,
                    first_write ? armTicksToNs(close_tick - first_write) / 1e6 : -1.);
            if (!profile && last_write_end) {
                rt::log("save-work: t%u first-to-last-cpu-ms=%.2f longest-gap-ms=%.2f before-request=%u caller=%08X last-to-close-ms=%.2f previous=%08X/%u next=%08X/%u",
                        writer, first_cpu && last_cpu>=first_cpu && !mixed ? double(last_cpu-first_cpu)/1e6 : -1.,
                        armTicksToNs(max_gap)/1e6,gap_request,gap_caller,armTicksToNs(close_tick-last_write_end)/1e6,
                        prev_parent,prev_size,gap_parent,gap_size);
            }
        }
        if (ahead && ahead->requests)
            rt::log("save-read: %s requests=%u reads=%u io-ms=%.2f",win.c_str(),ahead->requests,
                    ahead->reads,armTicksToNs(io_ticks)/1e6);
        if (armTicksToNs(io_ticks) > 100000000 && !overlapped)
            rt::log("slow-file: %s reads=%u writes=%u io-ms=%.2f",win.c_str(),read_calls,write_calls,armTicksToNs(io_ticks)/1e6);
#endif
    }
    int fd = -1;
    bool console = false;
    bool overlapped = false;  // opened with FILE_FLAG_OVERLAPPED
    std::string win, host;
    std::mutex mu;  // serialises seek+read/write pairs
    std::unique_ptr<CheckpointWrites> save;
    std::unique_ptr<CheckpointReads> ahead;
#if defined(__SWITCH2__)
    bool profile = false;
    uint64_t opened = 0, first_write = 0;
    uint64_t first_cpu = 0, last_cpu = 0, max_gap = 0, last_write_end = 0;
    uint32_t writer = 0, gap_request = 0, gap_caller = 0;
    uint32_t gap_parent=0, gap_size=0, prev_parent=0, prev_size=0, last_parent=0, last_size=0;
    bool mixed = false;
    uint64_t io_ticks = 0;
    unsigned read_calls = 0, write_calls = 0;
#endif
    off_t seek(off_t offset, int origin) {
        if (ahead) return ahead->seek(fd, offset, origin);
        // Querying the logical position must not turn every small write into
        // an SD transfer. Real seeks still drain before moving the descriptor.
        if (save && origin == SEEK_CUR && offset == 0 && !save->pending.empty()) {
            const auto pos = ::lseek(fd, 0, SEEK_CUR);
            return pos < 0 ? pos : pos + off_t(save->pending.size());
        }
        return drain() ? ::lseek(fd, offset, origin) : -1;
    }
    // Call under mu or with exclusive ownership at destruction.
    bool drain() {
        if (!save || save->pending.empty()) return true;
#if defined(__SWITCH2__)
        rt::StallTimer time{save->ticks};
#endif
        if (save->drain([&](const void* p, size_t n) { return ::write(fd, p, n); })) return true;
        set_last_error(errno == ENOSPC ? 112u : 29u); // DISK_FULL / WRITE_FAULT
        return false;
    }
};

struct Find : KObject {
    Find() : KObject(Kind::Find) {}
    std::vector<std::string> names;
    std::string host_dir;
    size_t next = 0;
};

constexpr uint32_t GENERIC_READ = 0x80000000, GENERIC_WRITE = 0x40000000;
constexpr uint32_t CREATE_NEW = 1, CREATE_ALWAYS = 2, OPEN_EXISTING = 3, OPEN_ALWAYS = 4, TRUNCATE_EXISTING = 5;
constexpr uint32_t FILE_ATTRIBUTE_READONLY = 0x1, FILE_ATTRIBUTE_DIRECTORY = 0x10, FILE_ATTRIBUTE_NORMAL = 0x80;
constexpr uint32_t INVALID_ATTRS = 0xFFFFFFFF;

uint32_t errno_to_win(int e) {
    switch (e) {
        case ENOENT: return ERROR_FILE_NOT_FOUND;
        case ENOTDIR: return ERROR_PATH_NOT_FOUND;
        case EEXIST: return ERROR_FILE_EXISTS;
        case EACCES: case EPERM: case EROFS: return ERROR_ACCESS_DENIED;
        default: return ERROR_INVALID_PARAMETER;
    }
}

std::string parent(const std::string& host) {
    const size_t s = host.rfind('/');
    return s == std::string::npos ? "." : host.substr(0, s);
}

void mkdirs(const std::string& dir) {
    struct stat st;
    if (dir.empty() || stat(dir.c_str(), &st) == 0) return;
    mkdirs(parent(dir));
    ::mkdir(dir.c_str(), 0755);
}

bool is_data_path(const std::string& host) { return vfs::is_data_path(host); }

std::shared_ptr<File> std_handle(uint32_t which) {
    static std::shared_ptr<File> out[3];
    static std::once_flag once;
    std::call_once(once, [] {
        for (int i = 0; i < 3; ++i) {
            out[i] = std::make_shared<File>();
            out[i]->fd = i;
            out[i]->console = true;
        }
    });
    return out[which];
}

std::shared_ptr<File> file_for(uint32_t h) {
    if (h == 0xFFFFFFF6) return std_handle(0);  // STD_INPUT_HANDLE values used as handles
    if (h == 0xFFFFFFF5) return std_handle(1);
    if (h == 0xFFFFFFF4) return std_handle(2);
    return handle_as<File>(h);
}

}  // namespace

uint32_t shim::open_file(const std::string& win, uint32_t access, uint32_t disposition) {
    return open_file_ex(win, access, disposition, 0);
}

uint32_t shim::open_file_ex(const std::string& win, uint32_t access, uint32_t disposition, uint32_t flags_attrs) {
    const std::string host = vfs::host_path(win);
    int flags = O_RDONLY;
    if ((access & GENERIC_WRITE) && (access & GENERIC_READ)) flags = O_RDWR;
    else if (access & GENERIC_WRITE) flags = O_WRONLY;
    switch (disposition) {
        case CREATE_NEW: flags |= O_CREAT | O_EXCL; break;
        case CREATE_ALWAYS: flags |= O_CREAT | O_TRUNC; break;
        case OPEN_ALWAYS: flags |= O_CREAT; break;
        case TRUNCATE_EXISTING: flags |= O_TRUNC; break;
        default: break;
    }
    if (flags & O_CREAT) {
        if (is_data_path(host)) mkdirs(parent(host));
        vfs::invalidate(parent(host));
    }
    struct stat st;
    const bool existed = stat(host.c_str(), &st) == 0;
    if (existed && S_ISDIR(st.st_mode)) flags = O_RDONLY;  // FILE_FLAG_BACKUP_SEMANTICS directory handles
    const int fd = ::open(host.c_str(), flags | O_CLOEXEC, 0644);
    if (fd < 0) {
        set_last_error(errno_to_win(errno) == ERROR_FILE_NOT_FOUND && !existed && errno == ENOENT &&
                               stat(parent(host).c_str(), &st) != 0
                           ? ERROR_PATH_NOT_FOUND
                           : errno_to_win(errno));
        return kInvalidHandle;
    }
    auto f = std::make_shared<File>();
    f->fd = fd;
    f->win = vfs::full_path(win);
    f->host = host;
    f->overlapped = (flags_attrs & 0x40000000) != 0;
#if defined(__SWITCH2__)
    if (checkpoint_path(f->win) && is_data_path(host)) {
        const bool buffered = !(flags_attrs & 0xe0000000u) && !std::getenv("FEAR2_DIRECT_SAVE");
        if (access & GENERIC_WRITE) {
            f->profile = !checkpoint_path(f->win, false);
            f->save = std::make_unique<CheckpointWrites>();
            f->opened = armGetSystemTick();
            // Keep a typical 320-384 KiB save together. Profiles remain small.
            // Seeks, explicit flushes and close still synchronously drain it.
            f->save->capacity = f->profile ? 8192 : CheckpointWrites::save_capacity;
            f->save->enabled = buffered && (disposition == CREATE_ALWAYS || disposition == CREATE_NEW ||
                                            disposition == TRUNCATE_EXISTING);
        } else if (buffered && (access & GENERIC_READ) && existed && S_ISREG(st.st_mode)) {
            f->ahead = std::make_unique<CheckpointReads>();
        }
    }
#endif
    set_last_error((existed && (disposition == CREATE_ALWAYS || disposition == OPEN_ALWAYS)) ? ERROR_ALREADY_EXISTS : 0);
    static const bool log_files = std::getenv("FEAR2_LOG_FILES") != nullptr;
    if (log_files) rt::log("t%u open %s%s", rt::current_thread_id(), f->win.c_str(), f->overlapped ? " (overlapped)" : "");
    return handle_new(f);
}

namespace {

void filetime_from(uint32_t dst, const timespec& ts) {
    const uint64_t ft = (uint64_t(ts.tv_sec) + 11644473600ull) * 10000000ull + uint64_t(ts.tv_nsec) / 100;
    wr64(dst, ft);
}

uint32_t attrs_of(const struct stat& st) {
    uint32_t a = S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : 0;
    if (!(st.st_mode & S_IWUSR)) a |= FILE_ATTRIBUTE_READONLY;
    return a ? a : FILE_ATTRIBUTE_NORMAL;
}

uint32_t get_attrs(const std::string& win) {
    struct stat st;
    if (stat(vfs::host_path(win).c_str(), &st) != 0) {
        set_last_error(ERROR_FILE_NOT_FOUND);
        return INVALID_ATTRS;
    }
    return attrs_of(st);
}

// Completes an OVERLAPPED request: Internal, InternalHigh, then signals hEvent.
void complete_overlapped(uint32_t ov, uint32_t bytes, uint32_t status = 0) {
    wr32(ov + 0, status);
    wr32(ov + 4, bytes);
    if (const uint32_t ev = rd32(ov + 16)) set_event(ev);
}

uint32_t do_io(uint32_t h, uint32_t buf, uint32_t n, uint32_t done_out, uint32_t ov, bool write) {
#if defined(__SWITCH2__)
    rt::StallTimer elapsed{rt::stall_ticks.io};
#endif
    auto f = file_for(h);
    if (!f) {
        set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    ssize_t r;
    if (ov) {
        const off_t off = off_t(rd32(ov + 8)) | (off_t(rd32(ov + 12)) << 32);
#if defined(__SWITCH__)
        // libnx has no pread/pwrite: seek there and back under the file's lock,
        // so the position the sequential path uses is kept.
        std::lock_guard lk(f->mu);
        if (!f->drain()) {
            if (done_out) wr32(done_out, 0);
            return 0;
        }
        const off_t pos = ::lseek(f->fd, 0, SEEK_CUR);
        r = ::lseek(f->fd, off, SEEK_SET) < 0 ? -1
            : write ? ::write(f->fd, rt::host_ptr(buf), n) : ::read(f->fd, rt::host_ptr(buf), n);
        ::lseek(f->fd, pos, SEEK_SET);
#else
        r = write ? ::pwrite(f->fd, rt::host_ptr(buf), n, off) : ::pread(f->fd, rt::host_ptr(buf), n, off);
#endif
    } else {
        std::lock_guard lk(f->mu);
#if defined(__SWITCH2__)
        rt::StallTimer operation{f->io_ticks};
        ++(write ? f->write_calls : f->read_calls);
#endif
        if (write && f->save) {
#if defined(__SWITCH2__)
            if (!f->first_write) {
                f->first_write = armGetSystemTick();
                if (!f->profile) {
                    f->writer=rt::current_thread_id();
                    f->first_cpu=rt::current_thread_cpu_ns();
                }
            }
            if (!f->profile) {
                // 417B51 sets EBP immediately after pushing the old frame pointer.
                // Its own WriteFile return address is shared by virtual callers.
                auto* cpu=rt::current_cpu();
                const auto caller=cpu ? rd32(cpu->esp) : 0;
                auto parent=caller==0x417B71 && cpu->ebp>=cpu->esp &&
                    cpu->ebp-cpu->esp<128 && rt::guest_span_backed(cpu->ebp,8)
                    ? rd32(cpu->ebp+4) : 0;
                // 43822D pushes ESI and two arguments before calling
                // 417B51. Report the caller above this shared stream wrapper.
                if (parent==0x438240 && rt::guest_span_backed(cpu->ebp,24))
                    parent=rd32(cpu->ebp+20);
                const auto gap=armGetSystemTick()-f->last_write_end;
                if (f->last_write_end && gap>f->max_gap) {
                    f->max_gap=gap;
                    f->gap_request=f->save->requests+1;
                    f->gap_caller=caller;
                    f->gap_parent=parent; f->gap_size=n;
                    f->prev_parent=f->last_parent; f->prev_size=f->last_size;
                }
                f->last_parent=parent; f->last_size=n;
            }
            const auto write_start=armGetSystemTick();
#endif
            r = f->save->append(static_cast<const uint8_t*>(rt::host_ptr(buf)), n,
                                [&](const void* p, size_t len) { return ::write(f->fd, p, len); });
#if defined(__SWITCH2__)
            f->save->ticks+=armGetSystemTick()-write_start;
            // Checkpoint streams make about twenty requests. Leave the
            // thousands of tiny profile writes out of CPU sampling.
            if (!f->profile) {
                if (rt::current_thread_id()!=f->writer) f->mixed=true;
                f->last_cpu=rt::current_thread_cpu_ns();
                f->last_write_end=armGetSystemTick();
            }
#endif
        } else if (!write && f->ahead) {
            r = f->ahead->read(static_cast<uint8_t*>(rt::host_ptr(buf)), n,
                               [&](void* p, size_t len) { return ::read(f->fd, p, len); });
        } else if (!f->drain()) {
            if (done_out) wr32(done_out, 0);
            return 0;
        } else {
            r = write ? ::write(f->fd, rt::host_ptr(buf), n) : ::read(f->fd, rt::host_ptr(buf), n);
        }
    }
    const int io_error = r < 0 ? errno : 0;
#if defined(__SWITCH__)
    static std::atomic<unsigned> failures{0}, reads{0};
    if (r < 0 && ++failures <= 12)
        rt::log("io-error t%u %s n=%u errno=%d", rt::current_thread_id(), f->win.c_str(), n, io_error);
    if (!write && r > 0) {
        const unsigned seq = ++reads;
        if (!(seq & (seq - 1)))
            rt::log("read #%u t%u %s n=%u got=%zd", seq, rt::current_thread_id(), f->win.c_str(), n, r);
    }
#endif
    static const bool log_io = std::getenv("FEAR2_LOG_FILES") != nullptr;
    if (log_io && !ov)
        rt::log("t%u %s %s n=%u -> %zd", rt::current_thread_id(), write ? "write" : "read", f->win.c_str(), n, r);
    if (log_io && ov)
        rt::log("t%u %s %s @%llu n=%u -> %zd (ov %08X ev %08X)", rt::current_thread_id(), write ? "write" : "read",
                f->win.c_str(), (unsigned long long)(off_t(rd32(ov + 8)) | (off_t(rd32(ov + 12)) << 32)), n, r, ov,
                rd32(ov + 16));
    if (r < 0) {
        set_last_error(errno_to_win(io_error));
        if (done_out) wr32(done_out, 0);
        return 0;
    }
    if (done_out) wr32(done_out, uint32_t(r));
    if (ov) {
        if (!write && r == 0 && n) {
            // Publish final status before waking the waiting thread.
            complete_overlapped(ov, 0, 0xC0000011);  // STATUS_END_OF_FILE
            set_last_error(ERROR_HANDLE_EOF);
            return 0;
        }
        complete_overlapped(ov, uint32_t(r));
        // Like Windows for real asynchronous handles: report the request as
        // pending even though the data is already there; the caller then
        // completes it through its event / GetOverlappedResult path.
        if (f->overlapped) {
            if (done_out) wr32(done_out, 0);
            set_last_error(ERROR_IO_PENDING);
            return 0;
        }
    }
    return 1;
}

// struct stat's timestamps: Darwin names them st_*timespec, POSIX st_*tim.
#if defined(__APPLE__)
#define ST_CTIME(st) (st).st_ctimespec
#define ST_ATIME(st) (st).st_atimespec
#define ST_MTIME(st) (st).st_mtimespec
#else
#define ST_CTIME(st) (st).st_ctim
#define ST_ATIME(st) (st).st_atim
#define ST_MTIME(st) (st).st_mtim
#endif

// Windows wildcard match, ignoring case (newlib's fnmatch has no FNM_CASEFOLD).
bool match_name(const std::string& pattern, const char* name) {
#if defined(FNM_CASEFOLD)
    return fnmatch(pattern.c_str(), name, FNM_CASEFOLD) == 0;
#else
    std::string p = pattern, n = name;
    for (char& c : p) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (char& c : n) c = char(std::tolower(static_cast<unsigned char>(c)));
    return fnmatch(p.c_str(), n.c_str(), 0) == 0;
#endif
}

void fill_find_data(uint32_t d, const std::string& dir, const std::string& name, bool wide) {
    std::memset(rt::host_ptr(d), 0, wide ? 592 : 320);
    struct stat st{};
    stat((dir + "/" + name).c_str(), &st);
    wr32(d + 0, attrs_of(st));
    filetime_from(d + 4, ST_CTIME(st));
    filetime_from(d + 12, ST_ATIME(st));
    filetime_from(d + 20, ST_MTIME(st));
    wr32(d + 28, uint32_t(uint64_t(st.st_size) >> 32));
    wr32(d + 32, uint32_t(st.st_size));
    if (wide) copy_out_w(d + 44, 260, name);
    else copy_out(d + 44, 260, name);
}

// Lists the directory a Win32-style wildcard pattern (e.g. "C:\foo\*.cfg")
// resolves to, matching entries against the pattern's file-name part. Shared
// by the Win32 Find*File* functions below and the CRT _findfirst64 family,
// which enumerate the same filesystem through two different output
// structures (WIN32_FIND_DATA vs. struct __finddata64_t).
std::shared_ptr<Find> build_find(const std::string& pattern_win) {
    const std::string full = vfs::full_path(pattern_win);
    const size_t s = full.rfind('\\');
    const std::string dir_win = full.substr(0, s), pat = full.substr(s + 1);
    auto f = std::make_shared<Find>();
    f->host_dir = vfs::host_path(dir_win.size() == 2 ? dir_win + "\\" : dir_win);
    if (DIR* d = opendir(f->host_dir.c_str())) {
        while (dirent* e = readdir(d))
            if (match_name(pat, e->d_name) || pat == "*.*" || pat == "*") f->names.emplace_back(e->d_name);
        closedir(d);
    }
    return f;
}

uint32_t find_first(const std::string& pattern_win, uint32_t data, bool wide) {
    auto f = build_find(pattern_win);
    if (f->names.empty()) {
        set_last_error(ERROR_FILE_NOT_FOUND);
        return kInvalidHandle;
    }
    fill_find_data(data, f->host_dir, f->names[0], wide);
    f->next = 1;
    return handle_new(f);
}

uint32_t find_next(uint32_t h, uint32_t data, bool wide) {
    auto f = handle_as<Find>(h);
    if (!f || f->next >= f->names.size()) {
        set_last_error(ERROR_NO_MORE_FILES);
        return 0;
    }
    fill_find_data(data, f->host_dir, f->names[f->next++], wide);
    return 1;
}

// struct __finddata64_t (msvcr80's <io.h>): attrib(4), time_create/
// time_access/time_write (__time64_t, 8 bytes each -- plain Unix seconds,
// unlike WIN32_FIND_DATA's 100ns-since-1601 FILETIME), size(__int64, 8
// bytes), name[260]. Total 0x128 bytes.
void fill_finddata64(uint32_t d, const std::string& dir, const std::string& name) {
    std::memset(rt::host_ptr(d), 0, 0x128);
    struct stat st{};
    stat((dir + "/" + name).c_str(), &st);
    wr32(d + 0, attrs_of(st));
    wr64(d + 4, uint64_t(ST_CTIME(st).tv_sec));
    wr64(d + 12, uint64_t(ST_ATIME(st).tv_sec));
    wr64(d + 20, uint64_t(ST_MTIME(st).tv_sec));
    wr64(d + 28, uint64_t(st.st_size));
    copy_out(d + 36, 260, name);
}

// _findfirst64/_findnext64 return an intptr_t handle, with -1 (not 0 or
// INVALID_HANDLE_VALUE's DWORD form) meaning "no match" or "no more files".
uint32_t crt_find_first64(const std::string& pattern_win, uint32_t data) {
    auto f = build_find(pattern_win);
    if (f->names.empty()) return uint32_t(-1);
    fill_finddata64(data, f->host_dir, f->names[0]);
    f->next = 1;
    return handle_new(f);
}

uint32_t crt_find_next64(uint32_t h, uint32_t data) {
    auto f = handle_as<Find>(h);
    if (!f || f->next >= f->names.size()) return uint32_t(-1);
    fill_finddata64(data, f->host_dir, f->names[f->next++]);
    return 0;
}

uint32_t full_path_out(const std::string& in, uint32_t cap, uint32_t buf, uint32_t file_part, bool wide) {
    const std::string full = vfs::full_path(in);
    const uint32_t need = uint32_t(wide ? to_utf16(full).size() : full.size());
    if (cap <= need) return need + 1;
    if (wide) copy_out_w(buf, cap, full);
    else copy_out(buf, cap, full);
    if (file_part) {
        const size_t s = full.rfind('\\');
        const uint32_t off = uint32_t(wide ? to_utf16(full.substr(0, s + 1)).size() * 2 : s + 1);
        wr32(file_part, buf + off);
    }
    return need;
}

}  // namespace

STDCALL(kernel32, CreateFileA, 7) {
    const uint32_t h = open_file_ex(a.str(0), a[1], a[4], a[5]);
    if (h == kInvalidHandle) rt::log("CreateFileA(%s) failed: %u", a.str(0), last_error());
    return h;
}
STDCALL(kernel32, CreateFileW, 7) {
    const std::string n = from_utf16(a[0]);
    const uint32_t h = open_file_ex(n, a[1], a[4], a[5]);
    if (h == kInvalidHandle) rt::log("CreateFileW(%s) failed: %u", n.c_str(), last_error());
    return h;
}
STDCALL(kernel32, ReadFile, 5) { return do_io(a[0], a[1], a[2], a[3], a[4], false); }
STDCALL(kernel32, WriteFile, 5) { return do_io(a[0], a[1], a[2], a[3], a[4], true); }
STDCALL(kernel32, GetOverlappedResult, 4) {  // (file, ov, *bytes, wait)
    if (a[2]) wr32(a[2], rd32(a[1] + 4));
    const uint32_t status = rd32(a[1]);
    if (status == 0xC0000011) {  // STATUS_END_OF_FILE
        set_last_error(ERROR_HANDLE_EOF);
        return 0;
    }
    return 1;
}
STDCALL(kernel32, CancelIo, 1) { return 1; }
bool shim::flush_before_close(uint32_t handle) {
    auto f = file_for(handle);
    if (!f || !f->save) return true;
#if defined(__SWITCH2__)
    rt::StallTimer elapsed{rt::stall_ticks.io};
#endif
    std::lock_guard lk(f->mu);
    return f->drain();
}
STDCALL(kernel32, FlushFileBuffers, 1) { return flush_before_close(a[0]) ? 1 : 0; }

STDCALL(kernel32, SetFilePointer, 4) {
    auto f = file_for(a[0]);
    if (!f) return 0xFFFFFFFF;
    int64_t off = int32_t(a[1]);
    if (a[2]) off = int64_t((uint64_t(rd32(a[2])) << 32) | a[1]);
    std::lock_guard lk(f->mu);
    const off_t r = f->seek(off, int(a[3]));  // FILE_BEGIN/CURRENT/END match SEEK_*
    if (r < 0) {
        set_last_error(ERROR_INVALID_PARAMETER);
        return 0xFFFFFFFF;
    }
    if (a[2]) wr32(a[2], uint32_t(uint64_t(r) >> 32));
    set_last_error(0);
    return uint32_t(r);
}
STDCALL(kernel32, SetFilePointerEx, 5) {
    auto f = file_for(a[0]);
    if (!f) return 0;
    const int64_t off = int64_t((uint64_t(a[2]) << 32) | a[1]);
    std::lock_guard lk(f->mu);
    const off_t r = f->seek(off, int(a[4]));
    if (r < 0) return 0;
    if (a[3]) wr64(a[3], uint64_t(r));
    return 1;
}
STDCALL(kernel32, GetFileSizeEx, 2) {
    auto f = file_for(a[0]);
    if (!f) return 0;
    std::lock_guard lk(f->mu);
    struct stat st;
    if (!f->drain() || fstat(f->fd, &st) != 0) return 0;
    wr64(a[1], uint64_t(st.st_size));
    return 1;
}
STDCALL(kernel32, SetEndOfFile, 1) {
    auto f = file_for(a[0]);
    if (!f) return 0;
    std::lock_guard lk(f->mu);
    if (!f->drain()) return 0;
    return ::ftruncate(f->fd, ::lseek(f->fd, 0, SEEK_CUR)) == 0 ? 1 : 0;
}
STDCALL(kernel32, GetFileType, 1) {
    auto f = file_for(a[0]);
    if (!f) return 0;
    return f->console ? 2 : 1;  // FILE_TYPE_CHAR / FILE_TYPE_DISK
}
STDCALL(kernel32, GetFileInformationByHandle, 2) {
    auto f = file_for(a[0]);
    if (!f) return 0;
    std::lock_guard lk(f->mu);
    struct stat st;
    if (!f->drain() || fstat(f->fd, &st) != 0) return 0;
    const uint32_t d = a[1];
    std::memset(rt::host_ptr(d), 0, 52);
    wr32(d + 0, attrs_of(st));
    filetime_from(d + 4, ST_CTIME(st));
    filetime_from(d + 12, ST_ATIME(st));
    filetime_from(d + 20, ST_MTIME(st));
    wr32(d + 28, 0x1234);  // volume serial
    wr32(d + 32, uint32_t(uint64_t(st.st_size) >> 32));
    wr32(d + 36, uint32_t(st.st_size));
    wr32(d + 40, 1);
    wr32(d + 44, uint32_t(uint64_t(st.st_ino) >> 32));
    wr32(d + 48, uint32_t(st.st_ino));
    return 1;
}
STDCALL(kernel32, GetStdHandle, 1) { return a[0]; }  // the STD_* values double as handles
STDCALL(kernel32, SetStdHandle, 2) { return 1; }
STDCALL(kernel32, SetHandleCount, 1) { return a[0]; }

STDCALL(kernel32, GetFileAttributesA, 1) { return get_attrs(a.str(0)); }
STDCALL(kernel32, GetFileAttributesExA, 3) {
    struct stat st;
    if (stat(vfs::host_path(a.str(0)).c_str(), &st) != 0) {
        set_last_error(ERROR_FILE_NOT_FOUND);
        return 0;
    }
    const uint32_t d = a[2];
    wr32(d + 0, attrs_of(st));
    filetime_from(d + 4, ST_CTIME(st));
    filetime_from(d + 12, ST_ATIME(st));
    filetime_from(d + 20, ST_MTIME(st));
    wr32(d + 28, uint32_t(uint64_t(st.st_size) >> 32));
    wr32(d + 32, uint32_t(st.st_size));
    return 1;
}
STDCALL(kernel32, SetFileAttributesA, 2) { return 1; }
STDCALL(kernel32, SetFileAttributesW, 2) { return 1; }

static uint32_t make_dir(const std::string& win) {
    const std::string host = vfs::host_path(win);
    if (is_data_path(host)) mkdirs(parent(host));
    vfs::invalidate(parent(host));
    if (::mkdir(host.c_str(), 0755) != 0) {
        set_last_error(errno == EEXIST ? ERROR_ALREADY_EXISTS : errno_to_win(errno));
        return 0;
    }
    return 1;
}
STDCALL(kernel32, CreateDirectoryA, 2) { return make_dir(a.str(0)); }
STDCALL(kernel32, CreateDirectoryW, 2) { return make_dir(from_utf16(a[0])); }
STDCALL(kernel32, RemoveDirectoryA, 1) {
    const std::string host = vfs::host_path(a.str(0));
    vfs::invalidate(parent(host));
    return ::rmdir(host.c_str()) == 0 ? 1 : 0;
}
static uint32_t delete_file(const std::string& win) {
    const std::string host = vfs::host_path(win);
    vfs::invalidate(parent(host));
    if (::unlink(host.c_str()) != 0) {
        set_last_error(errno_to_win(errno));
        return 0;
    }
    return 1;
}
STDCALL(kernel32, DeleteFileA, 1) { return delete_file(a.str(0)); }
STDCALL(kernel32, DeleteFileW, 1) { return delete_file(from_utf16(a[0])); }
// int remove(const char* path) / int _rmdir(const char* path): CRT
// semantics (0 success, -1 failure) over the same host operations as
// DeleteFileA/RemoveDirectoryA above, just with errno-style return instead
// of BOOL+SetLastError.
CDECL(msvcr80, remove) {
    const std::string host = vfs::host_path(a.str(0));
    vfs::invalidate(parent(host));
    return ::unlink(host.c_str()) == 0 ? 0u : uint32_t(-1);
}
CDECL(msvcr80, _rmdir) {
    const std::string host = vfs::host_path(a.str(0));
    vfs::invalidate(parent(host));
    return ::rmdir(host.c_str()) == 0 ? 0u : uint32_t(-1);
}
STDCALL(kernel32, MoveFileW, 2) {
    const std::string from = vfs::host_path(from_utf16(a[0])), to = vfs::host_path(from_utf16(a[1]));
    vfs::invalidate(parent(from));
    vfs::invalidate(parent(to));
    return ::rename(from.c_str(), to.c_str()) == 0 ? 1 : 0;
}

STDCALL(kernel32, FindFirstFileA, 2) { return find_first(a.str(0), a[1], false); }
STDCALL(kernel32, FindFirstFileW, 2) { return find_first(from_utf16(a[0]), a[1], true); }
STDCALL(kernel32, FindNextFileA, 2) { return find_next(a[0], a[1], false); }
STDCALL(kernel32, FindNextFileW, 2) { return find_next(a[0], a[1], true); }
STDCALL(kernel32, FindClose, 1) { return handle_close(a[0]) ? 1 : 0; }

// intptr_t _findfirst64(const char* filespec, struct __finddata64_t* fileinfo)
CDECL(msvcr80, _findfirst64) { return crt_find_first64(a.str(0), a[1]); }
// int _findnext64(intptr_t handle, struct __finddata64_t* fileinfo)
CDECL(msvcr80, _findnext64) { return crt_find_next64(a[0], a[1]); }
// int _findclose(intptr_t handle)
CDECL(msvcr80, _findclose) { return handle_close(a[0]) ? 0 : uint32_t(-1); }

namespace {

// Classic "[section]\nkey=value" INI format, read straight off the VFS; no
// caching, since this is called rarely enough (localized-string lookups,
// small config files) that re-reading the file each time isn't worth the
// complexity of tracking changes.
bool read_ini_value(const std::string& file_win, const std::string& section, const std::string& key, std::string& out) {
    std::ifstream in(vfs::host_path(file_win));
    if (!in) return false;
    std::string line, cur_section;
    for (; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t b = line.find_first_not_of(" \t");
        if (b == std::string::npos || line[b] == ';') continue;
        if (line[b] == '[') {
            const size_t e = line.find(']', b);
            cur_section = line.substr(b + 1, e == std::string::npos ? std::string::npos : e - b - 1);
            continue;
        }
        if (strcasecmp(cur_section.c_str(), section.c_str()) != 0) continue;
        const size_t eq = line.find('=', b);
        if (eq == std::string::npos) continue;
        std::string k = line.substr(b, eq - b);
        while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
        if (strcasecmp(k.c_str(), key.c_str()) != 0) continue;
        const std::string v = line.substr(eq + 1);
        const size_t vb = v.find_first_not_of(" \t");
        out = vb == std::string::npos ? "" : v.substr(vb);
        return true;
    }
    return false;
}

// Writes/updates a single "[section]\nkey=value" entry, creating the file
// or section if missing. key == nullptr deletes the whole section; value ==
// nullptr deletes just the key. Minimal but correct for simple settings
// persistence (FEAR2's actual usage) -- not a full INI editor, e.g. a
// deleted key's surrounding comments aren't specially preserved.
bool write_ini_value(const std::string& file_win, const std::string& section, const char* key, const char* value) {
    const std::string host = vfs::host_path(file_win);
    std::vector<std::string> lines;
    {
        std::ifstream in(host);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
        }
    }
    auto is_section_header = [&](const std::string& l) {
        if (l.empty() || l[0] != '[') return false;
        const size_t e = l.find(']');
        return e != std::string::npos && strcasecmp(l.substr(1, e - 1).c_str(), section.c_str()) == 0;
    };
    size_t sec_start = lines.size(), sec_end = lines.size();
    for (size_t i = 0; i < lines.size(); ++i) {
        if (is_section_header(lines[i])) {
            sec_start = i;
            sec_end = lines.size();
            for (size_t j = i + 1; j < lines.size(); ++j) {
                if (!lines[j].empty() && lines[j][0] == '[') {
                    sec_end = j;
                    break;
                }
            }
            break;
        }
    }
    if (!key) {
        if (sec_start < lines.size()) lines.erase(lines.begin() + long(sec_start), lines.begin() + long(sec_end));
    } else {
        size_t key_line = sec_end;
        for (size_t i = sec_start < lines.size() ? sec_start + 1 : lines.size(); i < sec_end; ++i) {
            const size_t eq = lines[i].find('=');
            if (eq == std::string::npos) continue;
            std::string k = lines[i].substr(0, eq);
            while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
            if (strcasecmp(k.c_str(), key) == 0) {
                key_line = i;
                break;
            }
        }
        if (!value) {
            if (key_line < sec_end) lines.erase(lines.begin() + long(key_line));
        } else {
            const std::string entry = std::string(key) + "=" + value;
            if (key_line < sec_end) {
                lines[key_line] = entry;
            } else if (sec_start < lines.size()) {
                lines.insert(lines.begin() + long(sec_end), entry);
            } else {
                lines.push_back("[" + section + "]");
                lines.push_back(entry);
            }
        }
    }
    if (is_data_path(host)) mkdirs(parent(host));
    std::ofstream out(host, std::ios::trunc);
    if (!out) return false;
    for (const std::string& l : lines) out << l << "\n";
    vfs::invalidate(parent(host));
    return true;
}

}  // namespace

// DWORD GetPrivateProfileStringW(section, key, default, buf, cap(wide chars),
// filename): we only implement the common case (section and key both given);
// a null section or key (enumerate all sections/keys) isn't a pattern FEAR2
// actually uses, so it falls through to the default like a missing key would.
STDCALL(kernel32, GetPrivateProfileStringW, 6) {
    std::string v;
    const std::string section = a[0] ? from_utf16(a[0]) : std::string();
    const std::string key = a[1] ? from_utf16(a[1]) : std::string();
    const std::string file = a[5] ? from_utf16(a[5]) : std::string();
    if (!a[0] || !a[1] || !read_ini_value(file, section, key, v)) v = a[2] ? from_utf16(a[2]) : std::string();
    return copy_out_w(a[3], a[4], v);
}
STDCALL(kernel32, GetPrivateProfileStringA, 6) {
    std::string v;
    const std::string section = a[0] ? a.str(0) : std::string();
    const std::string key = a[1] ? a.str(1) : std::string();
    const std::string file = a[5] ? a.str(5) : std::string();
    if (!a[0] || !a[1] || !read_ini_value(file, section, key, v)) v = a[2] ? a.str(2) : std::string();
    return copy_out(a[3], a[4], v);
}
STDCALL(kernel32, WritePrivateProfileStringA, 4) {
    return write_ini_value(a.str(3), a.str(0), a[1] ? a.str(1) : nullptr, a[2] ? a.str(2) : nullptr) ? 1 : 0;
}
STDCALL(kernel32, WritePrivateProfileStringW, 4) {
    const std::string section = from_utf16(a[0]);
    const std::string file = from_utf16(a[3]);
    const std::string key_s = a[1] ? from_utf16(a[1]) : std::string();
    const std::string value_s = a[2] ? from_utf16(a[2]) : std::string();
    return write_ini_value(file, section, a[1] ? key_s.c_str() : nullptr, a[2] ? value_s.c_str() : nullptr) ? 1 : 0;
}

STDCALL(kernel32, GetFullPathNameA, 4) { return full_path_out(a.str(0), a[1], a[2], a[3], false); }
STDCALL(kernel32, GetFullPathNameW, 4) { return full_path_out(from_utf16(a[0]), a[1], a[2], a[3], true); }
uint32_t guest_crt_errno();

// Return a guest Windows path, never the host SD mount point.
CDECL(msvcr80, _getcwd) {
    const std::string cwd = vfs::cwd();
    const int32_t cap = int32_t(a[1]);
    uint32_t dst = a[0];
    if (cap < 0 || (dst && !cap)) {
        wr32(guest_crt_errno(), 22);
        return 0;
    }
    if (dst && uint32_t(cap) <= cwd.size()) {
        wr32(guest_crt_errno(), 34);
        return 0;
    }
    if (!dst) {
        dst = rt::heap_alloc(std::max(uint32_t(cap), uint32_t(cwd.size() + 1)));
        if (!dst) { wr32(guest_crt_errno(), 12); return 0; }
    }
    std::memcpy(rt::host_ptr(dst), cwd.c_str(), cwd.size() + 1);
    static std::atomic<unsigned> calls{0};
    if (++calls <= 3) rt::log("CRT _getcwd: %s", cwd.c_str());
    return dst;
}

STDCALL(kernel32, GetCurrentDirectoryA, 2) {
    const std::string d = vfs::cwd();
    if (a[0] <= d.size()) return uint32_t(d.size() + 1);
    return copy_out(a[1], a[0], d);
}
STDCALL(kernel32, SetCurrentDirectoryA, 1) {
    if (vfs::set_cwd(a.str(0))) return 1;
    set_last_error(ERROR_PATH_NOT_FOUND);
    return 0;
}
STDCALL(kernel32, GetDriveTypeA, 1) { return 3; }  // DRIVE_FIXED
STDCALL(kernel32, GetDriveTypeW, 1) { return 3; }
STDCALL(kernel32, GetDiskFreeSpaceA, 5) {
    if (a[1]) wr32(a[1], 8);
    if (a[2]) wr32(a[2], 512);
    if (a[3]) wr32(a[3], 0x00F00000);
    if (a[4]) wr32(a[4], 0x01000000);
    return 1;
}
STDCALL(kernel32, GetDiskFreeSpaceExA, 4) {
    const uint64_t free = 64ull << 30, total = 256ull << 30;
    if (a[1]) wr64(a[1], free);
    if (a[2]) wr64(a[2], total);
    if (a[3]) wr64(a[3], free);
    return 1;
}
STDCALL(kernel32, GetWindowsDirectoryA, 2) { return copy_out(a[0], a[1], "C:\\Windows"); }
STDCALL(kernel32, GetSystemDirectoryA, 2) { return copy_out(a[0], a[1], "C:\\Windows\\system32"); }

namespace {

std::string temp_directory() {
    std::string path;
    if (const char* value = std::getenv("TMP"); value && *value) path = value;
    else if (const char* value = std::getenv("TEMP"); value && *value) path = value;
    else if (const char* profile = std::getenv("USERPROFILE"); profile && *profile)
        path = std::string(profile) + "\\AppData\\Local\\Temp";
    else
        path = "C:\\Users\\Player\\AppData\\Local\\Temp";
    if (path.back() != '\\' && path.back() != '/') path.push_back('\\');
    return path;
}

}  // namespace

// Windows returns the path length without the NUL on success, and the required
// size including the NUL when the caller's buffer is too small.
STDCALL(kernel32, GetTempPathA, 2) {
    const std::string path = temp_directory();
    const uint32_t required = uint32_t(path.size() + 1);
    if (!a[0] || !a[1] || a[0] < required) {
        if (a[0] && a[1]) copy_out(a[1], a[0], path);
        set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return required;
    }
    copy_out(a[1], a[0], path);
    set_last_error(ERROR_SUCCESS);
    return uint32_t(path.size());
}

STDCALL(kernel32, GetTempFileNameA, 4) {
    if (!a[0] || !a[3]) { set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    std::string directory = a.str(0);
    if (directory.empty()) { set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    if (directory.back() != '\\' && directory.back() != '/') directory.push_back('\\');
    std::string prefix = a[1] && a.str(1) ? a.str(1) : "tmp";
    if (prefix.size() > 3) prefix.resize(3);

    static std::atomic<uint32_t> sequence{1};
    const uint32_t requested = a[2] & 0xFFFFu;
    for (uint32_t attempt = 0; attempt < (requested ? 1u : 0x10000u); ++attempt) {
        uint32_t unique = requested;
        if (!unique) {
            unique = sequence.fetch_add(1, std::memory_order_relaxed) & 0xFFFFu;
            if (!unique) continue;
        }
        char suffix[16];
        std::snprintf(suffix, sizeof(suffix), "%04X.tmp", unique);
        const std::string filename = directory + prefix + suffix;

        if (!requested) {
            const uint32_t file = open_file_ex(filename, GENERIC_READ | GENERIC_WRITE, CREATE_NEW, 0);
            if (file == kInvalidHandle) {
                if (last_error() == ERROR_FILE_EXISTS) continue;
                return 0;
            }
            handle_close(file);
        }
        if (copy_out(a[3], 260, filename) != filename.size()) {
            set_last_error(ERROR_INSUFFICIENT_BUFFER);
            return 0;
        }
        set_last_error(ERROR_SUCCESS);
        return unique;
    }
    set_last_error(ERROR_FILE_EXISTS);
    return 0;
}

// Pipes and child processes are only used by optional tools paths.
STDCALL(kernel32, CreatePipe, 4) {
    set_last_error(ERROR_NOT_SUPPORTED);
    return 0;
}
STDCALL(kernel32, PeekNamedPipe, 6) { return 0; }

// Console output goes to stderr.
static uint32_t console_write(uint32_t buf, uint32_t n, uint32_t written, bool wide) {
    const std::string s = wide ? from_utf16(buf, int(n)) : std::string(rt::host_str(buf), n);
    std::fwrite(s.data(), 1, s.size(), stderr);
    if (written) wr32(written, n);
    return 1;
}
STDCALL(kernel32, WriteConsoleA, 5) { return console_write(a[1], a[2], a[3], false); }
STDCALL(kernel32, WriteConsoleW, 5) { return console_write(a[1], a[2], a[3], true); }
STDCALL(kernel32, GetConsoleMode, 2) { return 0; }
STDCALL(kernel32, GetConsoleCP, 0) { return 437; }
STDCALL(kernel32, GetConsoleOutputCP, 0) { return 437; }
STDCALL(kernel32, SetConsoleCtrlHandler, 2) { return 1; }

// ---- msvcr80.dll stdio (FILE*) ----
// The guest never dereferences a FILE* itself (every consumer is one of the
// CRT functions below), so an opaque handle into this table is enough --
// no need to fake up the real CRT's FILE struct layout in guest memory.
namespace {
std::mutex g_file_mu;
std::unordered_map<uint32_t, FILE*> g_files;
// Keep ordinary streams outside the fixed __iob_func slots even after wrap.
uint32_t g_next_file_handle = 0x200;

// __iob_func's _iob[3] (stdin/stdout/stderr): reserve small fixed handle
// values spaced like the real CRT's 0x20-byte FILE struct so that the
// common `__iob_func() + N` pointer arithmetic (computing &_iob[1] for
// stdout, etc.) lands on the right reserved handle in our table instead of
// needing to actually replicate the struct's layout in guest memory.
constexpr uint32_t kIobBase = 0x100, kIobStride = 0x20;
struct IobInit {
    IobInit() {
        g_files[kIobBase + 0 * kIobStride] = stdin;
        g_files[kIobBase + 1 * kIobStride] = stdout;
        g_files[kIobBase + 2 * kIobStride] = stderr;
    }
} g_iob_init;
}  // namespace

CDECL(msvcr80, __iob_func) { return kIobBase; }

CDECL(msvcr80, fopen) {
    const std::string win = a.str(0);
    const char* mode = a.str(1);
    const std::string host = vfs::host_path(win);
    if (mode[0] == 'w' || mode[0] == 'a') {
        if (is_data_path(host)) mkdirs(parent(host));
    }
    FILE* f = std::fopen(host.c_str(), mode);
    if (!f) return 0;
    if (mode[0] == 'w' || mode[0] == 'a') vfs::invalidate(parent(host));
    std::lock_guard lk(g_file_mu);
    uint32_t h;
    do {
        h = g_next_file_handle++;
        if (!g_next_file_handle) g_next_file_handle = 0x200;
    } while (g_files.count(h));
    g_files.emplace(h, f);
    return h;
}
// Keep descriptors in the guest stream namespace. Only translate to a
// host descriptor while holding the lock that protects the underlying FILE.
CDECL(msvcr80, _fileno) {
    std::lock_guard lk(g_file_mu);
    if (!g_files.count(a[0])) { wr32(guest_crt_errno(), 9); return UINT32_MAX; }
    if (a[0] >= kIobBase && a[0] <= kIobBase + 2*kIobStride)
        return (a[0] - kIobBase) / kIobStride;
    return a[0];
}

CDECL(msvcr80, _fstat64i32) {
    const uint32_t dst = a[1];
    if (!dst) { wr32(guest_crt_errno(), 22); return UINT32_MAX; }
    const uint32_t h = a[0] < 3 ? kIobBase + a[0]*kIobStride : a[0];
    struct stat st{};
    {
        std::lock_guard lk(g_file_mu);
        auto it = g_files.find(h);
        if (it == g_files.end() || ::fstat(::fileno(it->second), &st) != 0) {
            wr32(guest_crt_errno(), 9);
            return UINT32_MAX;
        }
    }
    // 0048795D reads size at +20 and modification time at +32.
    std::memset(rt::host_ptr(dst), 0, 48);
    wr32(dst, 2); // drive C
    wr16(dst + 6, uint16_t(st.st_mode));
    wr16(dst + 8, uint16_t(st.st_nlink));
    wr32(dst + 16, 2);
    wr32(dst + 20, uint32_t(st.st_size));
    wr64(dst + 24, uint64_t(ST_ATIME(st).tv_sec));
    wr64(dst + 32, uint64_t(ST_MTIME(st).tv_sec));
    wr64(dst + 40, uint64_t(ST_CTIME(st).tv_sec));
    return 0;
}

CDECL(msvcr80, fclose) {
    std::lock_guard lk(g_file_mu);
    auto it = g_files.find(a[0]);
    if (it == g_files.end()) return uint32_t(-1);
    const int r = std::fclose(it->second);
    g_files.erase(it);
    return uint32_t(r);
}
CDECL(msvcr80, fscanf) {
    std::lock_guard lk(g_file_mu);
    auto it = g_files.find(a[0]);
    if (it == g_files.end()) return UINT32_MAX;
    return shim::scan_file(it->second, a.str(1), a[2]);
}
CDECL(msvcr80, fread) {
    std::lock_guard lk(g_file_mu);
    auto it = g_files.find(a[3]);
    if (it == g_files.end()) return 0;
    return uint32_t(std::fread(rt::host_ptr(a[0]), a[1], a[2], it->second));
}
CDECL(msvcr80, fwrite) {
    std::lock_guard lk(g_file_mu);
    auto it = g_files.find(a[3]);
    if (it == g_files.end()) return 0;
    return uint32_t(std::fwrite(rt::host_ptr(a[0]), a[1], a[2], it->second));
}
CDECL(msvcr80, fseek) {
    std::lock_guard lk(g_file_mu);
    auto it = g_files.find(a[0]);
    if (it == g_files.end()) return uint32_t(-1);
    return uint32_t(std::fseek(it->second, int32_t(a[1]), int32_t(a[2])));
}
CDECL(msvcr80, ftell) {
    std::lock_guard lk(g_file_mu);
    auto it = g_files.find(a[0]);
    if (it == g_files.end()) return uint32_t(-1);
    return uint32_t(std::ftell(it->second));
}
CDECL(msvcr80, feof) {
    std::lock_guard lk(g_file_mu);
    auto it = g_files.find(a[0]);
    return it == g_files.end() ? 0u : (std::feof(it->second) ? 1u : 0u);
}
CDECL(msvcr80, ferror) {
    std::lock_guard lk(g_file_mu);
    auto it = g_files.find(a[0]);
    return it == g_files.end() ? 0u : (std::ferror(it->second) ? 1u : 0u);
}
// Flush guest streams only. The runtime also owns unrelated host logs.
CDECL(msvcr80, fflush) {
    std::lock_guard lk(g_file_mu);
    if (!a[0]) {
        uint32_t result = 0;
        for (const auto& entry : g_files)
            if (entry.first != kIobBase && std::fflush(entry.second)) result = uint32_t(-1);
        return result;
    }
    auto it = g_files.find(a[0]);
    return it == g_files.end() ? uint32_t(-1) : uint32_t(std::fflush(it->second));
}
CDECL(msvcr80, rewind) {
    std::lock_guard lk(g_file_mu);
    auto it = g_files.find(a[0]);
    if (it != g_files.end()) std::rewind(it->second);
    return 0;
}
CDECL(msvcr80, fgetc) {
    std::lock_guard lk(g_file_mu);
    auto it = g_files.find(a[0]);
    return it == g_files.end() ? uint32_t(-1) : uint32_t(std::fgetc(it->second));
}
CDECL(msvcr80, fputc) {
    std::lock_guard lk(g_file_mu);
    auto it = g_files.find(a[1]);
    return it == g_files.end() ? uint32_t(-1) : uint32_t(std::fputc(int32_t(a[0]), it->second));
}
// char* fgets(char* buf, int n, FILE*): reads into a host-side scratch
// buffer first (std::fgets needs a real contiguous buffer, not scattered
// guest memory accessors), then copies out -- same shape as every other
// "format/parse on the host, copy_out the result" shim in this codebase.
CDECL(msvcr80, fgets) {
    std::lock_guard lk(g_file_mu);
    auto it = g_files.find(a[2]);
    if (it == g_files.end() || int32_t(a[1]) <= 0) return 0;
    std::vector<char> buf(a[1]);
    if (!std::fgets(buf.data(), int32_t(a[1]), it->second)) return 0;
    const uint32_t len = uint32_t(std::strlen(buf.data()));
    for (uint32_t i = 0; i <= len; ++i) wr8(a[0] + i, uint8_t(buf[i]));
    return a[0];
}
CDECL(msvcr80, fputs) {
    std::lock_guard lk(g_file_mu);
    auto it = g_files.find(a[1]);
    if (it == g_files.end()) return uint32_t(-1);
    return uint32_t(std::fputs(a.str(0), it->second));
}

// int sprintf(char*, const char*, ...) / _snprintf(char*, size_t, const
// char*, ...): true cdecl variadic functions -- their varargs sit directly
// on our own stack frame right after the format argument, at the guest
// address of that argument slot (c->esp + 4 + 4*i), unlike a va_list
// parameter (vsprintf/_vsnprintf below) where the caller already computed
// and passed that address as a plain value.
CDECL(msvcr80, sprintf) {
    const std::string s = shim::guest_format(a.str(1), c->esp + 4 + 4 * 2);
    return shim::copy_out(a[0], 0xFFFFFFFFu, s);
}
CDECL(msvcr80, vsprintf) {
    const std::string s = shim::guest_format(a.str(1), a[2]);
    return shim::copy_out(a[0], 0xFFFFFFFFu, s);
}
CDECL(msvcr80, _vsnprintf) {
    const std::string s = shim::guest_format(a.str(2), a[3]);
    const uint32_t written = shim::copy_out(a[0], a[1], s);
    return written < s.size() ? uint32_t(-1) : written;
}
CDECL(msvcr80, _snprintf) {
    const std::string s = shim::guest_format(a.str(2), c->esp + 4 + 4 * 3);
    const uint32_t written = shim::copy_out(a[0], a[1], s);
    return written < s.size() ? uint32_t(-1) : written;
}
CDECL(msvcr80, fprintf) {
    std::lock_guard lk(g_file_mu);
    auto it = g_files.find(a[0]);
    if (it == g_files.end()) return uint32_t(-1);
    const std::string s = shim::guest_format(a.str(1), c->esp + 4 + 4 * 2);
    const size_t written = std::fwrite(s.data(), 1, s.size(), it->second);
    return written == s.size() ? uint32_t(written) : uint32_t(-1);
}

// void qsort(void* base, size_t num, size_t size, int (*cmp)(const void*,
// const void*)): sorts an index permutation first (comparator calls read
// the original, not-yet-moved elements either way), then applies it to the
// guest array via one host-side scratch copy -- avoids needing an in-place
// guest-memory swap routine.
CDECL(msvcr80, qsort) {
    const uint32_t base = a[0], count = a[1], size = a[2], cmp = a[3];
    if (count < 2 || size == 0) return 0;
    std::vector<uint32_t> idx(count);
    for (uint32_t i = 0; i < count; ++i) idx[i] = i;
    std::stable_sort(idx.begin(), idx.end(), [&](uint32_t i, uint32_t j) {
        return int32_t(rt::invoke(c, cmp, {base + i * size, base + j * size}, false)) < 0;
    });
    std::vector<uint8_t> tmp(uint64_t(count) * size);
    for (uint32_t i = 0; i < count; ++i) std::memcpy(tmp.data() + i * size, rt::host_ptr(base + idx[i] * size), size);
    std::memcpy(rt::host_ptr(base), tmp.data(), tmp.size());
    return 0;
}
