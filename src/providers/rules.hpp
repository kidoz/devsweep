#pragma once

#include "core.hpp"
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace devsweep {
struct RuleMarkers {
    std::uint32_t files{}, directories{};
};

inline constexpr size_t max_plugin_parameters = 16;
bool valid_plugin_label(std::string_view);
bool valid_version(std::string_view);
bool valid_plugin_key(std::string_view);
bool valid_plugin_text(std::string_view);

std::string parameter_type(const Parameter&);
std::string parameter_text(const Parameter&);
Parameter parse_parameter(std::string_view type, std::string_view text);
class InventoryRules;
void apply_saved(InventoryRules&, const fs::path&, const SavedPlugins&);
struct Detection {
    std::string label;
    std::optional<PluginFinding> plugin;
};

// Only the walker owns paths, measurements, identities and cleanup capabilities.
class InventoryRules {
  protected:
    std::vector<std::string> markers;

  public:
    virtual ~InventoryRules() = default;
    std::uint32_t marker(std::string_view name) const;
    std::span<const std::string> marker_names() const { return markers; }
    std::optional<PluginIdentity> plugin;
    std::map<std::string, Parameter> parameters;
    bool reporting{}, incremental{};
    virtual bool cache_hit() const { return false; }
    virtual Bytes peak_bytes() const { return 0; }
    virtual PluginAdvice report(const PluginTotals&) { return {}; }
    virtual bool self_test() { return false; }
    virtual Detection detect(std::string_view name, RuleMarkers here, RuleMarkers parent) = 0;
};

// A selection has an independent option namespace for each provider.
class PluginBindings {
    const PluginOptions& options;

  public:
    std::map<std::string, bool> available;
    explicit PluginBindings(const PluginOptions& options) : options(options) {}
    void bind(InventoryRules&);
    std::string error() const;
};

// Each worker gets an independent state for each root.
using RuleFactory =
    std::function<std::unique_ptr<InventoryRules>(std::string_view, std::stop_token, unsigned)>;
RuleFactory lua_rules();

using MarkerSets = std::array<RuleMarkers, max_rule_files>;
struct RuleMatch {
    std::string label;
    fs::path file;
    std::optional<PluginFinding> plugin;
};

// The indices in the marker arrays belong to this root's interpreters.
// A failed detector is retired in place so the remaining indices stay stable.
class RuleSet {
    struct Entry {
        fs::path file;
        std::unique_ptr<InventoryRules> runtime;
        PluginRun* run;
    };
    std::vector<Entry> entries;
    struct MarkerTarget {
        size_t index;
        std::uint32_t bit;
    };
    struct NameHash {
        using is_transparent = void;
        size_t operator()(std::string_view name) const { return std::hash<std::string_view>{}(name); }
    };
    // Own the names because a detector may be retired in the middle of a walk.
    std::unordered_map<std::string, std::vector<MarkerTarget>, NameHash, std::equal_to<>> targets;

  public:
    PluginBindings bindings;
    bool profile;
    std::map<std::string, PluginRun> runs;
    explicit RuleSet(const PluginOptions& options, bool profile = false)
        : bindings(options), profile(profile) {}
    std::vector<std::string> issues;
    void add(const fs::path&, std::unique_ptr<InventoryRules>);
    bool observes(std::string_view name) const { return targets.contains(name); }
    void observe(MarkerSets&, std::string_view, bool directory) const;
    RuleMatch detect(std::string_view name, const MarkerSets&, const MarkerSets&);
};
} // namespace devsweep
