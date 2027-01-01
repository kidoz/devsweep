#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <optional>
#include <stop_token>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <cstring>
#include <sys/attr.h>
#include <sys/vnode.h>
#else
#include <linux/stat.h>
#include <sys/sysmacros.h>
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

// A batch ends before descending, so one buffer serves the whole walk.
class DirectoryReader {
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
        enum class Mode : std::uint8_t { Initial, Bulk, Single } mode = Mode::Initial;
    };
    Result read(DIR* dir, const struct stat& here, const std::stop_token& stop, Cursor& cursor,
                auto visit, auto yield) {
#ifdef __APPLE__
        // A cursor belongs to one open descriptor. Never replay a partial bulk read.
        if (here.st_size >= 1024 && cursor.mode != Cursor::Mode::Single) {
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
        (void)here;
        (void)cursor;
#endif
        while (!stop.stop_requested()) {
            errno = 0;
            auto entry = readdir(dir);
            if (!entry) return errno == 0 ? Result::Done : Result::Error;
#ifdef __linux__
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
