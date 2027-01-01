#include "store.hpp"
#include "rules.hpp"
#include <algorithm>
#include <charconv>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <memory>
#include <sstream>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef HAVE_SQLITE
#include <sqlite3.h>
#ifdef __APPLE__
#include <sys/mount.h>
#else
#include <linux/magic.h>
#include <sys/vfs.h>
#endif
#endif

namespace devsweep {
fs::path state_dir() {
    auto home = getenv("HOME");
    if (!home || !fs::path(home).is_absolute()) throw std::runtime_error("Missing home directory");
    return fs::canonical(home) / ".devsweep";
}
namespace {
void private_dir() {
    auto dir = state_dir();
    if (mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST)
        throw std::runtime_error("Cannot create settings directory");
    struct stat s{};
    if (lstat(dir.c_str(), &s) || !S_ISDIR(s.st_mode) || s.st_uid != geteuid() || (s.st_mode & 0077U))
        throw std::runtime_error("Expected private ~/.devsweep directory");
}
struct Descriptor {
    int fd;
    ~Descriptor() {
        if (fd >= 0) close(fd);
    }
};
Bytes read_number(std::istream& in) {
    std::string text;
    if (!(in >> text)) throw std::runtime_error("Missing setting value");
    Bytes number{};
    auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
    if (error != std::errc{} || end != text.data() + text.size())
        throw std::runtime_error("Invalid setting value");
    return number;
}
void validate(const Settings& settings) {
    if (!Settings::valid_interval(settings.monitor_interval))
        throw std::runtime_error("Invalid monitor interval");
    for (const auto& [_, bytes] : settings.targets)
        if (bytes > Settings::max_target_gib * GiB) throw std::runtime_error("Invalid target");
    for (const auto& name : settings.disabled_rules)
        if (name != name.filename() || name.extension() != ".lua" || name.native().starts_with('.') ||
            name.native().find('\0') != std::string::npos)
            throw std::runtime_error("Invalid disabled plugin filename");
    if (settings.saved_plugins.size() > max_rule_files)
        throw std::runtime_error("Too many saved plugins");
    for (const auto& [id, saved] : settings.saved_plugins) {
        if (!valid_plugin_key(id) || !saved.file.is_absolute() ||
            saved.file.native().find('\0') != std::string::npos || saved.values.empty() ||
            saved.values.size() > max_plugin_parameters)
            throw std::runtime_error("Invalid plugin settings");
        for (const auto& [key, value] : saved.values)
            if (!valid_plugin_key(key) || !valid_plugin_text(parameter_text(value)))
                throw std::runtime_error("Invalid plugin setting");
    }
    for (const auto& pin : settings.pins)
        if (!pin.is_absolute() || pin.native().find('\0') != std::string::npos)
            throw std::runtime_error("Invalid pin");
}
} // namespace
Settings LocalStore::load_settings() {
    Settings settings;
    auto path = state_dir() / "settings";
    if (!fs::exists(fs::symlink_status(path))) return settings;
    private_dir();
    Descriptor input{open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)};
    struct stat st{};
    if (input.fd < 0 || fstat(input.fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid())
        throw std::runtime_error("Expected regular settings file");
    std::string data;
    char buffer[4096];
    for (;;) {
        auto n = read(input.fd, buffer, sizeof(buffer));
        if (!n) break;
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) throw std::runtime_error("Cannot read settings");
        data.append(buffer, static_cast<size_t>(n));
    }
    std::istringstream in(std::move(data));
    std::string key;
    if (!(in >> key)) throw std::runtime_error("Missing settings version");
    bool configured = key == "devsweep-4";
    bool plugins = configured || key == "devsweep-3";
    if (plugins || key == "devsweep-2") {
        if (!(in >> key) || key != "monitor-seconds")
            throw std::runtime_error("Missing monitor interval");
        auto seconds = read_number(in);
        if (seconds > 86400) throw std::runtime_error("Invalid monitor interval");
        settings.monitor_interval = std::chrono::seconds(seconds);
    } else if (key != "devsweep-1")
        throw std::runtime_error("Unsupported settings version");
    while (in >> key) {
        if (configured && key == "plugin-option") {
            std::string id, file, name, type, text;
            if (!(in >> id >> std::quoted(file) >> name >> type >> std::quoted(text)))
                throw std::runtime_error("Invalid saved plugin option");
            auto& saved = settings.saved_plugins[id];
            if ((!saved.values.empty() && saved.file != file) ||
                !saved.values.emplace(name, parse_parameter(type, text)).second)
                throw std::runtime_error("Duplicate or conflicting plugin setting");
            saved.file = file;
        } else if (plugins && key == "disabled-rule") {
            std::string name;
            if (!(in >> std::quoted(name)) || !settings.disabled_rules.insert(name).second)
                throw std::runtime_error("Invalid disabled plugin");
        } else if (key == "pin") {
            std::string pin;
            if (!(in >> std::quoted(pin))) throw std::runtime_error("Invalid pin");
            settings.pins.insert(pin);
        } else if (key == "target") {
            auto id = read_number(in);
            if (!settings.targets.emplace(id, read_number(in)).second)
                throw std::runtime_error("Duplicate target");
        } else
            throw std::runtime_error("Unknown setting");
    }
    validate(settings);
    return settings;
}
void LocalStore::save_settings(SettingsChange change) {
    const auto& settings = change.next;
    validate(settings);
    private_dir();
    auto dir = state_dir();
    Descriptor lock{open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
    if (lock.fd < 0 || flock(lock.fd, LOCK_EX)) throw std::runtime_error("Cannot lock settings");
    if (load_settings() != change.previous)
        throw std::runtime_error("Settings changed. Reopen before editing.");
    std::ostringstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out << (!settings.saved_plugins.empty()   ? "devsweep-4"
            : settings.disabled_rules.empty() ? "devsweep-2"
                                              : "devsweep-3")
        << "\nmonitor-seconds " << settings.monitor_interval.count() << '\n';
    for (const auto& [id, saved] : settings.saved_plugins)
        for (const auto& [key, value] : saved.values)
            out << "plugin-option " << id << " " << std::quoted(saved.file.string()) << " " << key << " "
                << parameter_type(value) << " " << std::quoted(parameter_text(value)) << "\n";
    for (const auto& file : settings.disabled_rules)
        out << "disabled-rule " << std::quoted(file.string()) << "\n";
    for (auto& path : settings.pins)
        out << "pin " << std::quoted(path.string()) << "\n";
    for (auto& [id, target] : settings.targets)
        out << "target " << id << " " << target << "\n";
    auto data = out.str();
    auto temp = (dir / "settings.XXXXXX").string();
    Descriptor file{mkstemp(temp.data())};
    if (file.fd < 0) throw std::runtime_error("Cannot create settings file");
    try {
        size_t offset = 0;
        while (offset < data.size()) {
            auto n = write(file.fd, data.data() + offset, data.size() - offset);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) throw std::runtime_error("Cannot write settings");
            offset += static_cast<size_t>(n);
        }
        if (fsync(file.fd)) throw std::runtime_error("Cannot sync settings");
        fs::rename(temp, dir / "settings");
    } catch (...) {
        unlink(temp.c_str());
        throw;
    }
}
CleanupLock::CleanupLock() {
    auto path = "/tmp/devsweep-clean-" + std::to_string(geteuid()) + ".lock";
    fd = open(path.c_str(), O_NOFOLLOW | O_RDWR | O_CREAT | O_CLOEXEC | O_NONBLOCK, 0600);
    struct stat s{};
    if (fd < 0 || fstat(fd, &s) || !S_ISREG(s.st_mode) || s.st_uid != geteuid() || s.st_nlink != 1 ||
        flock(fd, LOCK_EX | LOCK_NB)) {
        if (fd >= 0) close(fd);
        throw std::runtime_error("Cleanup lock unavailable");
    }
}
CleanupLock::~CleanupLock() {
    close(fd);
}
#ifdef HAVE_SQLITE
namespace {
class Statement {
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement{nullptr, sqlite3_finalize};

