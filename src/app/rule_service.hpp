#pragma once
#include "core.hpp"

namespace devsweep {
struct RuleCheck {
    fs::path file;
    std::string error;
    std::optional<PluginIdentity> plugin;
    std::map<std::string, std::string> parameters;
    bool tested{}, incremental{};
    std::map<std::string, Parameter> configured;
    int api_version() const { return plugin ? plugin_api_version : rule_api_version; }
};

struct RuleReport {
    std::vector<RuleCheck> checks;
    std::string error;
    bool valid() const;
    std::string text() const;
};

class RuleService {
  public:
    virtual ~RuleService() = default;
    virtual bool rules_enabled() const = 0;
    virtual std::vector<fs::path> user_rules() const = 0;
    virtual RuleReport validate_rules(std::span<const fs::path>, const std::stop_token&,
                                      const PluginOptions& = {}, const SavedPlugins& = {},
                                      unsigned kib = 1024) const = 0;
};

void remember_options(Settings&, const RuleReport&);
std::string saved_options_text(const SavedPlugins&, std::span<const fs::path>);
void add_plugin_option(PluginOptions&, std::string_view);
void add_rule_file(std::vector<fs::path>&, const fs::path&);
} // namespace devsweep
