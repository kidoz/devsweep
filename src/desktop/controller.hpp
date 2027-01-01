#pragma once
#include "changes.hpp"
#include "options.hpp"
#include <memory>
namespace nk {
class Application;
class Window;
class Dialog;
} // namespace nk
namespace devsweep {
class Session;
class HistoryStore;
class Diagnostics;
class RuleService;
void present_review(nk::Dialog&, nk::Window&);
struct DashboardServices {
    Session& session;
    SettingsStore& settings;
    HistoryStore& history;
    Diagnostics& diagnostics;
    RuleService& rules;
    PackageService& packages;
    ChangeFactory watch = native_changes;
    ChangeFactory watch_rules = rule_changes;
    std::function<std::chrono::steady_clock::time_point()> now = std::chrono::steady_clock::now;
    std::function<void(nk::Dialog&, nk::Window&)> present = present_review;
};
struct Dashboard {
    std::shared_ptr<nk::Dialog> dialog;
};
std::shared_ptr<Dashboard> dashboard(nk::Application&, nk::Window&, Options, DashboardServices);
} // namespace devsweep
