#include "inventory.hpp"
#include "providers.hpp"
#include "tool_json.hpp"
#include <cstdlib>
#include <sstream>

namespace devsweep {
namespace {
bool overlaps(const fs::path& a, const fs::path& b) {
    return within(a, b) || within(b, a);
}
bool safe_cache(const fs::path& path, const std::vector<fs::path>& roots) {
    auto home = getenv("HOME");
    if (!home || within(fs::canonical(home), path) || path.parent_path() == path.root_path() ||
        identify(path, path).volume != identify(path.parent_path(), path.parent_path()).volume)
        return false;
    for (auto& root : roots)
        if (within(root, path)) return false;
    for (auto parent = path; parent != parent.root_path(); parent = parent.parent_path()) {
        for (auto name :
             {".git", "Cargo.toml", "package.json", "go.mod", "CMakeLists.txt", "meson.build"})
            if (fs::exists(parent / name)) return false;
    }
    return true;
}
void add_cache(std::vector<Finding>& rows, const std::vector<fs::path>& roots, fs::path tool,
               std::string kind, fs::path raw, std::string warning, Operation action) {
    if (!raw.is_absolute() || raw.string().find_first_of("\r\n") != std::string::npos)
        throw std::runtime_error("Invalid cache path");
    if (!fs::exists(raw)) return;
    if (raw.filename().empty()) raw = raw.parent_path();
    auto path = fs::canonical(raw);
    if (fs::is_symlink(raw) || !safe_cache(path, roots)) throw std::runtime_error("Unsafe cache root");
    for (auto& row : rows)
        if (overlaps(row.path, path)) {
            row.unsafe = true;
            throw std::runtime_error("Overlapping caches");
        }
    Finding row;
    row.id = ToolCache{tool, kind, identify(path, path), installation(tool)};
    row.kind = kind;
    row.evidence = "Whole cache resolved by " + tool.filename().string();
    if (kind == "Go build") row.evidence += " • only hex buckets and log.txt recoverable";
    row.category = Category::Caches;
    row.path = path;
    row.owners = {tool};
    row.consequence = warning;
    // A configured location alone does not establish that the directory is disposable.
    auto name = path.filename();
    bool known =
        kind == "npm" || (kind == "Go build" && (name == "go-build" || fs::exists(path / "README"))) ||
        (kind == "Go modules" && (name == "mod" || fs::is_directory(path / "cache/download"))) ||
        (kind == "NuGet global-packages" && (name == "packages" || name == "global-packages")) ||
        (kind == "NuGet http-cache" && name == "http-cache") ||
        (kind == "NuGet plugins-cache" && (name == "plugins-cache" || name == "plugin-cache")) ||
        (kind == "NuGet temp" && name.string().starts_with("NuGetScratch"));
    if (known)
        row.action = action;
    else
        row.evidence += " • nonstandard location, inspect only";
    rows.push_back(std::move(row));
}
} // namespace

std::vector<Finding> caches(Snapshot& snap, const Tools& tools, const std::vector<fs::path>& roots,
                            const ToolCache* selected) {
    std::vector<Finding> rows;
    auto provider = [&](std::string name, std::string executable_name, auto query) {
        if (selected && executable_name != selected->executable.filename()) return;
        auto start = rows.size();
        try {
            query();
            snap.providers[name] = rows.size() == start ? "No populated cache" : "Available";
        } catch (const Timeout& e) {
            snap.interrupted = true;
            snap.providers[name] = e.what();
        } catch (const std::exception& e) {
            snap.providers[name] = e.what();
            for (size_t i = start; i < rows.size(); ++i)
                rows[i].unsafe = true;
        }
    };
    provider("NuGet", "dotnet", [&] {
        auto dotnet = executable("dotnet");
        std::istringstream lines(
            tools.run(dotnet, {"nuget", "locals", "all", "--list", "--force-english-output"}));
        std::set<std::string> valid{"http-cache", "global-packages", "plugins-cache", "temp"};
        for (std::string line; std::getline(lines, line);) {
            auto sep = line.find(": ");
            if (sep == std::string::npos) continue;
            auto kind = line.substr(0, sep);
            if (!valid.erase(kind)) continue;
            add_cache(rows, roots, dotnet, "NuGet " + kind, line.substr(sep + 2),
                      "Clear this entire NuGet cache. Offline restore may fail.", ClearNuGetCache{kind});
        }
        if (!valid.empty()) throw std::runtime_error("Incomplete NuGet listing");
    });
    provider("npm", "npm", [&] {
        auto npm = executable("npm");
        auto root = fs::path(tools.run(npm, {"config", "get", "cache"}));
        if (!root.is_absolute() || !safe_cache(fs::canonical(root), roots))
            throw std::runtime_error("Unsafe npm cache");
        add_cache(rows, roots, npm, "npm", root / "_cacache",
                  "Force clear all npm content. Offline installs may fail.", ClearNpmCache{});
    });
    provider("Go", "go", [&] {
        auto go = executable("go");
        auto env = parse(tools.run(go, {"env", "-json", "GOCACHE", "GOMODCACHE"}));
        add_cache(rows, roots, go, "Go build", value(env.get(), "GOCACHE"),
                  "Clear the Go build cache for all projects. Builds will be slower.",
                  ClearGoBuildCache{});
        add_cache(rows, roots, go, "Go modules", value(env.get(), "GOMODCACHE"),
                  "Remove all downloaded sources. Offline builds may fail.", ClearGoModuleCache{});
    });
    return rows;
}
} // namespace devsweep
