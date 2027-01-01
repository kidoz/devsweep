#pragma once
#include "core.hpp"

namespace devsweep {
struct Verification {
    bool complete;
    std::string detail;
};

// The monitor may sample a volume concurrently with discovery or cleanup.
class Resources {
  public:
    virtual ~Resources() = default;
    virtual Volume volume(const fs::path&) = 0;
    // Normalize roots in the request for subsequent cleanup revalidation.
    virtual Snapshot discover(ScanRequest&, SnapshotId, std::stop_token, const EventSink&) = 0;
    virtual PlanItem prepare(const Finding&, const ScanRequest&, std::stop_token, Policy) = 0;
    virtual void execute(const PlanItem&, std::stop_token, std::chrono::milliseconds timeout) = 0;
    virtual Bytes available(const Finding&) = 0;
    virtual Verification verify(const Finding&, std::chrono::milliseconds timeout) = 0;
};
} // namespace devsweep
