#include "application.hpp"
#include "discovery.hpp"
#include "monitoring.hpp"
#include "registry.hpp"
#include "rule_sources.hpp"
#include "store.hpp"

namespace devsweep {
struct Application::Components {
    NativeFilesystem files;
    NativeProcessRunner runner;
    ProviderRegistry providers{files, runner};
    LocalInventory inventory{providers, lua_rules()};
    LocalCleanup cleanup{providers};
    LocalStore store;
    LocalPackages packages{files, lua_rules(), store};
    MonitoringService monitoring{inventory, store};
    Session session{{.inventory = inventory,
                     .cleanup = cleanup,
                     .monitoring = monitoring,
                     .settings = store,
                     .history = store,
                     .journal = store}};
};

Application::Application() : components(std::make_unique<Components>()) {
}
Application::~Application() = default;
Options Application::parse(int argc, char** argv, bool desktop) {
    return options(argc, argv, components->inventory, components->store, desktop, &rules());
}
PackageService& Application::packages() {
    return components->packages;
}
RuleService& Application::rules() {
    return components->inventory;
}
Session& Application::session() {
    return components->session;
}
SettingsStore& Application::settings() {
    return components->store;
}
HistoryStore& Application::history() {
    return components->store;
}
} // namespace devsweep
