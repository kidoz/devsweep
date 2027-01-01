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
