#include "changes.hpp"
#include <condition_variable>
#include <mutex>
#include <sys/stat.h>
#ifdef __APPLE__
#include <CoreServices/CoreServices.h>
#else
#include <array>
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <sys/inotify.h>
#include <unistd.h>
#endif

namespace devsweep {
namespace {
// Watch only explicitly selected paths, including replacements by an editor's atomic save.
struct Stamp {
    dev_t device{};
    ino_t inode{};
    off_t size{};
    time_t modified{};
    long ns{};
    bool operator==(const Stamp&) const = default;
};
Stamp stamp(const fs::path& path) {
    struct stat s{};
    if (lstat(path.c_str(), &s) != 0 || !S_ISREG(s.st_mode)) return {};
#ifdef __APPLE__
    auto time = s.st_mtimespec;
#else
    auto time = s.st_mtim;
#endif
    return {s.st_dev, s.st_ino, s.st_size, time.tv_sec, time.tv_nsec};
}
class RuleFeed final : public ChangeSource {
    std::atomic_bool dirty{};
    std::jthread worker;

  public:
    explicit RuleFeed(const std::vector<fs::path>& paths) {
        std::map<fs::path, Stamp> initial;
        for (const auto& path : paths)
            initial.emplace(path, stamp(path));
        worker = std::jthread([this, files = std::move(initial)](const std::stop_token& stop) mutable {
            std::mutex guard;
            std::unique_lock lock(guard);
            std::condition_variable_any timer;
            while (!stop.stop_requested()) {
                timer.wait_for(lock, stop, std::chrono::milliseconds(500), [] { return false; });
                if (stop.stop_requested()) return;
                for (auto& [file, previous] : files) {
                    auto current = stamp(file);
                    if (current != previous) {
                        previous = current;
                        dirty = true;
                    }
                }
            }
        });
    }
    bool active() const override { return true; }
    bool changed() override { return dirty.exchange(false); }
};
} // namespace
std::unique_ptr<ChangeSource> rule_changes(const std::vector<fs::path>& paths) {
    if (paths.empty()) return {};
    return std::make_unique<RuleFeed>(paths);
}
bool internal_change(std::string_view path) {
    return path == ".devsweep" || path.ends_with("/.devsweep") ||
           path.find("/.devsweep/") != path.npos || path.find("/.git/") != path.npos ||
           path.find("/.hg/") != path.npos || path.find("/.svn/") != path.npos;
}
std::unique_ptr<ChangeSource> native_changes(const std::vector<fs::path>& roots) {
    return std::make_unique<ChangeFeed>(roots);
}
// Installation may race the first walk, especially on Linux where every
// directory needs a watch. Bound the wait on the scan worker. If it expires,
// cover the registration gap with a complete refresh once watches are live.
void ChangeFeed::synchronize_startup(const std::stop_token& stop) {
    std::unique_lock lock(guard);
    if (!registered.wait_for(lock, stop, std::chrono::milliseconds(20), [this] { return ready.load(); }))
        reconcile_on_ready = true;
}

void ChangeFeed::watching() {
    std::lock_guard lock(guard);
    if (reconcile_on_ready) pending.add(nullptr);
    reconcile_on_ready = false;
    ready = true;
    registered.notify_all();
}

void ChangeFeed::mark(const fs::path* path) {
    std::lock_guard lock(guard);
    pending.add(path);
}
ChangeFeed::ChangeFeed(std::vector<fs::path> roots)
    : watched(std::move(roots)), worker([this](const std::stop_token& stop) {
          try {
              for (auto& root : watched)
                  root = fs::canonical(root);
              if (!watched.empty()) watch(watched, stop);
          } catch (const std::exception&) {
              ready = false;
              mark();
              return;
          }
          ready = false;
          if (!stop.stop_requested()) mark();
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
            constexpr unsigned lost = unsigned(kFSEventStreamEventFlagMustScanSubDirs) |
                                      unsigned(kFSEventStreamEventFlagRootChanged) |
                                      unsigned(kFSEventStreamEventFlagUserDropped) |
                                      unsigned(kFSEventStreamEventFlagKernelDropped) |
                                      unsigned(kFSEventStreamEventFlagMount) |
                                      unsigned(kFSEventStreamEventFlagUnmount);
            if (flags[i] & lost) {
                self->mark();
                continue;
            }
            if (internal_change(names[i])) continue;
            try {
                fs::path path(names[i]);
                bool matched = false;
                for (const auto& root : self->watched) {
                    if (!within(path, root)) continue;
                    self->mark(&path);
                    matched = true;
                    break;
                }
                if (!matched) self->mark();
            } catch (...) {
                // Do not propagate exceptions across the FSEvents callback.
                self->mark();
            }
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
        watching();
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
    std::map<int, fs::path> directories{};
    bool install(int parent, const char* name, const fs::path& path, dev_t device = 0,
                 unsigned depth = 0) {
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
        int wd = inotify_add_watch(notify, target.c_str(), mask);
        if (wd < 0) return false;
        auto [it, fresh] = directories.emplace(wd, path);
        if (!fresh && it->second != path) it->second.clear();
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
            if (!install(fd, entry->d_name, path / entry->d_name, here.st_dev, depth + 1)) return false;
        }
        return false;
    }
};
} // namespace
void ChangeFeed::watch(const std::vector<fs::path>& roots, const std::stop_token& stop) {
    bool reconnecting = false;
    while (!stop.stop_requested()) {
        Descriptor notify{inotify_init1(IN_NONBLOCK | IN_CLOEXEC)};
        if (notify.fd < 0) return;
        Watches tree{notify.fd, stop};
        for (const auto& root : roots) {
            if (!tree.install(AT_FDCWD, root.c_str(), root)) return;
        }
        watching();
        if (reconnecting) mark();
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
                if (record->mask &
                        (IN_IGNORED | IN_Q_OVERFLOW | IN_MOVE_SELF | IN_DELETE_SELF | IN_UNMOUNT) ||
                    ((record->mask & IN_ISDIR) && (record->mask & (IN_CREATE | IN_DELETE | IN_MOVE)))) {
                    // Invalidate coverage before publishing the directory change.
                    ready = false;
                    rebuild = true;
                }
                auto it = tree.directories.find(record->wd);
                if (rebuild || it == tree.directories.end() || it->second.empty()) {
                    mark();
                } else {
                    auto path = record->len ? it->second / record->name : it->second;
                    mark(&path);
                }
            }
        }
        ready = false;
        // A rescan after re-registration covers the short gap between watch sets.
        if (rebuild) {
            reconnecting = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    }
}
#endif
} // namespace devsweep
