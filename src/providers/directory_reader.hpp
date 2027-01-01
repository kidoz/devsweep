#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <optional>
#include <stop_token>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <cstring>
#include <sys/attr.h>
#include <sys/vnode.h>
#else
#include "core.hpp"
#include "pressure.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <linux/stat.h>
#include <sched.h>
#include <semaphore>
#include <sys/sysmacros.h>
#include <thread>
#endif

namespace devsweep {
struct OpenDirectoryInfo {
    struct stat status{};
    std::optional<std::uint64_t> mount;

    bool read(int fd) {
#if defined(__linux__) && defined(STATX_MNT_ID)
        // One descriptor lookup supplies both the directory identity and its mount.
        struct statx info{};
        constexpr auto fields = STATX_TYPE | STATX_MODE | STATX_NLINK | STATX_UID | STATX_INO |
                                STATX_MTIME | STATX_CTIME | STATX_SIZE;
        if (statx(fd, "", AT_EMPTY_PATH, fields | STATX_MNT_ID, &info) == 0) {
            if (info.stx_mask & STATX_MNT_ID) mount = info.stx_mnt_id;
            if ((info.stx_mask & fields) == fields) {
                status.st_dev = makedev(info.stx_dev_major, info.stx_dev_minor);
                status.st_ino = info.stx_ino;
                status.st_mode = info.stx_mode;
                status.st_nlink = info.stx_nlink;
                status.st_uid = info.stx_uid;
                status.st_size = info.stx_size;
                status.st_mtim = {info.stx_mtime.tv_sec, info.stx_mtime.tv_nsec};
                status.st_ctim = {info.stx_ctime.tv_sec, info.stx_ctime.tv_nsec};
                return true;
            }
        }
#endif
        return fstat(fd, &status) == 0;
    }
};

#ifdef __linux__
class WorkerCapacity {
    using Clock = std::chrono::steady_clock;
    Clock::time_point next{};
    unsigned available{1};

  public:
    unsigned limit() {
        auto now = Clock::now();
        if (now >= next) {
            next = now + std::chrono::seconds(1);
            cpu_set_t cpus{};
            auto pressure = Pressure::sample();
            available = 1;
            if (!pressure.cpu && !pressure.io) {
                available = sched_getaffinity(0, sizeof(cpus), &cpus)
                                ? 2U
                                : std::max(1U, unsigned(CPU_COUNT(&cpus)));
            }
        }
        return available;
    }
};

// readdir owns its buffer. Copy only a bounded run of regular names and
// finish every lookup before yielding the descriptor or visiting children.
class MetadataBatch {
    struct Entry {
        char name[256];
        struct stat status;
        bool valid;
    };
    std::array<Entry, 512> entries;
    std::atomic_size_t next{};
    size_t count{};
    int fd{};
    std::stop_token stop;
    struct Helper {
        std::binary_semaphore start{0}, finished{0};
        std::jthread thread;
    };
    std::array<Helper, ScanLimits::max_workers - 1> helpers{};

    // Slow and cached lookups can occur in the same directory. Claim small
    // runs to share the slower part of a batch across the available workers.
    void lookup() {
        constexpr size_t chunk = 16;
        while (!stop.stop_requested()) {
            auto begin = next.fetch_add(chunk, std::memory_order_relaxed);
            if (begin >= count) break;
            auto end = std::min(count, begin + chunk);
            for (auto i = begin; i < end && !stop.stop_requested(); ++i) {
                auto& e = entries[i];
                e.valid = fstatat(fd, e.name, &e.status, AT_SYMLINK_NOFOLLOW) == 0;
            }
        }
    }

