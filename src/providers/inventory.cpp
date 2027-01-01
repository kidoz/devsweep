#include "inventory.hpp"
#include "directory_reader.hpp"

#include <algorithm>
#include <cerrno>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#ifdef __linux__
#include <fstream>
#endif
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

// Keep the verified descriptor, but defer allocating a directory stream
// until we know this branch actually needs enumeration.
struct DirectoryHandle {
    int fd;
    DirectoryHandle(int parent, const char* name)
        : fd(openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)) {}
    ~DirectoryHandle() {
        if (fd >= 0) close(fd);
    }
    DirectoryHandle(const DirectoryHandle&) = delete;
    Directory stream() {
        Directory result(fdopendir(fd));
        if (result) fd = -1;
        return result;
    }
};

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

std::string stamp(const struct stat& st) {
#ifdef __APPLE__
    auto time = st.st_mtimespec, change = st.st_ctimespec;
#else
    auto time = st.st_mtim, change = st.st_ctim;
#endif
    // Do not trust a filesystem with only second-resolution timestamps.
    if (!time.tv_nsec && !change.tv_nsec) return {};
    return std::to_string(st.st_dev) + "/" + std::to_string(st.st_ino) + "/" +
           std::to_string(st.st_size) + "/" + std::to_string(time.tv_sec) + "/" +
           std::to_string(time.tv_nsec) + "/" + std::to_string(change.tv_sec) + "/" +
           std::to_string(change.tv_nsec);
}

struct MarkerFile {
    int fd;
    struct stat status{};
    explicit MarkerFile(const fs::path& file)
        : fd(open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)) {
        if (fd >= 0 && (fstat(fd, &status) || !S_ISREG(status.st_mode))) {
            close(fd);
            fd = -1;
        }
    }
    MarkerFile(const MarkerFile&) = delete;
    ~MarkerFile() {
        if (fd >= 0) close(fd);
    }
    std::string prefix() const {
        if (fd < 0) return {};
        auto size = status.st_size > 0 ? std::min<size_t>(65536, size_t(status.st_size)) : 65536;
        std::string data(size, '\0');
        auto n = read(fd, data.data(), data.size());
        data.resize(n > 0 ? n : 0);
        return data;
    }
};

