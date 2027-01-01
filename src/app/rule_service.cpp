#include "rule_service.hpp"
#include "discovery.hpp"
#include "registry.hpp"
#include "rule_sources.hpp"
#include <algorithm>

namespace devsweep {
void remember_options(Settings& settings, const RuleReport& report) {
    if (!report.valid()) throw std::runtime_error("Validate plugin options before saving");
    for (const auto& check : report.checks)
        if (check.plugin && !check.configured.empty()) {
            auto& saved = settings.saved_plugins[check.plugin->id];
            if (saved.file != check.file) saved = {check.file, {}};
            for (const auto& [key, value] : check.configured)
                saved.values[key] = value;
        }
}
std::string saved_options_text(const SavedPlugins& saved, std::span<const fs::path> files) {
    std::string text;
    for (const auto& [id, plugin] : saved) {
        if (std::find(files.begin(), files.end(), plugin.file) == files.end()) continue;
        for (const auto& [key, value] : plugin.values)
            text.append(id)
                .append(".")
                .append(key)
                .append("=")
                .append(parameter_text(value))
                .append("\n");
    }
    return text;
}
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
        if (check.error.empty()) result += check.incremental ? "  •  Incremental" : "  •  Full scan";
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
                                          const PluginOptions& options, const SavedPlugins& saved,
                                          unsigned kib) const {
    if (!create_rules) throw std::runtime_error("Lua inventory rules disabled in this build");
    if (paths.empty() || paths.size() > max_rule_files)
        throw std::runtime_error("Select between 1 and 16 rules files");
    RuleReport report;
    PluginBindings bindings(options);
    for (const auto& source : load_sources(providers.files(), paths, stop, false)) {
        if (stop.stop_requested()) throw std::runtime_error("Validation cancelled");
        RuleCheck check;
        check.file = source.file;
        try {
            auto detector = source.create(create_rules, stop, kib);
            check.plugin = detector->plugin;
            check.incremental = detector->incremental;
            for (const auto& [key, value] : detector->parameters)
                check.parameters[key] = parameter_type(value);
            apply_saved(*detector, source.file, saved);
            bindings.bind(*detector);
            if (check.plugin && options.contains(check.plugin->id))
                for (const auto& [key, _] : options.at(check.plugin->id))
                    check.configured.emplace(key, detector->parameters.at(key));
            probe_rule(*detector);
            check.tested = detector->self_test();
        } catch (const std::runtime_error& e) {
            check.error = display(e.what());
        }
        report.checks.push_back(std::move(check));
    }
    if (stop.stop_requested()) throw std::runtime_error("Validation cancelled");
    report.error = bindings.error();
    return report;
}
} // namespace devsweep
