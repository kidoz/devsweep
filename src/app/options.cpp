#include "options.hpp"
#include "resources.hpp"
#include "state.hpp"
#include <charconv>
namespace devsweep {
Options options(int argc, char** argv, VolumeSampler& resources, SettingsStore& store, bool desktop) {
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
    r.settings = store.load_settings();
    if ((desktop || o.command == "history") && i == argc) return o;
    if (o.command != "scan" && o.command != "clean" && o.command != "monitor" &&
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
        else if (arg == "--rules") {
            if (r.rules || o.command == "monitor")
                throw std::runtime_error("Specify one rules file for inventory");
            auto file = next();
            if (file.empty()) throw std::runtime_error("Missing rules file");
            r.rules = fs::absolute(file);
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
    if (o.command == "history" || (desktop && r.roots.empty() && o.log_json && argc == 2)) return o;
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
