#include "discovery.hpp"
#include "registry.hpp"

namespace devsweep {
Volume LocalInventory::volume(const fs::path& path) {
    return providers.files().sample(providers.files().canonical(path));
}
PlanItem LocalCleanup::prepare(const Finding& f, const ScanRequest& request, const std::stop_token& stop,
                               Policy policy) {
    return providers.prepare(f, request, stop, policy);
}
void LocalCleanup::execute(const PlanItem& item, const std::stop_token& stop,
                           std::chrono::milliseconds timeout) {
    providers.execute(item, stop, timeout);
}
Bytes LocalCleanup::available(const Finding& f) {
    const auto& files = providers.files();
    auto volume = files.sample(files.exists(f.path) ? f.path : f.path.parent_path());
    if (volume.id != f.volume()) throw std::runtime_error("Resource volume changed");
    return volume.available;
}
Verification LocalCleanup::verify(const Finding& f, std::chrono::milliseconds timeout) {
    // Even cancelled operations may have changed the resource. Observe with a fresh token.
    if (f.category == Category::Docker) {
        if (!providers.image_removed(f, timeout)) return {false, "Image still present"};
        return {true, {}};
    }
    if (!providers.files().exists(f.path)) return {true, {}};
    auto remaining = providers.files().measure(f.path, {}, {}, f.kind == "Go build");
    return {!remaining.partial && remaining.recovery == 0 && !remaining.unsafe,
            size_label(remaining.allocated) + " remains"};
}
} // namespace devsweep
