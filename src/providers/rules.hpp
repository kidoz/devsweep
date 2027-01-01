#pragma once

#include "core.hpp"
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace devsweep {
struct RuleMarkers {
    std::uint32_t files{}, directories{};
};

// Only the walker owns paths, measurements, identities and cleanup capabilities.
class InventoryRules {
  protected:
    std::vector<std::string> markers;

  public:
    virtual ~InventoryRules() = default;
    std::uint32_t marker(std::string_view name) const;
    virtual std::string detect(std::string_view name, RuleMarkers here, RuleMarkers parent) = 0;
};

// Each worker gets an independent state for each root.
using RuleFactory = std::function<std::unique_ptr<InventoryRules>(std::string_view, std::stop_token)>;
RuleFactory lua_rules();

using MarkerSets = std::array<RuleMarkers, max_rule_files>;
struct RuleMatch {
    std::string label;
    fs::path file;
};

// The indices in the marker arrays belong to this root's interpreters.
// A failed detector is retired in place so the remaining indices stay stable.
class RuleSet {
    struct Entry {
        fs::path file;
        std::unique_ptr<InventoryRules> runtime;
    };
    std::vector<Entry> entries;

  public:
    std::vector<std::string> issues;
    void add(const fs::path&, std::unique_ptr<InventoryRules>);
    void observe(MarkerSets&, std::string_view, bool directory) const;
    RuleMatch detect(std::string_view name, const MarkerSets&, const MarkerSets&);
};
} // namespace devsweep
