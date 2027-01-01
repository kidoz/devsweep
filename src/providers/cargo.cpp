#include "inventory.hpp"
#include "providers.hpp"
#include "tool_json.hpp"
#include <algorithm>
#include <fcntl.h>
#include <sstream>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace devsweep {
namespace {
struct Layout {
    fs::path workspace, target, build;
    std::set<std::string> artifacts;
    std::string metadata;
};
Layout layout(const fs::path& dir, const Tools& tools) {
    auto manifest = dir / "Cargo.toml";
    if (fs::canonical(manifest) != manifest) throw std::runtime_error("Linked manifest");
    auto text = tools.run("cargo",
                          {"metadata", "--format-version", "1", "--no-deps", "--frozen",
                           "--manifest-path", manifest.string()},
                          dir, Diagnostics::Quiet);
    auto data = parse(text);
    Layout l{value(data.get(), "workspace_root"),
             value(data.get(), "target_directory"),
             {},
             {},
             std::move(text)};
    json_object* build = nullptr;
    l.build = json_object_object_get_ex(data.get(), "build_directory", &build)
                  ? fs::path(value(data.get(), "build_directory"))
                  : l.target;
    for (auto pkg : array(data.get(), "packages")) {
        for (auto target : array(pkg, "targets")) {
            auto name = value(target, "name");
            l.artifacts.insert(name);
            l.artifacts.insert(name + ".d");
            l.artifacts.insert("lib" + name + ".rlib");
            l.artifacts.insert("lib" + name + ".d");
        }
    }
    return l;
}
void check_locks(const fs::path& dir) {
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
Args command(const CargoProfileClean& op) {
    return {"clean",
            "--profile",
            op.profile,
            "--verbose",
            "--frozen",
            "--manifest-path",
            (op.workspace / "Cargo.toml").string(),
            "--target-dir",
            op.target.string()};
}
bool recognized(const fs::path& relative, bool dir, const Layout& l) {
    if (relative == ".") return dir;
    auto first = relative.begin()->string();
    auto name = relative.filename().string();
    if (relative == first) {
        if (dir)
            return first == "deps" || first == "build" || first == "incremental" ||
                   first == ".fingerprint" || first == "examples";
        return l.artifacts.contains(name) || name == ".cargo-lock" || name == ".cargo-build-lock" ||
               name == ".cargo-artifact-lock";
    }
    if (dir) {
        auto parent = relative.parent_path();
        auto hex = [](const std::string& str) {
            return str.size() == 16 && str.find_first_not_of("0123456789abcdef") == std::string::npos;
        };
        if (first == "incremental")
            return parent == first ? name.find('-') != std::string::npos : name.starts_with("s-");
        if (first == ".fingerprint")
            return parent == first && hex(name.substr(name.find_last_of('-') + 1));
        if (first != "build") return false;
        if (parent == first)
            return name.find_first_not_of(
                       "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
                   std::string::npos;
        if (parent.parent_path() == first) return hex(name);
        return (name == "fingerprint" || name == "out") && hex(parent.filename().string());
    }
    if (first == ".fingerprint" ||
        (first == "build" && relative.parent_path().filename() == "fingerprint")) {
        for (auto prefix :
             {"bin-", "lib-", "test-", "dep-", "output-", "build-script-", "run-build-script-"})
            if (name.starts_with(prefix) &&
                (relative.extension().empty() || relative.extension() == ".json"))
                return true;
        return name == "invoked.timestamp";
    }
    if (first == "incremental")
        return name == "dep-graph.bin" || name == "query-cache.bin" || name == "work-products.bin" ||
               (name.size() >= 24 && name.ends_with(".o")) ||
               (name.starts_with("s-") && name.ends_with(".lock")) || name.ends_with(".pre-lto.bc");
    if (first == "build" && relative.parent_path().filename() != "out") return false;
    if (first == "build") return l.artifacts.contains(name) || name.ends_with(".rcgu.o");
    if (first != "deps") return false;
    auto stem = relative.stem().string();
    auto hash = stem.substr(stem.find_last_of('-') + 1);
    auto ext = relative.extension();
    return hash.size() == 16 && hash.find_first_not_of("0123456789abcdef") == std::string::npos &&
           (ext.empty() || ext == ".d" || ext == ".rlib" || ext == ".rmeta" || ext == ".so" ||
            ext == ".dylib");
}
} // namespace
void cargo_owners(Snapshot& snap, const Tools& tools) {
    std::map<fs::path, std::set<fs::path>> owners;
    std::set<fs::path> split;
    bool unresolved = false;
    for (auto& dir : snap.manifests) {
        try {
            auto l = layout(dir, tools);
            for (auto& target : {l.target, l.build}) {
                if (!target.is_absolute() || !fs::is_directory(target) ||
                    fs::canonical(target) != target)
                    continue;
                owners[target].insert(l.workspace);
                if (l.target != l.build) split.insert(target);
            }
        } catch (const Timeout&) {
            throw;
        } catch (const std::exception&) {
            unresolved = true;
        }
    }
    snap.providers["Cargo"] = unresolved ? "Unresolved workspace, inspection only" : "Available";
    for (auto& [target, projects] : owners) {
        for (auto profile : {"debug", "release"}) {
            auto path = target / profile;
            if (!fs::is_directory(path) || fs::canonical(path) != path) continue;
            auto it = std::find_if(snap.rows.begin(), snap.rows.end(),
                                   [&](auto& f) { return within(path, f.path); });
            if (it == snap.rows.end()) {
                if (!(fs::is_directory(path / ".fingerprint") && fs::is_directory(path / "deps")) &&
                    !(fs::is_regular_file(path / ".cargo-lock") && fs::is_directory(path / "build") &&
                      fs::is_directory(path / "incremental")))
                    continue;
                auto row = measure(path, tools.stop);
                row.kind = "Cargo";
                row.evidence = "Configured Cargo directory and profile markers";
                row.consequence = "Recompile workspace";
                snap.rows.push_back(std::move(row));
                it = std::prev(snap.rows.end());
            }
            if (it->path != path || it->kind != "Cargo") continue;
            it->owners.assign(projects.begin(), projects.end());
            if (projects.size() != 1)
                it->evidence += " • shared target";
            else if (split.contains(target))
                it->evidence += " • separate build directory";
            else if (!unresolved && path.filename() == "debug" &&
                     target == *projects.begin() / "target") {
                it->action = CargoProfileClean{*projects.begin(), target, "dev"};
            }
        }
    }
}

PlanItem cargo_preview(const Finding& f, const Tools& tools) {
    auto op = std::get<CargoProfileClean>(*f.action);
    auto tool = executable("cargo");
    auto l = layout(op.workspace, tools);
    if (l.target != op.target || l.build != l.target || l.workspace != op.workspace ||
        f.path != l.target / "debug" || f.owners.size() != 1 || fs::canonical(f.path) != f.path)
        throw std::runtime_error("Ambiguous Cargo scope");
    check_locks(f.path);
    for (auto dir = op.target; dir != dir.root_path(); dir = dir.parent_path()) {
        for (auto vcs : {".hg", ".svn"})
            if (fs::exists(dir / vcs)) throw std::runtime_error("Unsupported VCS");
        if (fs::exists(dir / ".git")) {
            if (dir == op.target ||
                !tools
                     .run("git", {"--no-optional-locks", "ls-files", "-z", "--", "target/debug"},
                          op.workspace, Diagnostics::Quiet)
                     .empty())
                throw std::runtime_error("Tracked files or nested repository");
            break;
        }
    }
    std::set<fs::path> expected{f.path};
    size_t bytes = f.path.string().size() + 1;
    for (auto& e : fs::recursive_directory_iterator(f.path)) {
        if (tools.stop.stop_requested()) throw Timeout("Cancelled");
        auto p = e.path();
        if (e.is_symlink() || (!e.is_directory() && !e.is_regular_file()) ||
            p.string().find_first_of("\r\n") != std::string::npos ||
            !recognized(p.lexically_relative(f.path), e.is_directory(), l))
            throw std::runtime_error("Unrecognized Cargo content: " + p.string());
        bytes += p.string().size() + 1;
        if (bytes > 16 * 1024 * 1024) throw std::runtime_error("Cargo scope exceeds preview limit");
        expected.insert(p);
    }
    auto args = command(op);
    args.insert(args.begin() + 1, "--dry-run");
    std::istringstream lines(tools.run(tool, args, op.workspace, Diagnostics::CargoPreview));
    std::set<fs::path> proposed;
    for (std::string line; std::getline(lines, line);) {
        if (!expected.contains(line) || !proposed.insert(line).second)
            throw std::runtime_error("Unexpected Cargo dry-run path");
    }
    if (proposed != expected) throw std::runtime_error("Incomplete Cargo dry run");
    check_locks(f.path);
    auto stamp = installation(tool) + tools.run(tool, {"--version"}, op.workspace) +
                 installation(op.workspace / "Cargo.toml") + l.metadata;
    return {f, op, tool, std::move(stamp), {expected.begin(), expected.end()}, {}};
}
void cargo_execute(const PlanItem& item, const Tools& tools) {
    auto op = std::get<CargoProfileClean>(item.operation);
    check_locks(item.finding.path);
    tools.run(item.executable, command(op), op.workspace);
}
} // namespace devsweep
