#pragma once
#include "core.hpp"

namespace devsweep {
// Settings, receipts and history share one backing store. Monitoring can write
// samples concurrently with the UI reading history or the worker recording a scan.
class StateStore {
  public:
    virtual ~StateStore() = default;
    virtual Settings load_settings() = 0;
    virtual void save_settings(const Settings&) = 0;
    virtual std::string history() = 0;
    virtual void record_snapshot(const Snapshot&) = 0;
    virtual void record_volume(const Volume&) = 0;
    // A Started write must return a nonzero receipt ID for the final update.
    virtual std::int64_t journal(const Finding&, const Outcome&, std::int64_t started = 0) = 0;
};
} // namespace devsweep
