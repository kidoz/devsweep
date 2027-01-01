#pragma once
#include "options.hpp"
#include "rule_service.hpp"
#include "session.hpp"
#include "state.hpp"
#include <memory>

namespace devsweep {
// One owner per CLI invocation or desktop window. Workers must finish before destruction.
class Application {
    struct Components;
    std::unique_ptr<Components> components;

  public:
    Application();
    ~Application();
    Options parse(int argc, char** argv, bool desktop = false);
    RuleService& rules();
    PackageService& packages();
    Session& session();
    SettingsStore& settings();
    HistoryStore& history();
};
} // namespace devsweep
