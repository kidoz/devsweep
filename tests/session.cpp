#include "application.hpp"
#include <atomic>
#include <barrier>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>
using namespace devsweep;
void require(bool ok) {
    if (!ok) throw std::runtime_error("session assertion failed");
}
int main() try {
    char path[] = "/tmp/devsweep-tests-XXXXXX";
    require(mkdtemp(path) != nullptr);
    setenv("HOME", path, 1);
    Application application;
    ScanLimits limits;
    require(!limits.rate_for(2));
    require(!limits.rate_for(0.1, true, true));
    require(limits.parallel_background(2, 0.74, false, false));
    require(!limits.parallel_background(2, 0.75, false, false));
    require(!limits.parallel_background(1, 0.1, false, false));
    require(!limits.parallel_background(2, 0.1, true, false));
    require(!limits.parallel_background(2, 0.1, false, true));
    limits.workers = 1;
    require(!limits.parallel_background(2, 0.1, false, false));
    limits.workers = 2;
    limits.adaptive = true;
    require(limits.rate_for(0.1, true, false) == 20000 && limits.rate_for(0.1, false, true) == 5000 &&
            limits.rate_for(0.8, true, true) == 5000);
    require(!limits.rate_for(0.74) && limits.rate_for(0.75) == 20000 && limits.rate_for(1) == 5000 &&
            !limits.rate_for(0.2));
    limits.entries_per_second = 100;
    require(limits.rate_for(0.2, true, true) == 100);
    require(limits.rate_for(2) == 100 && limits.rate_for(0.1) == 100);
    char program[] = "devsweep-desktop", cache[] = "--scan-cache-dirs", limit[] = "65536";
    char* args[] = {program, cache, limit};
    require(application.parse(1, args, true).request.limits.cache_dirs == 4096);
    require(application.parse(3, args, true).request.limits.cache_dirs == 65536);
    char excessive[] = "65537";
    args[2] = excessive;
    bool rejected = false;
    try {
        application.parse(3, args, true);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    require(rejected);
    auto& s = application.session();
    ScanRequest req;
    req.roots = {path};
    auto first = s.scan(req);
    std::stop_source source;
    source.request_stop();
    auto cancelled = s.scan(req, source.get_token());
    require(cancelled.interrupted && s.snapshot().generation == first.generation);
    auto root = fs::path(path);
    auto missing = req;
    missing.roots = {root / "deleted"};
    require(s.scan(missing, source.get_token()).interrupted);
    std::stop_source during;
    auto stopped = s.scan(req, during.get_token(), [&](const Event& e) {
        if (e.sample) during.request_stop();
    });
    require(stopped.interrupted && !stopped.entries && s.snapshot().generation == first.generation);
    fs::create_directories(root / "node_modules/lib");
    std::ofstream(root / "package.json") << "{}";
    auto file = root / "node_modules/lib/deep";
    std::ofstream(file) << "a";
    require(s.scan(req).changes == 1);
    require(s.scan(req).changes == 0);
    std::ofstream(file) << "change";
    require(s.scan(req).changes == 1);
    auto a = fs::canonical(root) / "a", b = fs::canonical(root) / "b";
    for (const auto& dir : {a, b}) {
        fs::create_directories(dir / "node_modules");
        std::ofstream(dir / "package.json") << "{}";
        std::ofstream(dir / "Cargo.toml") << "";
        std::ofstream(dir / "node_modules/file") << "first";
    }
    fs::create_directory_symlink(b, b / "node_modules/link");
    ScanRequest multi;
    multi.roots = {a, b};
    auto initial = s.scan_shared(multi);
    require(initial.get() == &s.snapshot() && initial->rows.size() == 2);
    std::ofstream(a / "node_modules/added") << "second";
    auto refresh = s.scan_shared(multi, {}, {}, {a});
    require(refresh->reused_roots == 1 && refresh->changes == 1 && refresh->links_skipped == 1);
    require(refresh->entries == initial->entries + 1 && refresh->manifests.size() == 2);
    require(initial->rows.front().logical == 5 && refresh->rows.size() == 2);
    fs::remove(b / "node_modules/file");
    auto other = s.scan_shared(multi, {}, {}, {b});
    require(other->reused_roots == 1 && other->changes == 1 && other->entries == initial->entries);
    auto full = s.scan_shared(multi);
    require(!full->reused_roots && full->changes == 0 && full->entries == other->entries &&
            full->manifests == other->manifests);
    require(!s.scan_shared(multi, {}, {}, {root / "unknown"})->reused_roots);
    fs::rename(b, root / "old");
    fs::create_directory(b);
    auto replaced = s.scan_shared(multi, {}, {}, {a});
    require(!replaced->reused_roots && replaced->rows.size() == 1);
    multi.settings.pins.insert(a);
    auto pinned = s.scan_shared(multi, {}, {}, {b});
    require(!pinned->reused_roots && pinned->rows.front().pinned);
    require(s.scan_shared(multi, source.get_token(), {}, {b})->interrupted);
    require(&s.snapshot() == pinned.get() && !s.scan_shared(multi, {}, {}, {b})->reused_roots);
    // A single watched root can contain several projects and large output trees.
    // Compare each incremental result with an independent complete walk.
    auto projects = fs::canonical(root) / "projects";
    auto web = projects / "web", app = projects / "app";
    auto modules = web / "node_modules";
    for (const auto& dir : {web, app}) {
        fs::create_directories(dir / "node_modules/left");
        fs::create_directories(dir / "node_modules/right");
        std::ofstream(dir / "package.json") << "{}";
        std::ofstream(dir / "Cargo.toml") << "";
        std::ofstream(dir / "node_modules/left/file") << "first";
        std::ofstream(dir / "node_modules/right/file") << "second";
    }
    fs::create_directory_symlink(app, app / "node_modules/loop");
    ScanRequest watched;
    watched.roots = {projects};
    watched.limits.cache_dirs = 32;
    auto base = s.scan_shared(watched);
    require(base->rows.size() == 2 && !base->reused_directories);
    Application reference;
    auto compare = [&](const fs::path& changed, bool expected_reuse) {
        auto result = s.scan_shared(watched, {}, {}, {changed});
        auto expected = reference.session().scan_shared(watched);
        require(bool(result->reused_directories) == expected_reuse && !result->errors &&
                result->entries == expected->entries && result->rows.size() == expected->rows.size() &&
                result->links_skipped == expected->links_skipped &&
                result->mounts_skipped == expected->mounts_skipped &&
                std::set(result->manifests.begin(), result->manifests.end()) ==
                    std::set(expected->manifests.begin(), expected->manifests.end()));
        for (size_t i = 0; i < result->rows.size(); ++i) {
            const auto& x = result->rows[i];
            const auto& y = expected->rows[i];
            require(x.id == y.id && x.logical == y.logical && x.allocated == y.allocated &&
                    x.latest == y.latest && x.fingerprint == y.fingerprint && x.entries == y.entries &&
                    x.unsafe == y.unsafe && x.recovery == y.recovery && x.evidence == y.evidence);
        }
        return result->reused_directories;
    };
    std::ofstream(modules / "left/file") << "new data";
    // Both the other project and the untouched sibling inside node_modules.
    require(compare(modules / "left/file", true) == 2);
    fs::remove(modules / "right/file");
    compare(modules / "right/file", true);
    std::ofstream(web / "package.json") << R"({"workspaces":[]})";
    compare(web / "package.json", true);
    fs::remove(web / "package.json");
    compare(web / "package.json", true);
    std::ofstream(web / "package.json") << "{}";
    compare(web / "package.json", true);
    fs::create_hard_link(modules / "left/file", modules / "right/new-link");
    compare(modules / "right/new-link", false);
    fs::remove(modules / "right/new-link");
    watched.limits.cache_dirs = 1;
    auto bounded = s.scan_shared(watched);
    require(bounded->summaries.at(projects).index->size() == 1);
    watched.limits.cache_dirs = 0;
    compare(modules / "left/file", false);
    // Interrupt a deliberately slow scan while its rate limiter is sleeping.
    auto slow = watched;
    slow.limits.entries_per_second = 1;
    std::stop_source cancel;
    auto start_time = std::chrono::steady_clock::now();
    std::jthread interrupt([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        cancel.request_stop();
    });
    require(s.scan_shared(slow, cancel.get_token())->interrupted);
    require(std::chrono::steady_clock::now() - start_time < std::chrono::milliseconds(900));
    // The desktop worker's stack can be much smaller than the CLI main stack.
    auto deep = root / "deep";
    fs::create_directory(deep);
    std::ofstream(deep / "package.json") << "{}";
    auto leaf = deep / "node_modules";
    for (int i = 0; i < 260; ++i)
        leaf /= "d";
    fs::create_directories(leaf);
    ScanRequest nested;
    nested.roots = {deep};
    nested.limits.cache_dirs = 4096;
    std::shared_ptr<const Snapshot> limited;
    std::jthread worker([&] { limited = s.scan_shared(nested); });
    worker.join();
    require(limited->errors && limited->rows.size() == 1 && limited->rows.front().partial);
    std::stop_source monitor;
    int samples = 0;
    s.monitor({req.roots}, monitor.get_token(), [&](const Event& e) {
        if (e.sample) ++samples;
        monitor.request_stop();
    });
    require(samples == 1);
    // Two windows editing the same old settings may not overwrite each other's pins.
    const auto previous = application.settings().load_settings();
    std::barrier start(2);
    std::atomic_int written{};
    auto save = [&](const char* pin) {
        auto next = previous;
        next.pins.insert(pin);
        start.arrive_and_wait();
        try {
            application.settings().save_settings({previous, next});
            ++written;
        } catch (const std::runtime_error& error) {
            require(std::string_view(error.what()).starts_with("Settings changed"));
        }
    };
    {
        std::jthread a(save, "/first"), b(save, "/second");
    }
    auto saved = application.settings().load_settings();
    require(written == 1 && saved.pins.size() == 1);
    fs::remove_all(path);
    std::cout << "Cancellation, change tracking and monitoring passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
