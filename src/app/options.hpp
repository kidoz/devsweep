#pragma once
#include "core.hpp"

namespace devsweep {
class RuleService;
class VolumeSampler;
class SettingsStore;
struct Options {
    std::string command;
    ScanRequest request;
    Policy policy;
    std::vector<std::string> selections;
    bool old_only{}, progress{}, json{}, log_json{};
};
Options options(int argc, char** argv, VolumeSampler&, SettingsStore&, bool desktop = false,
                RuleService* rules = nullptr);
} // namespace devsweep
