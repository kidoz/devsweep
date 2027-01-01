#include "discovery.hpp"
#include "registry.hpp"
#include <algorithm>
#include <atomic>
#include <iterator>
#include <mutex>
#include <thread>

namespace devsweep {
namespace {
void merge(Snapshot& snap, Inventory& part) {
    snap.errors += part.errors;
    snap.entries += part.entries;
    snap.links_skipped += part.links_skipped;
    snap.mounts_skipped += part.mounts_skipped;
    snap.issues.insert(snap.issues.end(), part.issues.begin(), part.issues.end());
    snap.manifests.insert(snap.manifests.end(), part.manifests.begin(), part.manifests.end());
    if (snap.rows.empty())
        snap.rows = std::move(part.rows);
    else
        snap.rows.insert(snap.rows.end(), std::make_move_iterator(part.rows.begin()),
                         std::make_move_iterator(part.rows.end()));
}
} // namespace

Snapshot LocalInventory::discover(ScanRequest& req, SnapshotId id, const std::stop_token& stop,
                                  const EventSink& sink) {
    const auto& files = providers.files();
    Snapshot s;
    s.started = std::time(nullptr);
    s.generation = id;
    if (req.roots.empty()) throw std::runtime_error("Select a project root");
    std::vector<std::pair<fs::path, std::string>> sources;
    if (req.rules.size() > max_rule_files) throw std::runtime_error("Too many inventory rules");
    if (!req.rules.empty() && !create_rules)
        throw std::runtime_error("Lua inventory rules disabled in this build");
    for (const auto& path : req.rules) {
        if (stop.stop_requested()) break;
        try {
            sources.emplace_back(path, files.read_regular(path, max_rule_source));
        } catch (const std::runtime_error& e) {
            if (req.rules.size() == 1) throw;
            ++s.errors;
            s.issues.emplace_back(e.what());
        }
    }
    bool rules_failed = s.errors != 0;
    std::set<fs::path> paths;
    std::set<std::pair<VolumeId, std::uint64_t>> identities;
    for (auto& path : req.roots) {
        if (stop.stop_requested()) break;
        paths.insert(files.canonical(path));
    }
    struct Group {
        std::vector<fs::path> roots;
        std::vector<Finding> caches;
    };
    std::map<VolumeId, Group> groups;
    for (auto& path : paths) {
        if (stop.stop_requested()) break;
        auto v = files.sample(path, req.settings);
        if (!identities.emplace(v.id, files.identify(path, path).inode).second) continue;
        auto& roots = groups[v.id].roots;
        if (std::any_of(roots.begin(), roots.end(), [&](auto& root) { return within(path, root); }))
            continue;
        roots.push_back(path);
        s.roots.push_back(path);
        s.volumes.try_emplace(v.id, v);
        if (sink) sink({id, summary(v), 0, v});
    }
    req.roots = s.roots;
    std::set<fs::path> excluded;
    for (auto& row : providers.cache_roots(s, req, stop)) {
        excluded.insert(row.path);
        groups[row.volume()].caches.push_back(std::move(row));
    }
    std::vector<Group*> work;
    work.reserve(groups.size());
    for (auto& [_, g] : groups)
        work.push_back(&g);
    std::atomic_size_t next{};
    std::mutex guard;
    size_t visited = 0;
    auto last = std::chrono::steady_clock::now();
    auto worker = [&] {
        while (!stop.stop_requested()) {
            auto i = next++;
            if (i >= work.size()) return;
            size_t previous = 0;
            auto progress = [&](size_t entries) {
                if (!sink) return;
                std::lock_guard lock(guard);
                visited += entries - previous;
                previous = entries;
                auto now = std::chrono::steady_clock::now();
                if (now - last >= std::chrono::milliseconds(150)) {
                    last = now;
                    sink({id, "Scanning", visited});
                }
            };
            for (auto& root : work[i]->roots) {
                if (stop.stop_requested()) return;
                try {
                    previous = 0;
                    RuleSet rules(req.plugin_options);
                    for (const auto& [path, source] : sources) {
                        if (stop.stop_requested()) return;
                        try {
                            rules.add(path, create_rules(source, stop));
                        } catch (const std::runtime_error& e) {
                            rules.issues.push_back(display(path.string()) + " • " + e.what());
                        }
                    }
                    if (auto error = rules.bindings.error(); !error.empty())
                        rules.issues.push_back(error);
                    auto part =
                        files.scan(root, stop, progress, excluded, sources.empty() ? nullptr : &rules);
                    std::lock_guard lock(guard);
                    for (const auto& [plugin, available] : rules.bindings.available) {
                        auto& status = s.providers["Lua/" + plugin];
                        if (!available || status.empty())
                            status = available ? "Available" : "Incomplete inventory";
                    }
                    rules_failed |= !rules.issues.empty();
                    s.errors += rules.issues.size();
                    s.issues.insert(s.issues.end(), rules.issues.begin(), rules.issues.end());
                    visited += part.entries - previous;
                    merge(s, part);
                } catch (const std::exception& e) {
                    std::lock_guard lock(guard);
                    ++s.errors;
                    s.issues.emplace_back(e.what());
                }
            }
            for (auto& cache : work[i]->caches) {
                if (stop.stop_requested()) return;
                try {
                    previous = 0;
                    auto f = files.measure(cache.path, stop, progress, cache.kind == "Go build");
                    f.id = cache.id;
                    f.owners = cache.owners;
                    f.action = cache.action;
                    f.kind = cache.kind;
                    f.category = cache.category;
                    f.evidence = cache.evidence;
                    f.consequence = cache.consequence;
                    f.unsafe |= cache.unsafe;
                    std::lock_guard lock(guard);
                    s.entries += f.entries;
                    s.errors += f.partial;
                    s.rows.push_back(std::move(f));
                } catch (const std::exception& e) {
                    std::lock_guard lock(guard);
                    ++s.errors;
                    s.issues.emplace_back(e.what());
                }
            }
        }
    };
    if (work.size() > 1) {
        std::jthread first(worker);
        worker();
    } else
        worker();
    if (!req.rules.empty()) s.providers["Lua"] = rules_failed ? "Incomplete inventory" : "Available";
    providers.enrich(s, req, stop);
    for (auto& f : s.rows) {
        if (stop.stop_requested()) break;
        if (!f.action) f.links.clear();
        if (f.category == Category::Docker) continue;
        if (f.unsafe) f.evidence += " • excluded content or ownership mismatch";
        if (!s.volumes.contains(f.volume())) {
            auto p = f.category == Category::Temporary ? f.path.parent_path() : f.path;
            s.volumes.emplace(f.volume(), files.sample(p, req.settings));
        }
        for (auto& pin : req.settings.pins) {
            if (within(f.path, pin) || within(pin, f.path)) f.pinned = true;
            for (auto& owner : f.owners)
                if (within(owner, pin)) f.pinned = true;
        }
    }
    s.interrupted |= stop.stop_requested();
    s.finished = std::time(nullptr);
    if (!s.interrupted) rank(s);
    return s;
}
} // namespace devsweep
