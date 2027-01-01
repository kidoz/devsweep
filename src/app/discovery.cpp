#include "discovery.hpp"
#include "changes.hpp"
#include "registry.hpp"
#include "rule_sources.hpp"
#include "store.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <iterator>
#include <mutex>
#include <thread>
#include <tuple>
#ifdef __APPLE__
#include <pthread/qos.h>
#else
#include "pressure.hpp"
#include <linux/ioprio.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace devsweep {
// Source bytes, order, options and memory limits are checked before reuse.
// A snapshot never retains the interpreter, its heap or its stop token.
struct RuleCache {
    using Input = std::tuple<std::string, uint32_t, uint32_t, uint32_t, uint32_t>;
    struct Detector {
        fs::path file;
        std::vector<std::string> markers;
        std::optional<PluginIdentity> plugin;
        std::map<std::string, Parameter> parameters;
        bool reporting{};
        // Misses need only a null pointer. Copy just the affected bucket
        // when an incremental walk sees a new input.
        using Bucket = std::map<Input, std::shared_ptr<const Detection>, std::less<>>;
        std::array<std::shared_ptr<Bucket>, 32> results{};
        size_t count{};
    };
    std::vector<std::shared_ptr<const Detector>> detectors;
    size_t hits{}, deferred{};
    bool transient{};
};

namespace {
class CachedDetector final : public InventoryRules {
    RuleCache& cache;
    size_t slot, limit;
    std::function<std::unique_ptr<InventoryRules>()> create;
    std::unique_ptr<InventoryRules> runtime;
    std::shared_ptr<RuleCache::Detector> changed;
    bool hit{}, bound{};
    // Reserve part of a single-walk budget for late recurring inputs.
    // Persistent caches keep their full copy-on-write index across walks.
    struct Recent {
        RuleCache::Input input;
        std::shared_ptr<const Detection> result;
    };
    std::vector<Recent> recent;

  public:
    CachedDetector(RuleCache& cache, size_t limit, std::shared_ptr<const RuleCache::Detector> previous,
                   std::function<std::unique_ptr<InventoryRules>()> factory)
        : cache(cache), slot(cache.detectors.size()), limit(limit), create(std::move(factory)) {
        markers = previous->markers;
        plugin = previous->plugin;
        parameters = previous->parameters;
        reporting = previous->reporting;
        incremental = true;
        cache.detectors.push_back(std::move(previous));
        ++cache.deferred;
    }
    CachedDetector(RuleCache& cache, size_t limit, const fs::path& file,
                   std::unique_ptr<InventoryRules> initial)
        : cache(cache), slot(cache.detectors.size()), limit(limit), runtime(std::move(initial)),
          changed(std::make_shared<RuleCache::Detector>()) {
        auto names = runtime->marker_names();
        changed->file = file;
        changed->markers = markers = {names.begin(), names.end()};
        changed->plugin = plugin = runtime->plugin;
        changed->parameters = parameters = runtime->parameters;
        changed->reporting = reporting = runtime->reporting;
        incremental = true;
        cache.detectors.push_back(changed);
    }
    Bytes peak_bytes() const override { return runtime ? runtime->peak_bytes() : 0; }
    bool cache_hit() const override { return hit; }
    Detection detect(std::string_view name, RuleMarkers here, RuleMarkers parent) override {
        // Borrow the basename for lookup. Only new retained keys own it.
        const auto key =
            std::tuple{name, here.files, here.directories, parent.files, parent.directories};
        const auto& saved = cache.detectors[slot];
        hit = false;
        // Pure detectors can share identical inputs in this walk too.
        const auto hash = std::hash<std::string_view>{}(name);
        const auto bucket = hash % saved->results.size();
        if (const auto& page = saved->results[bucket]) {
            if (auto it = page->find(key); it != page->end()) {
                hit = true;
                ++cache.hits;
                return it->second ? *it->second : Detection{};
            }
        }
        const auto window = cache.transient ? limit / 8 : 0;
        Recent* entry = nullptr;
        if (window && saved->count >= limit - window) {
            if (recent.empty()) recent.resize(window);
            auto index = hash;
            for (auto mask : {here.files, here.directories, parent.files, parent.directories})
                index = index * 31 + mask;
            entry = &recent[index % window];
            if (entry->input == key) {
                hit = true;
                ++cache.hits;
                return entry->result ? *entry->result : Detection{};
            }
        }
        if (!runtime) {
            --cache.deferred;
            runtime = create();
        }
        if (!bound) {
            runtime->parameters = parameters;
            bound = true;
        }
        auto result = runtime->detect(name, here, parent);
        if (entry) {
            entry->input = key;
            entry->result = result.label.empty() ? nullptr : std::make_shared<const Detection>(result);
        } else if (saved->count < limit) {
            if (!changed) {
                changed = std::make_shared<RuleCache::Detector>(*saved);
                cache.detectors[slot] = changed;
            }
            auto& page = changed->results[bucket];
            using Bucket = RuleCache::Detector::Bucket;
            if (!page)
                page = std::make_shared<Bucket>();
            else if (page.use_count() > 1)
                page = std::make_shared<Bucket>(*page);
            page->emplace(RuleCache::Input(key),
                          result.label.empty() ? nullptr : std::make_shared<const Detection>(result));
            ++changed->count;
        }
        return result;
    }
};

// Only called on disposable threads. Lowering nice may be irreversible
// for an unprivileged process, so never change the caller's priority.
bool lower_priority() {
#ifdef __APPLE__
    return pthread_set_qos_class_self_np(QOS_CLASS_BACKGROUND, 0) == 0;
#else
#ifdef SYS_ioprio_set
    // Some schedulers and containers ignore or reject idle I/O priority.
    syscall(SYS_ioprio_set, IOPRIO_WHO_PROCESS, 0, IOPRIO_PRIO_VALUE(IOPRIO_CLASS_IDLE, 0));
#endif
    return getpriority(PRIO_PROCESS, 0) >= 10 || setpriority(PRIO_PROCESS, 0, 10) == 0;
#endif
}

struct SystemLoad {
    unsigned cpus = std::max(1U, std::thread::hardware_concurrency());
    double per_cpu{};
    bool cpu{}, io{};

