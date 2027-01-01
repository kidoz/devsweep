#pragma once
#include "process.hpp"

namespace devsweep {
// Built-in providers only. Cache roots must be excluded before starting the walk.
class ProviderRegistry {
    const Filesystem& fs;
    const ProcessRunner& runner;

  public:
    ProviderRegistry(const Filesystem& files, const ProcessRunner& runner) : fs(files), runner(runner) {}
    const Filesystem& files() const { return fs; }
    std::vector<Finding> cache_roots(Snapshot&, const ScanRequest&, const std::stop_token&) const;
    void enrich(Snapshot&, const ScanRequest&, const std::stop_token&) const;
    PlanItem prepare(const Finding&, const ScanRequest&, const std::stop_token&, Policy) const;
    void execute(const PlanItem&, const std::stop_token&, std::chrono::milliseconds) const;
    bool image_removed(const Finding&, std::chrono::milliseconds) const;
};
} // namespace devsweep
