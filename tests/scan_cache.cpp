#include "application.hpp"
#include <fstream>
#include <iostream>
#include <source_location>
#include <unistd.h>
#ifdef __linux__
#include <sys/resource.h>
#endif
using namespace devsweep;

namespace {
void require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) throw std::runtime_error("Scan cache check failed at " + std::to_string(where.line()));
}
struct Fixture {
    fs::path home;
    ~Fixture() { fs::remove_all(home); }
};
} // namespace
int main() try {
    char path[] = "/tmp/devsweep-cache-XXXXXX";
    require(mkdtemp(path));
    Fixture fixture{fs::canonical(path)};
    setenv("HOME", path, 1);
    auto root = fixture.home / "projects";
    ScanRequest req;
    req.roots = {root};
    req.limits.cache_dirs = 128;
    for (auto name : {"app", "app-ext", "site"}) {
        auto dir = root / name;
        fs::create_directories(dir / "node_modules/lib");
        std::ofstream(dir / "package.json") << "{}";
        std::ofstream(dir / "node_modules/lib/data") << "one";
    }
#ifdef __APPLE__
    constexpr int files = 24;
#else
    constexpr int files = 80;
#endif
    for (auto name : {"app", "app-ext"})
        for (int i = 0; i < files; ++i)
            std::ofstream(root / name / "node_modules/lib" / std::to_string(i)) << "data";
    {
        Application initial;
        require(initial.session().scan_shared(req)->rows.size() == 3);
    }
    Application app;
    auto& history = app.history();
    auto& session = app.session();
    auto cached = history.cached_inventory(req, {});
#ifdef TEST_SQLITE
    require(cached && cached->rows.size() == 3 && !cached->generation);
    for (const auto& row : cached->rows)
        require(row.partial && !row.action && row.kind == "Node" && !eligible(row, {}));
    require(!session.snapshot().generation);
    require(cached->wide_directories.size() == 2 &&
            cached->wide_directories.contains("app/node_modules/lib"));
    auto different = req;
    different.limits.cache_dirs = 2;
    require(!history.cached_inventory(different, {}));
    different = req;
    different.caches = true;
    require(!history.cached_inventory(different, {}));
    std::stop_source cancelled;
    cancelled.request_stop();
    require(!history.cached_inventory(req, cancelled.get_token()));
    fs::rename(root, fixture.home / "previous");
    fs::create_directory(root);
    require(!history.cached_inventory(req, {}));
    fs::remove(root);
    fs::rename(fixture.home / "previous", root);
#else
    require(!cached);
#endif
    fs::remove(root / "site/package.json");
    // A replacement at the same relative path must not inherit a read hint.
    fs::rename(root / "app-ext/node_modules/lib", fixture.home / "removed");
    fs::create_directory(root / "app-ext/node_modules/lib");
    std::ofstream(root / "app/node_modules/lib/data") << "changed while closed";
    std::ofstream(root / "app-ext/package.json") << R"({"workspaces":[]})";
    auto fresh = session.scan_shared(req);
    require(!fresh->errors && fresh->rows.size() == 2 && !fresh->reused_directories);
#ifdef TEST_SQLITE
    require(fresh->stats.directory_hints == 1 && !fresh->stats.reused_entries);
    require(fresh->stats.manifest_hits == 1 && cached->node_evidence.size() == 3);
#endif
    require(fresh->stats.scan_ms > 0 && fresh->stats.peak_rss > 0);
    auto reference_req = req;
    reference_req.limits.cache_dirs = 0;
    reference_req.limits.background = true;
    Application normal;
#ifdef __linux__
    int priority = getpriority(PRIO_PROCESS, 0);
#endif
    auto reference_scan = normal.session().scan_shared(reference_req);
#ifdef __linux__
    require(getpriority(PRIO_PROCESS, 0) == priority);
#endif
    require(reference_scan->stats.background);
    require(!reference_scan->errors && !reference_scan->stats.manifest_hits &&
            reference_scan->entries == fresh->entries &&
            reference_scan->rows.size() == fresh->rows.size());
    for (size_t i = 0; i < fresh->rows.size(); ++i) {
        const auto& x = fresh->rows[i];
        const auto& y = reference_scan->rows[i];
        require(x.id == y.id && x.logical == y.logical && x.allocated == y.allocated &&
                x.evidence == y.evidence && x.fingerprint == y.fingerprint);
    }
    const auto& index = *fresh->summaries.at(root).index;
    require(index.contains("app/node_modules/lib"));
#ifdef TEST_SQLITE
    // A warm connection must still enforce the state directory's permissions.
    auto state = fixture.home / ".devsweep";
    fs::permissions(state, fs::perms::group_read, fs::perm_options::add);
    auto blocked = session.scan_shared(req);
    require(blocked->providers.contains("History"));
    fs::permissions(state, fs::perms::owner_all);
#endif
    auto other = session.scan_shared(req, {}, {}, {root / "site/file"});
#ifdef TEST_SQLITE
    require(!other->providers.contains("History"));
#endif
    require(other->stats.reused_entries > 0 && other->stats.reused_entries < other->entries);
    require(other->summaries.at(root).index->contains("app/node_modules/lib"));
#ifdef TEST_LUA
    auto rule = fixture.home / "site.lua";
    req.rules = {rule};
    req.profile_plugins = true;
    auto write_rule = [&](std::string_view value) {
        std::ofstream(rule) << R"(return {api_version=2,id="site",name="Site",version="1.0.0",
            markers={"marker"},parameters={score=40},incremental=)"
                            << value << R"(,
            detect=function(d,p) if d.name=="generated" and d.parent_files.marker then
                return {label="Generated",classification="Output",score=p.score} end end,
            report=function(t) return {summary=t.matches.." outputs"} end})";
    };
    write_rule("true");
    for (auto name : {"app", "site"}) {
        auto dir = root / name;
        fs::create_directories(dir / "generated");
        std::ofstream(dir / "marker") << "marker";
        std::ofstream(dir / "generated/output") << "test";
    }
    auto base = session.scan_shared(req);
    require(!base->errors && base->plugins.at("site").totals.matches == 2);
    require(base->stats.rule_hits > 0);
    auto file = root / "app/generated/output";
    std::ofstream(file) << "a longer result";
    auto compare = [&](const fs::path& dirty, bool reuse) {
        auto result = session.scan_shared(req, {}, {}, {dirty});
        Application reference;
        auto full = reference.session().scan_shared(req);
        require(!result->errors && !full->errors && bool(result->reused_directories) == reuse);
        require(result->entries == full->entries && result->rows.size() == full->rows.size());
        for (size_t i = 0; i < result->rows.size(); ++i) {
            const auto& x = result->rows[i];
            const auto& y = full->rows[i];
            require(x.id == y.id && x.plugin == y.plugin && x.logical == y.logical &&
                    x.allocated == y.allocated && x.fingerprint == y.fingerprint &&
                    x.evidence == y.evidence);
        }
        const auto& x = result->plugins.at("site");
        const auto& y = full->plugins.at("site");
        require(x.totals.matches == y.totals.matches && x.totals.logical == y.totals.logical &&
                x.advice.summary == y.advice.summary &&
                (reuse ? x.calls < y.calls : x.calls == y.calls));
    };
    compare(file, true);
    require(session.snapshot().stats.rule_hits > 0 && session.snapshot().stats.lazy_rules == 1);
    require(session.snapshot().plugins.at("site").calls == 0);
    fs::remove(root / "app/marker");
    compare(root / "app/marker", true);
    require(session.snapshot().plugins.at("site").calls > 0);
    req.plugin_options["site"]["score"] = "99";
    compare(file, false);
    std::ofstream(rule, std::ios::app) << "\n-- source revision";
    compare(file, false);
    write_rule("false");
    compare(file, false);
    compare(file, false);
    require(session.snapshot().summaries.empty() && session.snapshot().indexed_rules.empty());
    write_rule("1");
    require(session.scan_shared(req)->errors > 0);
    req.plugin_options.clear();
    std::ofstream(rule) << R"(return {incremental=true,markers={},detect=function(d)
        if d.name=="generated" then return "Generated" end end})";
    require(!session.scan_shared(req)->errors);
    require(session.scan_shared(req, {}, {}, {file})->reused_directories > 0);
#endif
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
