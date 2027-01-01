#include "session.hpp"
#include "resources.hpp"
#include "store.hpp"
#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace devsweep {
namespace {
// Reconcile completed walks. A parent's timestamp cannot establish that its descendants are unchanged.
size_t changed_resources(const Snapshot& previous, const Snapshot& fresh) {
    std::map<std::pair<std::string, fs::path>, const Finding*> prior;
    for (auto& row : previous.rows)
        prior[{row.kind, row.path}] = &row;
    size_t changed = 0;
    for (auto& row : fresh.rows) {
        auto it = prior.find({row.kind, row.path});
        if (it == prior.end()) {
            ++changed;
            continue;
        }
        auto& old = *it->second;
        if (old.id != row.id || old.latest != row.latest || old.allocated != row.allocated ||
            old.fingerprint != row.fingerprint || old.owners != row.owners)
            ++changed;
        prior.erase(it);
    }
    return changed + prior.size();
}
} // namespace

Session::Session(Resources& resources, StateStore& store, std::function<Clock::time_point()> now)
    : resources(resources), store(store), now(std::move(now)) {
}

Snapshot Session::scan(ScanRequest req, std::stop_token stop, EventSink sink) {
    authoritative.reset();
    auto result = resources.discover(req, ++generation, stop, sink);
    if (!result.interrupted) {
#ifndef HAVE_SQLITE
        result.providers["History"] = "SQLite disabled, inventory only";
        for (auto& row : result.rows)
            row.action.reset();
#endif
        if (current.generation && current.roots == result.roots && !current.errors && !result.errors &&
            current.providers == result.providers)
            result.changes = changed_resources(current, result);
        try {
            store.record_snapshot(result);
        } catch (const std::exception& e) {
            result.providers["History"] = e.what();
        }
        request = std::move(req);
        current = result;
    }
    if (sink) sink({generation, result.interrupted ? "Interrupted" : "Finished", result.entries});
    return result;
}
Plan Session::preview(SnapshotId id, std::span<const ResourceId> ids, const Policy& p,
                      std::stop_token stop) {
    authoritative.reset();
    if (!id || id != generation || current.generation != id || current.errors || ids.empty())
        throw std::runtime_error("Select resources from a complete, current scan");
    Plan plan{++revision, id, {}, {}};
    for (auto& key : ids) {
        auto it =
            std::find_if(current.rows.begin(), current.rows.end(), [&](auto& f) { return f.id == key; });
        if (it == current.rows.end() || std::count(ids.begin(), ids.end(), key) != 1)
            throw std::runtime_error("Missing or duplicate selection");
        auto item = resources.prepare(*it, request, stop, p);
        item.expiry = now() + std::chrono::minutes(5);
        plan.items.push_back(std::move(item));
    }
    estimate(plan);
    policy = p;
    authoritative = plan;
    return plan;
}
Receipt Session::apply(PlanId id, Confirmation confirmation, std::stop_token stop, EventSink sink) {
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
        Outcome out{f.id,  "Skipped", "Cancelled or preceding failure", {}, {}, std::time(nullptr),
                    f.path};
        bool started = false;
        std::int64_t record = 0;
        try {
            if (halt || stop.stop_requested()) {
                try {
                    store.journal(f, out);
                } catch (const std::exception&) {
                    out.reason += " • journal unavailable";
                }
                receipt.push_back(out);
                continue;
            }
            if (sink) sink({generation, "Revalidating " + display(f.path.string())});
            if (request.settings != store.load_settings())
                throw std::runtime_error("Settings or pins changed");
            if (f.category == Category::Projects) {
                auto fresh = resources.discover(request, generation, stop, {});
                if (fresh.errors || fresh.interrupted ||
                    std::none_of(fresh.rows.begin(), fresh.rows.end(), [&](auto& row) {
                        return row.id == f.id && row.owners == f.owners && eligible(row, policy);
                    }))
                    throw std::runtime_error("Incomplete or changed workspace");
            }
            auto check = resources.prepare(f, request, stop, policy);
            if (check.executable != item.executable || check.tool_identity != item.tool_identity ||
                check.scope != item.scope || now() >= item.expiry)
                throw std::runtime_error("Expired or changed scope");
            if (f.category != Category::Docker) out.before = resources.available(f);
            out.state = "Started";
            out.reason = "Completion unknown";
            record = store.journal(f, out);
            if (!record) throw std::runtime_error("Missing cleanup receipt");
            if (stop.stop_requested()) throw std::runtime_error("Cancelled");
            started = true;
            resources.execute(item, stop, request.timeout);
            out.state = "Completed";
            out.reason = "Tool completed";
        } catch (const std::exception& e) {
            halt = true;
            out.state = started ? "Partial" : stop.stop_requested() ? "Cancelled" : "Rejected";
            out.reason = e.what();
        }
        try {
            if (f.category != Category::Docker) out.after = resources.available(f);
            if (started) {
                auto result = resources.verify(f, request.timeout);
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
            store.journal(f, out, record);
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
void Session::monitor(MonitorOptions opts, std::stop_token stop, EventSink sink) {
    Alerts alerts;
    std::mutex mutex;
    std::condition_variable_any cv;
    while (!stop.stop_requested()) {
        std::set<VolumeId> seen;
        for (auto& path : opts.roots) {
            try {
                auto v = resources.volume(path);
                if (!seen.insert(v.id).second) continue;
                bool was_low = alerts.active(v.id);
                bool entered = alerts.entered(v, opts);
                sink({0,
                      entered                           ? "Low space"
                      : was_low && !alerts.active(v.id) ? "Recovered"
                                                        : "Sample",
                      0, v});
                try {
                    store.record_volume(v);
                } catch (const std::exception&) {
                }
            } catch (const std::exception& e) {
                sink({0, e.what()});
            }
        }
        std::unique_lock lock(mutex);
        cv.wait_for(lock, stop, opts.interval, [] { return false; });
    }
}
} // namespace devsweep
