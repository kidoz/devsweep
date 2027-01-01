#pragma once
#include "core.hpp"

namespace devsweep {
class Resources;
class StateStore;
class Session {
    Resources& resources;
    StateStore& store;
    using Clock = std::chrono::steady_clock;
    std::function<Clock::time_point()> now;
    ScanRequest request;
    Snapshot current;
    std::optional<Plan> authoritative;
    Policy policy;
    SnapshotId generation{};
    PlanId revision{};

  public:
    // The caller owns both dependencies for the lifetime of this session.
    Session(Resources&, StateStore&, std::function<Clock::time_point()> now = Clock::now);
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    const Snapshot& snapshot() const { return current; }
    Snapshot scan(ScanRequest, std::stop_token = {}, EventSink = {});
    Plan preview(SnapshotId, std::span<const ResourceId>, const Policy&, std::stop_token = {});
    Receipt apply(PlanId, Confirmation, std::stop_token = {}, EventSink = {});
    void monitor(MonitorOptions, std::stop_token, EventSink);
};
} // namespace devsweep