  public:
    void open(int directory, const std::stop_token& token) {
        fd = directory;
        stop = token;
    }
    bool append(const char* name) {
        auto length = std::strlen(name);
        if (length >= sizeof(entries.front().name)) return false;
        std::memcpy(entries[count++].name, name, length + 1);
        return true;
    }
    bool full() const { return count == entries.size(); }
    void flush(auto& visit, unsigned workers) {
        if (!count) return;
        // The calling thread participates. Use at least 32 names per worker.
        const auto limit = std::min({workers, ScanLimits::max_workers, unsigned(count / 32)});
        unsigned active = 0;
        while (active + 1 < limit) {
            auto& helper = helpers[active];
            if (!helper.thread.joinable()) {
                try {
                    helper.thread = std::jthread([this, &helper] {
                        for (;;) {
                            helper.start.acquire();
                            if (!count) return;
                            lookup();
                            helper.finished.release();
                        }
                    });
                } catch (const std::system_error&) {
                    // A thread quota must not prevent a complete walk.
                    break;
                }
            }
            ++active;
        }
        if (active) {
            next.store(0, std::memory_order_relaxed);
            for (unsigned i = 0; i < active; ++i)
                helpers[i].start.release();
            lookup();
            for (unsigned i = 0; i < active; ++i)
                helpers[i].finished.acquire();
            if (stop.stop_requested()) {
                count = 0;
                return;
            }
            for (size_t i = 0; i < count; ++i) {
                auto& e = entries[i];
                visit(e.name, e.valid ? &e.status : nullptr);
            }
        } else {
            for (size_t i = 0; i < count; ++i)
                visit(entries[i].name, nullptr);
        }
        count = 0;
    }
    ~MetadataBatch() {
        count = 0;
        for (auto& helper : helpers)
            if (helper.thread.joinable()) helper.start.release();
    }
};
#endif

// A batch ends before descending, so one buffer serves the whole walk.
class DirectoryReader {
#ifdef __linux__
    WorkerCapacity capacity;
    std::unique_ptr<MetadataBatch> batch;
#endif
#ifdef __APPLE__
    static constexpr size_t capacity = 64UL * 1024;
    std::unique_ptr<char[]> buffer;
    // FSOPT_PACK_INVAL_ATTRS fixes field offsets even for unavailable attributes.
    // The returned mask still determines which values can be used.
#pragma pack(push, 4)
    struct Attributes {
        uint32_t length;
        attribute_set_t returned;
        uint32_t error;
        attrreference_t name;
        dev_t device;
        uint32_t type;
        timespec modified, changed;
        uid_t owner;
        uint32_t mode;
        uint64_t inode;
        uint32_t links;
        off_t allocated, size;
    };
#pragma pack(pop)
    static constexpr uint32_t common = ATTR_CMN_NAME | ATTR_CMN_DEVID | ATTR_CMN_OBJTYPE |
                                       ATTR_CMN_MODTIME | ATTR_CMN_CHGTIME | ATTR_CMN_OWNERID |
                                       ATTR_CMN_ACCESSMASK | ATTR_CMN_FILEID;
    static constexpr uint32_t file = ATTR_FILE_LINKCOUNT | ATTR_FILE_ALLOCSIZE | ATTR_FILE_DATALENGTH;

    static bool regular(const Attributes& a, struct stat& st) {
        if (a.error || (a.returned.commonattr & common) != common ||
            (a.returned.fileattr & file) != file || a.type != VREG || a.allocated < 0 ||
            a.allocated % 512 != 0 || a.links > UINT16_MAX)
            return false;
        st.st_mode = unsigned(S_IFREG) | (a.mode & 07777U);
        st.st_dev = a.device;
        st.st_ino = a.inode;
        st.st_uid = a.owner;
        st.st_nlink = a.links;
        st.st_size = a.size;
        st.st_blocks = a.allocated / 512;
        st.st_mtimespec = a.modified;
        st.st_ctimespec = a.changed;
        return true;
    }

    bool batch(int count, auto& visit) {
        size_t pos = 0;
        for (int i = 0; i < count; ++i) {
            Attributes a{};
            // Directories omit the file-specific tail, even with packed invalid fields.
            constexpr size_t header = offsetof(Attributes, links);
            if (capacity - pos < header) return false;
            std::memcpy(&a, buffer.get() + pos, header);
            if (a.length < header || a.length > capacity - pos ||
                !(a.returned.commonattr & ATTR_CMN_NAME) || a.name.attr_dataoffset < 0)
                return false;
            const size_t start = offsetof(Attributes, name) + a.name.attr_dataoffset;
            const size_t size = a.name.attr_length;
            if (start < header || start >= a.length || size < 2 || size > a.length - start) return false;
            const char* name = buffer.get() + pos + start;
            if (name[size - 1] || std::memchr(name, '/', size) || std::memchr(name, 0, size - 1))
                return false;
            struct stat st{};
            if (a.type == VREG && start >= sizeof(a)) {
                std::memcpy(&a, buffer.get() + pos, sizeof(a));
                visit(name, regular(a, st) ? &st : nullptr);
            } else {
                visit(name, nullptr);
            }
            pos += a.length;
        }
        return true;
    }
#endif

