#include "inventory.hpp"
#include "directory_reader.hpp"

#include <algorithm>
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <set>
#include <sstream>
#include <string_view>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace devsweep {
namespace fs = std::filesystem;
namespace {
struct CloseDirectory {
    void operator()(DIR* dir) const { closedir(dir); }
};
using Directory = std::unique_ptr<DIR, CloseDirectory>;

Directory open_directory(int parent, const char* name) {
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "open directory");
    Directory result(fdopendir(fd));
    if (!result) {
        const int error = errno;
        close(fd);
        throw std::system_error(error, std::generic_category(), "read directory");
    }
    return result;
}

bool gradle_manifest(std::string_view name) {
    return name == "build.gradle" || name == "build.gradle.kts" || name == "settings.gradle" ||
           name == "settings.gradle.kts";
}
bool project_marker(std::string_view name) {
    return gradle_manifest(name) || name == "pom.xml" || name == "composer.json" ||
           name == "pyproject.toml" || name == "pyvenv.cfg" || name == "setup.py";
}

struct Markers {
    MarkerSets custom;
    bool python{}, bytecode{}, environment{}, scripts{}, library{};
    bool gradle{}, gradle_output{}, maven{}, maven_output{}, composer{}, autoload{}, packages{};
    bool cargo = false, node = false, dotnet = false;
    bool cargo_lock = false, build = false, incremental = false;
    bool fingerprint = false, deps = false, meson_info = false, meson_private = false;
    bool cmake_cache = false, cmake_files = false;

    bool config = false, source = false;
    std::string manager, project;
    void file(std::string_view name) {
        if (name == "yarn.lock" || name == "pnpm-lock.yaml" || name == "package-lock.json" ||
            name == "bun.lock" || name == "npm-shrinkwrap.json")
            manager = name;
        if (name.ends_with(".csproj") || name.ends_with(".fsproj") || name.ends_with(".vbproj"))
            project = name;
        python |= name.ends_with(".py") || name == "pyproject.toml";
        bytecode |= name.ends_with(".pyc");
        environment |= name == "pyvenv.cfg";
        gradle |= gradle_manifest(name);
        maven |= name == "pom.xml";
        composer |= name == "composer.json";
        autoload |= name == "autoload.php";
        source |= name == "CMakeLists.txt" || name == "meson.build";
        config |= name == "project.assets.json";
        cargo |= name == "Cargo.toml";
        cargo_lock |= name == ".cargo-lock";
        node |= name == "package.json";
        dotnet |= name.ends_with(".csproj") || name.ends_with(".fsproj") || name.ends_with(".vbproj");
        cmake_cache |= name == "CMakeCache.txt";
    }

    void directory(std::string_view name) {
        config |= name == "Debug" || name == "Release";
        scripts |= name == "bin" || name == "Scripts";
        library |= name == "lib" || name == "Lib";
        gradle_output |= name == "classes" || name == "outputs" || name == "kotlin";
        maven_output |= name == "classes" || name == "maven-status" || name == "surefire-reports";
        packages |= name == "composer";
        fingerprint |= name == ".fingerprint";
        build |= name == "build";
        incremental |= name == "incremental";
        deps |= name == "deps";
        meson_info |= name == "meson-info";
        meson_private |= name == "meson-private";
        cmake_files |= name == "CMakeFiles";
    }

    std::string classify(const fs::path& path, const Markers& parent, bool in_target) const {
        const auto name = path.filename();
        const bool cargo_layout = (fingerprint && deps) || (cargo_lock && build && incremental);
        if (in_target && (name == "debug" || name == "release") && cargo_layout) return "Cargo";
        if (parent.node && name == "node_modules") return "Node";
        if (parent.dotnet && (name == "bin" || name == "obj")) return ".NET";
        if (environment && scripts && library) return "Python venv";
        if (parent.python && name == "__pycache__" && bytecode) return "Python bytecode";
        if (parent.gradle && name == "build" && gradle_output) return "Gradle";
        if (parent.maven && name == "target" && maven_output) return "Maven";
        if (parent.composer && name == "vendor" && autoload && packages) return "Composer";
        if (meson_info && meson_private) return "Meson";
        if (cmake_cache && cmake_files) return "CMake";
        return {};
    }
};

