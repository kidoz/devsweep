#pragma once
#include "core.hpp"
namespace devsweep {
DirectoryId identify(const fs::path& root, const fs::path& path);
Volume sample(const fs::path& path, const Settings& settings = {});
using Progress = std::function<void(std::size_t)>;
Inventory scan(const fs::path&, const std::stop_token& = {}, Progress = {},
               const std::set<fs::path>& excluded = {});
Finding measure(const fs::path&, const std::stop_token&, Progress = {}, bool go_build = false);
} // namespace devsweep