  public:
    enum class Result : std::uint8_t { More, Done, Error };
    struct Cursor {
        bool wide{};
        enum class Mode : std::uint8_t { Initial, Bulk, Single } mode = Mode::Initial;
    };
    Result read(DIR* dir, const struct stat& here, const std::stop_token& stop, Cursor& cursor,
                unsigned workers, auto visit, auto yield) {
#ifdef __APPLE__
        (void)workers;
        // A cursor belongs to one open descriptor. Never replay a partial bulk read.
        if ((cursor.wide || here.st_size >= 1024) && cursor.mode != Cursor::Mode::Single) {
            if (!buffer) buffer = std::make_unique<char[]>(capacity);
            struct attrlist attrs{};
            attrs.bitmapcount = ATTR_BIT_MAP_COUNT;
            attrs.commonattr = common | unsigned(ATTR_CMN_RETURNED_ATTRS) | unsigned(ATTR_CMN_ERROR);
            attrs.fileattr = file;
            while (!stop.stop_requested()) {
                int count =
                    getattrlistbulk(dirfd(dir), &attrs, buffer.get(), capacity, FSOPT_PACK_INVAL_ATTRS);
                if (count < 0) {
                    if (errno == EINTR) continue;
                    if (cursor.mode == Cursor::Mode::Bulk) return Result::Error;
                    rewinddir(dir);
                    cursor.mode = Cursor::Mode::Single;
                    break;
                }
                if (!count) return Result::Done;
                cursor.mode = Cursor::Mode::Bulk;
                if (!batch(count, visit)) return Result::Error;
                if (yield()) return Result::More;
            }
        }
#else
        // Cheap cached metadata is faster serially. Sample a contiguous run
        // before spending the spare worker slot. A known wide directory
        // needs a shorter sample, but still gets a live latency check.
        const unsigned sample = cursor.wide || (batch && here.st_size > 4096) ? 16 : 64;
        unsigned regular = 0;
        bool parallel = workers > 1, split = false;
        using Clock = std::chrono::steady_clock;
        Clock::time_point started{};
#endif
        while (!stop.stop_requested()) {
            errno = 0;
            auto entry = readdir(dir);
            if (!entry) {
                auto result = errno == 0 ? Result::Done : Result::Error;
#ifdef __linux__
                if (split) batch->flush(visit, std::min(workers, capacity.limit()));
#endif
                return result;
            }
#ifdef __linux__
            if (parallel) {
                bool file = entry->d_type == DT_REG && entry->d_name[0] != '.';
                if (!file) regular = 0;
                if (file && !split) {
                    if (!regular) started = Clock::now();
                    if (regular++ == sample) {
                        split = Clock::now() - started >= std::chrono::microseconds(3 * sample) &&
                                capacity.limit() > 1;
                        if (split) {
                            if (!batch) batch = std::make_unique<MetadataBatch>();
                            batch->open(dirfd(dir), stop);
                        }
                    }
                }
                if (split) {
                    if (file && batch->append(entry->d_name)) {
                        if (batch->full()) {
                            batch->flush(visit, std::min(workers, capacity.limit()));
                            if (capacity.limit() <= 1) parallel = split = false;
                        }
                        continue;
                    }
                    batch->flush(visit, std::min(workers, capacity.limit()));
                }
            }
            // Link targets are never inspected. DT_UNKNOWN still uses fstatat.
            if (entry->d_type == DT_LNK) {
                struct stat link{};
                link.st_mode = S_IFLNK;
                visit(entry->d_name, &link);
                continue;
            }
#endif
            visit(entry->d_name, nullptr);
            if (yield()) return Result::More;
        }
        return Result::Done;
    }
};
} // namespace devsweep
