#include "application.hpp"
#include "discovery.hpp"
#include "monitoring.hpp"
#include "registry.hpp"
#include "store.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <thread>
#include <unistd.h>
using namespace devsweep;
namespace {
using Clock = std::chrono::steady_clock;
double elapsed(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}
// Include the real SQLite commit in end-to-end results, and measure its
// latency independently so disk sync jitter cannot mask traversal regressions.
struct TimedHistory final : HistoryStore {
    LocalStore store;
    double write_ms{};
    History read_history() override { return store.read_history(); }
    void record_volume(const Volume& v) override { store.record_volume(v); }
    bool record_snapshot(const Snapshot& snapshot) override {
        auto start = Clock::now();
        bool uncertain = store.record_snapshot(snapshot);
        write_ms = elapsed(start);
        return uncertain;
    }
};
struct Fixture {
    fs::path home;
    ~Fixture() { fs::remove_all(home); }
};
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
double median(std::vector<double>& times) {
    std::sort(times.begin(), times.end());
    return times.at(times.size() / 2);
}
} // namespace

int main() try {
    char path[] = "/tmp/devsweep-bench-XXXXXX";
    check(mkdtemp(path), "temporary directory");
    Fixture fixture{fs::canonical(path)};
    setenv("HOME", path, 1);
    auto root = fixture.home / "projects/example";
    auto modules = root / "node_modules";
    constexpr int branches = 64, files = 500;
    for (int i = 0; i < branches; ++i) {
        auto dir = modules / std::to_string(i);
        fs::create_directories(dir);
        for (int j = 0; j < files; ++j)
            std::ofstream(dir / std::to_string(j)).close();
    }
    std::ofstream(root / "package.json") << "{}";
    ScanRequest req;
    req.roots = {root};
    req.limits.cache_dirs = 4096;
    NativeFilesystem filesystem;
    NativeProcessRunner runner;
    ProviderRegistry providers(filesystem, runner);
    LocalInventory inventory(providers);
    LocalCleanup cleanup(providers);
    TimedHistory history;
    MonitoringService monitoring(inventory, history);
    Session session({inventory, cleanup, monitoring, history.store, history, history.store});
    auto first = session.scan_shared(req);
    check(first->rows.size() == 1 && first->entries == 2 + branches * (1 + files), "fixture coverage");
    auto& index = *first->summaries.at(root).index;
    size_t bytes = 0;
    for (auto& [key, summary] : index)
        bytes += key.size();
    std::vector<double> full, refresh, preview, scan, incremental_scan, commits, serial, automatic;
    auto one = req;
    one.limits.workers = 1;
    for (int i = 0; i < 8; ++i) {
#ifdef TEST_SQLITE
        Application restart;
        auto load = Clock::now();
        auto cached = restart.history().cached_inventory(req, {});
        auto latency = elapsed(load);
        check(cached && cached->rows.size() == 1 && !cached->generation, "startup preview");
        check(cached->wide_directories.size() == branches, "persistent directory coverage");
        if (i) preview.push_back(latency);
#endif
        auto file = modules / std::to_string(i) / "1";
        std::ofstream(file) << std::string(100 + i, 'x');
        auto start = Clock::now();
        auto changed = session.scan_shared(req, {}, {}, {file});
        auto incremental = elapsed(start);
        auto write = history.write_ms;
        start = Clock::now();
        auto reference = session.scan_shared(req);
        auto complete = elapsed(start);
#ifdef TEST_SQLITE
        check(!changed->providers.contains("History") && !reference->providers.contains("History"),
              "history unavailable");
#endif
        check(!changed->errors && !reference->errors && changed->entries == reference->entries &&
                  changed->rows.size() == 1 && reference->rows.size() == 1 &&
                  changed->stats.reused_entries == size_t(branches - 1) * files &&
                  reference->stats.reused_entries == 0 && changed->reused_directories == branches - 1 &&
                  !reference->reused_directories,
              "branch coverage");
        const auto& x = changed->rows.front();
        const auto& y = reference->rows.front();
        check(x.id == y.id && x.allocated == y.allocated && x.logical == y.logical &&
                  x.entries == y.entries && x.fingerprint == y.fingerprint && x.latest == y.latest &&
                  x.recovery == y.recovery && x.unsafe == y.unsafe && x.evidence == y.evidence,
              "result parity");
        // Measure the serial reference separately from the active session
        // so it cannot change the prior generation used for refresh.
        start = Clock::now();
        auto single = inventory.discover(one, 1, {}, {});
        auto single_ms = elapsed(start);
        check(!single.errors && single.rows.size() == 1 && single.entries == reference->entries &&
                  single.rows.front().fingerprint == y.fingerprint &&
                  single.rows.front().logical == y.logical &&
                  single.rows.front().allocated == y.allocated,
              "serial parity");
        if (i) {
            serial.push_back(single_ms);
            automatic.push_back(reference->stats.scan_ms);
            incremental_scan.push_back(incremental - write);
            scan.push_back(complete - history.write_ms);
            commits.push_back(write);
            commits.push_back(history.write_ms);
            full.push_back(complete);
            refresh.push_back(incremental);
        }
    }
#ifdef TEST_SQLITE
    // Select the contents without the parent package marker. These same
    // regular files now contribute only to discovery, with no preview rows.
    auto source = req;
    source.roots = {modules};
    Application seed;
    auto initial = seed.session().scan_shared(source);
    check(initial->rows.empty() && initial->entries == size_t(branches) * (files + 1), "source fixture");
    std::vector<double> indexed, manual;
    for (int i = 0; i < 8; ++i) {
        Application reopened;
        auto startup = reopened.session().scan_shared(source);
        auto complete = reopened.session().scan_shared(source);
        check(!startup->errors && !complete->errors && startup->rows.empty() && complete->rows.empty() &&
                  startup->entries == initial->entries && complete->entries == initial->entries &&
                  !complete->stats.source_files &&
                  startup->stats.source_files == size_t(branches) * files,
              "indexed source coverage");
        if (i) {
            indexed.push_back(startup->stats.scan_ms);
            manual.push_back(complete->stats.scan_ms);
        }
    }
#endif
    req.limits.entries_per_second = 1;
    std::stop_source stop;
    Clock::time_point requested;
    std::jthread interrupt([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        requested = Clock::now();
        stop.request_stop();
    });
    auto cancelled = session.scan_shared(req, stop.get_token());
    interrupt.join();
    auto delay = elapsed(requested);
    auto repeated = median(refresh), baseline = median(full);
    auto walk = median(scan), update = median(incremental_scan);
    auto single = median(serial), normal = median(automatic);
    std::cout << "entries=" << first->entries << " full_ms=" << baseline << " refresh_ms=" << repeated
              << " saved_percent=" << 100 * (1 - repeated / baseline) << " cancel_ms=" << delay
              << " full_scan_ms=" << walk << " refresh_scan_ms=" << update << " serial_ms=" << single
              << " auto_ms=" << normal << " history_ms=" << median(commits) << " key_bytes=" << bytes
              << " absolute_key_bytes=" << bytes + index.size() * (root.native().size() + 1);
    if (!preview.empty()) std::cout << " preview_ms=" << median(preview);
#ifdef TEST_SQLITE
    std::cout << " source_full_ms=" << median(manual) << " source_restart_ms=" << median(indexed);
#endif
    std::cout << '\n';
    check(cancelled->interrupted && delay < 250, "cancellation exceeded 250 ms");
    if (repeated > 0.30 * baseline)
        std::cout << "End-to-end savings below 70% including history writes\n";
    check(normal <= single + std::max(3.0, single * 0.35), "metadata scheduling regression");
    check(update <= 0.30 * walk, "scan saved less than 70% before history writes");
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
