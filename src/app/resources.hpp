#pragma once
#include "core.hpp"

namespace devsweep {
struct Verification {
    bool complete;
    std::string detail;
};

class VolumeSampler {
  public:
    virtual ~VolumeSampler() = default;
    virtual Volume volume(const fs::path&) = 0;
};

struct EventJournal;
struct RefreshHint {
    const Snapshot* previous{};
    std::set<fs::path> dirty;
    const NodeIndex* manifests{};
    const DirectoryHints* wide{};
    const RestartIndex* restart{};
    const EventJournal* events{};
};
class InventoryService {
  public:
    virtual ~InventoryService() = default;
    // Normalize roots in the request for subsequent cleanup revalidation.
    virtual Snapshot discover(ScanRequest&, SnapshotId, const std::stop_token&, const EventSink&,
                              RefreshHint = {}) = 0;
};

class CleanupService {
  public:
    virtual ~CleanupService() = default;
    virtual PlanItem prepare(const Finding&, const ScanRequest&, const std::stop_token&, Policy) = 0;
    virtual void execute(const PlanItem&, const std::stop_token&, std::chrono::milliseconds timeout) = 0;
    virtual Bytes available(const Finding&) = 0;
    virtual Verification verify(const Finding&, std::chrono::milliseconds timeout) = 0;
};
} // namespace devsweep
