#include "store.hpp"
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
    bool plugins = key == "devsweep-3";
    if (plugins || key == "devsweep-2") {
        if (!(in >> key) || key != "monitor-seconds")
            throw std::runtime_error("Missing monitor interval");
        auto seconds = read_number(in);
        if (seconds > 86400) throw std::runtime_error("Invalid monitor interval");
        settings.monitor_interval = std::chrono::seconds(seconds);
    } else if (key != "devsweep-1")
        throw std::runtime_error("Unsupported settings version");
    while (in >> key) {
        if (plugins && key == "disabled-rule") {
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
    out << (settings.disabled_rules.empty() ? "devsweep-2" : "devsweep-3") << "\nmonitor-seconds "
        << settings.monitor_interval.count() << '\n';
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
    void run(std::initializer_list<std::string> values) {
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
    }
};
struct Database {
    sqlite3* db = nullptr;
    void run(const char* sql, std::initializer_list<std::string> values = {}) {
        Statement(db, sql).run(values);
    }
    Database() {
        private_dir();
        if (fs::space(state_dir()).available < 128ULL * 1024 * 1024)
            throw std::runtime_error("Low space, history suspended");
        try {
            if (sqlite3_open_v2((state_dir() / "history.db").c_str(), &db,
                                static_cast<int>(unsigned(SQLITE_OPEN_READWRITE) |
                                                 unsigned(SQLITE_OPEN_CREATE) |
                                                 unsigned(SQLITE_OPEN_NOFOLLOW)),
                                nullptr) != SQLITE_OK)
                throw std::runtime_error("Cannot open history");
            sqlite3_busy_timeout(db, 1000);
            run("PRAGMA max_page_count=8192");
            run("CREATE TABLE IF NOT EXISTS scans(id INTEGER PRIMARY KEY, ts INTEGER, errors INTEGER)");
            run("CREATE TABLE IF NOT EXISTS roots(scan INTEGER,path TEXT)");
            run("CREATE TABLE IF NOT EXISTS findings(scan INTEGER,path TEXT,kind TEXT,allocated "
                "INTEGER)");
            run("CREATE TABLE IF NOT EXISTS samples(ts INTEGER,volume TEXT,available INTEGER)");
            run("CREATE TABLE IF NOT EXISTS receipts(ts INTEGER,path TEXT,kind TEXT,state TEXT,reason "
                "TEXT,before INTEGER,after INTEGER)");
            run("BEGIN IMMEDIATE");
            run("DELETE FROM findings WHERE scan IN (SELECT id FROM scans WHERE "
                "ts<strftime('%s','now','-30 days'))");
            run("DELETE FROM roots WHERE scan IN (SELECT id FROM scans WHERE "
                "ts<strftime('%s','now','-30 days'))");
            for (auto sql : {"DELETE FROM scans WHERE ts<strftime('%s','now','-30 days')",
                             "DELETE FROM samples WHERE ts<strftime('%s','now','-30 days')",
                             "DELETE FROM receipts WHERE ts<strftime('%s','now','-30 days')"})
                run(sql);
        } catch (...) {
            sqlite3_close(db);
            throw;
        }
    }
    void sample(const Volume& v) {
        run("INSERT INTO samples VALUES(strftime('%s','now'),?,?)",
            {std::to_string(v.id), std::to_string(v.available)});
    }
    ~Database() { sqlite3_close(db); }
};
} // namespace
void LocalStore::record_snapshot(const Snapshot& s) {
    Database db;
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
    db.run("COMMIT");
}
void LocalStore::record_volume(const Volume& v) {
    Database db;
    db.sample(v);
    db.run("COMMIT");
}
std::int64_t LocalStore::write_receipt(const Finding& f, const Outcome& result, std::int64_t started) {
    Database db;
    if (started) {
        db.run("UPDATE receipts SET ts=?,state=?,reason=?,after=? WHERE rowid=? AND state='Started'",
               {std::to_string(result.time), result.state, result.reason,
                result.after ? std::to_string(*result.after) : "", std::to_string(started)});
        if (sqlite3_changes(db.db) != 1) throw std::runtime_error("Receipt unavailable");
    } else
        db.run("INSERT INTO receipts VALUES(?,?,?,?,?,?,?)",
               {std::to_string(result.time), f.path.string(), f.kind, result.state, result.reason,
                result.before ? std::to_string(*result.before) : "",
                result.after ? std::to_string(*result.after) : ""});
    db.run("COMMIT");
    return started ? started : sqlite3_last_insert_rowid(db.db);
}
History LocalStore::read_history() {
    Database db;
    History result;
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
    read("SELECT ts,kind,path,state,reason FROM receipts ORDER BY rowid DESC LIMIT 50",
         [&](std::time_t time, auto column) {
             result.receipts.push_back({time, column(1), column(2), column(3), column(4)});
         });
    db.run("COMMIT");
    if (result.samples.empty() && result.receipts.empty()) result.message = "No recorded history";
    return result;
}
#else
void LocalStore::record_snapshot(const Snapshot&) {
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
std::string History::text() const {
    std::ostringstream out;
    auto timestamp = [&](std::time_t time) {
        std::tm local{};
        if (localtime_r(&time, &local)) out << std::put_time(&local, "%Y-%m-%d %H:%M:%S") << "  ";
    };
    for (const auto& sample : samples) {
        timestamp(sample.time);
        out << sample.volume << "  " << sample.available << "  bytes available\n";
    }
    for (const auto& r : receipts) {
        timestamp(r.time);
        out << display(r.kind) << "  " << display(r.path) << "  " << display(r.state) << "  "
            << display(r.reason) << '\n';
    }
    return out.str() + message;
}
} // namespace devsweep
