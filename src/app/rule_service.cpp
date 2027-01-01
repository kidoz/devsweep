#include "rule_service.hpp"
#include "discovery.hpp"
#include "registry.hpp"
#include <algorithm>

namespace devsweep {
void add_plugin_option(PluginOptions& options, std::string_view assignment) {
    auto dot = assignment.find('.');
    auto equals = assignment.find('=');
    if (equals == assignment.npos || dot >= equals || !valid_plugin_key(assignment.substr(0, dot)) ||
        !valid_plugin_key(assignment.substr(dot + 1, equals - dot - 1)) ||
        !valid_plugin_text(assignment.substr(equals + 1)))
        throw std::runtime_error("Expected plugin option id.key=value");
    auto& params = options[std::string(assignment.substr(0, dot))];
    if (options.size() > max_rule_files || params.size() >= max_plugin_parameters)
        throw std::runtime_error("Too many plugin options");
    if (!params.emplace(assignment.substr(dot + 1, equals - dot - 1), assignment.substr(equals + 1))
             .second)
        throw std::runtime_error("Duplicate plugin option");
}

void add_rule_file(std::vector<fs::path>& files, const fs::path& path) {
    if (path.empty()) throw std::runtime_error("Missing rules file");
    auto file = fs::absolute(path);
    // Resolve parent aliases without following the final component of the script.
    std::error_code ec;
    auto parent = fs::canonical(file.parent_path(), ec);
    if (!ec) file = parent / file.filename();
    if (std::find(files.begin(), files.end(), file) != files.end())
        throw std::runtime_error("Duplicate rules file " + display(file.string()));
    if (files.size() >= max_rule_files)
        throw std::runtime_error("Select at most " + std::to_string(max_rule_files) + " rules files");
    files.push_back(std::move(file));
}

bool RuleReport::valid() const {
    return error.empty() && !checks.empty() &&
           std::all_of(checks.begin(), checks.end(),
                       [](const auto& check) { return check.error.empty(); });
}

std::string RuleReport::text() const {
    std::string result;
    if (!error.empty()) result = error + '\n';
    for (const auto& check : checks) {
        result +=
            check.error.empty() ? "OK  •  API " + std::to_string(check.api_version()) : check.error;
        if (check.plugin) {
            result += "  •  " + check.plugin->name + " (" + check.plugin->id + " " +
                      check.plugin->version + ")";
            if (check.tested) result += "  •  Test passed";
            for (const auto& [key, type] : check.parameters)
                result.append("  ").append(key).append(" (").append(type).append(")");
        }
        result += "  •  " + display(check.file.string()) + '\n';
    }
    return result;
}

std::vector<fs::path> LocalInventory::user_rules() const {
    return providers.files().user_rules();
}

RuleReport LocalInventory::validate_rules(std::span<const fs::path> paths, const std::stop_token& stop,
                                          const PluginOptions& options) const {
    if (!create_rules) throw std::runtime_error("Lua inventory rules disabled in this build");
    if (paths.empty() || paths.size() > max_rule_files)
        throw std::runtime_error("Select between 1 and 16 rules files");
    RuleReport report;
    PluginBindings bindings(options);
    for (const auto& path : paths) {
        if (stop.stop_requested()) throw std::runtime_error("Validation cancelled");
        RuleCheck check;
        check.file = path;
        try {
            auto source = providers.files().read_regular(path, max_rule_source);
            auto detector = create_rules(source, stop);
            if (!detector) throw std::runtime_error("Missing Lua detector");
            check.plugin = detector->plugin;
            for (const auto& [key, value] : detector->parameters)
                check.parameters[key] = std::holds_alternative<bool>(value)  ? "boolean"
                                        : std::holds_alternative<int>(value) ? "integer"
                                                                             : "string";
            bindings.bind(*detector);
            // Probe both empty and populated marker tables. A real scan checks every return value.
            detector->detect("sample", {}, {});
            constexpr RuleMarkers present{UINT32_MAX, UINT32_MAX};
            detector->detect("sample", present, present);
            check.tested = detector->self_test();
        } catch (const std::runtime_error& e) {
            check.error = display(e.what());
        }
        report.checks.push_back(std::move(check));
    }
    report.error = bindings.error();
    return report;
}
} // namespace devsweep
