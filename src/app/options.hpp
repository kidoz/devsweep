#pragma once
#include "core.hpp"
#include "packages.hpp"

namespace devsweep {
class RuleService;
class VolumeSampler;
class SettingsStore;
struct Options {
    std::string command;
    PackageCommand package;
    ScanRequest request;
    Policy policy;
    std::vector<std::string> selections;
    bool configure{}, old_only{}, progress{}, json{}, log_json{};
};
Options options(int argc, char** argv, VolumeSampler&, SettingsStore&, bool desktop = false,
                RuleService* rules = nullptr);
} // namespace devsweep
