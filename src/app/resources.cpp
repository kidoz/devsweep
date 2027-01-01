#include "discovery.hpp"
#include "inventory.hpp"
#include "providers.hpp"
#include <algorithm>

namespace devsweep {
Volume LocalResources::volume(const fs::path& path) {
    return sample(fs::canonical(path));
}
PlanItem LocalResources::prepare(const Finding& f, const ScanRequest& request, std::stop_token stop,
                                 Policy policy) {
    return devsweep::prepare(f, request, {stop, request.timeout}, policy);
}
void LocalResources::execute(const PlanItem& item, std::stop_token stop,
                             std::chrono::milliseconds timeout) {
    devsweep::execute(item, {stop, timeout});
}
Bytes LocalResources::available(const Finding& f) {
    return fs::space(f.path.parent_path()).available;
}
Verification LocalResources::verify(const Finding& f, std::chrono::milliseconds timeout) {
    // Even cancelled operations may have changed the resource. Observe with a fresh token.
    if (f.category == Category::Docker) {
        Snapshot observed;
        docker(observed, {{}, timeout});
        if (observed.providers["Docker"] != "Available" ||
            std::any_of(observed.rows.begin(), observed.rows.end(),
                        [&](auto& row) { return row.path == f.path; }))
            return {false, "Image still present"};
        return {true, {}};
    }
    if (!fs::exists(f.path)) return {true, {}};
    auto remaining = measure(f.path, {}, {}, f.kind == "Go build");
    return {!remaining.partial && remaining.recovery == 0 && !remaining.unsafe,
            size_label(remaining.allocated) + " remains"};
}
} // namespace devsweep