std::string prefix(const fs::path& file) {
    // Limit detector reads and never follow a marker replaced with a link.
    int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return {};
    struct stat st{};
    std::string data(65536, '\0');
    ssize_t n = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) ? read(fd, data.data(), data.size()) : 0;
    close(fd);
    data.resize(n > 0 ? n : 0);
    return data;
}
void describe(Finding& row, const Markers& self, const Markers& parent, const fs::path& cargo) {
    auto owner = row.path.parent_path();
    row.consequence = "Inspect mixed content. Native clean may run project code.";
    if (row.kind == "Cargo") {
        owner = cargo;
        row.evidence = "Cargo.toml and profile markers";
        row.consequence = "Recompile development builds. A trusted idle workspace is required.";
    } else if (row.kind == "Python venv") {
        row.evidence = "pyvenv.cfg with scripts and library directories";
        row.consequence = "Local packages and environment settings may be unique.";
    } else if (row.kind == "Python bytecode") {
        row.evidence = "Python source or pyproject.toml and cached .pyc files";
        row.consequence = "Bytecode may need regeneration.";
    } else if (row.kind == "Gradle") {
        row.evidence = "Gradle build or settings file and generated build directories";
    } else if (row.kind == "Maven") {
        row.evidence = "pom.xml and generated target directories";
    } else if (row.kind == "Composer") {
        row.evidence = "composer.json with vendor/autoload.php and vendor/composer";
        row.consequence = "Local vendor changes may be irreplaceable.";
    } else if (row.kind == "Node") {
        auto manifest = prefix(owner / "package.json");
        row.evidence =
            "package.json • " + (parent.manager.empty() ? "unknown restore path" : parent.manager);
        if (manifest.find("workspaces") != std::string::npos) row.evidence += " • workspace";
        if (manifest.find("file:") != std::string::npos || manifest.find("link:") != std::string::npos ||
            manifest.find("workspace:") != std::string::npos)
            row.evidence += " • local dependencies";
        row.consequence = "Edited or linked dependencies may be irreplaceable.";
    } else if (row.kind == ".NET") {
        row.evidence =
            parent.project + (self.config ? " • generated configuration" : " • ambiguous output");
        row.consequence = "Rebuild and restore may require network access.";
    } else {
        row.evidence =
            row.kind == "Meson" ? "meson-info and meson-private" : "CMake cache and generated files";
        std::string source;
        if (row.kind == "CMake") {
            std::istringstream lines(prefix(row.path / "CMakeCache.txt"));
            std::string key = "CMAKE_HOME_DIRECTORY:INTERNAL=";
            for (std::string line; std::getline(lines, line);)
                if (line.starts_with(key)) source = line.substr(key.size());
        } else {
            auto text = prefix(row.path / "meson-info/meson-info.json");
            auto key = text.find("\"source\"");
            if (key != std::string::npos) {
                auto start = text.find('"', key + 8);
                if (start != std::string::npos)
                    source = text.substr(start + 1, text.find('"', start + 1) - start - 1);
            }
        }
        if (fs::path(source).is_absolute()) owner = source;
        row.evidence += self.source || owner == row.path ? " • in-source"
                        : source.empty()                 ? " • unknown source"
                                                         : " • out-of-tree";
    }
    row.owners = {owner};
}

// Fingerprints cover names and metadata, including directory changes. Execution
// additionally compares the provider's exact scope and physical identities.
void record(uid_t uid, Finding& row, const struct stat& st, std::string_view name,
            bool in_scope = true) {
#ifdef __APPLE__
    auto time = st.st_mtimespec, change = st.st_ctimespec;
#else
    auto time = st.st_mtim, change = st.st_ctim;
#endif
    row.latest = std::max(row.latest, st.st_mtime);
    auto h = std::hash<std::string_view>{}(name);
    for (auto x : {Bytes(st.st_ino), Bytes(st.st_size), Bytes(st.st_nlink), Bytes(st.st_mode),
                   Bytes(time.tv_sec), Bytes(time.tv_nsec), Bytes(change.tv_sec), Bytes(change.tv_nsec)})
        h ^= x + 0x9e3779b97f4a7c15ULL + (h << 6U) + (h >> 2U);
    row.fingerprint += h;
    ++row.entries;
    if (st.st_uid != uid) row.unsafe = true;
    if (!S_ISREG(st.st_mode)) return;
    Bytes blocks = Bytes(st.st_blocks) * 512;
    if (st.st_nlink > 1) {
        auto [it, first] = row.links.try_emplace(st.st_ino);
        auto& link = it->second;
        link.total = st.st_nlink;
        link.blocks = blocks;
        if (in_scope) ++link.count;
        if (!first) return;
    } else if (in_scope)
        row.recovery += blocks;
    row.allocated += blocks;
    row.logical += st.st_size;
}
struct Walker {
    Inventory result;
    DirectoryId root;
    std::set<ino_t> ancestors;
    const std::stop_token& stop;
    WalkControl control;
    const std::set<fs::path>& excluded;
    bool force, go_build;
    RuleSet* rules;
    const uid_t uid = geteuid();
    DirectoryReader reader{};
    bool linked{};
    size_t visited{};
    size_t next_report{control.report_batch};

