#include "changes.hpp"
#ifdef __APPLE__
#include <CoreServices/CoreServices.h>
#include <condition_variable>
#include <mutex>
#else
#include <array>
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace devsweep {
bool internal_change(std::string_view path) {
    return path == ".devsweep" || path.ends_with("/.devsweep") ||
           path.find("/.devsweep/") != path.npos || path.find("/.git/") != path.npos ||
           path.find("/.hg/") != path.npos || path.find("/.svn/") != path.npos;
}
std::unique_ptr<ChangeSource> native_changes(const std::vector<fs::path>& roots) {
    return std::make_unique<ChangeFeed>(roots);
}
ChangeFeed::ChangeFeed(std::vector<fs::path> roots)
    : worker([this, roots = std::move(roots)](const std::stop_token& stop) {
          try {
              if (!roots.empty()) watch(roots, stop);
          } catch (const std::exception&) {
              // Request reconciliation if native coverage was lost.
              dirty = true;
          }
          ready = false;
      }) {
}
#ifdef __APPLE__
void ChangeFeed::watch(const std::vector<fs::path>& roots, const std::stop_token& stop) {
    auto paths = CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
    if (!paths) return;
    for (const auto& root : roots) {
        auto path = CFStringCreateWithFileSystemRepresentation(nullptr, root.c_str());
        if (!path) {
            CFRelease(paths);
            return;
        }
        CFArrayAppendValue(paths, path);
        CFRelease(path);
    }
    FSEventStreamContext context{0, this, nullptr, nullptr, nullptr};
    auto handler = [](ConstFSEventStreamRef, void* context, size_t n, void* data,
                      const FSEventStreamEventFlags* flags, const FSEventStreamEventId*) {
        auto self = static_cast<ChangeFeed*>(context);
        auto names = static_cast<char**>(data);
        for (size_t i = 0; i < n; ++i) {
            if (flags[i] & kFSEventStreamEventFlagRootChanged) self->ready = false;
            std::string_view path(names[i]);
            if ((flags[i] & (unsigned(kFSEventStreamEventFlagMustScanSubDirs) |
                             unsigned(kFSEventStreamEventFlagRootChanged))) ||
                !internal_change(path))
                self->dirty = true;
        }
    };
    auto stream =
        FSEventStreamCreate(nullptr, handler, &context, paths, kFSEventStreamEventIdSinceNow, 0.3,
                            kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagWatchRoot);
    CFRelease(paths);
    if (!stream) return;
    auto queue = dispatch_queue_create("devsweep.changes", DISPATCH_QUEUE_SERIAL);
    FSEventStreamSetDispatchQueue(stream, queue);
    if (FSEventStreamStart(stream)) {
        ready = true;
        std::mutex mutex;
        std::condition_variable_any cv;
        std::unique_lock lock(mutex);
        cv.wait(lock, stop, [] { return false; });
        FSEventStreamStop(stream);
    }
    FSEventStreamInvalidate(stream);
    dispatch_sync_f(queue, nullptr, [](void*) {});
    FSEventStreamRelease(stream);
    dispatch_release(queue);
}
#else
namespace {
struct Descriptor {
    int fd;
    ~Descriptor() {
        if (fd >= 0) close(fd);
    }
};
struct CloseDir {
    void operator()(DIR* dir) const { closedir(dir); }
};
struct Watches {
    int notify;
    const std::stop_token& stop;
    size_t count{};
    bool install(int parent, const char* name, dev_t device = 0, unsigned depth = 0) {
        if (depth >= 256 || ++count > 8192 || stop.stop_requested()) return false;
        int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0) return false;
        std::unique_ptr<DIR, CloseDir> dir(fdopendir(fd));
        if (!dir) {
            close(fd);
            return false;
        }
        struct stat here{};
        if (fstat(fd, &here)) return false;
        if (depth && device != here.st_dev) return true;
        // Anchor registration to the open directory, even if a path is replaced.
        auto target = "/proc/self/fd/" + std::to_string(fd);
        constexpr auto mask =
            IN_CREATE | IN_DELETE | IN_MOVE | IN_MODIFY | IN_ATTRIB | IN_MOVE_SELF | IN_DELETE_SELF;
        if (inotify_add_watch(notify, target.c_str(), mask) < 0) return false;
        while (!stop.stop_requested()) {
            errno = 0;
            auto entry = readdir(dir.get());
            if (!entry) return errno == 0;
            std::string_view child(entry->d_name);
            if (child == "." || child == ".." || child == ".git" || child == ".hg" || child == ".svn" ||
                child == ".devsweep")
                continue;
            if (entry->d_type != DT_DIR && entry->d_type != DT_UNKNOWN) continue;
            if (entry->d_type == DT_UNKNOWN) {
                struct stat st{};
                if (fstatat(fd, entry->d_name, &st, AT_SYMLINK_NOFOLLOW)) return false;
                if (!S_ISDIR(st.st_mode)) continue;
            }
            if (!install(fd, entry->d_name, here.st_dev, depth + 1)) return false;
        }
        return false;
    }
};
} // namespace
void ChangeFeed::watch(const std::vector<fs::path>& roots, const std::stop_token& stop) {
    while (!stop.stop_requested()) {
        Descriptor notify{inotify_init1(IN_NONBLOCK | IN_CLOEXEC)};
        if (notify.fd < 0) return;
        Watches tree{notify.fd, stop};
        for (const auto& root : roots)
            if (!tree.install(AT_FDCWD, root.c_str())) return;
        ready = true;
        pollfd event{notify.fd, POLLIN, 0};
        bool rebuild = false;
        while (!stop.stop_requested() && !rebuild) {
            int result = poll(&event, 1, 100);
            if (result == 0 || (result < 0 && errno == EINTR)) continue;
            if (result < 0 || !(event.revents & POLLIN)) return;
            alignas(inotify_event) std::array<char, 16384> buffer{};
            auto length = read(notify.fd, buffer.data(), buffer.size());
            if (length < 0 && (errno == EAGAIN || errno == EINTR)) continue;
            if (length <= 0) return;
            for (size_t offset = 0; offset < static_cast<size_t>(length);) {
                auto record = reinterpret_cast<const inotify_event*>(buffer.data() + offset);
                offset += sizeof(inotify_event) + record->len;
                if (record->len && internal_change(record->name)) continue;
                dirty = true;
                if (record->mask &
                        (IN_IGNORED | IN_Q_OVERFLOW | IN_MOVE_SELF | IN_DELETE_SELF | IN_UNMOUNT) ||
                    ((record->mask & IN_ISDIR) && (record->mask & (IN_CREATE | IN_DELETE | IN_MOVE))))
                    rebuild = true;
            }
        }
        ready = false;
        // A rescan after re-registration covers the short gap between watch sets.
        if (rebuild) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            dirty = true;
        }
    }
}
#endif
} // namespace devsweep
