#pragma once
#include "core.hpp"
#include "rules.hpp"
namespace devsweep {
DirectoryId identify(const fs::path& root, const fs::path& path);
Volume sample(const fs::path& path, const Settings& settings = {});
struct BranchRefresh {
    size_t limit{};
    const DirectoryIndex* previous{};
    std::set<fs::path> changes;
    DirectoryIndex next;
    std::set<fs::path> reused;
    size_t hits{};
};
struct WalkControl {
    std::function<void(size_t)> report;
    std::function<void()> pace;
    BranchRefresh* branches{};
    size_t report_batch{256};
};
Inventory scan(const fs::path&, const std::stop_token& = {}, WalkControl = {},
               const std::set<fs::path>& excluded = {}, RuleSet* rules = nullptr);
Finding measure(const fs::path&, const std::stop_token&, WalkControl = {}, bool go_build = false);
} // namespace devsweep
