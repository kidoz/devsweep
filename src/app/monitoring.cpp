#include "monitoring.hpp"
#include <condition_variable>
#include <mutex>
namespace devsweep {
void MonitoringService::run(const MonitorOptions& opts, const std::stop_token& stop,
                            const EventSink& sink) const {
    Alerts alerts;
    std::mutex mutex;
    std::condition_variable_any cv;
    while (!stop.stop_requested()) {
        std::set<VolumeId> seen;
        for (auto& path : opts.roots) {
            if (stop.stop_requested()) break;
            try {
                auto v = volumes.volume(path);
                if (!seen.insert(v.id).second) continue;
                bool was_low = alerts.active(v.id);
                bool entered = alerts.entered(v, opts);
                sink({0,
                      entered                           ? "Low space"
                      : was_low && !alerts.active(v.id) ? "Recovered"
                                                        : "Sample",
                      0, v});
                try {
                    history.record_volume(v);
                } catch (const std::exception&) {
                    // Keep sampling the other volumes if history is suspended.
                    continue;
                }
            } catch (const std::exception& e) {
                sink({0, e.what()});
            }
        }
        std::unique_lock lock(mutex);
        cv.wait_for(lock, stop, opts.interval, [] { return false; });
    }
}
} // namespace devsweep
