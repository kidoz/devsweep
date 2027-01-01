#include "filesystem.hpp"
#include "rule_sources.hpp"
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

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

void publish(const fs::path& path, std::string_view code) {
    StagedFile stage(path.parent_path());
    while (!code.empty()) {
        auto n = write(stage.handle.fd, code.data(), code.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::runtime_error("Cannot write package");
        code.remove_prefix(static_cast<size_t>(n));
    }
    if (fsync(stage.handle.fd) != 0 || link(stage.path.c_str(), path.c_str()) != 0)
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
    if ((install || remove) ? args.size() != 1
                            : (catalog ? args.size() > 1 : action != "installed" || !args.empty()))
        throw std::runtime_error("Invalid package arguments");
    if (remove && !valid_plugin_key(args.front())) throw std::runtime_error("Invalid plugin ID");
    auto base = files.home() / ".devsweep";
    auto dir = base / "plugins";
    auto present = directory(base, install, install || remove) && directory(dir, install, true);
    Descriptor lock{present && (install || remove)
                        ? open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
                        : -1};
    if ((install || remove) && (lock.fd < 0 || flock(lock.fd, LOCK_EX) != 0))
        throw std::runtime_error("Cannot lock installed packages");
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
        StagedFile backup(dir);
        if (rename(target.c_str(), backup.path.c_str()) != 0)
            throw std::runtime_error("Cannot archive package");
        result.entries.front().file = std::move(backup.path);
        backup.path.clear();
        return result;
    }
    if (install) {
        auto candidate = read_package(files, fs::absolute(args.front()));
        if (!candidate.error.empty()) throw std::runtime_error(candidate.error);
        if (!candidate.manifest) throw std::runtime_error("Missing package manifest");
        auto target = dir / (candidate.manifest->plugin.id + ".lua");
        auto selected = files.user_rules();
        if (selected.size() >= max_rule_files) throw std::runtime_error("Too many user rules");
        for (const auto& path : selected)
            if (path.filename() == target.filename())
                throw std::runtime_error("Plugin filename already in use");
        installed.push_back(std::move(candidate));
        resolve_dependencies(installed);
        for (const auto& s : installed)
            if (!s.error.empty()) throw std::runtime_error(s.error);
        auto& source = installed.back();
        auto runtime = source.create(factory, {});
        probe_rule(*runtime);
        runtime->self_test();
        publish(target, source.code);
        result.entries.push_back({target, source.manifest, {}, true});
    } else if (catalog) {
        auto folder = args.empty() ? base / "catalog" : fs::absolute(args.front());
        if (!directory(folder, false, false)) {
            if (args.empty()) return result;
            throw std::runtime_error("Catalog directory not found");
        }
        for (const auto& file : scripts(folder, 128)) {
            auto candidate = read_package(files, file);
            std::vector<RuleSource> graph;
            bool current = false;
            for (const auto& s : installed) {
                if (candidate.manifest && s.manifest &&
                    s.manifest->plugin.id == candidate.manifest->plugin.id) {
                    current = s.manifest->plugin.version == candidate.manifest->plugin.version;
                    continue;
                }
                graph.push_back({s.file, {}, s.manifest, s.error});
            }
            graph.push_back(std::move(candidate));
            resolve_dependencies(graph);
            const auto& entry = graph.back();
            result.entries.push_back({file, entry.manifest, entry.error, current});
        }
    } else {
        for (const auto& s : installed)
            result.entries.push_back({s.file, s.manifest, s.error, true});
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
            if (entry.installed) out += " • installed";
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
