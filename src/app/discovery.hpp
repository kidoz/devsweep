#pragma once
#include "resources.hpp"
#include "rules.hpp"

namespace devsweep {
class ProviderRegistry;
class LocalInventory final : public InventoryService, public VolumeSampler {
    const ProviderRegistry& providers;

    RuleFactory create_rules;

  public:
    explicit LocalInventory(const ProviderRegistry& providers, RuleFactory rules = {})
        : providers(providers), create_rules(std::move(rules)) {}
    Volume volume(const fs::path&) override;
    Snapshot discover(ScanRequest&, SnapshotId, const std::stop_token&, const EventSink&) override;
};

class LocalCleanup final : public CleanupService {
    const ProviderRegistry& providers;

  public:
    explicit LocalCleanup(const ProviderRegistry& providers) : providers(providers) {}
    PlanItem prepare(const Finding&, const ScanRequest&, const std::stop_token&, Policy) override;
    void execute(const PlanItem&, const std::stop_token&, std::chrono::milliseconds timeout) override;
    Bytes available(const Finding&) override;
    Verification verify(const Finding&, std::chrono::milliseconds timeout) override;
};
} // namespace devsweep
