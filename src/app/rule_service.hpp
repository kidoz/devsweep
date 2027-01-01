#pragma once
#include "core.hpp"

namespace devsweep {
struct RuleCheck {
    fs::path file;
    std::string error;
};

struct RuleReport {
    std::vector<RuleCheck> checks;
    bool valid() const;
    std::string text() const;
};

class RuleService {
  public:
    virtual ~RuleService() = default;
    virtual bool rules_enabled() const = 0;
    virtual std::vector<fs::path> user_rules() const = 0;
    virtual RuleReport validate_rules(std::span<const fs::path>, const std::stop_token&) const = 0;
};

void add_rule_file(std::vector<fs::path>&, const fs::path&);
} // namespace devsweep
