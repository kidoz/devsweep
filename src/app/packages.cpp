#include "filesystem.hpp"
#include "rule_sources.hpp"
#include "state.hpp"
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace devsweep {
namespace {
std::string starter(const std::string& id) {
    if (!valid_plugin_key(id)) throw std::runtime_error("Invalid plugin ID");
    return R"(-- devsweep-package {"format":1,"id":")" + id + R"(","name":")" + id +
           R"(","version":"1.0.0","api_version":2,"requires":[]}
return {
  api_version = 2,
  id = ")" +
           id + R"(",
  name = ")" +
           id + R"(",
  version = "1.0.0",
  incremental = true,
  markers = {"site.toml"},
  parameters = {folder = "public"},
  detect = function(d, params)
    if d.name == params.folder and d.parent_files["site.toml"] then
      return {label = "Site output", classification = "Generated", score = 70}
    end
  end,
  report = function(totals, params)
    return {summary = params.folder .. " outputs found " .. totals.matches,
            recommendation = "Review generated files before rebuilding."}
  end,
  test = function(detect, params)
    local sample = {name = params.folder, parent_files = {["site.toml"] = true}}
    return detect(sample, params).score == 70
  end
}
)";
}

struct Descriptor {
    int fd;
    ~Descriptor() {
        if (fd >= 0) close(fd);
    }
};
struct StagedFile {
    std::string path;
    Descriptor handle;
    explicit StagedFile(const fs::path& dir)
        : path((dir / ".devsweep-XXXXXX").string()), handle{mkstemp(path.data())} {
        if (handle.fd < 0) throw std::runtime_error("Cannot stage package");
    }
    ~StagedFile() {
        if (!path.empty()) unlink(path.c_str());
    }
};

void write_stage(const StagedFile& stage, std::string_view code) {
    while (!code.empty()) {
        auto n = write(stage.handle.fd, code.data(), code.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::runtime_error("Cannot write package");
        code.remove_prefix(static_cast<size_t>(n));
    }
    if (fsync(stage.handle.fd) != 0) throw std::runtime_error("Cannot sync package");
}
void publish(const fs::path& path, std::string_view code) {
    StagedFile stage(path.parent_path());
    write_stage(stage, code);
    if (link(stage.path.c_str(), path.c_str()) != 0)
        throw std::runtime_error("Cannot create package. Check permissions and existing files.");
}

bool directory(const fs::path& path, bool create, bool require_private) {
    if (create && mkdir(path.c_str(), 0700) != 0 && errno != EEXIST)
        throw std::runtime_error("Cannot create plugin directory");
    struct stat s{};
    if (lstat(path.c_str(), &s) != 0) {
        if (errno == ENOENT && !create) return false;
        throw std::runtime_error("Cannot inspect plugin directory");
    }
    if (!S_ISDIR(s.st_mode) || (require_private && (s.st_uid != geteuid() || (s.st_mode & 0077U))))
        throw std::runtime_error("Expected a real, private plugin directory");
    return true;
}

std::vector<fs::path> scripts(const fs::path& dir, size_t limit) {
    std::vector<fs::path> paths;
    for (const auto& item : fs::directory_iterator(dir)) {
        const auto& file = item.path();
        if (file.extension() != ".lua" || file.filename().native().starts_with('.') ||
            !fs::is_regular_file(item.symlink_status()))
            continue;
        if (paths.size() >= limit) throw std::runtime_error("Too many packages");
        paths.push_back(file);
    }
    std::sort(paths.begin(), paths.end());
    return paths;
}
RuleSource read_package(const Filesystem& files, const fs::path& file) {
    RuleSource s;
    s.file = file;
    try {
        if (file.extension() != ".lua") throw std::runtime_error("Expected a .lua file");
        s.code = files.read_regular(file, max_rule_source);
        s.manifest = read_manifest(s.code);
        if (!s.manifest) throw std::runtime_error("Missing package manifest");
    } catch (const std::runtime_error& e) {
        s.error = display(e.what());
    }
    return s;
}
// Manifests have already checked three decimal components with at most six digits each.
std::array<unsigned, 3> version_key(std::string_view text) {
    std::array<unsigned, 3> result{};
    size_t i = 0;
    for (char ch : text) {
        if (ch == '.')
            ++i;
        else
            result.at(i) = result.at(i) * 10 + static_cast<unsigned>(ch - '0');
    }
    return result;
}
fs::path archive(const fs::path& target) {
    StagedFile backup(target.parent_path());
    if (rename(target.c_str(), backup.path.c_str()) != 0)
        throw std::runtime_error("Cannot archive package");
    return std::exchange(backup.path, {});
}

void validate_candidate(const RuleSource& source, const fs::path& target, const RuleFactory& factory,
                        const SavedPlugins& saved) {
    auto runtime = source.create(factory, {});
    probe_rule(*runtime);
    runtime->self_test();
    if (runtime->plugin && saved.contains(runtime->plugin->id) &&
        saved.at(runtime->plugin->id).file == target) {
        auto configured = source.create(factory, {});
        apply_saved(*configured, target, saved);
        probe_rule(*configured);
        configured->self_test();
    }
}

void replace_package(const Filesystem& files, const RuleSource& current, const RuleSource& next,
                     const fs::path& backup, bool rollback) {
    auto target = current.file;
    StagedFile replacement(target.parent_path());
    write_stage(replacement, next.code);
    if (files.read_regular(target, max_rule_source) != current.code)
        throw std::runtime_error("Installed script changed during validation");
    if (!rollback) {
        // Keep the installed file intact until a complete backup is on disk.
        StagedFile previous(backup.parent_path());
        write_stage(previous, current.code);
        fs::rename(previous.path, backup);
        previous.path.clear();
    }
    fs::rename(replacement.path, target);
    replacement.path.clear();
}
} // namespace