    // go clean -cache preserves e.g. README and the trim timestamp.
    bool in_scope(std::string_view name, bool root_level) const {
        return !go_build || !root_level || name == "log.txt" ||
               (name.size() == 2 &&
                name.find_first_not_of("0123456789abcdef") == std::string_view::npos);
    }

    void error(const fs::path& path) {
        ++result.errors;
        if (result.issues.size() < 32)
            result.issues.push_back("Cannot fully inspect " + display(path.string()));
    }
    void classify(const fs::path& path, const OpenDirectoryInfo& here, const Markers& markers,
                  const Markers& parent, const fs::path& cargo, Finding& local, bool allow_custom) {
        if (markers.cargo) result.manifests.push_back(path);
        local.kind = force ? "Measured" : markers.classify(path, parent, !cargo.empty());
        if (rules && allow_custom && local.kind.empty() && path != root.root) {
            auto match = rules->detect(path.filename().native(), markers.custom, parent.custom);
            if (!match.label.empty()) {
                local.custom = true;
                local.plugin = std::move(match.plugin);
                local.kind = "Lua: " + match.label;
                local.owners = {path.parent_path()};
                local.evidence =
                    "Custom inventory rule • " + local.kind + " • " + display(match.file.string());
                if (local.plugin) {
                    auto& p = *local.plugin;
                    local.evidence = p.classification + " • Score " + std::to_string(p.score) +
                                     "/100 • " + p.provider.name + " (" + p.provider.id + " " +
                                     p.provider.version + ") • " + local.evidence;
                }
                local.consequence = "Inspect manually. No cleanup action.";
            }
        }
        if (!local.kind.empty()) {
            local.path = path;
            local.id = DirectoryId{root.root, path.lexically_relative(root.root), root.volume,
                                   here.status.st_ino, root.root_inode};
            if (!local.custom && !force) describe(local, markers, parent, cargo);
        }
    }
    // A worker on macOS has a small stack. Keep marker sets and findings off
    // the recursive call stack, including at the 256-directory depth limit.
    struct DirectoryState {
        Markers markers;
        Finding local;
        std::vector<std::string> children;
        fs::path next;
    };
    bool reuse(BranchRefresh& cache, const fs::path& path, ino_t inode, Finding* active) {
        if (!cache.previous) return false;
        auto found = cache.previous->find(path);
        if (found == cache.previous->end()) return false;
        const auto& saved = found->second;
        if (saved.inode != inode || saved.measured != bool(active)) return false;
        for (const auto& change : cache.changes)
            if (within(change, path) || within(path, change)) return false;
        result.entries += saved.entries;
        result.links_skipped += saved.links;
        result.mounts_skipped += saved.mounts;
        if (active) {
            active->logical += saved.logical;
            active->allocated += saved.allocated;
            active->recovery += saved.allocated;
            active->fingerprint += saved.fingerprint;
            active->entries += saved.recorded;
            active->latest = std::max(active->latest, saved.latest);
            active->unsafe |= saved.unsafe;
        } else {
            cache.reused.insert(path);
        }
        ++cache.hits;
        // Keep descendants available for a later edit inside this branch.
        for (auto it = found; it != cache.previous->end() && cache.next.size() < cache.limit &&
                              within(it->first, path) && !stop.stop_requested();
             ++it)
            cache.next.insert(*it);
        return true;
    }

    // Reserve the parent first so a small cache still covers large subtrees.
    DirectorySummary* begin_summary(const fs::path& path, const OpenDirectoryInfo& here,
                                    Finding* active) {
        auto& cache = *control.branches;
        if (linked || cache.next.size() >= cache.limit) return nullptr;
        auto& summary = cache.next[path];
        summary.inode = here.status.st_ino;
        summary.entries = result.entries;
        summary.links = result.links_skipped;
        summary.mounts = result.mounts_skipped;
        summary.measured = active != nullptr;
        if (active) {
            summary.logical = active->logical;
            summary.allocated = active->allocated;
            summary.fingerprint = active->fingerprint;
            summary.recorded = active->entries;
            std::swap(summary.latest, active->latest);
            std::swap(summary.unsafe, active->unsafe);
        }
        return &summary;
    }
    void end_summary(DirectorySummary& summary, Finding* active) const {
        if (active) {
            summary.logical = active->logical - summary.logical;
            summary.allocated = active->allocated - summary.allocated;
            summary.fingerprint = active->fingerprint - summary.fingerprint;
            summary.recorded = active->entries - summary.recorded;
            std::swap(summary.latest, active->latest);
            std::swap(summary.unsafe, active->unsafe);
            active->latest = std::max(active->latest, summary.latest);
            active->unsafe |= summary.unsafe;
        }
        summary.entries = result.entries - summary.entries;
        summary.links = result.links_skipped - summary.links;
        summary.mounts = result.mounts_skipped - summary.mounts;
    }

