#include "options.hpp"
#include "resources.hpp"
#include "session.hpp"
#include "state.hpp"
#include <iostream>
#include <source_location>
#include <stdexcept>

namespace {
using namespace devsweep;
using namespace std::chrono_literals;

void require(bool ok, std::source_location loc = std::source_location::current()) {
    if (!ok) throw std::runtime_error("Dependency check failed at line " + std::to_string(loc.line()));
}

struct MemoryStore final : StateStore {
    Settings settings;
    std::vector<std::string> receipts;
    SnapshotId recorded{};
    VolumeId sampled{};
    bool refuse_start{};
    bool missing_receipt{};

    Settings load_settings() override { return settings; }
    void save_settings(const Settings& value) override { settings = value; }
    std::string history() override { return "Test history"; }
    void record_snapshot(const Snapshot& snapshot) override { recorded = snapshot.generation; }
    void record_volume(const Volume& volume) override { sampled = volume.id; }
    std::int64_t journal(const Finding&, const Outcome& out, std::int64_t started) override {
        if (refuse_start && out.state == "Started") throw std::runtime_error("Journal offline");
        if (missing_receipt && out.state == "Started") return 0;
        if (started) require(started == 42 && !receipts.empty() && receipts.back() == "Started");
        receipts.push_back(out.state);
        return 42;
    }
};

struct FakeResources final : Resources {
    int prepared{}, executed{}, verified{};
    bool complete = true;

    Volume volume(const fs::path& path) override { return {17, path, GiB, 100 * GiB, 50 * GiB}; }
    Snapshot discover(ScanRequest& req, SnapshotId id, std::stop_token, const EventSink&) override {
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
    PlanItem prepare(const Finding& f, const ScanRequest&, std::stop_token, Policy) override {
        ++prepared;
        if (!f.action) throw std::runtime_error("Missing test operation");
        return {f, *f.action, "/virtual/go", "test", {f.path}, {}};
    }
    void execute(const PlanItem& item, std::stop_token stop,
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
    Session session(resources, store);
    std::stop_source stop;
    session.monitor({opts.request.roots}, stop.get_token(), [&](const Event& e) {
        stop.request_stop();
        require(e.message == "Low space" && e.sample && e.sample->available == GiB);
    });
    require(store.sampled == 17 && !resources.executed);
}

void test_cleanup() {
    FakeResources resources;
    MemoryStore store;
    std::chrono::steady_clock::time_point now{};
    Session session(resources, store, [&] { return now; });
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
    now += 5min;
    require(apply(id).reason == "Expired or changed scope");
    id = preview();
    store.settings.pins.insert("/virtual");
    require(apply(id).reason == "Settings or pins changed");
    store.settings.pins.clear();
    store.refuse_start = true;
    require(apply(preview()).reason == "Journal offline");
    store.refuse_start = false;
    store.missing_receipt = true;
    require(apply(preview()).reason == "Missing cleanup receipt");
    require(!resources.executed && !resources.verified);

    store.missing_receipt = false;
    store.receipts.clear();
    id = preview();
    auto prepared = resources.prepared;
    now += 5min - 1ms;
    auto outcome = apply(id);
    require(outcome.state == "Completed" && outcome.before == GiB && outcome.after == 2 * GiB);
    require(resources.prepared == prepared + 1 && resources.executed == 1 && resources.verified == 1);
    require(store.receipts == std::vector<std::string>{"Started", "Completed"});

    resources.complete = false;
    require(apply(preview()).state == "Partial");
    require(store.receipts.back() == "Partial" && resources.verified == 2);
}
} // namespace

int main() {
    try {
        test_settings_and_monitor();
        test_cleanup();
        std::cout << "Injected settings, monitoring, expiry, journal and verification passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