PackageResult LocalPackages::execute(const PackageCommand& cmd) const {
    if (!factory) throw std::runtime_error("Lua inventory rules disabled in this build");
    const auto& [action, args] = cmd;
    PackageResult result{action, {}};
    if (action == "init") {
        if (args.size() != 2 || fs::path(args[1]).extension() != ".lua")
            throw std::runtime_error("Expected plugins init ID FILE.lua");
        auto code = starter(args[0]);
        auto path = fs::absolute(args[1]);
        publish(path, code);
        result.entries.push_back({path, read_manifest(code), {}, false});
        return result;
    }
    const bool install = action == "install", remove = action == "uninstall",
               catalog = action == "catalog";
    const bool update = action == "update", rollback = action == "rollback";
    const bool modifying = install || remove || update || rollback;
    if ((modifying && args.size() != 1) || (catalog && args.size() > 1) ||
        (!modifying && !catalog && (action != "installed" || !args.empty())))
        throw std::runtime_error("Invalid package arguments");
    if ((remove || rollback) && !valid_plugin_key(args.front()))
        throw std::runtime_error("Invalid plugin ID");
    auto base = files.home() / ".devsweep";
    auto dir = base / "plugins";
    auto present = directory(base, install, modifying) && directory(dir, install, true);
    if (!present && modifying) throw std::runtime_error("Package not installed");
    Descriptor lock{
        present && modifying ? open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1};
    if (modifying && (lock.fd < 0 || flock(lock.fd, LOCK_EX) != 0))
        throw std::runtime_error("Cannot lock installed packages");
    auto previous = dir / ".previous";
    bool has_backups = present && directory(previous, update, true);
    std::vector<RuleSource> installed;
    if (present) installed = load_sources(files, scripts(dir, max_rule_files), {}, false);
    if (remove) {
        auto target = dir / (args.front() + ".lua");
        bool found = false;
        for (const auto& s : installed) {
            if (!s.manifest || s.manifest->plugin.id != s.file.stem())
                throw std::runtime_error("Invalid installed manifest");
            if (s.file == target) {
                found = true;
                result.entries.push_back({s.file, s.manifest, {}, false});
            } else if (s.manifest->dependencies.contains(args.front()))
                throw std::runtime_error("Required by " + s.manifest->plugin.id);
        }
        if (!found) throw std::runtime_error("Package not installed");
        auto backup = previous / target.filename();
        if (has_backups && fs::is_regular_file(fs::symlink_status(backup))) archive(backup);
        result.entries.front().file = archive(target);
        return result;
    }
    if (install || update || rollback) {
        auto input = rollback ? previous / (args.front() + ".lua") : fs::absolute(args.front());
        auto candidate = read_package(files, input);
        if (!candidate.error.empty()) throw std::runtime_error(candidate.error);
        if (!candidate.manifest) throw std::runtime_error("Missing package manifest");
        const auto& plugin = candidate.manifest->plugin;
        if (rollback && plugin.id != args.front()) throw std::runtime_error("Invalid rollback identity");
        auto target = dir / (plugin.id + ".lua");
        auto backup = previous / target.filename();
        std::optional<RuleSource> current;
        std::string previous_version;
        if (install) {
            auto selected = files.user_rules();
            if (selected.size() >= max_rule_files) throw std::runtime_error("Too many user rules");
            for (const auto& path : selected)
                if (path.filename() == target.filename())
                    throw std::runtime_error("Plugin filename already in use");
        } else {
            auto it = std::find_if(installed.begin(), installed.end(),
                                   [&](const auto& entry) { return entry.file == target; });
            if (it == installed.end()) throw std::runtime_error("Package not installed");
            const auto& original = it->manifest;
            if (!original || original->plugin.id != plugin.id)
                throw std::runtime_error("Expected a matching installed package");
            previous_version = original->plugin.version;
            auto from = version_key(previous_version);
            auto to = version_key(plugin.version);
            if (update && to <= from) throw std::runtime_error("Update requires a newer version");
            if (rollback && to >= from) throw std::runtime_error("No earlier version available");
            auto state = fs::symlink_status(backup);
            if (fs::exists(state) && !fs::is_regular_file(state))
                throw std::runtime_error("Invalid rollback file");
            current = std::move(*it);
            installed.erase(it);
        }
        installed.push_back(std::move(candidate));
        resolve_dependencies(installed);
        for (const auto& s : installed)
            if (!s.error.empty()) throw std::runtime_error(s.error);
        auto& source = installed.back();
        validate_candidate(source, target, factory, settings.load_settings().saved_plugins);
        if (current)
            replace_package(files, *current, source, backup, rollback);
        else
            publish(target, source.code);
        result.entries.push_back({target, source.manifest, {}, true});
        if (update) result.entries.back().rollback_version = previous_version;
    } else if (catalog) {
        auto folder = args.empty() ? base / "catalog" : fs::absolute(args.front());
        if (!directory(folder, false, false)) {
            if (args.empty()) return result;
            throw std::runtime_error("Catalog directory not found");
        }
        for (const auto& file : scripts(folder, 128)) {
            auto candidate = read_package(files, file);
            std::vector<RuleSource> graph;
            std::string version;
            for (const auto& s : installed) {
                if (candidate.manifest && s.manifest &&
                    s.manifest->plugin.id == candidate.manifest->plugin.id) {
                    version = s.manifest->plugin.version;
                    continue;
                }
                graph.push_back({s.file, {}, s.manifest, s.error});
            }
            graph.push_back(std::move(candidate));
            resolve_dependencies(graph);
            const auto& entry = graph.back();
            bool current = entry.manifest && version == entry.manifest->plugin.version;
            auto error = entry.error;
            if (entry.manifest && error.empty() && !version.empty() && !current) {
                if (version_key(entry.manifest->plugin.version) < version_key(version))
                    error = "Older than installed version";
                for (const auto& dep : graph)
                    if (!dep.error.empty()) error = dep.error;
            }
            result.entries.push_back({file, entry.manifest, error, current, version});
        }
    } else {
        for (const auto& s : installed) {
            result.entries.push_back({s.file, s.manifest, s.error, true});
            if (!s.manifest || !has_backups) continue;
            auto old = read_package(files, previous / s.file.filename());
            if (old.manifest && old.manifest->plugin.id == s.manifest->plugin.id &&
                version_key(old.manifest->plugin.version) < version_key(s.manifest->plugin.version))
                result.entries.back().rollback_version = old.manifest->plugin.version;
        }
    }
    return result;
}
std::string PackageResult::text() const {
    std::string out;
    for (const auto& entry : entries) {
        if (!out.empty()) out += '\n';
        if (entry.manifest) {
            auto& m = *entry.manifest;
            out += m.plugin.name + " (" + m.plugin.id + " " + m.plugin.version + ")";
            if (entry.installed)
                out += " • installed";
            else if (!entry.installed_version.empty())
                out += " • installed " + entry.installed_version;
            if (!entry.rollback_version.empty()) out += " • rollback to " + entry.rollback_version;
            for (const auto& [key, version] : m.dependencies)
                out.append(" • requires ").append(key).append("@").append(version);
            out += " • ";
        }
        if (!entry.error.empty()) out += entry.error + " • ";
        if (action == "uninstall") out += "Archived at ";
        out += display(entry.file.string());
    }
    return out.empty() ? "No packages found." : out;
}
} // namespace devsweep
