#include "session.hpp"
#include "monitoring.hpp"
#include "store.hpp"
#include <algorithm>
#include <stdexcept>
#include <sys/resource.h>
#include <utility>

namespace devsweep {
namespace {
// Reconcile completed walks. A parent's timestamp cannot establish that its descendants are unchanged.
size_t changed_resources(const Snapshot& previous, const Snapshot& fresh) {
    // Both snapshots outlive this index. Borrow keys instead of copying every path.
    std::map<std::pair<std::string_view, std::string_view>, const Finding*> prior;
    for (auto& row : previous.rows)
        prior[{row.kind, row.path.native()}] = &row;
    size_t changed = 0;
    for (auto& row : fresh.rows) {
        auto it = prior.find({row.kind, row.path.native()});
        if (it == prior.end()) {
            ++changed;
            continue;
        }
        auto& old = *it->second;
        if (old.id != row.id || old.latest != row.latest || old.allocated != row.allocated ||
            old.fingerprint != row.fingerprint || old.owners != row.owners || old.kind != row.kind ||
            old.plugin != row.plugin)
            ++changed;
        prior.erase(it);
    }
    return changed + prior.size();
}
} // namespace

Session::Session(SessionServices services, std::function<Clock::time_point()> now)
    : services(services), now(std::move(now)) {
}

Snapshot Session::scan(ScanRequest req, const std::stop_token& stop, const EventSink& sink) {
    return *scan_shared(std::move(req), stop, sink);
}

std::shared_ptr<const Snapshot> Session::scan_shared(ScanRequest req, const std::stop_token& stop,
                                                     const EventSink& sink, std::set<fs::path> dirty,
                                                     const EventJournal* events) {
    authoritative.reset();
    RefreshHint hint;
    // A cancelled or failed attempt consumes a generation and invalidates reuse.
    if (!dirty.empty() && current->generation == generation && !current->errors &&
        request.settings == req.settings && request.limits == req.limits && request.rules == req.rules &&
        request.plugin_options == req.plugin_options && !current->summaries.empty())
        hint = {current.get(), std::move(dirty)};
    hint.events = events;
    auto started = Clock::now();
    std::shared_ptr<const Snapshot> preview;
    if (!generation && req.limits.cache_dirs && !stop.stop_requested()) {
        preview = services.history.cached_inventory(req, stop);
        if (preview) {
            hint.manifests = &preview->node_evidence;
            hint.wide = &preview->wide_directories;
            hint.restart = &preview->restart;
            if (sink && !preview->rows.empty()) sink({0, "Cached inventory", 0, {}, preview});
        }
    }
    auto published = std::make_shared<Snapshot>(
        services.inventory.discover(req, ++generation, stop, sink, std::move(hint)));
    auto& result = *published;
    result.stats.scan_ms = std::chrono::duration<double, std::milli>(Clock::now() - started).count();
    result.interrupted |= stop.stop_requested();
    if (!result.interrupted) {
#ifndef HAVE_SQLITE
        result.providers["History"] = "SQLite disabled, inventory only";
        for (auto& row : result.rows)
            row.action.reset();
#endif
        if (current->generation && current->roots == result.roots && !current->errors &&
            !result.errors && current->providers == result.providers)
            result.changes = changed_resources(*current, result);
        try {
            auto write = Clock::now();
            result.uncertain_cleanup = services.history.record_snapshot(result);
            if (result.uncertain_cleanup)
                result.issues.emplace_back(
                    "Uncertain cleanup outcome. Review history before cleaning again.");
            result.stats.history_ms =
                std::chrono::duration<double, std::milli>(Clock::now() - write).count();
        } catch (const std::exception& e) {
            result.providers["History"] = e.what();
        }
        result.node_evidence.clear();
        struct rusage usage{};
        if (getrusage(RUSAGE_SELF, &usage) == 0) {
            result.stats.peak_rss = Bytes(usage.ru_maxrss);
#ifdef __linux__
            result.stats.peak_rss *= 1024;
#endif
        }
        request = std::move(req);
        current = published;
    }
    if (sink) sink({generation, result.interrupted ? "Interrupted" : "Finished", result.entries});
    return published;
}
Plan Session::preview(SnapshotId id, std::span<const ResourceId> ids, const Policy& p,
                      const std::stop_token& stop) {
    authoritative.reset();
    if (!id || id != generation || current->generation != id || current->errors || ids.empty())
        throw std::runtime_error("Select resources from a complete, current scan");
    Plan plan{++revision, id, {}, {}};
    for (auto& key : ids) {
        if (stop.stop_requested()) throw std::runtime_error("Cancelled");
        auto it = std::find_if(current->rows.begin(), current->rows.end(),
                               [&](auto& f) { return f.id == key; });
        if (it == current->rows.end() || std::count(ids.begin(), ids.end(), key) != 1)
            throw std::runtime_error("Missing or duplicate selection");
        if (!eligible(*it, p))
            throw std::runtime_error("Protected, recent, incomplete or inspect-only resource");
        auto item = services.cleanup.prepare(*it, request, stop, p);
        if (item.finding.id != it->id || item.finding.path != it->path || item.operation != it->action)
            throw std::runtime_error("Provider changed the selection");
        item.expiry = now() + std::chrono::minutes(5);
        plan.items.push_back(std::move(item));
    }
    if (stop.stop_requested()) throw std::runtime_error("Cancelled");
    estimate(plan);
    policy = p;
    authoritative = plan;
    return plan;
}
Receipt Session::apply(PlanId id, Confirmation confirmation, const std::stop_token& stop,
                       const EventSink& sink) {
    if (!authoritative || authoritative->revision != id || !confirmation.accepted ||
        confirmation.revision != id || authoritative->generation != generation)
        throw std::runtime_error("Confirmation does not match the current plan");
    Plan plan = std::move(*authoritative);
    authoritative.reset();
    CleanupLock lock;
    ++generation;
    Receipt receipt;
    bool halt = false;
    for (auto& item : plan.items) {
        auto& f = item.finding;
        Outcome out{f.id, "Skipped", "Cancelled or preceding failure", {}, std::time(nullptr), f.path};
        if (f.category != Category::Docker && f.size_known) out.space.estimated = f.recovery;
        bool started = false;
        std::int64_t record = 0;
        try {
            if (halt || stop.stop_requested()) {
                try {
                    services.journal.write_receipt(f, out);
                } catch (const std::exception&) {
                    out.reason += " • journal unavailable";
                }
                receipt.push_back(out);
                continue;
            }
            if (sink) sink({generation, "Revalidating " + display(f.path.string())});
            if (request.settings != services.settings.load_settings())
                throw std::runtime_error("Settings or pins changed");
            if (now() >= item.expiry) throw std::runtime_error("Expired or changed scope");
            if (f.category != Category::Docker) out.space.before = services.cleanup.available(f);
            out.state = "Started";
            out.reason = "Completion unknown";
            record = services.journal.write_receipt(f, out);
            if (!record) throw std::runtime_error("Missing cleanup receipt");
            if (stop.stop_requested()) throw std::runtime_error("Cancelled");
            // Committing the journal can block. Refresh the actual provider scope afterwards.
            if (f.category == Category::Projects) {
                auto fresh = services.inventory.discover(request, generation, stop, {});
                if (fresh.errors || fresh.interrupted ||
                    std::none_of(fresh.rows.begin(), fresh.rows.end(), [&](auto& row) {
                        return row.id == f.id && row.owners == f.owners && eligible(row, policy);
                    }))
                    throw std::runtime_error("Incomplete or changed workspace");
            }
            auto check = services.cleanup.prepare(f, request, stop, policy);
            if (request.settings != services.settings.load_settings())
                throw std::runtime_error("Settings or pins changed");
            if (check.finding.id != f.id || check.finding.path != f.path ||
                check.operation != item.operation || check.executable != item.executable ||
                check.tool_identity != item.tool_identity || check.scope != item.scope ||
                now() >= item.expiry)
                throw std::runtime_error("Expired or changed scope");
            if (stop.stop_requested()) throw std::runtime_error("Cancelled");
            started = true;
            services.cleanup.execute(item, stop, request.timeout);
            out.state = "Completed";
            out.reason = "Tool completed";
        } catch (const std::exception& e) {
            halt = true;
            out.state = started ? "Partial" : stop.stop_requested() ? "Cancelled" : "Rejected";
            out.reason = e.what();
        }
        if (started && f.category != Category::Docker) {
            try {
                out.space.after = services.cleanup.available(f);
            } catch (const std::exception&) {
                out.state = "Partial";
                out.reason += " • available space unknown";
                halt = true;
            }
        }
        try {
            if (started) {
                auto result = services.cleanup.verify(f, request.timeout);
                if (f.category == Category::Docker && !result.complete)
                    out.reason = result.detail;
                else if (!result.detail.empty())
                    out.reason += ", " + result.detail;
                if (!result.complete) {
                    out.state = "Partial";
                    halt = true;
                }
            }
        } catch (const std::exception&) {
            if (started) {
                out.state = "Partial";
                out.reason += " • verification unavailable";
                halt = true;
            }
        }
        out.time = std::time(nullptr);
        try {
            services.journal.write_receipt(f, out, record);
        } catch (const std::exception&) {
            if (started) out.state = "Partial";
            out.reason += " • journal unavailable";
            halt = true;
        }
        receipt.push_back(out);
        if (sink) sink({generation, out.state + " " + display(f.path.string())});
    }
    return receipt;
}
void Session::monitor(const MonitorOptions& opts, const std::stop_token& stop, const EventSink& sink) {
    services.monitoring.run(opts, stop, sink);
}
} // namespace devsweep
