#include "cleanup_fixture.hpp"
#include "monitoring.hpp"
#include "options.hpp"
#include "report.hpp"
#include "resources.hpp"
#include "session.hpp"
#include "state.hpp"
#include <future>
#include <iostream>
#include <source_location>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace {
using namespace devsweep;
using namespace std::chrono_literals;

void require(bool ok, std::source_location loc = std::source_location::current()) {
    if (!ok) throw std::runtime_error("Dependency check failed at line " + std::to_string(loc.line()));
}

struct MemoryStore final : SettingsStore, HistoryStore, CleanupJournal {
    Settings settings;
    std::vector<std::string> receipts;
    SnapshotId recorded{};
    VolumeId sampled{};
    bool refuse_start{};
    bool missing_receipt{};
    bool refuse_finish{};
    std::function<void()> on_start;

    Settings load_settings() override { return settings; }
    void save_settings(SettingsChange update) override {
        require(settings == update.previous);
        settings = update.next;
    }
    History read_history() override { return {{}, {}, "Test history"}; }
    bool record_snapshot(const Snapshot& snapshot) override {
        recorded = snapshot.generation;
        return false;
    }
    void record_volume(const Volume& volume) override { sampled = volume.id; }
    std::int64_t write_receipt(const Finding&, const Outcome& out, std::int64_t started) override {
        if (refuse_finish && started) throw std::runtime_error("Final write failed");
        if (refuse_start && out.state == "Started") throw std::runtime_error("Journal offline");
        if (missing_receipt && out.state == "Started") return 0;
        if (started) require(started == 42 && !receipts.empty() && receipts.back() == "Started");
        if (on_start && out.state == "Started") on_start();
        receipts.push_back(out.state);
        return 42;
    }
};

struct FakeResources final : VolumeSampler, InventoryService, CleanupService {
    int prepared{}, executed{}, verified{};
    bool complete = true;
    bool redirected{};

    Volume volume(const fs::path& path) override { return {17, path, GiB, 100 * GiB, 50 * GiB}; }
    Snapshot discover(ScanRequest& req, SnapshotId id, const std::stop_token&, const EventSink&,
                      RefreshHint) override {
        Snapshot s;
        s.generation = id;
        s.roots = req.roots;
        Finding f;
        f.path = "/virtual/go-build";
        f.id = ToolCache{"/virtual/go", "Go build", {"/virtual", "go-build", 17, 1, 2}, "test"};
        f.category = Category::Caches;
        f.action = ClearGoBuildCache{};
        s.rows.push_back(f);
        return s;
    }
    PlanItem prepare(const Finding& f, const ScanRequest&, const std::stop_token&, Policy) override {
        ++prepared;
        if (!f.action) throw std::runtime_error("Missing test operation");
        return {
            f, redirected ? Operation(ClearGoModuleCache{}) : *f.action, "/virtual/go", "test", {f.path},
            {}};
    }
    void execute(const PlanItem& item, const std::stop_token& stop,
                 std::chrono::milliseconds timeout) override {
        require(!stop.stop_requested() && timeout == 234ms);
        require(std::holds_alternative<ClearGoBuildCache>(item.operation));
        ++executed;
    }
    Bytes available(const Finding&) override { return (1 + executed) * GiB; }
    Verification verify(const Finding&, std::chrono::milliseconds timeout) override {
        require(timeout == 234ms);
        ++verified;
        return {complete, complete ? "" : "data remains"};
    }
};

void test_settings_and_monitor() {
    FakeResources resources;
    MemoryStore store;
    store.settings.pins.insert("/existing");
    char name[] = "devsweep", scan[] = "scan", root[] = "/", flag[] = "--target-gib", target[] = "7";
    char* argv[] = {name, scan, root, flag, target};
    auto opts = options(5, argv, resources, store);
    require(opts.request.settings.pins.contains("/existing"));
    require(store.settings.targets.at(17) == 7 * GiB);
    MonitoringService monitoring(resources, store);
    Session session({resources, resources, monitoring, store, store, store});
    std::stop_source stop;
    session.monitor({opts.request.roots}, stop.get_token(), [&](const Event& e) {
        stop.request_stop();
        require(e.message == "Low space" && e.sample && e.sample->available == GiB);
    });
    require(store.sampled == 17 && !resources.executed);
}

void test_concurrent_monitor() {
    FakeResources resources;
    MemoryStore store;
    MonitoringService monitoring(resources, store);
    Session session({resources, resources, monitoring, store, store, store});
    std::promise<void> sampling;
    auto ready = sampling.get_future();
    std::promise<void> scanned;
    auto done = scanned.get_future();
    bool overlapped = false;
    std::jthread worker([&](const std::stop_token& stop) {
        session.monitor({{"/virtual"}}, stop, [&](const Event&) {
            sampling.set_value();
            overlapped = done.wait_for(5s) == std::future_status::ready;
        });
    });
    require(ready.wait_for(5s) == std::future_status::ready);
    ScanRequest req;
    req.roots = {"/virtual"};
    auto snap = session.scan(req);
    worker.request_stop();
    scanned.set_value();
    worker.join();
    require(overlapped && store.sampled == 17 && store.recorded == snap.generation);
    require(!resources.executed && store.receipts.empty());
}

