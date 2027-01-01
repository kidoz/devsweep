#include "discovery.hpp"
#include "inventory.hpp"
#include "providers.hpp"
#include "store.hpp"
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
    snap.rows.insert(snap.rows.end(), std::make_move_iterator(part.rows.begin()),
                     std::make_move_iterator(part.rows.end()));
}
} // namespace

Snapshot LocalResources::discover(ScanRequest& req, SnapshotId id, std::stop_token stop,
                                  const EventSink& sink) {
    Snapshot s;
    s.started = std::time(nullptr);
    s.generation = id;
    if (req.roots.empty()) throw std::runtime_error("Select a project root");
    std::set<fs::path> paths;
    std::set<std::pair<VolumeId, std::uint64_t>> identities;
    for (auto& path : req.roots)
        paths.insert(fs::canonical(path));
    struct Group {
        std::vector<fs::path> roots;
        std::vector<Finding> caches;
    };
    std::map<VolumeId, Group> groups;
    for (auto& path : paths) {
        auto v = sample(path, req.settings);
        if (!identities.emplace(v.id, identify(path, path).inode).second) continue;
        auto& roots = groups[v.id].roots;
        if (std::any_of(roots.begin(), roots.end(), [&](auto& root) { return within(path, root); }))
            continue;
        roots.push_back(path);
        s.roots.push_back(path);
        s.volumes.try_emplace(v.id, v);
        if (sink) sink({id, summary(v), 0, v});
    }
    req.roots = s.roots;
    Tools tools{stop, req.timeout};
    std::set<fs::path> excluded;
    if (req.caches) {
        for (auto& row : caches(s, tools, s.roots)) {
            excluded.insert(row.path);
            groups[row.volume()].caches.push_back(std::move(row));
        }
    }
    std::vector<Group*> work;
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
                    auto part = devsweep::scan(root, stop, progress, excluded);
                    std::lock_guard lock(guard);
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
                    auto f = measure(cache.path, stop, progress, cache.kind == "Go build");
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
    {
        std::jthread first(worker);
        if (work.size() > 1) worker();
    }
    auto provider = [&](std::string name, auto query) {
        if (stop.stop_requested()) return;
        try {
            query();
        } catch (const Timeout& e) {
            s.interrupted = true;
            s.providers[name] = e.what();
        } catch (const std::exception& e) {
            s.providers[name] = e.what();
        }
    };
    if (req.trust_cargo) provider("Cargo", [&] { cargo_owners(s, tools); });
    if (req.docker) provider("Docker", [&] { docker(s, tools); });
    if (req.temporary)
        provider("Temporary", [&] {
            temporary(s, state_dir() / "tmp", stop);
            s.providers["Temporary"] = "Available";
        });
    for (auto& f : s.rows) {
        if (f.category == Category::Docker) continue;
        if (f.unsafe) f.evidence += " • excluded content or ownership mismatch";
        if (!s.volumes.contains(f.volume())) {
            auto p = f.category == Category::Temporary ? f.path.parent_path() : f.path;
            s.volumes.emplace(f.volume(), sample(p, req.settings));
        }
        for (auto& pin : req.settings.pins) {
            if (within(f.path, pin) || within(pin, f.path)) f.pinned = true;
            for (auto& owner : f.owners)
                if (within(owner, pin)) f.pinned = true;
        }
    }
    s.interrupted |= stop.stop_requested();
    s.finished = std::time(nullptr);
    rank(s);
    std::stable_sort(s.rows.begin(), s.rows.end(), [&](auto& a, auto& b) {
        auto gap = [&](const Finding& f) -> Bytes {
            return f.category == Category::Docker ? 0 : s.volumes.at(f.volume()).gap();
        };
        return gap(a) > gap(b);
    });
    return s;
}
} // namespace devsweep