    void walk(DIR* dir, const OpenDirectoryInfo& here, const fs::path& path, const Markers& parent,
              const fs::path& cargo, Finding* active, bool included = true,
              Finding* candidate = nullptr) {
        DirectorySummary* summary = nullptr;
        Finding* outer = active;
        if (control.branches && path != root.root) {
            if (reuse(*control.branches, path, here.status.st_ino, active)) return;
            summary = begin_summary(path, here, active);
        }
        const auto first_row = result.rows.size();
        auto before = result.errors, skipped = result.links_skipped;
        int fd = dirfd(dir);
        auto state = std::make_unique<DirectoryState>();
        auto& [markers, local, children, next] = *state;
        auto& row = active ? *active : local;
        if (!active) record(uid, local, here.status, ".");
        if (parent.cargo && path.filename() == "target")
            next = path.parent_path();
        else if (!cargo.empty() && path.parent_path().filename() == "target" &&
                 path.filename().string().find('-') != std::string::npos)
            next = cargo;
        auto descend = [&] {
            for (auto& child : children) {
                if (stop.stop_requested()) return;
                try {
                    auto sub = open_directory(fd, child.c_str());
                    OpenDirectoryInfo opened;
                    const auto& st = opened.status;
                    auto child_fd = dirfd(sub.get());
                    if (child_fd < 0 || !opened.read(child_fd)) {
                        error(path / child);
                        continue;
                    }
                    if (VolumeId(st.st_dev) != root.volume ||
                        (here.mount && opened.mount && here.mount != opened.mount)) {
                        ++result.mounts_skipped;
                        row.unsafe = true;
                    } else if (ancestors.size() >= 256 || !ancestors.insert(st.st_ino).second)
                        error(path / child);
                    else {
                        walk(sub.get(), opened, path / child, markers, next, active,
                             included && in_scope(child, path == root.root),
                             active ? nullptr : candidate);
                        ancestors.erase(st.st_ino);
                    }
                } catch (const std::system_error&) {
                    error(path / child);
                }
            }
            children.clear();
        };
        auto visit = [&](const char* raw, const struct stat* metadata) {
            if (stop.stop_requested()) return;
            std::string_view name(raw);
            if (name == "." || name == "..") return;
            if (control.pace) {
                control.pace();
                if (stop.stop_requested()) return;
            }
            ++result.entries;
            if (++visited == next_report) {
                next_report += control.report_batch;
                if (control.report) control.report(visited);
            }
            if (name == ".git" || name == ".hg" || name == ".svn") {
                row.unsafe = true;
                return;
            }
            struct stat fallback{};
            const auto& st = metadata ? *metadata : fallback;
            if (!metadata && fstatat(fd, raw, &fallback, AT_SYMLINK_NOFOLLOW) != 0) {
                error(path / raw);
            } else if (S_ISLNK(st.st_mode)) {
                ++result.links_skipped;
                row.unsafe = true;
            } else if (VolumeId(st.st_dev) != root.volume) {
                ++result.mounts_skipped;
                row.unsafe = true;
            } else if (S_ISDIR(st.st_mode)) {
                if (!excluded.empty() && excluded.contains(path / raw)) {
                    row.unsafe = true;
                    return;
                }
                children.emplace_back(name);
                if (!active) markers.directory(name);
                if (rules && !active && !candidate) rules->observe(markers.custom, name, true);
                record(uid, row, st, name, included && in_scope(name, !active));
                if (candidate) record(uid, *candidate, st, name);
            } else if (S_ISREG(st.st_mode)) {
                if (st.st_nlink > 1) linked = true;
                if (!active) markers.file(name);
                if (rules && !active && !candidate) rules->observe(markers.custom, name, false);
                if (force && (project_marker(name) || name == "Cargo.toml" || name == "CMakeLists.txt" ||
                              name == "meson.build" || name.ends_with(".csproj") ||
                              name.ends_with(".fsproj") || name.ends_with(".vbproj")))
                    row.unsafe = true;
                record(uid, row, st, name, included && in_scope(name, !active));
                if (candidate) record(uid, *candidate, st, name);
            } else
                row.unsafe = true;
        };
        // Detection needs all sibling markers. Inside a measured output, only
        // the names in the current batch need to survive until descent.
        auto flush = [&] {
            if (active && !children.empty()) descend();
        };
        if (!reader.read(dir, here.status, stop, visit, flush)) error(path);
        if (stop.stop_requested()) return;
        if (!active) {
            classify(path, here, markers, parent, cargo, local, !candidate);
            if (local.custom)
                candidate = &local;
            else if (!local.kind.empty())
                active = &local;
        }
        descend();
        if (stop.stop_requested()) return;
        if (summary) end_summary(*summary, outer);
        // Keep looking for native matches and Cargo manifests inside a proposed
        // rule match. Any nested native finding takes precedence over that proposal.
        if (candidate) candidate->unsafe |= row.unsafe;
        if (active == &local || (candidate == &local && first_row == result.rows.size())) {
            local.partial = result.errors != before;
            for (auto& [inode, link] : local.links)
                if (link.count == link.total) local.recovery += link.blocks;
            // Only potentially actionable scopes need per-inode overlap data after measurement.
            if (!force && local.kind != "Cargo") local.links.clear();
            if (result.links_skipped > skipped) local.evidence += " • links skipped";
            result.rows.push_back(std::move(local));
        }
    }
};
Inventory collect(const fs::path& root, const std::stop_token& stop, WalkControl control,
                  const std::set<fs::path>& excluded, bool force, bool go_build = false,
                  RuleSet* rules = nullptr) {
    auto resolved = fs::canonical(root);
    auto dir = open_directory(AT_FDCWD, resolved.c_str());
    auto id = identify(resolved, resolved);
    OpenDirectoryInfo opened;
    auto fd = dirfd(dir.get());
    if (fd < 0 || !opened.read(fd) || opened.status.st_ino != id.inode ||
        VolumeId(opened.status.st_dev) != id.volume)
        throw std::runtime_error("Root changed during scan");
    Walker walker{{}, id, {id.inode}, stop, std::move(control), excluded, force, go_build, rules};
    auto* cache = walker.control.branches;
    if (cache) {
        // A manifest or lockfile can change detection in sibling directories.
        std::set<fs::path> parents;
        for (const auto& path : cache->changes) {
            Markers m;
            m.file(path.filename().native());
            if (m.node || m.dotnet || m.cargo || m.python || m.gradle || m.maven || m.composer ||
                !m.manager.empty())
                parents.insert(path.parent_path());
        }
        cache->changes.merge(parents);
    }
    walker.walk(dir.get(), opened, resolved, {}, {}, nullptr);
    if (cache && (walker.result.errors || stop.stop_requested())) cache->next.clear();
    if (cache && walker.linked) {
        // A new hard link can join two previously independent branches.
        cache->next.clear();
        if (cache->hits && !stop.stop_requested()) {
            cache->hits = 0;
            cache->reused.clear();
            walker.control.branches = nullptr;
            walker.control.report = {};
            return collect(root, stop, std::move(walker.control), excluded, force, go_build, rules);
        }
    }
    return std::move(walker.result);
}
} // namespace
DirectoryId identify(const fs::path& root, const fs::path& path) {
    struct stat r{}, p{};
    if (lstat(root.c_str(), &r) || lstat(path.c_str(), &p) || !S_ISDIR(r.st_mode) ||
        !S_ISDIR(p.st_mode) || !within(path, root) || r.st_dev != p.st_dev)
        throw std::runtime_error("Invalid directory identity: " + path.string());
    return {root, path.lexically_relative(root), VolumeId(p.st_dev), p.st_ino, r.st_ino};
}
Volume sample(const fs::path& path, const Settings& settings) {
    auto id = identify(path, path).volume;
    auto space = fs::space(path);
    return {id, path, space.available, space.capacity, settings.target(id)};
}
Inventory scan(const fs::path& root, const std::stop_token& stop, WalkControl control,
               const std::set<fs::path>& excluded, RuleSet* rules) {
    return collect(root, stop, std::move(control), excluded, false, false, rules);
}
Finding measure(const fs::path& path, const std::stop_token& stop, WalkControl control, bool go_build) {
    auto result = collect(path, stop, std::move(control), {}, true, go_build);
    if (stop.stop_requested() || result.rows.empty())
        throw std::runtime_error("Measurement interrupted");
    return std::move(result.rows.front());
}
} // namespace devsweep
