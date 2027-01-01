#include "application.hpp"
#include "report.hpp"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <csignal>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <thread>
#include <unistd.h>

namespace {
using namespace devsweep;
static_assert(std::atomic_bool::is_always_lock_free);
std::atomic_bool interrupted{false};
void render(const Snapshot& s, const Options& options) {
    for (auto& [_, v] : s.volumes)
        std::cout << summary(v) << '\n';
    for (auto& [name, status] : s.providers)
        std::cout << name << "  " << display(status) << '\n';
    std::cout << plugin_notes(s);
    std::cout << std::setw(12) << "Allocated" << std::setw(12) << "Logical"
              << "  Type    Path / estimate / age / status\n";
    size_t count = 0;
    for (auto& f : s.rows) {
        if (!matches_age(f, options)) continue;
        ++count;
        std::cout << std::setw(12) << (f.size_known ? size_label(f.allocated) : "unknown")
                  << std::setw(12) << (f.size_known ? size_label(f.logical) : "unknown") << "  "
                  << std::left << std::setw(8) << f.kind << std::right << "  "
                  << display(f.path.string()) << "  " << (f.action ? size_label(f.recovery) : "unknown")
                  << (f.category == Category::Docker ? " in engine" : "") << "  "
                  << (f.latest ? std::to_string((std::time(nullptr) - f.latest) / 86400) + " days"
                               : "unknown")
                  << "  "
                  << (f.action && !eligible(f, options.policy) && f.status() == "Review" ? "Recent"
                                                                                         : f.status())
                  << "\n    " << display(f.evidence) << " • " << f.consequence << '\n';
        for (auto& owner : f.owners)
            std::cout << "    Owner " << display(owner.string()) << '\n';
    }
    std::cout << count << " matches. Sizes may share blocks. Scan age "
              << std::time(nullptr) - s.finished << "s. "
              << (s.interrupted ? "Interrupted"
                  : s.errors    ? "Partial"
                                : "Complete")
              << "\nSkipped links: " << s.links_skipped << ", other devices: " << s.mounts_skipped
              << ", errors: " << s.errors << '\n';
    if (s.changes) std::cout << *s.changes << " resources changed since previous scan.\n";
    if (!options.log_json)
        for (auto& issue : s.issues)
            std::cerr << display(issue) << '\n';
}
} // namespace
int main(int argc, char** argv) {
    Diagnostics diagnostics(std::cerr);
    bool json = false, log = false;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg(argv[i]);
        json |= arg == "--json";
        log |= arg == "--log-json";
    }
    try {
        Application application;
        auto o = application.parse(argc, argv);
        json = o.json;
        log = o.log_json;
        if (o.command == "reset") {
            if (log) diagnostics.event("plugins", 1, "complete");
            std::cout << (json ? R"({"schema_version":1,"type":"plugins","action":"reset"})"
                               : "Saved options cleared.")
                      << '\n';
            return 0;
        }
        if (o.command == "packages") {
            auto result = application.packages().execute(o.package);
            if (log) diagnostics.event("plugins", result.entries.size(), "complete");
            std::cout << (json ? report(result) : result.text()) << '\n';
            return 0;
        }
        if (o.command == "plugins") {
            if (log) diagnostics.event("plugins", o.request.rules.size(), "complete");
            if (json)
                std::cout << plugin_report(o.request) << '\n';
            else
                for (const auto& path : o.request.rules)
                    std::cout << (o.request.settings.disabled_rules.contains(path.filename())
                                      ? "Disabled  "
                                      : "Enabled   ")
                              << display(path.filename().string()) << '\n';
            return 0;
        }
        if (o.command == "rules") {
            auto result = application.rules().validate_rules(
                o.request.rules, {}, o.request.plugin_options, o.request.settings.saved_plugins);
            bool valid = result.valid();
            if (valid && o.configure) {
                auto next = o.request.settings;
                remember_options(next, result);
                application.settings().save_settings({o.request.settings, next});
                if (!json) std::cout << "Plugin options saved.\n";
            }
            if (log) diagnostics.event("rules", result.checks.size(), valid ? "valid" : "invalid");
            if (json)
                std::cout << report(result) << '\n';
            else
                std::cout << result.text();
            return valid ? 0 : 1;
        }
        auto& session = application.session();
        if (o.command == "history") {
            auto history = application.history().read_history();
            if (log) diagnostics.event("history", history.samples.size(), "read");
            std::cout << (json ? report(history) : history.text()) << '\n';
            return 0;
        }
        std::signal(SIGINT, [](int) { interrupted = true; });
        std::stop_source source;
        std::jthread watch([&](const std::stop_token& token) {
            // Keep SIGINT handling async-signal-safe, but wake immediately
            // on normal completion instead of waiting out the polling period.
            std::mutex guard;
            std::condition_variable_any timer;
            std::unique_lock lock(guard);
            while (!token.stop_requested() && !interrupted)
                timer.wait_for(lock, token, std::chrono::milliseconds(25),
                               [] { return interrupted.load(); });
            if (interrupted) source.request_stop();
        });
        auto stop = source.get_token();
        if (o.command == "monitor") {
            session.monitor({o.request.roots, o.request.settings.monitor_interval}, stop, [&](Event e) {
                if (e.sample) e.sample->target = o.request.settings.target(e.sample->id);
                if (log) diagnostics.event("monitor", 0, e.sample ? e.message.c_str() : "error");
                if (json)
                    std::cout << report(e) << '\n' << std::flush;
                else
                    std::cout << e.message << " " << (e.sample ? summary(*e.sample) : "") << '\n'
                              << std::flush;
            });
            return 0;
        }
        auto progress = [&](const Event& e) {
            if (o.progress && (log || json))
                diagnostics.event("progress", e.entries, "running");
            else if (o.progress)
                std::cerr << e.message << " " << e.entries << '\n';
        };
        auto initial = session.scan_shared(o.request, stop, progress);
        const auto& snap = *initial;
        if (log) diagnostics.scan(snap);
        if (!json)
            render(snap, o);
        else if (snap.errors || snap.interrupted || o.command == "scan")
            std::cout << report(o, snap) << '\n';
        if (snap.errors || snap.interrupted) return 1;
        if (o.command == "scan") return 0;
        std::vector<ResourceId> ids;
        for (auto& key : o.selections) {
            auto match =
                std::find_if(snap.rows.begin(), snap.rows.end(), [&](auto& f) { return f.path == key; });
            if (match == snap.rows.end()) throw std::runtime_error("Unknown selection " + key);
            ids.push_back(match->id);
        }
        auto plan = session.preview(snap.generation, ids, o.policy, stop);
        if (log) diagnostics.event("preview", plan.items.size(), "ready");
        if (!json)
            std::cout << review(plan, snap) << '\n';
        else if (o.command == "preview")
            std::cout << report(o, snap, &plan) << '\n';
        if (o.command == "preview") return 0;
        if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
            throw std::runtime_error("Interactive terminal required");
        std::string answer, phrase = "CLEAN " + std::to_string(plan.revision);
        std::ofstream terminal;
        if (json && (log || !isatty(STDERR_FILENO))) {
            terminal.open("/dev/tty");
            if (!terminal) throw std::runtime_error("Interactive terminal required");
        }
        auto& prompt = terminal.is_open() ? static_cast<std::ostream&>(terminal)
                       : json             ? std::cerr
                                          : std::cout;
        if (json) prompt << review(plan, snap) << '\n';
        prompt << "Type " << phrase << " to confirm this plan: " << std::flush;
        if (!std::getline(std::cin, answer) || answer != phrase) {
            if (log) diagnostics.event("cleanup", 0, "cancelled");
            if (json)
                std::cout << report(o, snap, &plan, nullptr, nullptr, true) << '\n';
            else
                std::cout << "Cancelled\n";
            return 1;
        }
        bool ok = true;
        auto receipt = session.apply(plan.revision, {plan.revision, true}, stop, progress);
        if (log) diagnostics.cleanup(receipt);
        for (auto& out : receipt) {
            ok &= out.state == "Completed";
            if (json) continue;
            std::cout << out.state << "  " << display(out.resource.string()) << "  "
                      << display(out.reason);
            if (out.before && out.after)
                std::cout << "  Available " << size_label(*out.before) << " → "
                          << size_label(*out.after);
            std::cout << '\n';
        }
        std::shared_ptr<const Snapshot> after;
        if (!stop.stop_requested()) {
            after = session.scan_shared(o.request, stop, progress);
            if (log) diagnostics.scan(*after);
            if (!json) render(*after, o);
            ok &= !after->interrupted && !after->errors;
        }
        if (json) std::cout << report(o, snap, &plan, &receipt, after.get()) << '\n';
        return ok ? 0 : 1;
    } catch (const std::exception& e) {
        if (log) diagnostics.event("command", 0, "error");
        if (json)
            std::cout << error_report(e.what()) << '\n';
        else if (!log)
            std::cerr << display(e.what())
                      << "\nUsage: devsweep scan|monitor|preview|clean ROOT... [--select PATH_OR_ID] "
                         "[--rules FILE]... [--user-rules] [--plugin-option ID.KEY=VALUE] "
                         "[--profile-plugins] [--caches] "
                         "[--scan-workers 1|2] [--scan-rate N] [--scan-adaptive] [--scan-background] "
                         "[--lua-memory-kib N] "
                         "[--docker] [--temp] "
                         "[--trust-cargo] [--days N] "
                         "[--pin PATH] "
                         "[--unpin PATH] "
                         "[--target-gib N] [--monitor-seconds N] [--progress] [--timeout-ms N] [--json] "
                         "[--log-json]\n       "
                         "devsweep history [--json] [--log-json]\n       "
                         "devsweep rules validate [FILE...] [--user-rules] [--plugin-option "
                         "ID.KEY=VALUE] [--json] [--log-json]\n       "
                         "devsweep plugins init ID FILE | catalog [DIR] | installed | install FILE | "
                         "update FILE | rollback ID | uninstall ID [--json]\n       "
                         "devsweep plugins configure [FILE...] --plugin-option ID.KEY=VALUE | reset "
                         "ID\n       "
                         "devsweep plugins list|enable|disable [FILENAME...] [--json] [--log-json]\n";
        return 2;
    }
}
