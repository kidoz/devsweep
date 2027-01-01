#include "filesystem.hpp"
#include <algorithm>
#include <cstdlib>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace devsweep {
fs::path NativeFilesystem::home() const {
    auto path = std::getenv("HOME");
    if (!path || !fs::path(path).is_absolute()) throw std::runtime_error("Missing home directory");
    return fs::canonical(path);
}
std::vector<fs::path> NativeFilesystem::user_rules() const {
    auto base = home() / ".devsweep";
    if (!fs::exists(fs::symlink_status(base))) return {};
    if (!fs::is_directory(fs::symlink_status(base)))
        throw std::runtime_error("Expected a real ~/.devsweep directory");
    std::vector<fs::path> paths;
    std::set<fs::path> names;
    for (auto part : {"rules", "plugins"}) {
        auto dir = base / part;
        auto type = fs::symlink_status(dir);
        if (!fs::exists(type)) continue;
        if (!fs::is_directory(type))
            throw std::runtime_error("Expected a real rules or plugins directory");
        for (const auto& item : fs::directory_iterator(dir)) {
            const auto& file = item.path();
            if (file.extension() != ".lua" || file.filename().native().starts_with('.') ||
                !fs::is_regular_file(item.symlink_status()))
                continue;
            if (paths.size() >= max_rule_files)
                throw std::runtime_error("Too many user rules. Select individual files with --rules.");
            if (!names.insert(file.filename()).second)
                throw std::runtime_error("Duplicate user rule filename");
            paths.push_back(file);
        }
    }
    std::sort(paths.begin(), paths.end(),
              [](const auto& a, const auto& b) { return a.filename() < b.filename(); });
    return paths;
}
fs::path NativeFilesystem::canonical(const fs::path& path) const {
    return fs::canonical(path);
}
fs::file_status NativeFilesystem::status(const fs::path& path, bool follow) const {
    return follow ? fs::status(path) : fs::symlink_status(path);
}
DirectoryId NativeFilesystem::identify(const fs::path& root, const fs::path& path) const {
    return devsweep::identify(root, path);
}
Bytes NativeFilesystem::available(const fs::path& path) const {
    return fs::space(path).available;
}
Volume NativeFilesystem::sample(const fs::path& path, const Settings& settings) const {
    return devsweep::sample(path, settings);
}
Inventory NativeFilesystem::scan(const fs::path& root, const std::stop_token& stop,
                                 const WalkControl& control, const std::set<fs::path>& excluded,
                                 RuleSet* rules) const {
    return devsweep::scan(root, stop, control, excluded, rules);
}
Finding NativeFilesystem::measure(const fs::path& path, const std::stop_token& stop,
                                  const WalkControl& control, bool go_build) const {
    return devsweep::measure(path, stop, control, go_build);
}
std::string NativeFilesystem::socket_identity(const fs::path& path) const {
    struct stat socket{};
    if (stat(path.c_str(), &socket)) return {};
    return " " + std::to_string(socket.st_ino) + ":" + std::to_string(socket.st_ctime);
}
void NativeFilesystem::visit_tree(const fs::path& root, const VisitEntry& visit) const {
    for (const auto& entry : fs::recursive_directory_iterator(root))
        visit(entry.path(), entry.symlink_status().type());
}
std::string NativeFilesystem::installation(const fs::path& tool) const {
    struct stat s{};
    if (stat(tool.c_str(), &s)) throw std::runtime_error("Tool unavailable");
    return fs::canonical(tool).string() + ":" + std::to_string(s.st_dev) + ":" +
           std::to_string(s.st_ino) + ":" + std::to_string(s.st_ctime) + ":" + std::to_string(s.st_size);
}
std::string NativeFilesystem::read_regular(const fs::path& path, size_t limit) const {
    const int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) throw std::runtime_error("Cannot open " + path.string());
    struct Close {
        int fd;
        ~Close() { close(fd); }
    } guard{fd};
    struct stat st{};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        static_cast<uintmax_t>(st.st_size) > limit)
        throw std::runtime_error("Invalid or oversized file: " + path.string());
    std::string bytes(static_cast<size_t>(st.st_size), '\0');
    size_t pos = 0;
    while (pos < bytes.size()) {
        auto n = read(fd, bytes.data() + pos, bytes.size() - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::runtime_error("Cannot read " + path.string());
        pos += static_cast<size_t>(n);
    }
    return bytes;
}
void NativeFilesystem::check_cargo_locks(const fs::path& dir) const {
    for (auto name : {".cargo-lock", ".cargo-artifact-lock", ".cargo-build-lock"}) {
        int fd = open((dir / name).c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (fd < 0 && errno == ENOENT) continue;
        if (fd < 0) throw std::runtime_error("Cannot inspect Cargo lock");
        struct flock lock{};
        lock.l_type = F_WRLCK;
        lock.l_whence = SEEK_SET;
        struct stat st{};
        bool busy = fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size != 0 ||
                    fcntl(fd, F_GETLK, &lock) != 0 || lock.l_type != F_UNLCK ||
                    flock(fd, LOCK_EX | LOCK_NB) != 0;
        close(fd);
        if (busy) throw std::runtime_error("Cargo build in progress");
    }
}
} // namespace devsweep
