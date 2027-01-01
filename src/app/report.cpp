#include "report.hpp"
#include "rule_service.hpp"
#include <json.h>
#include <memory>
#include <mutex>

namespace devsweep {
namespace {
using Object = json_object*;
using Document = std::unique_ptr<json_object, decltype(&json_object_put)>;
void put(Object obj, const char* key, Object value) {
    json_object_object_add(obj, key, value);
}
void put(Object obj, const char* key, const std::string& value) {
    put(obj, key, json_object_new_string_len(value.data(), static_cast<int>(value.size())));
}
void number(Object obj, const char* key, std::optional<Bytes> value) {
    put(obj, key, value ? json_object_new_uint64(*value) : nullptr);
}
void space_change(Object row, const SpaceChange& space) {
    number(row, "estimated_bytes", space.estimated);
    number(row, "before_bytes", space.before);
    number(row, "after_bytes", space.after);
    auto change = space.delta();
    put(row, "available_delta_bytes", change ? json_object_new_int64(*change) : nullptr);
}
void flag(Object obj, const char* key, bool value) {
    put(obj, key, json_object_new_boolean(value));
}
Object list(Object obj, const char* key) {
    auto array = json_object_new_array();
    put(obj, key, array);
    return array;
}
Object item(Object array) {
    auto obj = json_object_new_object();
    json_object_array_add(array, obj);
    return obj;
}
Document document(const std::string& type) {
    Document doc(json_object_new_object(), json_object_put);
    number(doc.get(), "schema_version", 1);
    put(doc.get(), "type", type);
    return doc;
}
std::string encode(const Document& doc) {
    // POSIX filenames may contain non-UTF-8 bytes. Keep the stream valid JSON.
    std::string_view result = json_object_to_json_string_ext(doc.get(), JSON_C_TO_STRING_PLAIN);
    std::string encoded;
    size_t start = 0;
    for (size_t i = 0; i < result.size();) {
        auto first = static_cast<unsigned char>(result[i]);
        if (first < 128) {
            ++i;
            continue;
        }
        size_t length = first < 194 || first > 244 ? 0 : first < 224 ? 2 : first < 240 ? 3 : 4;
        bool valid = length && length <= result.size() - i;
        for (size_t j = 1; valid && j < length; ++j) {
            auto next = static_cast<unsigned char>(result[i + j]);
            valid = next >= 128 && next < 192 &&
                    (j != 1 || !((first == 224 && next < 160) || (first == 237 && next >= 160) ||
                                 (first == 240 && next < 144) || (first == 244 && next >= 144)));
        }
        if (valid)
            i += length;
        else {
            encoded.append(result.substr(start, i - start));
            encoded.append("\xef\xbf\xbd");
            start = ++i;
        }
    }
    encoded.append(result.substr(start));
    return encoded;
}
void paths(Object obj, const char* name, const std::vector<fs::path>& values) {
    auto array = list(obj, name);
    for (const auto& path : values)
        json_object_array_add(array, json_object_new_string(path.c_str()));
}
void volume(Object obj, const Volume& v) {
    number(obj, "volume", v.id);
    put(obj, "root", v.root.string());
    number(obj, "capacity_bytes", v.capacity);
    number(obj, "available_bytes", v.available);
    number(obj, "target_bytes", v.target);
    number(obj, "gap_bytes", v.gap());
}
void identity(Object obj, const PluginIdentity& plugin) {
    auto provider = json_object_new_object();
    put(obj, "plugin", provider);
    put(provider, "id", plugin.id);
    put(provider, "name", plugin.name);
    put(provider, "version", plugin.version);
    number(provider, "api_version", plugin_api_version);
}
void snapshot(Object obj, const Snapshot& s, const Options& options) {
    Object reports = nullptr;
    auto profiles = s.profiled ? list(obj, "plugin_profiles") : nullptr;
    for (const auto& [id, run] : s.plugins) {
        if (!run.advice.summary.empty()) {
            if (!reports) reports = list(obj, "plugin_reports");
            auto row = item(reports);
            put(row, "id", id);
            put(row, "summary", run.advice.summary);
            if (!run.advice.recommendation.empty())
                put(row, "recommendation", run.advice.recommendation);
            number(row, "matches", run.totals.matches);
            number(row, "allocated_bytes", run.totals.allocated);
            number(row, "logical_bytes", run.totals.logical);
        }
        if (profiles) {
            auto row = item(profiles);
            put(row, "id", id);
            number(row, "calls", run.calls);
            number(row, "elapsed_ns", run.elapsed_ns);
            number(row, "peak_bytes", run.peak_bytes);
        }
    }
    number(obj, "generation", s.generation);
    number(obj, "started", s.started);
    number(obj, "finished", s.finished);
    number(obj, "errors", s.errors);
    number(obj, "entries", s.entries);
    number(obj, "links_skipped", s.links_skipped);
    number(obj, "mounts_skipped", s.mounts_skipped);
    flag(obj, "interrupted", s.interrupted);
    paths(obj, "roots", s.roots);
    auto issues = list(obj, "issues");
    for (const auto& issue : s.issues)
        json_object_array_add(issues, json_object_new_string(issue.c_str()));
    auto providers = json_object_new_object();
    put(obj, "providers", providers);
    for (const auto& [name, status] : s.providers)
        put(providers, name.c_str(), status);
    auto volumes = list(obj, "volumes");
    for (const auto& [_, v] : s.volumes)
        volume(item(volumes), v);
    auto rows = list(obj, "resources");
    for (const auto& f : s.rows) {
        if (!matches_age(f, options)) continue;
        auto row = item(rows);
        put(row, "kind", f.kind);
        if (f.plugin) {
            identity(row, f.plugin->provider);
            put(row, "classification", f.plugin->classification);
            number(row, "score", f.plugin->score);
        }
        put(row, "path", f.path.string());
        paths(row, "owners", f.owners);
        put(row, "evidence", f.evidence);
        put(row, "consequence", f.consequence);
        put(row, "status",
            f.status() == "Review" && !eligible(f, options.policy) ? "Recent" : f.status());
        flag(row, "eligible", !s.errors && !s.interrupted && eligible(f, options.policy));
        flag(row, "partial", f.partial);
        flag(row, "pinned", f.pinned);
        const char* category = f.category == Category::Projects ? "projects"
                               : f.category == Category::Caches ? "caches"
                               : f.category == Category::Docker ? "docker"
                                                                : "temporary";
        put(row, "category", category);
        number(row, "volume", f.category == Category::Docker ? std::nullopt : std::optional(f.volume()));
        number(row, "latest", f.latest ? std::optional(f.latest) : std::nullopt);
        number(row, "allocated_bytes", f.size_known ? std::optional(f.allocated) : std::nullopt);
        number(row, "logical_bytes", f.size_known ? std::optional(f.logical) : std::nullopt);
        number(row, "estimated_bytes", f.action ? std::optional(f.recovery) : std::nullopt);
    }
}
} // namespace
bool matches_age(const Finding& f, const Options& o) {
    return !o.old_only || (f.latest && f.latest <= std::time(nullptr) - 86400LL * o.policy.days);
}
void Diagnostics::event(const char* type, size_t count, const char* status,
                        const std::string& provider) {
    std::lock_guard lock(guard);
    auto doc = document(type);
    number(doc.get(), "time", now());
    put(doc.get(), "status", status);
    number(doc.get(), "count", count);
    if (!provider.empty()) put(doc.get(), "provider", provider);
    output << encode(doc) << '\n';
}
void Diagnostics::scan(const Snapshot& s) {
    for (const auto& [name, value] : s.providers) {
        if (name.starts_with("Lua/")) continue;
        event("provider", 0,
              value == "Available"            ? "available"
              : value == "No populated cache" ? "empty"
                                              : "limited",
              name);
    }
    event("scan", s.rows.size(), s.interrupted ? "interrupted" : s.errors ? "partial" : "complete");
}
void Diagnostics::cleanup(const Receipt& receipt) {
    for (const auto& out : receipt)
        event("cleanup", 1, out.state.c_str());
}
std::string error_report(const char* message) {
    auto doc = document("error");
    put(doc.get(), "message", message);
    return encode(doc);
}
std::string report(const Event& e) {
    auto doc = document("monitor");
    put(doc.get(), "message", e.message);
    number(doc.get(), "time", std::time(nullptr));
    if (e.sample) volume(doc.get(), *e.sample);
    return encode(doc);
}
std::string plugin_notes(const Snapshot& s) {
    std::string notes;
    for (const auto& [id, run] : s.plugins) {
        if (!run.advice.summary.empty()) notes += id + " • " + run.advice.summary + "\n";
        if (!run.advice.recommendation.empty())
            notes += "Recommendation • " + run.advice.recommendation + "\n";
        if (s.profiled)
            notes += id + " • " + std::to_string(run.calls) + " calls • " +
                     std::to_string(run.elapsed_ns) + " ns • " + std::to_string(run.peak_bytes) +
                     " bytes peak\n";
    }
    return notes;
}
std::string report(const PackageResult& result) {
    auto doc = document("packages");
    put(doc.get(), "action", result.action);
    auto entries = list(doc.get(), "packages");
    for (const auto& entry : result.entries) {
        auto row = item(entries);
        put(row, "path", entry.file.string());
        flag(row, "installed", entry.installed);
        if (!entry.installed_version.empty()) put(row, "installed_version", entry.installed_version);
        if (!entry.rollback_version.empty()) put(row, "rollback_version", entry.rollback_version);
        flag(row, "compatible", entry.error.empty());
        if (!entry.error.empty()) put(row, "error", entry.error);
        if (entry.manifest) {
            const auto& m = *entry.manifest;
            put(row, "id", m.plugin.id);
            put(row, "name", m.plugin.name);
            put(row, "version", m.plugin.version);
            number(row, "api_version", m.api);
            auto deps = list(row, "requires");
            for (const auto& [key, version] : m.dependencies)
                json_object_array_add(
                    deps, json_object_new_string(std::string(key).append("@").append(version).c_str()));
        }
    }
    return encode(doc);
}
std::string plugin_report(const ScanRequest& request) {
    auto doc = document("plugins");
    auto entries = list(doc.get(), "plugins");
    for (const auto& path : request.rules) {
        auto row = item(entries);
        put(row, "file", path.filename().string());
        flag(row, "enabled", !request.settings.disabled_rules.contains(path.filename()));
    }
    return encode(doc);
}
std::string report(const RuleReport& result) {
    auto doc = document("rules");
    auto root = doc.get();
    number(root, "api_version", plugin_api_version);
    if (!result.error.empty()) put(root, "error", result.error);
    flag(root, "valid", result.valid());
    auto entries = list(root, "rules");
    for (const auto& check : result.checks) {
        auto row = item(entries);
        put(row, "path", check.file.string());
        if (check.error.empty()) {
            number(row, "api_version", check.api_version());
            flag(row, "incremental", check.incremental);
        }
        if (check.plugin) {
            identity(row, *check.plugin);
            if (check.tested) flag(row, "test_passed", true);
            auto params = json_object_new_object();
            put(row, "parameters", params);
            for (const auto& [key, type] : check.parameters)
                put(params, key.c_str(), type);
        }
        flag(row, "valid", check.error.empty());
        put(row, "error", check.error);
    }
    return encode(doc);
}
std::string report(const History& history) {
    auto doc = document("history");
    put(doc.get(), "message", history.message);
    auto samples = list(doc.get(), "samples");
    for (const auto& s : history.samples) {
        auto row = item(samples);
        number(row, "time", s.time);
        number(row, "volume", s.volume);
        number(row, "available_bytes", s.available);
    }
    auto receipts = list(doc.get(), "receipts");
    for (const auto& r : history.receipts) {
        auto row = item(receipts);
        number(row, "time", r.time);
        put(row, "kind", r.kind);
        put(row, "path", r.path);
        put(row, "state", r.state);
        put(row, "reason", r.reason);
        space_change(row, r.space);
    }
    return encode(doc);
}
std::string report(const Options& o, const Snapshot& s, const Plan* plan, const Receipt* receipt,
                   const Snapshot* after, bool cancelled) {
    auto doc = document(o.command);
    auto root = doc.get();
    snapshot(root, s, o);
    if (plan) {
        number(root, "revision", plan->revision);
        flag(root, "cancelled", cancelled);
        auto items = list(root, "items");
        for (const auto& action : plan->items) {
            auto row = item(items);
            put(row, "path", action.finding.path.string());
            put(row, "kind", action.finding.kind);
            put(row, "consequence", action.finding.consequence);
            put(row, "executable", action.executable.string());
            paths(row, "scope", action.scope);
        }
        auto estimates = list(root, "estimates");
        for (const auto& [id, bytes] : plan->estimates) {
            auto row = item(estimates);
            number(row, "volume", id);
            number(row, "estimated_bytes", bytes);
        }
    }
    if (receipt) {
        auto outcomes = list(root, "outcomes");
        for (const auto& out : *receipt) {
            auto row = item(outcomes);
            put(row, "path", out.resource.string());
            put(row, "state", out.state);
            put(row, "reason", out.reason);
            number(row, "time", out.time);
            space_change(row, out.space);
        }
    }
    if (after) {
        auto post = json_object_new_object();
        put(root, "after", post);
        snapshot(post, *after, o);
    }
    return encode(doc);
}
} // namespace devsweep
