#include "inventory.hpp"
#include "providers.hpp"
#include <type_traits>

namespace devsweep {
namespace {
void compare(const Finding& a, const Finding& b) {
    if (a.id != b.id || a.allocated != b.allocated || a.logical != b.logical || a.latest != b.latest ||
        a.recovery != b.recovery || a.entries != b.entries || a.fingerprint != b.fingerprint ||
        b.partial || b.unsafe)
        throw std::runtime_error("Resource changed or incomplete. Scan again.");
}
} // namespace

PlanItem prepare(const Finding& f, const ScanRequest& request, const Tools& tools, Policy policy) {
    if (!eligible(f, policy))
        throw std::runtime_error("Protected, recent, incomplete or inspect-only resource");
    Snapshot fresh;
    if (f.category == Category::Docker) {
        docker(fresh, tools);
        for (auto& row : fresh.rows)
            if (row.id == f.id && row.action) {
                compare(f, row);
                auto tool = executable("docker");
                return {f, *f.action, tool, installation(tool), {f.path}, {}};
            }
        throw std::runtime_error("Engine, tags or references changed");
    }
    if (fs::canonical(f.path) != f.path) throw std::runtime_error("Linked or changed root");
    auto measured = measure(f.path, tools.stop, {}, f.kind == "Go build");
    if (auto dir = std::get_if<DirectoryId>(&f.id)) {
        measured.id = identify(dir->root, f.path);
        compare(f, measured);
        if (!request.trust_cargo) throw std::runtime_error("Trust the workspace first");
        return cargo_preview(f, tools);
    }
    auto cache = std::get<ToolCache>(f.id);
    if (installation(cache.executable) != cache.installation ||
        executable(cache.executable.filename().string()) != cache.executable)
        throw std::runtime_error("Cache tool changed");
    for (auto& row : caches(fresh, tools, request.roots, &cache)) {
        if (row.id != f.id || row.unsafe || !row.action) continue;
        measured.id = row.id;
        compare(f, measured);
        auto version =
            tools.run(cache.executable, {cache.executable.filename() == "go" ? "version" : "--version"});
        if (f.kind == "npm" && !version.starts_with("11."))
            throw std::runtime_error("Unverified npm cache scope");
        return {f, *f.action, cache.executable, installation(cache.executable) + version, {f.path}, {}};
    }
    throw std::runtime_error("Cache location changed");
}
void execute(const PlanItem& item, const Tools& tools) {
    std::visit(
        [&](auto& op) {
            using T = std::decay_t<decltype(op)>;
            if constexpr (std::is_same_v<T, CargoProfileClean>)
                cargo_execute(item, tools);
            else if constexpr (std::is_same_v<T, ClearNuGetCache>)
                tools.run(item.executable, {"nuget", "locals", op.kind, "--clear"});
            else if constexpr (std::is_same_v<T, ClearGoBuildCache>)
                tools.run(item.executable, {"clean", "-cache"});
            else if constexpr (std::is_same_v<T, ClearGoModuleCache>)
                tools.run(item.executable, {"clean", "-modcache"});
            else if constexpr (std::is_same_v<T, ClearNpmCache>)
                tools.run(item.executable, {"cache", "clean", "--force", "--cache",
                                            item.finding.path.parent_path().string()});
            else
                docker_execute(item, op, tools);
        },
        item.operation);
}
} // namespace devsweep
