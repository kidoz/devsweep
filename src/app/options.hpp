#pragma once
#include "core.hpp"

namespace devsweep {
class Resources;
class StateStore;
struct Options {
    std::string command;
    ScanRequest request;
    Policy policy;
    std::vector<std::string> selections;
    bool old_only{}, progress{};
};
Options options(int argc, char** argv, Resources&, StateStore&, bool desktop = false);
} // namespace devsweep
