#pragma once
#include "resources.hpp"
#include "state.hpp"

namespace devsweep {
class MonitoringService {
    VolumeSampler& volumes;
    HistoryStore& history;

  public:
    MonitoringService(VolumeSampler& volumes, HistoryStore& history)
        : volumes(volumes), history(history) {}
    void run(const MonitorOptions&, const std::stop_token&, const EventSink&) const;
};
} // namespace devsweep
