#pragma once
#include "packages.hpp"
#include "rules.hpp"
namespace devsweep {
class Filesystem;
class SettingsStore;
struct RuleSource {
    fs::path file;
    std::string code;
    std::optional<PackageManifest> manifest;
    std::string error;
    std::unique_ptr<InventoryRules> create(const RuleFactory&, const std::stop_token&,
                                           unsigned kib = 1024) const;
};
inline constexpr size_t max_rule_source = size_t{64} * 1024;
std::optional<PackageManifest> read_manifest(std::string_view);
std::vector<RuleSource> load_sources(const Filesystem&, std::span<const fs::path>,
                                     const std::stop_token&, bool scanning);
void resolve_dependencies(std::vector<RuleSource>&);
void probe_rule(InventoryRules&);
class LocalPackages final : public PackageService {
    const Filesystem& files;
    RuleFactory factory;
    SettingsStore& settings;

  public:
    LocalPackages(const Filesystem& files, RuleFactory factory, SettingsStore& store)
        : files(files), factory(std::move(factory)), settings(store) {}
    PackageResult execute(const PackageCommand&) const override;
};
} // namespace devsweep