  public:
    Statement(sqlite3* db, const char* sql) {
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db, sql, -1, &raw, nullptr) != SQLITE_OK)
            throw std::runtime_error("History unavailable");
        statement.reset(raw);
    }
    bool run(std::initializer_list<std::string> values) {
        // Release borrowed strings before the initializer list expires, also on failure.
        struct Clear {
            sqlite3_stmt* value;
            ~Clear() { sqlite3_clear_bindings(value); }
        } clear{statement.get()};
        int i = 0;
        for (const auto& v : values)
            if (sqlite3_bind_text(statement.get(), ++i, v.c_str(), -1, SQLITE_STATIC) != SQLITE_OK)
                throw std::runtime_error("History binding failed");
        int rc = sqlite3_step(statement.get());
        if (sqlite3_reset(statement.get()) != SQLITE_OK || (rc != SQLITE_DONE && rc != SQLITE_ROW))
            throw std::runtime_error("History write failed");
        return rc == SQLITE_ROW;
    }
};
// Shared-memory WAL files require local storage. Leave other mounts
// on their existing journal mode.
bool local_storage(const fs::path& dir) {
    struct statfs info{};
    if (statfs(dir.c_str(), &info)) return false;
#ifdef __APPLE__
    return (info.f_flags & MNT_LOCAL) != 0;
#else
    return info.f_type == EXT4_SUPER_MAGIC || info.f_type == XFS_SUPER_MAGIC ||
           info.f_type == BTRFS_SUPER_MAGIC || info.f_type == TMPFS_MAGIC ||
           info.f_type == OVERLAYFS_SUPER_MAGIC;
#endif
}
struct Database {
    sqlite3* db = nullptr;
    void run(const char* sql, std::initializer_list<std::string> values = {}) {
        Statement(db, sql).run(values);
    }
    fs::path path;
    std::chrono::steady_clock::time_point last_prune{};
    static fs::path checked_path() {
        private_dir();
        if (fs::space(state_dir()).available < 128ULL * 1024 * 1024)
            throw std::runtime_error("Low space, history suspended");
        return state_dir() / "history.db";
    }
    bool current() const {
        int moved = 1;
        return path == checked_path() &&
               sqlite3_file_control(db, "main", SQLITE_FCNTL_HAS_MOVED, &moved) == SQLITE_OK && !moved;
    }
    explicit Database(bool warm = false) : path(checked_path()) {
        try {
            if (sqlite3_open_v2(path.c_str(), &db,
                                static_cast<int>(unsigned(SQLITE_OPEN_READWRITE) |
                                                 unsigned(SQLITE_OPEN_CREATE) |
                                                 unsigned(SQLITE_OPEN_NOFOLLOW)),
                                nullptr) != SQLITE_OK)
                throw std::runtime_error("Cannot open history");
            sqlite3_busy_timeout(db, 1000);
            if (warm && local_storage(path.parent_path())) run("PRAGMA journal_mode=WAL");
            run("PRAGMA synchronous=FULL");
            run("PRAGMA max_page_count=8192");
            run("BEGIN IMMEDIATE");
            run("CREATE TABLE IF NOT EXISTS scans(id INTEGER PRIMARY KEY, ts INTEGER, errors INTEGER)");
            run("CREATE TABLE IF NOT EXISTS roots(scan INTEGER,path TEXT)");
            run("CREATE TABLE IF NOT EXISTS findings(scan INTEGER,path TEXT,kind TEXT,allocated "
                "INTEGER)");
            run("CREATE TABLE IF NOT EXISTS samples(ts INTEGER,volume TEXT,available INTEGER)");
            run("CREATE TABLE IF NOT EXISTS receipts(ts INTEGER,path TEXT,kind TEXT,state TEXT,reason "
                "TEXT,before INTEGER,after INTEGER)");
            // Older clients insert seven positional values into receipts. Keep that contract
            // and prune estimates even when an older client performs retention.
            run("CREATE TABLE IF NOT EXISTS receipt_estimates(receipt INTEGER PRIMARY KEY, "
                "path TEXT, kind TEXT, estimated TEXT)");
            run("CREATE TRIGGER IF NOT EXISTS forget_estimate AFTER DELETE ON receipts BEGIN "
                "DELETE FROM receipt_estimates WHERE receipt=OLD.rowid; END");
            run("CREATE INDEX IF NOT EXISTS pending_cleanup ON receipts(state) "
                "WHERE state IN ('Started','Uncertain')");
            run("CREATE TABLE IF NOT EXISTS inventory_cache(root TEXT PRIMARY KEY, device TEXT, "
                "inode TEXT, scan INTEGER)");
            run("CREATE INDEX IF NOT EXISTS findings_scan ON findings(scan)");
            run("CREATE TABLE IF NOT EXISTS node_cache(path TEXT PRIMARY KEY,stamp TEXT,"
                "flags INTEGER,ts INTEGER)");
            run("CREATE TABLE IF NOT EXISTS directory_hints(root TEXT,relative TEXT,"
                "inode TEXT,ts INTEGER,PRIMARY KEY(root,relative))");
#ifdef __APPLE__
            run("CREATE TABLE IF NOT EXISTS node_leaves(root TEXT,relative TEXT,inode TEXT,"
                "entries INTEGER,logical TEXT,allocated TEXT,fingerprint TEXT,latest INTEGER,"
                "PRIMARY KEY(root,relative))");
            run("CREATE TABLE IF NOT EXISTS node_checkpoints(root TEXT PRIMARY KEY,"
                "epoch TEXT,cursor TEXT,ts INTEGER)");
#endif
            prune();
        } catch (...) {
            sqlite3_close(db);
            throw;
        }
    }
    void resume() {
        run("BEGIN IMMEDIATE");
        if (std::chrono::steady_clock::now() - last_prune >= std::chrono::hours(1)) prune();
    }
    void prune() {
        last_prune = std::chrono::steady_clock::now();
#ifdef __APPLE__
        run("DELETE FROM node_checkpoints WHERE ts<strftime('%s','now','-6 hours')");
        run("DELETE FROM node_leaves WHERE root NOT IN (SELECT root FROM node_checkpoints)");
#endif
        run("DELETE FROM directory_hints WHERE ts<strftime('%s','now','-30 days')");
        run("DELETE FROM node_cache WHERE ts<strftime('%s','now','-30 days')");
        run("DELETE FROM inventory_cache WHERE scan IN (SELECT id FROM scans WHERE "
            "ts<strftime('%s','now','-30 days'))");
        run("DELETE FROM findings WHERE scan IN (SELECT id FROM scans WHERE "
            "ts<strftime('%s','now','-30 days'))");
        run("DELETE FROM roots WHERE scan IN (SELECT id FROM scans WHERE "
            "ts<strftime('%s','now','-30 days'))");
        for (auto sql : {"DELETE FROM scans WHERE ts<strftime('%s','now','-30 days')",
                         "DELETE FROM samples WHERE ts<strftime('%s','now','-30 days')",
                         "DELETE FROM receipts WHERE ts<strftime('%s','now','-30 days')"})
            run(sql);
    }
    bool reconcile() {
        // BEGIN IMMEDIATE excludes new journal writes until this transaction commits.
        // Never wait on a cleaner that may itself be waiting for this database.
        if (!Statement(db, "SELECT 1 FROM receipts WHERE state IN ('Started','Uncertain') LIMIT 1")
                 .run({}))
            return false;
        if (Statement(db, "SELECT 1 FROM receipts WHERE state='Started' LIMIT 1").run({})) {
            std::optional<CleanupLock> lock;
            try {
                lock.emplace();
            } catch (const std::runtime_error&) {
                return Statement(db, "SELECT 1 FROM receipts WHERE state='Uncertain' LIMIT 1").run({});
            }
            run("UPDATE receipts SET state='Uncertain', reason='No final receipt. Check the target "
                "and running tools before a new review.' WHERE state='Started'");
        }
        return true;
    }
    void sample(const Volume& v) {
        run("INSERT INTO samples VALUES(strftime('%s','now'),?,?)",
            {std::to_string(v.id), std::to_string(v.available)});
    }
    ~Database() { sqlite3_close(db); }
};
} // namespace
struct LocalStore::SnapshotWriter : Database {
    SnapshotWriter() : Database(true) {}
};
namespace {
// Remove obsolete keys without rewriting the unchanged portion of the index.
enum class IndexTable : std::uint8_t { Hints, Leaves };
using PendingIndex = std::map<std::string_view, const DirectorySummary*>;
void reconcile_index(Database& db, const std::string& root, IndexTable table, PendingIndex& pending) {
    auto select =
        table == IndexTable::Hints
            ? "SELECT relative,inode,ts>=strftime('%s','now','-1 day') FROM directory_hints WHERE root=?"
            : "SELECT relative FROM node_leaves WHERE root=?";
    sqlite3_stmt* query{};
    if (sqlite3_prepare_v2(db.db, select, -1, &query, nullptr) != SQLITE_OK)
        throw std::runtime_error("Cannot query directory index");
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(query, sqlite3_finalize);
    if (sqlite3_bind_text(query, 1, root.c_str(), -1, SQLITE_STATIC) != SQLITE_OK)
        throw std::runtime_error("Cannot bind directory index");
    std::vector<std::string> stale;
    int rc;
    while ((rc = sqlite3_step(query)) == SQLITE_ROW) {
        auto key = reinterpret_cast<const char*>(sqlite3_column_text(query, 0));
        if (!key) continue;
        auto found = pending.find(key);
        if (found == pending.end()) {
            stale.emplace_back(key);
        } else if (table == IndexTable::Hints && sqlite3_column_int(query, 2)) {
            auto inode = reinterpret_cast<const char*>(sqlite3_column_text(query, 1));
            if (inode && std::to_string(found->second->inode) == inode) pending.erase(found);
        }
    }
    if (rc != SQLITE_DONE) throw std::runtime_error("Cannot read directory index");
    if (stale.empty()) return;
    Statement drop(db.db, table == IndexTable::Hints
                              ? "DELETE FROM directory_hints WHERE root=? AND relative=?"
                              : "DELETE FROM node_leaves WHERE root=? AND relative=?");
    for (const auto& path : stale)
        drop.run({root, path});
}

#ifdef __APPLE__
void save_leaves(Database& db, const Snapshot& s, const std::string& root, const DirectoryIndex* index) {
    PendingIndex keep;
    size_t entries = 0;
    if (index && s.restart.cursor) {
        for (const auto& [key, leaf] : *index) {
            if (!leaf.node || leaf.unsafe || leaf.entries != leaf.regular_files ||
                leaf.recorded != leaf.entries || leaf.entries < 64 || root.size() + key.size() > 1024)
                continue;
            entries += leaf.entries;
            keep.emplace(key, &leaf);
            if (keep.size() == 4096) break;
        }
    }
    if (entries < restart_min_entries) keep.clear();
    reconcile_index(db, root, IndexTable::Leaves, keep);
    if (keep.empty()) {
        db.run("DELETE FROM node_checkpoints WHERE root=?", {root});
        return;
    }
    // Advance the cursor for the entire verified walk, including unchanged leaves.
    db.run("INSERT OR REPLACE INTO node_checkpoints VALUES(?,?,?,strftime('%s','now'))",
           {root, s.restart.epoch, std::to_string(s.restart.cursor)});
    Statement save(
        db.db,
        "INSERT INTO node_leaves VALUES(?,?,?,?,?,?,?,?) "
        "ON CONFLICT(root,relative) DO UPDATE SET inode=excluded.inode,entries=excluded.entries,"
        "logical=excluded.logical,allocated=excluded.allocated,fingerprint=excluded.fingerprint,"
        "latest=excluded.latest "
        "WHERE inode<>excluded.inode OR entries<>excluded.entries OR logical<>excluded.logical OR "
        "allocated<>excluded.allocated OR fingerprint<>excluded.fingerprint OR latest<>excluded.latest");
    for (auto [key, summary] : keep) {
        const auto& leaf = *summary;
        save.run({root, std::string(key), std::to_string(leaf.inode), std::to_string(leaf.entries),
                  std::to_string(leaf.logical), std::to_string(leaf.allocated),
                  std::to_string(leaf.fingerprint), std::to_string(leaf.latest)});
    }
    db.run("DELETE FROM node_leaves WHERE rowid IN (SELECT rowid FROM node_leaves ORDER BY rowid DESC "
           "LIMIT -1 OFFSET 4096)");
    db.run("DELETE FROM node_checkpoints WHERE root NOT IN (SELECT root FROM node_leaves)");
}
#endif

bool insert_snapshot(Database& db, const Snapshot& s) {
    db.run("INSERT INTO scans(ts,errors) VALUES(?,?)",
           {std::to_string(s.finished), std::to_string(s.errors)});
    auto id = std::to_string(sqlite3_last_insert_rowid(db.db));
    for (auto& root : s.roots)
        db.run("INSERT INTO roots VALUES(?,?)", {id, root.string()});
    for (auto& [_, v] : s.volumes)
        db.sample(v);
    Statement insert(db.db, "INSERT INTO findings VALUES(?,?,?,?)");
    for (const auto& f : s.rows)
        insert.run({id, f.path.string(), f.kind, std::to_string(f.allocated)});
    if (s.summaries.size() == 1 && s.indexed_rules.empty() && !s.errors && !s.interrupted) {
        // Keep only a pointer into existing history, never a second copy of the tree.
        const auto& root = s.summaries.begin()->second.identity;
        // Drop obsolete manifest flags as soon as the same verified root has
        // a complete replacement inventory. Leave history and receipts intact.
        if (!s.reused_directories)
            db.run("DELETE FROM node_cache WHERE path IN (SELECT f.path FROM inventory_cache c "
                   "JOIN findings f ON f.scan=c.scan WHERE c.root=? AND c.device=? AND c.inode=? "
                   "AND f.kind='Node' EXCEPT SELECT path FROM findings WHERE scan=? AND kind='Node')",
                   {root.root.string(), std::to_string(root.volume), std::to_string(root.inode), id});
        db.run("INSERT OR REPLACE INTO inventory_cache VALUES(?,?,?,?)",
               {root.root.string(), std::to_string(root.volume), std::to_string(root.inode), id});
        // Persist only wide directories during complete walks. Watched
        // refreshes should not rewrite a large index for a single edit.
        if (!s.reused_directories) {
            const auto& index = s.summaries.begin()->second.index;
            PendingIndex pending;
#ifdef __APPLE__
            save_leaves(db, s, root.root.native(), index.get());
#endif
            if (index) {
                for (const auto& [relative, dir] : *index) {
#ifdef __APPLE__
                    constexpr size_t minimum_files = 16;
#else
                    const size_t minimum_files =
                        !dir.measured && dir.regular_files == dir.entries ? 8 : 64;
#endif
                    if (dir.regular_files < minimum_files ||
                        root.root.native().size() + relative.size() > 1024)
                        continue;
                    pending.emplace(relative, &dir);
                    if (pending.size() == 4096) break;
                }
            }
            reconcile_index(db, root.root.native(), IndexTable::Hints, pending);
            if (!pending.empty()) {
                Statement save(
                    db.db,
                    "INSERT INTO directory_hints VALUES(?,?,?,strftime('%s','now')) "
                    "ON CONFLICT(root,relative) DO UPDATE SET inode=excluded.inode,ts=excluded.ts");
                for (auto [relative, dir] : pending)
                    save.run({root.root.string(), std::string(relative), std::to_string(dir->inode)});
                db.run("DELETE FROM directory_hints WHERE rowid IN (SELECT rowid FROM "
                       "directory_hints ORDER BY rowid DESC LIMIT -1 OFFSET 4096)");
            }
        }
        if (!s.node_evidence.empty()) {
            Statement save(db.db,
                           "INSERT INTO node_cache VALUES(?,?,?,strftime('%s','now')) "
                           "ON CONFLICT(path) DO UPDATE SET stamp=excluded.stamp,flags=excluded.flags,"
                           "ts=excluded.ts WHERE stamp<>excluded.stamp OR flags<>excluded.flags OR "
                           "ts<strftime('%s','now','-1 day')");
            for (const auto& [path, evidence] : s.node_evidence)
                save.run({path.string(), evidence.stamp, std::to_string(evidence.flags)});
            db.run("DELETE FROM node_cache WHERE rowid IN (SELECT rowid FROM node_cache "
                   "ORDER BY rowid DESC LIMIT -1 OFFSET 4096)");
        }
    }
    bool uncertain = db.reconcile();
    db.run("COMMIT");
    return uncertain;
}
} // namespace
bool LocalStore::record_snapshot(const Snapshot& s) {
    if (s.summaries.empty()) {
        Database db;
        return insert_snapshot(db, s);
    }
    // Keep only the refresh writer warm. Receipts open the current path
    // independently and never share an outstanding scan transaction.
    std::lock_guard lock(write_guard);
    try {
        if (writer && writer->current()) {
            writer->resume();
        } else {
            writer.reset();
            writer = std::make_shared<SnapshotWriter>();
        }
        return insert_snapshot(*writer, s);
    } catch (...) {
        writer.reset(); // Closing rolls back an unfinished transaction.
        throw;
    }
}
void LocalStore::record_volume(const Volume& v) {
    Database db;
    db.sample(v);
    db.run("COMMIT");
}
std::int64_t LocalStore::write_receipt(const Finding& f, const Outcome& result, std::int64_t started) {
    Database db;
    auto id = started;
    if (started) {
        db.run("UPDATE receipts SET ts=?,state=?,reason=?,after=? WHERE rowid=? AND state='Started' "
               "AND path=? AND kind=?",
               {std::to_string(result.time), result.state, result.reason,
                result.space.after ? std::to_string(*result.space.after) : "", std::to_string(started),
                f.path.string(), f.kind});
        if (sqlite3_changes(db.db) != 1) throw std::runtime_error("Receipt unavailable");
    } else {
        db.run("INSERT INTO receipts VALUES(?,?,?,?,?,?,?)",
               {std::to_string(result.time), f.path.string(), f.kind, result.state, result.reason,
                result.space.before ? std::to_string(*result.space.before) : "",
                result.space.after ? std::to_string(*result.space.after) : ""});
        if (sqlite3_changes(db.db) != 1) throw std::runtime_error("Receipt unavailable");
        id = sqlite3_last_insert_rowid(db.db);
        if (result.space.estimated)
            db.run(
                "INSERT INTO receipt_estimates VALUES(?,?,?,?)",
                {std::to_string(id), f.path.string(), f.kind, std::to_string(*result.space.estimated)});
    }
    db.run("COMMIT");
    return id;
}
History LocalStore::read_history() {
    Database db;
    History result;
    db.reconcile();
    auto read = [&](const char* sql, auto append) {
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db.db, sql, -1, &raw, nullptr) != SQLITE_OK)
            throw std::runtime_error("Cannot query history");
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(raw, sqlite3_finalize);
        int rc;
        while ((rc = sqlite3_step(raw)) == SQLITE_ROW) {
            append(sqlite3_column_int64(raw, 0), [raw](int i) {
                auto value = sqlite3_column_text(raw, i);
                return value ? std::string(reinterpret_cast<const char*>(value)) : "unknown";
            });
        }
        if (rc != SQLITE_DONE) throw std::runtime_error("Cannot read history");
    };
    read("SELECT ts,volume,available FROM samples ORDER BY ts DESC,rowid DESC LIMIT 50",
         [&](std::time_t time, auto column) {
             result.samples.push_back({time, std::stoull(column(1)), std::stoull(column(2))});
         });
    auto bytes = [](const std::string& value) -> std::optional<Bytes> {
        Bytes amount{};
        auto end = value.data() + value.size();
        auto [p, ec] = std::from_chars(value.data(), end, amount);
        if (ec != std::errc{} || p != end) return {};
        return amount;
    };
    read("SELECT r.ts,r.kind,r.path,r.state,r.reason,e.estimated,r.before,r.after FROM receipts r "
         "LEFT JOIN receipt_estimates e ON e.receipt=r.rowid AND e.path=r.path AND e.kind=r.kind "
         "WHERE r.rowid IN (SELECT rowid FROM receipts ORDER BY rowid DESC LIMIT 50 "
         ") OR r.rowid IN (SELECT rowid FROM receipts WHERE state='Uncertain' ORDER BY rowid DESC LIMIT "
         "50) "
         "ORDER BY r.rowid DESC",
         [&](std::time_t time, auto column) {
             result.receipts.push_back({time,
                                        column(1),
                                        column(2),
                                        column(3),
                                        column(4),
                                        {bytes(column(5)), bytes(column(6)), bytes(column(7))}});
         });
    db.run("COMMIT");
    if (result.samples.empty() && result.receipts.empty()) result.message = "No recorded history";
    return result;
}
#else
bool LocalStore::record_snapshot(const Snapshot&) {
    return false;
}
void LocalStore::record_volume(const Volume&) {
}
std::int64_t LocalStore::write_receipt(const Finding&, const Outcome&, std::int64_t) {
    throw std::runtime_error("Cleanup requires SQLite history");
}
History LocalStore::read_history() {
    return {{}, {}, "SQLite history disabled"};
}
#endif
std::shared_ptr<const Snapshot> LocalStore::cached_inventory(const ScanRequest& req,
                                                             const std::stop_token& stop) {
#ifdef HAVE_SQLITE
    if (!req.limits.cache_dirs || req.roots.size() != 1 || !req.rules.empty() || req.caches ||
        req.docker || req.temporary || req.trust_cargo || stop.stop_requested())
        return {};
    try {
        auto path = state_dir() / "history.db";
        if (!fs::exists(path)) return {};
        private_dir();
        const auto root = fs::canonical(req.roots.front());
        struct stat st{};
        if (stat(root.c_str(), &st) || !S_ISDIR(st.st_mode)) return {};
        auto token = stop;
        sqlite3* raw = nullptr;
        constexpr auto flags = unsigned(SQLITE_OPEN_READONLY) | unsigned(SQLITE_OPEN_NOFOLLOW);
        int rc = sqlite3_open_v2(path.c_str(), &raw, static_cast<int>(flags), nullptr);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
        if (rc != SQLITE_OK) return {};
        sqlite3_progress_handler(
            raw, 1000,
            [](void* p) { return int(static_cast<const std::stop_token*>(p)->stop_requested()); },
            &token);
        // Pre-upgrade databases can still display the preview before the first write.
        bool nodes = sqlite3_table_column_metadata(raw, "main", "node_cache", nullptr, nullptr, nullptr,
                                                   nullptr, nullptr, nullptr) == SQLITE_OK;
        std::string sql = "SELECT s.ts,f.path,f.kind,f.allocated";
        if (nodes) sql += ",n.stamp,n.flags";
        sql +=
            " FROM inventory_cache c JOIN scans s ON s.id=c.scan LEFT JOIN findings f ON f.scan=s.id ";
        if (nodes)
            sql += "LEFT JOIN node_cache n ON n.path=f.path AND n.ts>=strftime('%s','now','-30 days') ";
        sql += "WHERE c.root=? AND c.device=? AND c.inode=? AND s.errors=0 AND "
               "s.ts>=strftime('%s','now','-30 days') ORDER BY f.rowid LIMIT ?";
        // All bound strings outlive the statement, including on early returns.
        const auto device = std::to_string(VolumeId(st.st_dev));
        const auto inode = std::to_string(st.st_ino);
        sqlite3_stmt* query = nullptr;
        if (sqlite3_prepare_v2(raw, sql.c_str(), -1, &query, nullptr) != SQLITE_OK) return {};
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(query, sqlite3_finalize);
        auto bind = [&](int n, const std::string& value) {
            return sqlite3_bind_text(query, n, value.c_str(), -1, SQLITE_STATIC) == SQLITE_OK;
        };
        auto limit = std::min(req.limits.cache_dirs, 4096U);
        if (!bind(1, root.native()) || !bind(2, device) || !bind(3, inode) ||
            sqlite3_bind_int(query, 4, int(limit + 1)) != SQLITE_OK)
            return {};
        auto result = std::make_shared<Snapshot>();
        auto column = [&](int i) {
            auto value = sqlite3_column_text(query, i);
            return value ? std::string(reinterpret_cast<const char*>(value),
                                       sqlite3_column_bytes(query, i))
                         : std::string{};
        };
        while ((rc = sqlite3_step(query)) == SQLITE_ROW) {
            if (stop.stop_requested() || result->rows.size() >= limit) return {};
            result->finished = sqlite3_column_int64(query, 0);
            // A complete walk with no matches can still have useful directory hints.
            if (sqlite3_column_type(query, 1) == SQLITE_NULL) continue;
            auto& row = result->rows.emplace_back();
            row.path = column(1);
            row.kind = column(2);
            auto bytes = sqlite3_column_int64(query, 3);
            if (!within(row.path, root) || row.path.lexically_normal() != row.path || row.kind.empty() ||
                bytes < 0)
                return {};
            row.allocated = Bytes(bytes);
            row.partial = true;
            if (nodes && row.kind == "Node" && sqlite3_column_type(query, 5) == SQLITE_INTEGER) {
                auto flags = sqlite3_column_int64(query, 5);
                auto stamp = column(4);
                if (flags >= 0 && flags <= 3 && !stamp.empty() && stamp.size() <= 160)
                    result->node_evidence.emplace(row.path,
                                                  NodeEvidence{std::move(stamp), unsigned(flags)});
            }
        }
        if (rc != SQLITE_DONE || !result->finished || stop.stop_requested()) return {};
        // Old databases lack this optional table. These relative keys are
        // compared only with names found by the walker, never opened.
        stmt.reset();
        const char* hints = "SELECT relative,inode FROM directory_hints WHERE root=? "
                            "AND ts>=strftime('%s','now','-30 days') LIMIT ?";
        if (sqlite3_prepare_v2(raw, hints, -1, &query, nullptr) == SQLITE_OK) {
            stmt.reset(query);
            if (bind(1, root.native()) && sqlite3_bind_int(query, 2, int(limit)) == SQLITE_OK) {
                while (sqlite3_step(query) == SQLITE_ROW) {
                    if (stop.stop_requested()) return {};
                    auto key = column(0), inode = column(1);
                    std::uint64_t number{};
                    auto end = inode.data() + inode.size();
                    auto [ptr, error] = std::from_chars(inode.data(), end, number);
                    if (error == std::errc{} && ptr == end && !key.empty() && key.size() <= 1024)
                        result->wide_directories.emplace(std::move(key), number);
                }
            }
        }
#ifdef __APPLE__
        stmt.reset();
        const char* leaves =
            "SELECT relative,inode,entries,logical,allocated,fingerprint,latest,epoch,cursor "
            "FROM node_leaves JOIN node_checkpoints USING(root) WHERE root=? AND "
            "ts>=strftime('%s','now','-6 hours') LIMIT ?";
        if (sqlite3_prepare_v2(raw, leaves, -1, &query, nullptr) == SQLITE_OK) {
            stmt.reset(query);
            if (!bind(1, root.native()) || sqlite3_bind_int(query, 2, int(limit)) != SQLITE_OK)
                return result;
            RestartIndex saved;
            size_t total = 0;
            while ((rc = sqlite3_step(query)) == SQLITE_ROW) {
                if (stop.stop_requested()) return {};
                auto key = column(0), epoch = column(7);
                if (key.empty() || key.size() > 1024 || epoch.empty() ||
                    (!saved.epoch.empty() && saved.epoch != epoch))
                    return result;
                auto number = [&](int slot, std::uint64_t& value) {
                    auto text = column(slot);
                    auto end = text.data() + text.size();
                    auto [ptr, error] = std::from_chars(text.data(), end, value);
                    return error == std::errc{} && ptr == end;
                };
                DirectorySummary leaf;
                std::uint64_t cursor{}, count{};
                if (!number(1, leaf.inode) || !number(2, count) || count < 64 || count > UINT32_MAX ||
                    !number(3, leaf.logical) || !number(4, leaf.allocated) ||
                    !number(5, leaf.fingerprint) || !number(8, cursor) || !cursor)
                    return result;
                leaf.measured = leaf.node = true;
                leaf.entries = leaf.recorded = leaf.regular_files = count;
                leaf.latest = sqlite3_column_int64(query, 6);
                saved.leaves.emplace(std::move(key), leaf);
                saved.epoch = std::move(epoch);
                saved.cursor = cursor;
                total += count;
            }
            if (rc == SQLITE_DONE && total >= restart_min_entries) result->restart = std::move(saved);
        }
#endif
        if (result->rows.empty() && result->wide_directories.empty()) return {};
        return result;
    } catch (const std::exception&) {
        // A missing, old, busy or inaccessible cache never blocks live discovery.
        return {};
    }
#else
    (void)req;
    (void)stop;
#endif
    return {};
}
std::string History::text() const {
    std::ostringstream out;
    auto timestamp = [&](std::time_t time) {
        std::tm local{};
        if (localtime_r(&time, &local)) out << std::put_time(&local, "%Y-%m-%d %H:%M:%S") << "  ";
    };
    if (!receipts.empty()) out << "Cleanup receipts • volume changes include other activity\n\n";
    for (const auto& r : receipts) {
        timestamp(r.time);
        out << display(r.state) << "  " << display(r.kind) << '\n'
            << display(r.path) << '\n'
            << display(r.reason) << '\n'
            << r.space.text() << "\n\n";
    }
    if (!samples.empty()) out << "Volume samples\n";
    for (const auto& sample : samples) {
        timestamp(sample.time);
        out << sample.volume << "  " << sample.available << "  bytes available\n";
    }
    return out.str() + message;
}
} // namespace devsweep
