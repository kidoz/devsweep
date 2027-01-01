#pragma once
#include "process.hpp"

namespace devsweep {
std::vector<Finding> caches(Snapshot&, const Tools&, const std::vector<fs::path>&,
                            const ToolCache* selected = nullptr);
void docker(Snapshot&, const Tools&);
void cargo_owners(Snapshot&, const Tools&);
void temporary(Snapshot&, const fs::path& dir, std::stop_token);

PlanItem prepare(const Finding&, const ScanRequest&, const Tools&, Policy);
void execute(const PlanItem&, const Tools&);
PlanItem cargo_preview(const Finding&, const Tools&);
void cargo_execute(const PlanItem&, const Tools&);
void docker_execute(const PlanItem&, const RemoveImage&, const Tools&);
} // namespace devsweep
