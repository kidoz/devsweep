#include "process.hpp"
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
namespace devsweep {
fs::path executable(const std::string& name) {
    const char* path_env = getenv("PATH");
    std::istringstream paths(path_env ? path_env : "");
    for (std::string dir; std::getline(paths, dir, ':');) {
        fs::path path = fs::path(dir) / name;
        if (!path.is_absolute() || access(path.c_str(), X_OK)) continue;
        std::error_code ec;
        if (fs::is_regular_file(path, ec)) return path; // Preserve rustup proxy argv[0].
    }
    throw std::runtime_error(name + " unavailable");
}
std::string installation(const fs::path& tool) {
    struct stat s{};
    if (stat(tool.c_str(), &s)) throw std::runtime_error("Tool unavailable");
    return fs::canonical(tool).string() + ":" + std::to_string(s.st_dev) + ":" +
           std::to_string(s.st_ino) + ":" + std::to_string(s.st_ctime) + ":" + std::to_string(s.st_size);
}
namespace {
void check(int error) {
    if (error) throw std::system_error(error, std::generic_category(), "Tool launch");
}
struct Pipe {
    int fd[2];
    Pipe() {
        if (pipe(fd)) check(errno);
        for (int f : fd)
            fcntl(f, F_SETFD, FD_CLOEXEC);
        fcntl(fd[0], F_SETFL, O_NONBLOCK);
    }
    ~Pipe() {
        for (int f : fd)
            if (f >= 0) close(f);
    }
    void parent() {
        close(fd[1]);
        fd[1] = -1;
    }
};
struct Launch {
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    Launch() {
        check(posix_spawn_file_actions_init(&actions));
        check(posix_spawnattr_init(&attr));
    }
    ~Launch() {
        posix_spawnattr_destroy(&attr);
        posix_spawn_file_actions_destroy(&actions);
    }
};
} // namespace
std::string Tools::run(fs::path tool, Args args, fs::path cwd, Diagnostics diagnostics) const {
    if (stop.stop_requested()) throw Timeout("Cancelled");
    if (!tool.is_absolute()) tool = executable(tool.string());
    std::vector<char*> argv{const_cast<char*>(tool.c_str())};
    for (auto& a : args)
        argv.push_back(a.data());
    argv.push_back(nullptr);
    Pipe out, err;
    Launch l;
#if defined(__APPLE__) && __ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__ >= 260000
    check(posix_spawn_file_actions_addchdir(&l.actions, cwd.c_str()));
#else
    check(posix_spawn_file_actions_addchdir_np(&l.actions, cwd.c_str()));
#endif
    check(posix_spawn_file_actions_addopen(&l.actions, 0, "/dev/null", O_RDONLY, 0));
    check(posix_spawn_file_actions_adddup2(&l.actions, out.fd[1], 1));
    check(posix_spawn_file_actions_adddup2(&l.actions, err.fd[1], 2));
    check(posix_spawnattr_setpgroup(&l.attr, 0));
    check(posix_spawnattr_setflags(&l.attr, POSIX_SPAWN_SETPGROUP));
    pid_t pid;
    check(posix_spawn(&pid, tool.c_str(), &l.actions, &l.attr, argv.data(), environ));
    out.parent();
    err.parent();
    pollfd fds[] = {{out.fd[0], POLLIN, 0}, {err.fd[0], POLLIN, 0}};
    std::string data[2];
    auto deadline = std::chrono::steady_clock::now() + timeout;
    int status = 0;
    for (;;) {
        bool expired = std::chrono::steady_clock::now() >= deadline;
        bool overflow = data[0].size() > 16 * 1024 * 1024 || data[1].size() > 65536;
        if (expired || overflow || stop.stop_requested()) {
            kill(-pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            if (overflow) throw std::runtime_error("Tool output limit exceeded");
            throw Timeout(stop.stop_requested() ? "Cancelled" : tool.filename().string() + " timed out");
        }
        if (fds[0].fd < 0 && fds[1].fd < 0) {
            auto child = waitpid(pid, &status, WNOHANG);
            if (child == pid) break;
            if (child < 0 && errno != EINTR) check(errno);
        }
        if (poll(fds, 2, 20) <= 0) continue;
        for (int i = 0; i < 2; ++i) {
            if (!fds[i].revents) continue;
            char buffer[32768];
            auto n = read(fds[i].fd, buffer, sizeof buffer);
            if (n > 0)
                data[i].append(buffer, n);
            else if (n == 0)
                fds[i].fd = -1;
        }
    }
    // Never present or persist raw stderr (tool configuration may be private).
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 ||
        (diagnostics == Diagnostics::Quiet && !data[1].empty()))
        throw std::runtime_error(tool.filename().string() +
                                 " failed or reported unexpected diagnostics");
    if (diagnostics == Diagnostics::CargoPreview) {
        std::istringstream lines(data[1]);
        for (std::string line; std::getline(lines, line);) {
            auto start = line.find_first_not_of(" \t");
            if (start == std::string::npos) continue;
            line.erase(0, start);
            if (line == "warning: no files deleted due to --dry-run") continue;
            if (line.starts_with("Summary ") && line.find('/') == std::string::npos) continue;
            throw std::runtime_error("Unrecognized Cargo dry-run diagnostics");
        }
    }
    while (!data[0].empty() && (data[0].back() == '\n' || data[0].back() == '\r'))
        data[0].pop_back();
    return std::move(data[0]);
}
} // namespace devsweep