    SystemLoad() {
        double load{};
        if (getloadavg(&load, 1) == 1) per_cpu = load / cpus;
#ifdef __linux__
        auto pressure = Pressure::sample();
        cpu = pressure.cpu;
        io = pressure.io;
#endif
    }
};

// Both volume workers reserve entries on one clock. Permit up to 10 ms of
// batching so high rates do not turn every entry into a timer wakeup.
class ScanPacer {
    using Clock = std::chrono::steady_clock;
    Clock::time_point next{};
    Clock::time_point sample_at{};
    unsigned adaptive_rate{};
    std::mutex guard;
    std::condition_variable_any timer;

  public:
    void acquire(const ScanLimits& limits, const std::stop_token& stop) {
        using namespace std::chrono_literals;
        std::unique_lock lock(guard);
        auto now = Clock::now();
        unsigned rate = limits.entries_per_second;
        if (limits.adaptive) {
            if (now >= sample_at) {
                const SystemLoad load;
                adaptive_rate = limits.rate_for(load.per_cpu, load.cpu, load.io);
                sample_at = now + 1s;
            }
            rate = adaptive_rate;
            if (!rate) return;
        }
        auto due = std::max(next, now);
        next = due + std::chrono::ceil<Clock::duration>(std::chrono::duration<double>(1.0 / rate));
        if (due > now + 10ms) timer.wait_until(lock, stop, due, [] { return false; });
    }
};

// Skipped discovery branches are disjoint. Only the nearest predecessor
// can contain this path.
bool covered(const std::set<fs::path>& branches, const fs::path& path) {
    auto it = branches.upper_bound(path);
    return it != branches.begin() && within(path, *std::prev(it));
}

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
    const bool reusable = ((paths.size() > 1 && req.rules.empty()) || req.limits.cache_dirs) &&
                          !req.caches && !req.docker && !req.temporary && !req.trust_cargo;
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
    std::set<fs::path> reused, reused_branches;
    const auto* prior = hint.previous;
    const bool incremental =
        reusable && prior && !stop.stop_requested() && !prior->errors && !prior->interrupted &&
        prior->roots == s.roots && !hint.dirty.empty() &&
        std::equal(sources.begin(), sources.end(), prior->indexed_rules.begin(),
                   prior->indexed_rules.end(),
                   [](const auto& source, const auto& code) { return source.code == code; }) &&
        std::all_of(hint.dirty.begin(), hint.dirty.end(),
                    [&](const auto& path) {
                        return path == path.lexically_normal() &&
                               std::any_of(s.roots.begin(), s.roots.end(),
                                           [&](const auto& root) { return within(path, root); });
                    }) &&
        std::all_of(s.summaries.begin(), s.summaries.end(), [&](const auto& item) {
            auto old = prior->summaries.find(item.first);
            return old != prior->summaries.end() && old->second.identity == item.second.identity;
        });
    // Lua roots must still recompute reports and provider status.
    if (incremental && sources.empty()) {
        for (auto& [root, summary] : s.summaries) {
            if (std::any_of(hint.dirty.begin(), hint.dirty.end(),
                            [&](const auto& change) { return within(change, root); }))
                continue;
            reused.insert(root);
            summary = prior->summaries.at(root);
            s.entries += summary.entries;
            s.stats.reused_entries += summary.entries;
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
    ScanPacer pacer;
    const auto cache_limit = s.roots.empty() ? 0 : req.limits.cache_dirs / s.roots.size();
    std::atomic_size_t next{};
    std::mutex guard;
    size_t visited = 0;
    auto last = std::chrono::steady_clock::now();
    std::atomic_bool background{req.limits.background};
    auto worker = [&] {
        if (req.limits.background && !lower_priority()) background = false;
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
            WalkControl control{progress, {}, nullptr};
            if (req.limits.entries_per_second || req.limits.adaptive)
                control.pace = [&] { pacer.acquire(req.limits, stop); };
            if (auto rate = req.limits.rate_for(1.0))
                control.report_batch = std::clamp(rate / 40, 1U, 256U);
            for (auto& root : work[i]->roots) {
                if (reused.contains(root)) continue;
                if (stop.stop_requested()) return;
                try {
                    previous = 0;
                    // A plain CLI walk can reuse pure answers within a root
                    // without retaining a desktop cache after the walk.
                    const size_t slots =
                        reusable ? std::min<size_t>(cache_limit, 4096 / s.roots.size()) : 256;
                    const size_t budget = sources.empty() ? 0 : slots / sources.size();
                    auto decisions = budget ? std::make_shared<RuleCache>() : nullptr;
                    if (decisions) decisions->transient = !reusable;
                    auto previous_rules = incremental ? prior->summaries.at(root).decisions : nullptr;
                    RuleSet rules(req.plugin_options, req.profile_plugins);
                    bool independent = true;
                    for (const auto& source : sources) {
                        if (stop.stop_requested()) return;
                        try {
                            auto create = [&source, &req, &stop, this] {
                                auto runtime = source.create(create_rules, stop, req.limits.lua_kib);
                                apply_saved(*runtime, source.file, req.settings.saved_plugins);
                                return runtime;
                            };
                            std::unique_ptr<InventoryRules> detector;
                            auto index = decisions ? decisions->detectors.size() : 0;
                            if (decisions && previous_rules &&
                                previous_rules->detectors.size() == sources.size() &&
                                previous_rules->detectors[index]->file == source.file &&
                                source.error.empty()) {
                                detector = std::make_unique<CachedDetector>(
                                    *decisions, budget, previous_rules->detectors[index], create);
                            } else {
                                detector = create();
                                if (decisions && detector->incremental)
                                    detector = std::make_unique<CachedDetector>(
                                        *decisions, budget, source.file, std::move(detector));
                            }
                            independent &= detector->incremental;
                            rules.add(source.file, std::move(detector));
                        } catch (const std::runtime_error& e) {
                            rules.issues.push_back(display(source.file.string()) + " • " + e.what());
                        }
                    }
                    if (auto error = rules.bindings.error(); !error.empty())
                        rules.issues.push_back(error);
                    BranchRefresh branches;
                    auto project = control;
                    // Only a single unpaced foreground volume can use extra lookup threads.
                    if (work.size() == 1 && !req.limits.background && !project.pace)
                        project.metadata_workers = req.limits.workers;
                    ManifestCache manifests;
#ifdef HAVE_SQLITE
                    if (reusable && cache_limit && s.roots.size() == 1 && sources.empty()) {
#ifdef __APPLE__
                        if (!incremental && hint.events) {
                            s.restart = hint.events->capture(s.summaries.at(root).identity);
                            if (hint.restart && hint.restart->cursor &&
                                hint.restart->epoch == s.restart.epoch &&
                                hint.restart->cursor <= s.restart.cursor) {
                                RootChanges delta;
                                try {
                                    delta = hint.events->replay(root, state_dir(), *hint.restart, stop);
                                } catch (const std::runtime_error&) {
                                    // The state directory can disappear after loading the preview.
                                    delta.all = true;
                                }
                                if (!delta.all) {
                                    branches.restarting = true;
                                    branches.previous = &hint.restart->leaves;
                                    branches.changes = std::move(delta.paths);
                                }
                            }
                        }
#endif
                        manifests.limit = std::min<size_t>(cache_limit, 4096);
                        manifests.previous = hint.manifests;
                        project.manifests = &manifests;
                    }
#endif
                    if (reusable && cache_limit && independent && rules.issues.empty()) {
                        branches.limit = cache_limit;
                        branches.wide = hint.wide;
                        project.branches = &branches;
                        if (incremental) {
                            branches.previous = prior->summaries.at(root).index.get();
                            for (const auto& path : hint.dirty)
                                if (within(path, root)) branches.changes.insert(path);
                        }
                    }
                    auto part =
                        files.scan(root, stop, project, excluded, sources.empty() ? nullptr : &rules);
                    if (!branches.reused.empty()) {
                        const auto& old = prior->summaries.at(root);
                        for (const auto& path : std::span(prior->manifests)
                                                    .subspan(old.manifest_start, old.manifest_count)) {
                            if (stop.stop_requested()) return;
                            if (covered(branches.reused, path)) part.manifests.push_back(path);
                        }
                    }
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
                    s.plugin_issues.insert(rules.issues.begin(), rules.issues.end());
                    s.issues.insert(s.issues.end(), rules.issues.begin(), rules.issues.end());
                    // A hard-link retry may see fewer entries than the first pass.
                    if (part.entries > previous) visited += part.entries - previous;
                    if (decisions) s.stats.rule_hits += decisions->hits;
                    if (reusable) {
                        auto& summary = s.summaries.at(root);
                        if (!branches.next.empty())
                            summary.index = std::make_shared<DirectoryIndex>(std::move(branches.next));
                        if (decisions && independent && rules.issues.empty()) {
                            s.stats.lazy_rules += decisions->deferred;
                            summary.decisions = std::move(decisions);
                        }
                        s.reused_directories += branches.hits;
                        s.stats.reused_entries += branches.reused_entries;
                        s.stats.directory_hints += branches.hint_hits;
                        s.stats.source_files += branches.source_files;
                        s.stats.manifest_hits += manifests.hits;
                        s.node_evidence.merge(manifests.updates);
                        reused_branches.merge(branches.reused);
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
                    auto f = files.measure(cache.path, stop, control, cache.kind == "Go build");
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
    if (req.limits.background) {
        std::jthread first(worker);
        if (work.size() > 1 && req.limits.workers > 1) {
            const SystemLoad load;
            if (req.limits.parallel_background(load.cpus, load.per_cpu, load.cpu, load.io)) {
                std::jthread second(worker);
            }
        }
    } else if (work.size() > 1 && req.limits.workers > 1) {
        std::jthread first(worker);
        worker();
    } else
        worker();
    s.stats.background = background.load();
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
    // Previous rows already include pin state and provider annotations.
    if (!reused.empty() || !reused_branches.empty()) {
        for (const auto& row : prior->rows) {
            if (stop.stop_requested()) break;
            auto dir = std::get_if<DirectoryId>(&row.id);
            if (dir && (reused.contains(dir->root) || covered(reused_branches, row.path)))
                s.rows.push_back(row);
        }
    }
    if (!s.plugins.empty())
        for (const auto& f : s.rows) {
            if (stop.stop_requested()) break;
            if (f.plugin) {
                auto& totals = s.plugins.at(f.plugin->provider.id).totals;
                ++totals.matches;
                totals.allocated += f.allocated;
                totals.logical += f.logical;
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
            auto runtime = source->create(create_rules, stop, req.limits.lua_kib);
            apply_saved(*runtime, source->file, req.settings.saved_plugins);
            PluginBindings bindings(req.plugin_options);
            bindings.bind(*runtime);
            run.advice = runtime->report(run.totals);
            if (s.profiled) run.peak_bytes = std::max(run.peak_bytes, runtime->peak_bytes());
        } catch (const std::runtime_error& e) {
            ++s.errors;
            s.issues.push_back(display(run.source.string()) + " • " + e.what());
            s.plugin_issues.insert(s.issues.back());
            status = s.providers["Lua"] = "Incomplete inventory";
        }
    }
    s.interrupted |= stop.stop_requested();
    if (!sources.empty()) {
        // Keep exact source bytes only when a later refresh can use this index.
        if (s.interrupted || s.errors ||
            std::none_of(s.summaries.begin(), s.summaries.end(),
                         [](const auto& root) { return bool(root.second.index); })) {
            s.summaries.clear();
        } else {
            for (auto& source : sources)
                s.indexed_rules.push_back(std::move(source.code));
        }
    }
    s.finished = std::time(nullptr);
    if (!s.interrupted) rank(s);
    return s;
}
} // namespace devsweep
