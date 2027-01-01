#pragma once
#include "core.hpp"

namespace devsweep {
struct PackageCommand {
    std::string action;
    std::vector<std::string> arguments;
};
struct PackageManifest {
    PluginIdentity plugin;
    int api{};
    std::map<std::string, std::string> dependencies;
};
struct PackageEntry {
    fs::path file;
    std::optional<PackageManifest> manifest;
    std::string error;
    bool installed{};
    std::string installed_version{}, rollback_version{};
};
struct PackageResult {
    std::string action;
    std::vector<PackageEntry> entries;
    std::string text() const;
};
class PackageService {
  public:
    virtual ~PackageService() = default;
    virtual PackageResult execute(const PackageCommand&) const = 0;
};
} // namespace devsweep