// Reopen the manifest without following links before reusing its descriptive flags.
unsigned node_flags(const fs::path& modules, ManifestCache* cache) {
    MarkerFile file(modules.parent_path() / "package.json");
    if (file.fd < 0) return 0;
    auto key = cache ? stamp(file.status) : std::string{};
    if (!key.empty() && cache->previous) {
        auto old = cache->previous->find(modules);
        if (old != cache->previous->end() && old->second.stamp == key) {
            ++cache->hits;
            return old->second.flags;
        }
    }
    auto manifest = file.prefix();
    unsigned flags = manifest.find("workspaces") != std::string::npos ? 1U : 0U;
    if (manifest.find("file:") != std::string::npos || manifest.find("link:") != std::string::npos ||
        manifest.find("workspace:") != std::string::npos)
        flags |= 2U;
    struct stat after{};
    if (!key.empty() && cache->updates.size() < cache->limit &&
        manifest.size() == std::min<size_t>(65536, size_t(file.status.st_size)) &&
        !fstat(file.fd, &after) && stamp(after) == key)
        cache->updates[modules] = {std::move(key), flags};
    return flags;
}
void describe(Finding& row, const Markers& self, const Markers& parent, const fs::path& cargo,
              ManifestCache* cache) {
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
        auto flags = node_flags(row.path, cache);
        row.evidence =
            "package.json • " + (parent.manager.empty() ? "unknown restore path" : parent.manager);
        if (flags & 1U) row.evidence += " • workspace";
        if (flags & 2U) row.evidence += " • local dependencies";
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
            std::istringstream lines(MarkerFile(row.path / "CMakeCache.txt").prefix());
            std::string key = "CMAKE_HOME_DIRECTORY:INTERNAL=";
            for (std::string line; std::getline(lines, line);)
                if (line.starts_with(key)) source = line.substr(key.size());
        } else {
            auto text = MarkerFile(row.path / "meson-info/meson-info.json").prefix();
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
#ifdef __linux__
// A regular directory entry can hide a file bind mount. Keep metadata reads
// when the root contains a mount or the mount list cannot be interpreted.
bool no_nested_mounts(const fs::path& root) {
    std::ifstream mounts("/proc/self/mountinfo");
    std::string line;
    bool seen = false;
    while (std::getline(mounts, line)) {
        auto fields = std::string_view(line);
        for (int i = 0; i < 4; ++i) {
            auto space = fields.find(' ');
            if (space == fields.npos) return false;
            fields.remove_prefix(space + 1);
        }
        auto end = fields.find(' ');
        if (end == fields.npos) return false;
        auto path = fields.substr(0, end);
        if (!path.starts_with('/') || path.find('\\') != path.npos) return false;
        if (path != root.native() && within(path, root)) return false;
        seen = true;
    }
    return seen && mounts.eof();
}
#endif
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
#ifdef __linux__
    std::optional<bool> unmounted{};
#endif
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
            if (!local.custom && !force) describe(local, markers, parent, cargo, control.manifests);
        }
    }
    // A worker on macOS has a small stack. Keep marker sets and findings off
    // the recursive call stack, including at the 256-directory depth limit.
    struct DirectoryState {
        Markers markers;
        Finding local;
        std::vector<std::string> children;
        fs::path next;
        Directory dir;
        OpenDirectoryInfo here;
        fs::path path;
        DirectoryReader::Cursor cursor;
        size_t index{}, first_row{}, before{}, skipped{};
        Finding *outer{}, *active{}, *candidate{};
        DirectorySummary* summary{};
        bool included{}, done{};
    };
    std::string_view key(const fs::path& path) const {
        auto relative = std::string_view(path.native()).substr(root.root.native().size());
        if (relative.starts_with('/')) relative.remove_prefix(1);
        return relative;
    }
    bool reuse(BranchRefresh& cache, const fs::path& path, ino_t inode, Finding* active) {
        if (!cache.previous) return false;
        if (cache.restarting && (!active || active->kind != "Node")) return false;
        auto found = cache.previous->find(key(path));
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
        cache.reused_entries += saved.entries;
        // Keep descendants available for a later edit inside this branch.
        if (cache.next.size() < cache.limit) {
            cache.next.insert(*found);
            const auto prefix = found->first + "/";
            for (auto it = cache.previous->lower_bound(prefix);
                 it != cache.previous->end() && cache.next.size() < cache.limit &&
                 it->first.starts_with(prefix) && !stop.stop_requested();
                 ++it)
                cache.next.insert(*it);
        }
        return true;
    }

    // Reserve the parent first so a small cache still covers large subtrees.
    DirectorySummary* begin_summary(const fs::path& path, const OpenDirectoryInfo& here,
                                    Finding* active) {
        auto& cache = *control.branches;
        if (linked || cache.next.size() >= cache.limit) return nullptr;
        auto& summary = cache.next[std::string(key(path))];
        summary.inode = here.status.st_ino;
        summary.entries = result.entries;
        summary.links = result.links_skipped;
        summary.mounts = result.mounts_skipped;
        summary.measured = active != nullptr;
        summary.node = active && active->kind == "Node";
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

    // A flat source directory contributes only an entry count. Check every
    // name and type on this walk, even when a previous scan supplied the read hint.
    // Nothing is published until we know the directory is not an output.
    bool source_leaf(DirectoryState& frame, const Markers& parent, const fs::path& cargo) {
        if (frame.active || frame.candidate || force || rules || control.pace ||
            (control.branches && !frame.cursor.wide))
            return false;
#ifdef __APPLE__
        if (!frame.cursor.wide && frame.here.status.st_size < 384) return false;
#else
        if (frame.here.status.st_nlink > 2) return false;
#endif
        Markers markers;
        if (!markers.classify(frame.path, parent, !cargo.empty()).empty()) return false;
        auto* dir = frame.dir.get();
        size_t count = 0;
        while (!stop.stop_requested()) {
            errno = 0;
            auto* entry = readdir(dir);
            if (!entry) {
                if (errno || markers.cargo ||
                    !markers.classify(frame.path, parent, !cargo.empty()).empty())
                    break;
                if (!count) return true;
                if (faccessat(dirfd(dir), ".", X_OK, AT_EACCESS)) break;
#ifdef __linux__
                if (!unmounted) unmounted = no_nested_mounts(root.root);
                if (!*unmounted) break;
#endif
                result.entries += count;
                visited += count;
                if (visited >= next_report) {
                    next_report = visited + control.report_batch;
                    if (control.report) control.report(visited);
                }
                if (frame.summary) frame.summary->regular_files = count;
                if (control.branches) control.branches->source_files += count;
                return true;
            }
            std::string_view name(entry->d_name);
            if (name == "." || name == "..") continue;
            // Bound speculative work before regular progress reporting resumes.
            if (count >= 65536 || entry->d_type != DT_REG || name == ".git" || name == ".hg" ||
                name == ".svn")
                break;
            markers.file(name);
            ++count;
        }
        rewinddir(dir);
#ifdef __APPLE__
        // Bulk reads use the underlying descriptor, so reset its offset too.
        if (lseek(dirfd(dir), 0, SEEK_SET) < 0)
            frame.cursor.mode = DirectoryReader::Cursor::Mode::Single;
#endif
        return false;
    }

    void start(DirectoryState& frame, const Markers& parent, const fs::path& cargo) {
        const auto& path = frame.path;
        const auto& here = frame.here;
        auto* active = frame.active;
        if (control.branches && !frame.candidate && path != root.root) {
            frame.summary = begin_summary(path, here, active);
            if (auto wide = control.branches->wide) {
                auto it = wide->find(key(path));
                if (it != wide->end() && it->second == here.status.st_ino) {
                    frame.cursor.wide = true;
                    ++control.branches->hint_hits;
                }
            }
        }
        frame.first_row = result.rows.size();
        frame.before = result.errors;
        frame.skipped = result.links_skipped;
        if (source_leaf(frame, parent, cargo)) {
            frame.done = true;
            return;
        }
        if (!active) record(uid, frame.local, here.status, ".");
        if (parent.cargo && path.filename() == "target")
            frame.next = path.parent_path();
        else if (!cargo.empty() && path.parent_path().filename() == "target" &&
                 path.filename().string().find('-') != std::string::npos)
            frame.next = cargo;
    }
    void read_batch(DirectoryState& frame, const Markers& parent, const fs::path& cargo) {
        auto& markers = frame.markers;
        auto& local = frame.local;
        auto& children = frame.children;
        auto& path = frame.path;
        auto& active = frame.active;
        auto& candidate = frame.candidate;
        auto& row = active ? *active : local;
        int fd = dirfd(frame.dir.get());
        bool included = frame.included;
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
                if (frame.summary) ++frame.summary->regular_files;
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
        // Classification needs all sibling markers. Inside a measured output
        // we can yield after each batch, reusing the reader buffer for children.
        auto status =
            reader.read(frame.dir.get(), frame.here.status, stop, frame.cursor,
                        control.parallel_metadata, visit, [&] { return active && !children.empty(); });
        if (status == DirectoryReader::Result::Error) error(path);
        frame.done = status != DirectoryReader::Result::More;
        if (!active && !stop.stop_requested()) {
            classify(path, frame.here, markers, parent, cargo, local, !candidate);
            if (local.custom)
                candidate = &local;
            else if (!local.kind.empty())
                active = &local;
        }
    }
    void finish(DirectoryState& frame) {
        if (frame.summary) end_summary(*frame.summary, frame.outer);
        auto& local = frame.local;
        auto* active = frame.active;
        auto* candidate = frame.candidate;
        auto& row = frame.outer ? *frame.outer : local;
        // Keep looking for native matches and Cargo manifests inside a proposed
        // rule match. Any nested native finding takes precedence over that proposal.
        if (candidate) candidate->unsafe |= row.unsafe;
        if (active == &local || (candidate == &local && frame.first_row == result.rows.size())) {
            local.partial = result.errors != frame.before;
            for (auto& [inode, link] : local.links)
                if (link.count == link.total) local.recovery += link.blocks;
            // Only potentially actionable scopes need per-inode overlap data after measurement.
            if (!force && local.kind != "Cargo") local.links.clear();
            if (result.links_skipped > frame.skipped) local.evidence += " • links skipped";
            result.rows.push_back(std::move(local));
        }
    }
    void walk(Directory dir, const OpenDirectoryInfo& opened, const fs::path& resolved) {
        // Deque growth keeps references to ancestor findings stable, even on
        // small desktop worker stacks and in instrumented builds.
        std::deque<DirectoryState> stack;
        auto& first = stack.emplace_back();
        first.dir = std::move(dir);
        first.here = opened;
        first.path = resolved;
        first.included = true;
        const Markers empty;
        const fs::path none;
        start(first, empty, none);
        while (!stack.empty() && !stop.stop_requested()) {
            auto& frame = stack.back();
            if (frame.index == frame.children.size()) {
                if (frame.done) {
                    finish(frame);
                    ancestors.erase(frame.here.status.st_ino);
                    stack.pop_back();
                } else {
                    frame.children.clear();
                    frame.index = 0;
                    auto* parent = stack.size() > 1 ? &stack[stack.size() - 2] : nullptr;
                    read_batch(frame, parent ? parent->markers : empty, parent ? parent->next : none);
                }
                continue;
            }
            const auto& child = frame.children[frame.index++];
            DirectoryHandle sub(dirfd(frame.dir.get()), child.c_str());
            OpenDirectoryInfo info;
            if (sub.fd < 0 || !info.read(sub.fd)) {
                error(frame.path / child);
                continue;
            }
            if (VolumeId(info.status.st_dev) != root.volume ||
                (frame.here.mount && info.mount && frame.here.mount != info.mount)) {
                ++result.mounts_skipped;
                (frame.outer ? *frame.outer : frame.local).unsafe = true;
                continue;
            }
            if (ancestors.size() >= 256 || !ancestors.insert(info.status.st_ino).second) {
                error(frame.path / child);
                continue;
            }
            auto& next = stack.emplace_back();
            next.here = info;
            next.path = frame.path / child;
            next.outer = next.active = frame.active;
            next.candidate = frame.active ? nullptr : frame.candidate;
            next.included = frame.included && in_scope(child, frame.path == root.root);
            if (!control.branches || next.candidate ||
                !reuse(*control.branches, next.path, info.status.st_ino, next.active)) {
                next.dir = sub.stream();
                if (next.dir) {
                    start(next, frame.markers, frame.next);
                    continue;
                }
                error(next.path);
            }

            ancestors.erase(info.status.st_ino);
            stack.pop_back();
        }
    }
};
Inventory collect(const fs::path& root, const std::stop_token& stop, WalkControl control,
                  const std::set<fs::path>& excluded, bool force, bool go_build = false,
                  RuleSet* rules = nullptr) {
    auto resolved = fs::canonical(root);
    DirectoryHandle handle(AT_FDCWD, resolved.c_str());
    if (handle.fd < 0) throw std::system_error(errno, std::generic_category(), "open directory");
    auto dir = handle.stream();
    if (!dir) throw std::system_error(errno, std::generic_category(), "read directory");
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
                !m.manager.empty() || (rules && rules->observes(path.filename().native())))
                parents.insert(path.parent_path());
        }
        cache->changes.merge(parents);
    }
    walker.walk(std::move(dir), opened, resolved);
    if (cache && (walker.result.errors || stop.stop_requested())) cache->next.clear();
    if (cache && walker.linked) {
        // A new hard link can join two previously independent branches.
        cache->next.clear();
        if (cache->hits && !stop.stop_requested()) {
            cache->hits = 0;
            cache->reused_entries = 0;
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
