#include "options.hpp"
#include "resources.hpp"
#include "rule_service.hpp"
#include "rules.hpp"
#include "state.hpp"
#include <algorithm>
#include <charconv>
namespace devsweep {
Options options(int argc, char** argv, VolumeSampler& resources, SettingsStore& store, bool desktop,
                RuleService* rules) {
    Options o;
    int i = 1;
    auto next = [&]() -> std::string {
        if (i >= argc) throw std::runtime_error("Missing argument");
        return argv[i++];
    };
    auto number = [&] {
        unsigned n{};
        auto s = next();
        auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
        if (ec != std::errc{} || p != s.data() + s.size() || n > 1000000)
            throw std::runtime_error("Invalid number");
        return n;
    };
    o.command = desktop ? "scan" : next();
    auto& r = o.request;
    if (desktop) r.limits.cache_dirs = 4096;
    bool scan_options = false;
    if (o.command == "plugins") {
        auto action = next();
        if (action == "init" || action == "catalog" || action == "installed" || action == "install" ||
            action == "uninstall" || action == "update" || action == "rollback") {
            o.command = "packages";
            o.package.action = action;
            while (i < argc) {
                auto arg = next();
                if (arg == "--json")
                    o.json = true;
                else if (arg == "--log-json")
                    o.log_json = true;
                else if (arg.starts_with("--"))
                    throw std::runtime_error("Unexpected package option");
                else
                    o.package.arguments.push_back(arg);
            }
            return o;
        }
        if (action == "reset") {
            auto id = next();
            if (!valid_plugin_key(id)) throw std::runtime_error("Expected a plugin ID");
            while (i < argc) {
                auto arg = next();
                if (arg == "--json")
                    o.json = true;
                else if (arg == "--log-json")
                    o.log_json = true;
                else
                    throw std::runtime_error("Unexpected reset option");
            }
            auto settings = store.load_settings();
            auto previous = settings;
            if (!settings.saved_plugins.erase(id))
                throw std::runtime_error("No saved options for " + id);
            store.save_settings({previous, settings});
            o.command = "reset";
            return o;
        }
        o.configure = action == "configure";
        if (action == "validate" || o.configure)
            o.command = "rules";
        else {
            if (!rules || !rules->rules_enabled())
                throw std::runtime_error("Lua inventory rules disabled in this build");
            auto files = rules->user_rules();
            r.settings = store.load_settings();
            auto previous = r.settings;
            if (action != "list" && action != "enable" && action != "disable")
                throw std::runtime_error("Unknown plugins command");
            while (i < argc) {
                auto arg = next();
                if (arg == "--json")
                    o.json = true;
                else if (arg == "--log-json")
                    o.log_json = true;
                else {
                    if (action == "list" || arg.starts_with("--"))
                        throw std::runtime_error("Unexpected plugins argument");
                    auto found = std::find_if(files.begin(), files.end(),
                                              [&](const auto& p) { return p.filename() == arg; });
                    if (found == files.end())
                        throw std::runtime_error("Expected a filename from plugins list");
                    add_rule_file(r.rules, *found);
                    if (action == "enable")
                        r.settings.disabled_rules.erase(arg);
                    else
                        r.settings.disabled_rules.insert(arg);
                }
            }
            if (action == "list")
                r.rules = std::move(files);
            else if (r.rules.empty())
                throw std::runtime_error("Specify a plugin filename");
            if (previous != r.settings) store.save_settings({previous, r.settings});
            return o;
        }
    } else if (o.command == "rules" && next() != "validate")
        throw std::runtime_error("Expected rules validate");
    const bool validate = o.command == "rules";
    r.settings = store.load_settings();
    bool user_rules = false;
    if ((desktop || o.command == "history") && i == argc) return o;
    if (!validate && o.command != "scan" && o.command != "clean" && o.command != "monitor" &&
        o.command != "preview" && o.command != "history")
        throw std::runtime_error("Unknown command");
    const auto previous = r.settings;
    bool persist = false;
    std::optional<Bytes> target;
    while (i < argc) {
        auto arg = next();
        if (!desktop && arg == "--json")
            o.json = true;
        else if (arg == "--log-json")
            o.log_json = true;
        else if (o.command == "history")
            throw std::runtime_error("Unknown history option");
        else if (arg == "--plugin-option" && o.command != "monitor")
            add_plugin_option(r.plugin_options, next());
        else if (arg == "--rules" && o.command != "monitor") {
            auto file = next();
            if (file.starts_with("--")) throw std::runtime_error("Missing rules file");
            add_rule_file(r.rules, file);
        } else if (arg == "--user-rules" && o.command != "monitor") {
            if (user_rules) throw std::runtime_error("Duplicate --user-rules");
            user_rules = true;
        } else if (validate) {
            if (arg.starts_with('-')) throw std::runtime_error("Unknown validation option " + arg);
            add_rule_file(r.rules, arg);
        } else if (arg == "--profile-plugins" && o.command != "monitor")
            r.profile_plugins = true;
        else if (o.command == "scan" && arg == "--scan-background") {
            scan_options = true;
            r.limits.background = true;
        } else if (o.command == "scan" && arg == "--scan-adaptive") {
            scan_options = true;
            r.limits.adaptive = true;
        } else if (o.command == "scan" &&
                   (arg == "--scan-workers" || arg == "--scan-rate" || arg == "--lua-memory-kib" ||
                    (desktop && arg == "--scan-cache-dirs"))) {
            scan_options = true;
            auto value = number();
            if (arg == "--scan-workers") {
                if (value < 1 || value > ScanLimits::max_workers)
                    throw std::runtime_error("Scan workers must be between 1 and " +
                                             std::to_string(ScanLimits::max_workers));
                r.limits.workers = value;
            } else if (arg == "--scan-rate") {
                r.limits.entries_per_second = value;
            } else if (arg == "--lua-memory-kib") {
                if (value < 64 || value > 1024)
                    throw std::runtime_error("Lua memory must be 64 to 1024 KiB");
                r.limits.lua_kib = value;
            } else {
                if (value > 65536) throw std::runtime_error("Scan cache must be 0 to 65536 directories");
                r.limits.cache_dirs = value;
            }
        } else if (arg == "--caches")
            r.caches = true;
        else if (arg == "--docker")
            r.docker = true;
        else if (arg == "--temp")
            r.temporary = true;
        else if (arg == "--trust-cargo")
            r.trust_cargo = true;
        else if (arg == "--progress")
            o.progress = true;
        else if (arg == "--days") {
            o.policy.days = number();
            o.old_only = true;
        } else if (arg == "--monitor-seconds") {
            r.settings.monitor_interval = std::chrono::seconds(number());
            if (!Settings::valid_interval(r.settings.monitor_interval))
                throw std::runtime_error("Monitor interval must be 5 to 86400 seconds");
            persist = true;
        } else if (arg == "--timeout-ms") {
            r.timeout = std::chrono::milliseconds(number());
        } else if (arg == "--select")
            o.selections.push_back(next());
        else if (arg == "--target-gib") {
            target = number() * GiB;
            persist = true;
        } else if (arg == "--pin" || arg == "--unpin") {
            auto path = fs::weakly_canonical(fs::absolute(next()));
            if (arg == "--pin")
                r.settings.pins.insert(path);
            else
                r.settings.pins.erase(path);
            persist = true;
        } else if (arg.starts_with('-'))
            throw std::runtime_error("Unknown option " + arg);
        else
            r.roots.emplace_back(fs::canonical(arg));
    }
    if ((validate || user_rules || !r.rules.empty()) && (!rules || !rules->rules_enabled()))
        throw std::runtime_error("Lua inventory rules disabled in this build");
    if (user_rules || (validate && r.rules.empty())) {
        auto files = rules->user_rules();
        if (files.empty()) throw std::runtime_error("No user rules or installed plugins found");
        for (const auto& file : files)
            if (!r.settings.disabled_rules.contains(file.filename())) add_rule_file(r.rules, file);
        if (validate && r.rules.empty()) throw std::runtime_error("No enabled plugins");
    }
    if (o.configure && r.plugin_options.empty())
        throw std::runtime_error("Provide --plugin-option ID.KEY=VALUE");
    if (r.rules.empty() && !r.plugin_options.empty())
        throw std::runtime_error("Select rules for plugin options");
    if (validate || o.command == "history" ||
        (desktop && r.roots.empty() && !persist &&
         (scan_options || user_rules || !r.rules.empty() || (o.log_json && argc == 2))))
        return o;
    if (r.roots.empty() || ((o.command == "clean" || o.command == "preview") && o.selections.empty()))
        throw std::runtime_error("Specify roots and explicitly select cleanup items");
    for (auto& path : r.roots) {
        auto v = resources.volume(path);
        if (target) r.settings.targets[v.id] = *target;
    }
    if (persist) store.save_settings({previous, r.settings});
    return o;
}
} // namespace devsweep
