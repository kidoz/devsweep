#pragma once
#include "resources.hpp"

namespace devsweep {
class LocalResources final : public Resources {
  public:
    Volume volume(const fs::path&) override;
    Snapshot discover(ScanRequest&, SnapshotId, std::stop_token, const EventSink&) override;
    PlanItem prepare(const Finding&, const ScanRequest&, std::stop_token, Policy) override;
    void execute(const PlanItem&, std::stop_token, std::chrono::milliseconds timeout) override;
    Bytes available(const Finding&) override;
    Verification verify(const Finding&, std::chrono::milliseconds timeout) override;
};
} // namespace devsweep
