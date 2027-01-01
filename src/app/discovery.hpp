#pragma once
#include "resources.hpp"
#include "rule_service.hpp"
#include "rules.hpp"

namespace devsweep {
class ProviderRegistry;
class LocalInventory final : public InventoryService, public VolumeSampler, public RuleService {
    const ProviderRegistry& providers;

    RuleFactory create_rules;

  public:
    explicit LocalInventory(const ProviderRegistry& providers, RuleFactory rules = {})
        : providers(providers), create_rules(std::move(rules)) {}
    bool rules_enabled() const override { return bool(create_rules); }
    std::vector<fs::path> user_rules() const override;
    RuleReport validate_rules(std::span<const fs::path>, const std::stop_token&,
                              const PluginOptions& = {}, const SavedPlugins& = {},
                              unsigned kib = 1024) const override;
    Volume volume(const fs::path&) override;
    Snapshot discover(ScanRequest&, SnapshotId, const std::stop_token&, const EventSink&,
                      RefreshHint = {}) override;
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
