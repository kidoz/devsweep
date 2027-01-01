#include "rule_service.hpp"
#include "discovery.hpp"
#include "registry.hpp"
#include <algorithm>

namespace devsweep {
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
    return !checks.empty() && std::all_of(checks.begin(), checks.end(),
                                          [](const auto& check) { return check.error.empty(); });
}

std::string RuleReport::text() const {
    std::string result;
    for (const auto& check : checks) {
        result += check.error.empty() ? "OK  •  API " + std::to_string(rule_api_version) : check.error;
        result += "  •  " + display(check.file.string()) + '\n';
    }
    return result;
}

std::vector<fs::path> LocalInventory::user_rules() const {
    return providers.files().user_rules();
}

RuleReport LocalInventory::validate_rules(std::span<const fs::path> paths,
                                          const std::stop_token& stop) const {
    if (!create_rules) throw std::runtime_error("Lua inventory rules disabled in this build");
    if (paths.empty() || paths.size() > max_rule_files)
        throw std::runtime_error("Select between 1 and 16 rules files");
    RuleReport report;
    for (const auto& path : paths) {
        if (stop.stop_requested()) throw std::runtime_error("Validation cancelled");
        RuleCheck check{path, {}};
        try {
            auto source = providers.files().read_regular(path, max_rule_source);
            auto detector = create_rules(source, stop);
            // Probe both empty and populated marker tables. A real scan checks every return value.
            detector->detect("sample", {}, {});
            constexpr RuleMarkers present{UINT32_MAX, UINT32_MAX};
            detector->detect("sample", present, present);
        } catch (const std::runtime_error& e) {
            check.error = display(e.what());
        }
        report.checks.push_back(std::move(check));
    }
    return report;
}
} // namespace devsweep