void test_diagnostics() {
    std::ostringstream stream;
    Diagnostics diagnostics(stream, [] { return std::time_t{42}; });
    Snapshot snapshot;
    snapshot.providers["Cargo"] = "private/provider/path";
    {
        std::jthread a([&] {
            for (int n = 0; n < 100; ++n)
                diagnostics.scan(snapshot);
        });
        std::jthread b([&] {
            for (int n = 0; n < 100; ++n)
                diagnostics.event("monitor", 0, "sample");
        });
    }
    std::istringstream input(stream.str());
    size_t lines = 0;
    for (std::string line; std::getline(input, line);) {
        require(line.starts_with('{') && line.ends_with('}') && line.find('{', 1) == std::string::npos &&
                line.find("\"time\":42") != std::string::npos &&
                line.find("private") == std::string::npos);
        ++lines;
    }
    require(lines == 300);
}

void test_cleanup() {
    CleanupFixture fixture;
    FakeResources resources;
    MemoryStore store;
    std::chrono::steady_clock::time_point now{};
    MonitoringService monitoring(resources, store);
    Session session({resources, resources, monitoring, store, store, store}, [&] { return now; });
    auto preview = [&] {
        ScanRequest request;
        request.roots = {"/virtual"};
        request.timeout = 234ms;
        auto snap = session.scan(request);
        require(store.recorded == snap.generation);
        std::vector ids{snap.rows.at(0).id};
        return session.preview(snap.generation, ids, {}).revision;
    };
    auto apply = [&](PlanId id) { return session.apply(id, {id, true}).at(0); };

    auto id = preview();
    std::stop_source pre_cancelled;
    pre_cancelled.request_stop();
    std::vector ids{session.snapshot().rows.at(0).id};
    auto before = resources.prepared;
    try {
        session.preview(session.snapshot().generation, ids, {}, pre_cancelled.get_token());
        require(false);
    } catch (const std::runtime_error& e) {
        require(std::string_view(e.what()) == "Cancelled");
    }
    require(resources.prepared == before && !resources.executed);
    try {
        apply(id);
        require(false);
    } catch (const std::runtime_error& e) {
        require(std::string_view(e.what()).starts_with("Confirmation"));
    }
    id = preview();
    now += 5min;
    require(apply(id).reason == "Expired or changed scope");
    id = preview();
    store.settings.pins.insert("/virtual");
    require(apply(id).reason == "Settings or pins changed");
    store.settings.pins.clear();
    id = preview();
    resources.redirected = true;
    require(apply(id).state == "Rejected");
    resources.redirected = false;
    id = preview();
    std::stop_source cancelled;
    auto receipt = session.apply(id, {id, true}, cancelled.get_token(),
                                 [&](const Event&) { cancelled.request_stop(); });
    require(receipt.at(0).state == "Cancelled");
    store.refuse_start = true;
    require(apply(preview()).reason == "Journal offline");
    store.refuse_start = false;
    store.missing_receipt = true;
    require(apply(preview()).reason == "Missing cleanup receipt");
    require(!resources.executed && !resources.verified);

    store.missing_receipt = false;
    store.on_start = [&] { now += 5min; };
    require(apply(preview()).reason == "Expired or changed scope");
    store.on_start = [&] { store.settings.pins.insert("/virtual"); };
    require(apply(preview()).reason == "Settings or pins changed");
    store.settings.pins.clear();
    store.on_start = [&] { resources.redirected = true; };
    require(apply(preview()).state == "Rejected");
    resources.redirected = false;
    store.on_start = {};
    require(!resources.executed && !resources.verified);
    store.receipts.clear();
    id = preview();
    auto prepared = resources.prepared;
    now += 5min - 1ms;
    auto outcome = apply(id);
    require(outcome.state == "Completed" && outcome.space.before == GiB &&
            outcome.space.after == 2 * GiB);
    require(resources.prepared == prepared + 1 && resources.executed == 1 && resources.verified == 1);
    require(store.receipts == std::vector<std::string>{"Started", "Completed"});

    store.refuse_finish = true;
    auto failed = apply(preview());
    require(failed.state == "Partial" && failed.reason.find("journal unavailable") != std::string::npos);
    store.refuse_finish = false;
    resources.complete = false;
    require(apply(preview()).state == "Partial");
    require(store.receipts.back() == "Partial" && resources.verified == 3);
}
} // namespace

int main() {
    try {
        test_settings_and_monitor();
        test_concurrent_monitor();
        test_diagnostics();
        test_cleanup();
        std::cout << "Injected settings, monitoring, expiry, journal and verification passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
