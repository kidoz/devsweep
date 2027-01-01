#include "application.hpp"
#include "changes.hpp"
#ifdef TEST_SQLITE
#include <sqlite3.h>
#endif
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
    // Fail the write transaction if a second complete walk rewrites identical keys.
    {
        sqlite3* db{};
        require(sqlite3_open((fixture.home / ".devsweep/history.db").c_str(), &db) == SQLITE_OK);
        auto sql = [&](const std::string& command) {
            require(sqlite3_exec(db, command.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK);
        };
        for (auto table : {"directory_hints", "node_cache"})
            for (auto op : {"INSERT", "UPDATE", "DELETE"})
                sql(std::string("CREATE TRIGGER audit_") + table + op + " AFTER " + op + " ON " + table +
                    " BEGIN SELECT RAISE(ABORT,'unchanged key'); END");
        sql("CREATE TRIGGER audit_attempt BEFORE INSERT ON directory_hints "
            "BEGIN SELECT RAISE(ABORT,'unchanged hint attempted'); END");
        Application repeat;
        auto same = repeat.session().scan_shared(req);
        require(!same->errors && !same->providers.contains("History"));
        for (auto table : {"directory_hints", "node_cache"})
            for (auto op : {"INSERT", "UPDATE", "DELETE"})
                sql(std::string("DROP TRIGGER audit_") + table + op);
        sql("DROP TRIGGER audit_attempt");
        require(sqlite3_close(db) == SQLITE_OK);
    }
#ifdef __linux__
    {
        auto source = fixture.home / "small";
        auto leaf = source / "node_modules";
        fs::create_directories(leaf);
        for (int i = 0; i < 8; ++i)
            std::ofstream(leaf / std::to_string(i)) << "x";
        auto scan = req;
        scan.roots = {source};
        Application seed;
        require(seed.session().scan_shared(scan)->entries == 9);
        Application restart;
        auto listed = restart.session().scan_shared(scan);
        require(listed->stats.source_files == 8 && listed->rows.empty() && listed->entries == 9);
        std::ofstream(source / "package.json") << "{}";
        Application changed;
        auto output = changed.session().scan_shared(scan);
        require(!output->stats.source_files && output->rows.size() == 1 &&
                output->rows.front().logical == 8 && output->entries == 10);
    }
#endif
    // Source-only roots have no preview rows. Reopen with an empty
    // session and validate an indexed leaf against its current listing.
    {
        auto source = fixture.home / "source";
        auto leaf = source / "node_modules";
        fs::create_directories(leaf);
        for (int i = 0; i < 80; ++i)
            std::ofstream(leaf / std::to_string(i)) << "x";
        auto scan = req;
        scan.roots = {source};
        Application seed;
        auto initial = seed.session().scan_shared(scan);
        require(initial->rows.empty() && initial->entries == 81 && !initial->stats.source_files);
        std::ofstream(leaf / "new") << "ab";
        bool shown = false;
        Application reopened;
        auto listed = reopened.session().scan_shared(scan, {}, [&](const Event& e) {
            if (e.cached) shown = true;
        });
        require(!shown && !listed->errors && listed->rows.empty() && listed->entries == 82);
        require(listed->stats.directory_hints == 1 && listed->stats.source_files == 81);
        // Same inode, new parent marker. All file sizes must now be measured.
        std::ofstream(source / "package.json") << "{}";
        Application promoted;
        auto output = promoted.session().scan_shared(scan);
        require(!output->stats.source_files && output->rows.size() == 1 &&
                output->rows.front().logical == 82 && output->entries == 83);
        fs::remove(source / "package.json");
        fs::create_symlink("new", leaf / "link");
        Application links;
        auto symlink = links.session().scan_shared(scan);
        require(!symlink->stats.source_files && symlink->links_skipped == 1 && symlink->entries == 83 &&
                symlink->rows.empty());
        fs::remove(leaf / "link");
        fs::create_directories(leaf / "node_modules");
        std::ofstream(leaf / "package.json") << "{}";
        std::ofstream(leaf / "node_modules/payload") << "nested";
        Application nested;
        auto child = nested.session().scan_shared(scan);
        require(!child->errors && child->rows.size() == 1 && child->rows.front().logical == 6 &&
                child->entries == 85);
    }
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
#if defined(TEST_SQLITE) && defined(__APPLE__)
    {
        // Model a large dirty leaf without creating a quarter million files.
        auto project = fixture.home / "restart";
        auto modules = project / "node_modules";
        fs::create_directories(modules / "dirty");
        fs::create_directory(modules / "clean");
        std::ofstream(project / "package.json") << "{}";
        for (int i = 0; i < 64; ++i)
            std::ofstream(modules / "clean" / std::to_string(i)) << "data";
        auto startup = req;
        startup.roots = {project};
        Application seed;
        auto original = seed.session().scan(startup);
        auto& summary = original.summaries.at(project);
        auto index = std::make_shared<DirectoryIndex>(*summary.index);
        auto& dirty = index->at("node_modules/dirty");
        dirty.entries = dirty.recorded = dirty.regular_files = restart_min_entries;
        summary.index = index;
        original.restart = {"same", 123, {}};
        history.record_snapshot(original);
        std::ofstream(modules / "dirty/new") << "offline edit";
        EventJournal events{[](const DirectoryId&) { return RestartIndex{"same", 456, {}}; },
                            [](const fs::path& path, const fs::path&, const RestartIndex& saved,
                               const std::stop_token&) {
                                require(saved.cursor == 123 && saved.leaves.size() == 2);
                                return RootChanges{false, {path / "node_modules/dirty/new"}};
                            }};
        Application reopened;
        auto resumed = reopened.session().scan_shared(startup, {}, {}, {}, &events);
        require(!resumed->errors && resumed->stats.reused_entries == 64);
        auto full = reopened.session().scan_shared(startup, {}, {}, {}, &events);
        require(!full->stats.reused_entries && full->entries == resumed->entries);
        require(resumed->rows.size() == 1 && !resumed->rows.front().action &&
                resumed->rows.front().fingerprint == full->rows.at(0).fingerprint &&
                resumed->rows.front().logical == full->rows.at(0).logical);
        history.record_snapshot(original);
        events.capture = [](const DirectoryId&) { return RestartIndex{"other", 456, {}}; };
        Application changed;
        require(!changed.session().scan_shared(startup, {}, {}, {}, &events)->stats.reused_entries);
    }
#endif
    fs::remove(root / "site/package.json");
    // A replacement at the same relative path must not inherit a read hint.
    fs::rename(root / "app-ext/node_modules/lib", fixture.home / "removed");
    fs::create_directory(root / "app-ext/node_modules/lib");
    std::ofstream(root / "app/node_modules/lib/data") << "changed while closed";
    std::ofstream(root / "app-ext/package.json") << R"({"workspaces":[]})";
    // Cancel at the moment the historical preview is displayed. The preview
    // must not become the session inventory or authorize a cleanup.
#ifdef TEST_SQLITE
    {
        Application interrupted;
        auto& pending = interrupted.session();
        std::stop_source cancel;
        std::shared_ptr<const Snapshot> shown;
        auto result = pending.scan_shared(req, cancel.get_token(), [&](const Event& e) {
            if (e.cached) {
                shown = e.cached;
                cancel.request_stop();
            }
        });
        require(shown && shown->rows.size() == 3 && !shown->generation);
        require(result->interrupted && !pending.snapshot().generation);
        bool rejected = false;
        try {
            pending.preview(shown->generation, std::span(&shown->rows.front().id, 1), {});
        } catch (const std::runtime_error&) {
            rejected = true;
        }
        require(rejected);
    }
#endif
    std::shared_ptr<const Snapshot> preview;
    auto fresh = session.scan_shared(req, {}, [&](const Event& e) {
        if (e.cached) preview = e.cached;
    });
    require(!fresh->errors && fresh->rows.size() == 2 && !fresh->reused_directories);
#ifdef TEST_SQLITE
    require(preview && preview->rows.size() == 3 && !preview->generation && fresh->generation);
    require(fresh->stats.directory_hints == 1 && !fresh->stats.reused_entries);
    require(fresh->stats.manifest_hits == 1 && cached->node_evidence.size() == 3);
    {
        sqlite3* db{};
        require(sqlite3_open((fixture.home / ".devsweep/history.db").c_str(), &db) == SQLITE_OK);
        sqlite3_stmt* query{};
        require(sqlite3_prepare_v2(db, "SELECT count(*) FROM node_cache WHERE path=?", -1, &query,
                                   nullptr) == SQLITE_OK);
        for (auto name : {"site", "app"}) {
            auto path = root / name / "node_modules";
            require(sqlite3_bind_text(query, 1, path.c_str(), -1, SQLITE_STATIC) == SQLITE_OK);
            require(sqlite3_step(query) == SQLITE_ROW);
            require(sqlite3_column_int(query, 0) == (std::string_view(name) == "app" ? 1 : 0));
            require(sqlite3_reset(query) == SQLITE_OK);
            require(sqlite3_clear_bindings(query) == SQLITE_OK);
        }
        sqlite3_finalize(query);
        require(sqlite3_close(db) == SQLITE_OK);
    }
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
    // A changed persistent option must also invalidate unchanged siblings.
    req.settings.saved_plugins["site"] = {rule, {{"score", 87}}};
    compare(file, false);
    require(session.snapshot().plugins.at("site").totals.matches == 1);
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
