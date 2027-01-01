#pragma once
#include "process.hpp"

namespace devsweep {
std::vector<Finding> caches(Snapshot&, const Tools&, const std::vector<fs::path>&,
                            const ToolCache* selected = nullptr);
void docker(Snapshot&, const Tools&);
void cargo_owners(Snapshot&, const Tools&);
PlanItem cargo_preview(const Finding&, const Tools&);
void cargo_execute(const PlanItem&, const Tools&);
void docker_execute(const PlanItem&, const RemoveImage&, const Tools&);
} // namespace devsweep
