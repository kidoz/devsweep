#include "discovery.hpp"
#include "registry.hpp"
#include "rule_sources.hpp"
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
                                  const EventSink& sink, RefreshHint hint) {
    const auto& files = providers.files();
    Snapshot s;
    s.started = std::time(nullptr);
    s.generation = id;
    if (req.roots.empty()) throw std::runtime_error("Select a project root");
    if (req.rules.size() > max_rule_files) throw std::runtime_error("Too many inventory rules");
    if (!req.rules.empty() && !create_rules)
        throw std::runtime_error("Lua inventory rules disabled in this build");
    auto sources = load_sources(files, req.rules, stop, true);
    s.profiled = req.profile_plugins;
    bool rules_failed = false;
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
    const bool reusable = paths.size() > 1 && req.rules.empty() && !req.caches && !req.docker &&
                          !req.temporary && !req.trust_cargo;
    for (auto& path : paths) {
        if (stop.stop_requested()) break;
        auto v = files.sample(path, req.settings);
        auto identity = files.identify(path, path);
        if (!identities.emplace(v.id, identity.inode).second) continue;
        auto& roots = groups[v.id].roots;
        if (std::any_of(roots.begin(), roots.end(), [&](auto& root) { return within(path, root); }))
            continue;
        if (reusable) s.summaries[path].identity = std::move(identity);
        roots.push_back(path);
        s.roots.push_back(path);
        s.volumes.try_emplace(v.id, v);
        if (sink) sink({id, summary(v), 0, v});
    }
    req.roots = s.roots;
    // Check every canonical root before reusing any of the prior generation.
    // Unknown events, changed mounts and replaced directories force a full walk.
    std::set<fs::path> reused;
    const auto* prior = hint.previous;
    if (reusable && prior && !stop.stop_requested() && !prior->errors && !prior->interrupted &&
        prior->roots == s.roots && !hint.dirty.empty() &&
        std::all_of(hint.dirty.begin(), hint.dirty.end(),
                    [&](const auto& root) { return s.summaries.contains(root); }) &&
        std::all_of(s.summaries.begin(), s.summaries.end(), [&](const auto& item) {
            auto old = prior->summaries.find(item.first);
            return old != prior->summaries.end() && old->second.identity == item.second.identity;
        })) {
        for (auto& [root, summary] : s.summaries) {
            if (hint.dirty.contains(root)) continue;
            reused.insert(root);
            summary = prior->summaries.at(root);
            s.entries += summary.entries;
            s.links_skipped += summary.links;
            s.mounts_skipped += summary.mounts;
            auto manifests =
                std::span(prior->manifests).subspan(summary.manifest_start, summary.manifest_count);
            summary.manifest_start = s.manifests.size();
            s.manifests.insert(s.manifests.end(), manifests.begin(), manifests.end());
        }
        s.reused_roots = reused.size();
    }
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
                if (reused.contains(root)) continue;
                if (stop.stop_requested()) return;
                try {
                    previous = 0;
                    RuleSet rules(req.plugin_options, req.profile_plugins);
                    for (const auto& source : sources) {
                        if (stop.stop_requested()) return;
                        try {
                            rules.add(source.file, source.create(create_rules, stop));
                        } catch (const std::runtime_error& e) {
                            rules.issues.push_back(display(source.file.string()) + " • " + e.what());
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
                    for (const auto& [key, part_run] : rules.runs) {
                        auto& run = s.plugins[key];
                        run.source = part_run.source;
                        run.reporting = part_run.reporting;
                        run.calls += part_run.calls;
                        run.elapsed_ns += part_run.elapsed_ns;
                        run.peak_bytes = std::max(run.peak_bytes, part_run.peak_bytes);
                    }
                    rules_failed |= !rules.issues.empty();
                    s.errors += rules.issues.size();
                    s.issues.insert(s.issues.end(), rules.issues.begin(), rules.issues.end());
                    visited += part.entries - previous;
                    if (reusable) {
                        auto& summary = s.summaries.at(root);
                        summary.entries = part.entries;
                        summary.links = part.links_skipped;
                        summary.mounts = part.mounts_skipped;
                        summary.manifest_start = s.manifests.size();
                        summary.manifest_count = part.manifests.size();
                    }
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
        if (f.plugin) {
            auto& totals = s.plugins.at(f.plugin->provider.id).totals;
            ++totals.matches;
            totals.allocated += f.allocated;
            totals.logical += f.logical;
        }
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
    // Aggregate after native precedence is resolved. No root's Lua state is reused.
    for (auto& [key, run] : s.plugins) {
        if (stop.stop_requested()) break;
        auto& status = s.providers.at("Lua/" + key);
        if (!run.reporting || status != "Available") continue;
        try {
            auto source = std::find_if(sources.begin(), sources.end(),
                                       [&](const auto& file) { return file.file == run.source; });
            if (source == sources.end()) throw std::runtime_error("Missing report source");
            auto runtime = source->create(create_rules, stop);
            PluginBindings bindings(req.plugin_options);
            bindings.bind(*runtime);
            run.advice = runtime->report(run.totals);
            if (s.profiled) run.peak_bytes = std::max(run.peak_bytes, runtime->peak_bytes());
        } catch (const std::runtime_error& e) {
            ++s.errors;
            s.issues.push_back(display(run.source.string()) + " • " + e.what());
            status = s.providers["Lua"] = "Incomplete inventory";
        }
    }
    // Previous rows already include pin state and provider annotations.
    if (!reused.empty()) {
        for (const auto& row : prior->rows) {
            if (stop.stop_requested()) break;
            auto dir = std::get_if<DirectoryId>(&row.id);
            if (dir && reused.contains(dir->root)) s.rows.push_back(row);
        }
    }
    s.interrupted |= stop.stop_requested();
    s.finished = std::time(nullptr);
    if (!s.interrupted) rank(s);
    return s;
}
} // namespace devsweep
