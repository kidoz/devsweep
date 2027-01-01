#pragma once
#include "core.hpp"
#include <memory>

namespace devsweep {
struct EventJournal;
class InventoryService;
class CleanupService;
class MonitoringService;
class SettingsStore;
class HistoryStore;
class CleanupJournal;

struct SessionServices {
    InventoryService& inventory;
    CleanupService& cleanup;
    MonitoringService& monitoring;
    SettingsStore& settings;
    HistoryStore& history;
    CleanupJournal& journal;
};

class Session {
    SessionServices services;
    using Clock = std::chrono::steady_clock;
    std::function<Clock::time_point()> now;
    ScanRequest request;
    std::shared_ptr<const Snapshot> current = std::make_shared<Snapshot>();
    std::optional<Plan> authoritative;
    Policy policy;
    SnapshotId generation{};
    PlanId revision{};

  public:
    // The caller owns the services for the lifetime of this session.
    explicit Session(SessionServices, std::function<Clock::time_point()> now = Clock::now);
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    const Snapshot& snapshot() const { return *current; }
    std::shared_ptr<const Snapshot> scan_shared(ScanRequest, const std::stop_token& = {},
                                                const EventSink& = {}, std::set<fs::path> dirty = {},
                                                const EventJournal* events = nullptr);
    Snapshot scan(ScanRequest, const std::stop_token& = {}, const EventSink& = {});
    Plan preview(SnapshotId, std::span<const ResourceId>, const Policy&, const std::stop_token& = {});
    Receipt apply(PlanId, Confirmation, const std::stop_token& = {}, const EventSink& = {});
    void monitor(const MonitorOptions&, const std::stop_token&, const EventSink&);
};
} // namespace devsweep
