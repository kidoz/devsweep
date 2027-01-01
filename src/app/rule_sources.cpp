#include "rule_sources.hpp"
#include "filesystem.hpp"
#include "tool_json.hpp"
#include <algorithm>
#include <stdexcept>

namespace devsweep {
std::optional<PackageManifest> read_manifest(std::string_view source) {
    constexpr std::string_view prefix = "-- devsweep-package ";
    if (!source.starts_with("-- devsweep-package")) return {};
    auto line = source.substr(0, source.find('\n'));
    if (!line.starts_with(prefix) || line.size() > 4096 || line.find('\0') != line.npos)
        throw std::runtime_error("Invalid package header");
    auto doc = parse(std::string(line.substr(prefix.size())));
    auto obj = doc.get();
    if (!json_object_is_type(obj, json_type_object) || json_object_object_length(obj) != 6)
        throw std::runtime_error("Invalid manifest fields");
    auto integer = [&](const char* key) {
        auto n = field(obj, key);
        if (!json_object_is_type(n, json_type_int) || json_object_get_int64(n) < 1 ||
            json_object_get_int64(n) > 9999)
            throw std::runtime_error("Invalid manifest integer");
        return json_object_get_int(n);
    };
    if (integer("format") != 1) throw std::runtime_error("Unsupported package format");
    PackageManifest data;
    data.api = integer("api_version");
    data.plugin = {value(obj, "id"), value(obj, "name"), value(obj, "version")};
    if (!valid_plugin_key(data.plugin.id) || !valid_version(data.plugin.version) ||
        !valid_plugin_label(data.plugin.name))
        throw std::runtime_error("Invalid package identity");
    auto deps = array(obj, "requires");
    if (deps.size() >= max_rule_files) throw std::runtime_error("Too many dependencies");
    for (auto dep : deps) {
        if (!json_object_is_type(dep, json_type_string)) throw std::runtime_error("Expected id@version");
        std::string spec(json_object_get_string(dep),
                         static_cast<size_t>(json_object_get_string_len(dep)));
        auto split = spec.find('@');
        if (split == spec.npos || !valid_plugin_key(spec.substr(0, split)) ||
            !valid_version(spec.substr(split + 1)) ||
            !data.dependencies.emplace(spec.substr(0, split), spec.substr(split + 1)).second)
            throw std::runtime_error("Invalid or duplicate package dependency");
    }
    return data;
}

std::unique_ptr<InventoryRules> RuleSource::create(const RuleFactory& factory,
                                                   const std::stop_token& stop, unsigned kib) const {
    if (!error.empty()) throw std::runtime_error(error);
    auto runtime = factory(code, stop, kib);
    if (!runtime) throw std::runtime_error("Missing Lua detector");
    if (manifest && runtime->plugin != manifest->plugin)
        throw std::runtime_error("Plugin identity does not match package manifest");
    return runtime;
}

// Packages declare co-requisites. Check the graph without running Lua or reordering detectors.
void resolve_dependencies(std::vector<RuleSource>& sources) {
    std::map<std::string, RuleSource*> packages;
    for (auto& s : sources) {
        if (!s.manifest || !s.error.empty()) continue;
        auto& m = *s.manifest;
        if (m.api != plugin_api_version)
            s.error = "Incompatible package API";
        else if (!packages.emplace(m.plugin.id, &s).second)
            s.error = "Duplicate package ID";
    }
    std::set<std::string> visiting, done;
    auto visit = [&](auto&& recurse, RuleSource& s) -> void {
        const auto& id = s.manifest->plugin.id;
        if (done.contains(id) || !s.error.empty()) return;
        if (!visiting.insert(id).second) {
            s.error = "Circular package dependency";
            return;
        }
        for (const auto& [key, version] : s.manifest->dependencies) {
            auto dep = packages.find(key);
            if (dep == packages.end() || dep->second->manifest->plugin.version != version) {
                s.error = std::string("Requires ").append(key).append("@").append(version);
                break;
            }
            recurse(recurse, *dep->second);
            if (!dep->second->error.empty()) {
                if (s.error.empty()) s.error = "Unavailable dependency " + key;
                break;
            }
        }
        visiting.erase(id);
        done.insert(id);
    };
    for (auto& [_, s] : packages)
        visit(visit, *s);
}

std::vector<RuleSource> load_sources(const Filesystem& files, std::span<const fs::path> paths,
                                     const std::stop_token& stop, bool scanning) {
    std::vector<RuleSource> result;
    for (const auto& file : paths) {
        if (stop.stop_requested()) break;
        auto& source = result.emplace_back();
        source.file = file;
        try {
            source.code = files.read_regular(file, max_rule_source);
        } catch (const std::runtime_error& e) {
            if (scanning && paths.size() == 1) throw;
            source.error = e.what();
            continue;
        }
        try {
            source.manifest = read_manifest(source.code);
            auto dir = file.parent_path();
            if (dir.filename() == "plugins" && dir.parent_path().filename() == ".devsweep" &&
                (!source.manifest || source.manifest->plugin.id != file.stem()))
                throw std::runtime_error("Invalid managed package");
        } catch (const std::runtime_error& e) {
            source.error = e.what();
        }
    }
    resolve_dependencies(result);
    return result;
}

void probe_rule(InventoryRules& runtime) {
    runtime.detect("sample", {}, {});
    constexpr RuleMarkers present{UINT32_MAX, UINT32_MAX};
    runtime.detect("sample", present, present);
    if (runtime.reporting) {
        runtime.report({});
        runtime.report({1, 4096, 128});
    }
}
} // namespace devsweep
