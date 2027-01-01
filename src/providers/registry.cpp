#include "registry.hpp"
#include "providers.hpp"
#include <algorithm>

namespace devsweep {
namespace {
struct Detector {
    const char* name;
    bool ScanRequest::* enabled;
    void (*inspect)(Snapshot&, const Tools&);
};

constexpr Detector detectors[] = {
    {"Cargo", &ScanRequest::trust_cargo, cargo_owners},
    {"Docker", &ScanRequest::docker, docker},
    {"Temporary", &ScanRequest::temporary,
     [](Snapshot& snap, const Tools& tools) {
         tools.files.temporary(snap, tools.stop);
         snap.providers["Temporary"] = "Available";
     }},
};
} // namespace

std::vector<Finding> ProviderRegistry::cache_roots(Snapshot& snap, const ScanRequest& req,
                                                   const std::stop_token& stop) const {
    if (!req.caches || stop.stop_requested()) return {};
    return caches(snap, {fs, runner, stop, req.timeout}, req.roots);
}
void ProviderRegistry::enrich(Snapshot& snap, const ScanRequest& req,
                              const std::stop_token& stop) const {
    Tools tools{fs, runner, stop, req.timeout};
    for (const auto& provider : detectors) {
        if (stop.stop_requested()) break;
        if (!(req.*provider.enabled)) continue;
        try {
            provider.inspect(snap, tools);
        } catch (const Timeout& e) {
            snap.interrupted = true;
            snap.providers[provider.name] = e.what();
        } catch (const std::exception& e) {
            snap.providers[provider.name] = e.what();
        }
    }
}
bool ProviderRegistry::image_removed(const Finding& f, std::chrono::milliseconds timeout) const {
    Snapshot observed;
    docker(observed, {fs, runner, {}, timeout});
    return observed.providers["Docker"] == "Available" &&
           std::none_of(observed.rows.begin(), observed.rows.end(),
                        [&](const auto& row) { return row.path == f.path; });
}
} // namespace devsweep
