#include "providers.hpp"
#include "registry.hpp"

namespace devsweep {
namespace {
void compare(const Finding& a, const Finding& b) {
    if (a.id != b.id || a.allocated != b.allocated || a.logical != b.logical || a.latest != b.latest ||
        a.recovery != b.recovery || a.entries != b.entries || a.fingerprint != b.fingerprint ||
        b.partial || b.unsafe)
        throw std::runtime_error("Resource changed or incomplete. Scan again.");
}
Finding remeasure(const Finding& f, const Tools& tools) {
    if (tools.files.canonical(f.path) != f.path) throw std::runtime_error("Linked or changed root");
    return tools.files.measure(f.path, tools.stop, {}, f.kind == "Go build");
}
PlanItem prepare_project(const Finding& f, const ScanRequest& request, const Tools& tools) {
    if (!request.trust_cargo) throw std::runtime_error("Trust the workspace first");
    auto measured = remeasure(f, tools);
    measured.id = tools.files.identify(std::get<DirectoryId>(f.id).root, f.path);
    compare(f, measured);
    return cargo_preview(f, tools);
}
PlanItem prepare_image(const Finding& f, const ScanRequest&, const Tools& tools) {
    Snapshot fresh;
    docker(fresh, tools);
    for (const auto& row : fresh.rows)
        if (row.id == f.id && row.action && row.action == f.action) {
            compare(f, row);
            auto tool = tools.runner.executable("docker");
            return {f, *row.action, tool, tools.files.installation(tool), {f.path}, {}};
        }
    throw std::runtime_error("Engine, tags or references changed");
}
PlanItem prepare_cache(const Finding& f, const ScanRequest& request, const Tools& tools) {
    const auto& cache = std::get<ToolCache>(f.id);
    if (tools.files.installation(cache.executable) != cache.installation ||
        tools.runner.executable(cache.executable.filename().string()) != cache.executable)
        throw std::runtime_error("Cache tool changed");
    Snapshot fresh;
    for (const auto& row : caches(fresh, tools, request.roots, &cache)) {
        if (row.id != f.id || row.unsafe || !row.action || row.action != f.action) continue;
        auto version =
            tools.run(cache.executable, {cache.executable.filename() == "go" ? "version" : "--version"});
        if (f.kind == "npm" && !version.starts_with("11."))
            throw std::runtime_error("Unverified npm cache scope");
        auto measured = remeasure(f, tools);
        if (tools.files.identify(f.path, f.path) != cache.directory)
            throw std::runtime_error("Cache directory changed");
        measured.id = row.id;
        compare(f, measured);
        return {f,
                *row.action,
                cache.executable,
                tools.files.installation(cache.executable) + version,
                {f.path},
                {}};
    }
    throw std::runtime_error("Cache location changed");
}

struct Handler {
    Category category;
    PlanItem (*preview)(const Finding&, const ScanRequest&, const Tools&);
    void (*execute)(const PlanItem&, const Tools&);
};

// Overload resolution requires every Operation alternative to have an explicit binding.
Handler handler(const CargoProfileClean&) {
    return {Category::Projects, prepare_project, cargo_execute};
}
Handler handler(const RemoveImage&) {
    return {Category::Docker, prepare_image, [](const PlanItem& item, const Tools& tools) {
                docker_execute(item, std::get<RemoveImage>(item.operation), tools);
            }};
}
Handler handler(const ClearNuGetCache&) {
    return {Category::Caches, prepare_cache, [](const PlanItem& item, const Tools& tools) {
                const auto& op = std::get<ClearNuGetCache>(item.operation);
                tools.run(item.executable, {"nuget", "locals", op.kind, "--clear"});
            }};
}
Handler handler(const ClearGoBuildCache&) {
    return {Category::Caches, prepare_cache, [](const PlanItem& item, const Tools& tools) {
                tools.run(item.executable, {"clean", "-cache"});
            }};
}
Handler handler(const ClearGoModuleCache&) {
    return {Category::Caches, prepare_cache, [](const PlanItem& item, const Tools& tools) {
                tools.run(item.executable, {"clean", "-modcache"});
            }};
}
Handler handler(const ClearNpmCache&) {
    return {Category::Caches, prepare_cache, [](const PlanItem& item, const Tools& tools) {
                tools.run(item.executable, {"cache", "clean", "--force", "--cache",
                                            item.finding.path.parent_path().string()});
            }};
}
Handler lookup(const Finding& f) {
    if (!f.action) throw std::runtime_error("Missing operation");
    auto binding = std::visit([](const auto& op) { return handler(op); }, *f.action);
    if (binding.category != f.category) throw std::runtime_error("Wrong provider for operation");
    return binding;
}
} // namespace

PlanItem ProviderRegistry::prepare(const Finding& f, const ScanRequest& request,
                                   const std::stop_token& stop, Policy policy) const {
    if (!eligible(f, policy))
        throw std::runtime_error("Protected, recent, incomplete or inspect-only resource");
    return lookup(f).preview(f, request, {fs, runner, stop, request.timeout});
}
void ProviderRegistry::execute(const PlanItem& item, const std::stop_token& stop,
                               std::chrono::milliseconds timeout) const {
    if (item.operation != item.finding.action) throw std::runtime_error("Changed operation");
    lookup(item.finding).execute(item, {fs, runner, stop, timeout});
}
} // namespace devsweep
