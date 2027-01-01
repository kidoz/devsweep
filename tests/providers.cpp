#include "discovery.hpp"
#include "registry.hpp"
#ifdef __linux__
#include "directory_reader.hpp"
#endif
#include <iostream>
#include <source_location>
#include <stdexcept>

namespace {
using namespace devsweep;
using namespace std::chrono_literals;

void require(bool ok, std::source_location loc = std::source_location::current()) {
    if (!ok) throw std::runtime_error("Provider check failed at line " + std::to_string(loc.line()));
}
template <class F> void reject(F attempt) {
    try {
        attempt();
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error("Expected provider rejection");
}

#ifdef __linux__
// Exercise all worker counts even on hosts where cached stats stay below the
// scheduling threshold. A failed lookup must still reach serial fallback.
void exercise_metadata() {
    require(pressured("some avg10=20.00 avg60=4.00", 20));
    require(!pressured("some avg10=9.99 avg60=4.00", 10));
    require(!pressured("full avg10=21.00 avg60=4.00", 20));
    require(!pressured("some avg10=bad", 10));
    MetadataBatch batch;
    std::stop_source cancel;
    batch.open(AT_FDCWD, cancel.get_token());
    for (unsigned workers : {2U, 4U, 3U, 2U, 1U, 4U, 0U}) {
        size_t count = 0;
        for (size_t i = 0; i < 512; ++i)
            require(batch.append(i % 2 ? "." : ""));
        require(batch.full());
        if (!workers) cancel.request_stop();
        auto visit = [&](const char* name, const struct stat* st) {
            if (count % 2)
                require(name[0] == '.' && (workers == 1 ? !st : st && S_ISDIR(st->st_mode)));
            else
                require(!name[0] && !st);
            ++count;
        };
        batch.flush(visit, workers ? workers : 4);
        require(count == (workers ? 512 : 0));
    }
}
#endif

struct VirtualFiles final : Filesystem {
    const fs::path cache = "/virtual/cache/go-build";
    bool linked{}, changed{}, unavailable{};
    std::vector<fs::path> user_rules() const override { return {"/virtual/rules"}; }
    fs::path home() const override { return "/virtual"; }
    fs::path canonical(const fs::path& path) const override { return path; }
    fs::file_status status(const fs::path& path, bool follow) const override {
        if (path != cache) return fs::file_status(fs::file_type::not_found);
        return fs::file_status(linked && !follow ? fs::file_type::symlink : fs::file_type::directory);
    }
    DirectoryId identify(const fs::path& root, const fs::path& path) const override {
        return {root, path.lexically_relative(root), 7, 42, 42};
    }
    VolumeId sampled_volume = 7;
    Volume sample(const fs::path& path, const Settings&) const override {
        return {sampled_volume, path, GiB, 100 * GiB, 50 * GiB};
    }
    Inventory scan(const fs::path&, const std::stop_token&, const WalkControl&,
                   const std::set<fs::path>& excluded, RuleSet* rules) const override {
        if (rules) require(rules->detect("dir", {}, {}).label == "Fake");
        if (unavailable) throw std::runtime_error("No access");
        Inventory result;
        result.entries = excluded.contains(cache) ? 1 : 0;
        return result;
    }
    Finding measure(const fs::path& path, const std::stop_token&, const WalkControl&,
                    bool go) const override {
        require(path == cache && go);
        Finding f;
        f.path = path;
        f.allocated = f.recovery = changed ? 0 : 4096;
        return f;
    }
    std::string installation(const fs::path&) const override { return "fixture"; }
    std::string socket_identity(const fs::path&) const override {
        throw std::logic_error("Unexpected Docker query");
    }
    std::string read_regular(const fs::path& path, size_t limit) const override {
        if (path == "/virtual/rules" && limit == 65536) return "fixture";
        throw std::logic_error("Unexpected file read");
    }
    void check_cargo_locks(const fs::path&) const override {
        throw std::logic_error("Unexpected Cargo check");
    }
    void visit_tree(const fs::path&, const VisitEntry&) const override {
        throw std::logic_error("Unexpected Cargo walk");
    }
    void temporary(Snapshot&, const std::stop_token&) const override {
        throw std::logic_error("Unexpected temp query");
    }
};

struct VirtualRunner final : ProcessRunner {
    mutable int calls{}, actions{};
    bool slow{};
    fs::path executable(const std::string& name) const override {
        if (name != "go") throw std::runtime_error("Unavailable");
        return "/virtual/bin/go";
    }
    std::string run(Command cmd, const std::stop_token& stop,
                    std::chrono::milliseconds timeout) const override {
        ++calls;
        require(!stop.stop_requested() && timeout == 250ms && cmd.tool == "/virtual/bin/go" &&
                cmd.cwd == "/");
        if (slow) throw Timeout("Go timed out");
        if (cmd.args == Args{"env", "-json", "GOCACHE", "GOMODCACHE"})
            return R"({"GOCACHE":"/virtual/cache/go-build","GOMODCACHE":"/virtual/empty"})";
        if (cmd.args == Args{"version"}) return "go test";
        if (cmd.args == Args{"clean", "-cache"}) {
            ++actions;
            return {};
        }
        throw std::logic_error("Unexpected invocation");
    }
};

struct FakeRules final : InventoryRules {
    Detection detect(std::string_view, RuleMarkers, RuleMarkers) override { return {"Fake", {}}; }
};
void exercise_rules() {
    VirtualFiles files;
    VirtualRunner runner;
    ProviderRegistry registry(files, runner);
    int calls{};
    LocalInventory inventory(registry,
                             [&](std::string_view source, const std::stop_token& token, unsigned kib) {
                                 require(kib == 1024);
                                 require(source == "fixture" && !token.stop_requested());
                                 ++calls;
                                 return std::make_unique<FakeRules>();
                             });
    ScanRequest req;
    req.roots = {"/virtual/project"};
    req.rules = {"/virtual/rules"};
    auto snap = inventory.discover(req, 1, {}, {});
    require(calls == 1 && snap.errors == 0 && runner.calls == 0);
    const RuleService& service = inventory;
    require(service.rules_enabled() && service.user_rules() == req.rules);
    require(service.validate_rules(req.rules, {}).valid() && calls == 2 && runner.calls == 0);
    std::stop_source cancelled;
    cancelled.request_stop();
    reject([&] { service.validate_rules(req.rules, cancelled.get_token()); });
    require(calls == 2);
    if (auto create = lua_rules()) {
        std::stop_source stop;
        auto rules =
            create("return {markers={}, detect=function() return 'Site' end}", stop.get_token(), 1024);
        stop.request_stop();
        reject([&] { rules->detect("dir", {}, {}); });
    }
}
void exercise_providers() {
    VirtualFiles files;
    VirtualRunner runner;
    ProviderRegistry registry(files, runner);
    LocalInventory inventory(registry);
    LocalCleanup cleanup(registry);
    ScanRequest req;
    req.roots = {"/virtual/project"};
    req.timeout = 250ms;
    auto scan = [&] { return inventory.discover(req, 1, {}, {}); };
    require(scan().rows.empty() && runner.calls == 0);
    req.caches = true;
    auto snap = scan();
    require(snap.entries == 1 && snap.rows.size() == 1 && snap.providers.at("Go") == "Available");
    const auto& finding = snap.rows.front();
    auto item = cleanup.prepare(finding, req, {}, {});
    require(cleanup.available(finding) == GiB);
    files.sampled_volume = 8;
    reject([&] { cleanup.available(finding); });
    files.sampled_volume = 7;
    auto altered = item;
    altered.operation = ClearGoModuleCache{};
    reject([&] { cleanup.execute(altered, {}, req.timeout); });
    auto protected_row = finding;
    protected_row.action.reset();
    reject([&] { cleanup.prepare(protected_row, req, {}, {}); });
    std::stop_source cancelled;
    cancelled.request_stop();
    reject([&] { cleanup.execute(item, cancelled.get_token(), req.timeout); });
    require(runner.actions == 0);
    cleanup.execute(item, {}, req.timeout);
    require(runner.actions == 1 && !cleanup.verify(finding, req.timeout).complete);
    files.changed = true;
    require(cleanup.verify(finding, req.timeout).complete);
    reject([&] { cleanup.prepare(finding, req, {}, {}); });
    files.linked = true;
    require(scan().rows.empty());
    runner.slow = true;
    require(scan().interrupted);
    req.caches = false;
    files.unavailable = true;
    require(scan().errors == 1 && runner.actions == 1);
}
} // namespace
int main() try {
#ifdef __linux__
    exercise_metadata();
#endif
    exercise_rules();
    exercise_providers();
    std::cout << "In-memory registry, isolation, scope, cancellation and timeout checks passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
