#pragma once
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>

namespace shim {
bool flush_before_close(uint32_t handle);

// Normalize both directory conventions for synchronous player data handles.
inline bool checkpoint_path(std::string path, bool include_profiles = true) {
    for (auto& c : path) {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c == '/') c = '\\';
    }
    // GameClient also serializes Profiles/<name>.ltprofile during saves.
    return path.find("\\wbgames\\fear2\\save\\") != std::string::npos ||
           (include_profiles && path.find("\\wbgames\\fear2\\profiles\\") != std::string::npos);
}

// Only used on synchronous, read-only profile/save handles. The descriptor
// can be ahead of the guest by unread() bytes, including at physical EOF.
struct CheckpointReads {
    static constexpr size_t capacity = 64 * 1024;
    std::vector<uint8_t> data;
    size_t pos = 0, end = 0;
    unsigned requests = 0, reads = 0;
    size_t unread() const { return end - pos; }
    template<class Reader>
    ssize_t read(uint8_t* dst, size_t size, Reader source) {
        ++requests;
        size_t copied = 0;
        while (copied < size) {
            if (!unread()) {
                const bool direct = size - copied >= capacity;
                if (!direct && data.empty()) data.resize(capacity);
                ++reads;
                ssize_t n = direct ? source(dst + copied, size - copied) : source(data.data(), capacity);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) return copied ? ssize_t(copied) : n;
                if (direct) return ssize_t(copied) + n;
                pos = 0;
                end = size_t(n);
            }
            const size_t n = unread() < size - copied ? unread() : size - copied;
            std::memcpy(dst + copied, data.data() + pos, n);
            copied += n;
            pos += n;
        }
        return ssize_t(copied);
    }
    off_t seek(int fd, off_t offset, int origin) {
        if (origin == SEEK_CUR && !offset) {
            const off_t at = ::lseek(fd, 0, SEEK_CUR);
            return at < 0 ? at : at - off_t(unread());
        }
        if (origin == SEEK_CUR && __builtin_sub_overflow(offset, off_t(unread()), &offset)) {
            errno = EINVAL;
            return -1;
        }
        const off_t at = ::lseek(fd, offset, origin);
        if (at >= 0) pos = end = 0;
        return at;
    }
};
struct CheckpointWrites {
    static constexpr size_t save_capacity = 512 * 1024;
    size_t capacity = 128 * 1024;
    std::vector<uint8_t> pending;
    uint64_t bytes = 0, ticks = 0;
    unsigned requests = 0, writes = 0;
    bool enabled = false;

    template<class Writer>
    bool drain(Writer write_bytes) {
        size_t offset = 0;
        while (offset < pending.size()) {
            ++writes;
            auto n = write_bytes(pending.data() + offset, pending.size() - offset);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                if (!n) errno = EIO;
                // A retry must never duplicate a prefix that reached disk.
                pending.erase(pending.begin(), pending.begin() + offset);
                return false;
            }
            offset += size_t(n);
        }
        pending.clear();
        return true;
    }

    template<class Writer>
    ssize_t append(const uint8_t* src, size_t size, Writer write_bytes) {
        ++requests;
        bytes += size;
        if ((!enabled || size > capacity - pending.size()) && !drain(write_bytes)) return -1;
        if (!enabled || size >= capacity) {
            ++writes;
            return write_bytes(src, size);
        }
        if (size) {
            if (pending.empty()) pending.reserve(capacity);
            pending.insert(pending.end(), src, src + size);
        }
        return ssize_t(size);
    }
};
} // namespace shim
