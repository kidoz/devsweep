#pragma once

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
} // namespace devsweep
