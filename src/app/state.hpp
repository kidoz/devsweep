#pragma once
#include "core.hpp"

namespace devsweep {
// Reject stale saves so another window cannot silently erase pins.
struct SettingsChange {
    const Settings& previous;
    const Settings& next;
};
class SettingsStore {
  public:
    virtual ~SettingsStore() = default;
    virtual Settings load_settings() = 0;
    virtual void save_settings(SettingsChange) = 0;
};

struct VolumeSample {
    std::time_t time{};
    VolumeId volume{};
    Bytes available{};
};
struct HistoryEntry {
    std::time_t time{};
    std::string kind, path, state, reason;
    SpaceChange space;
};
struct History {
    std::vector<VolumeSample> samples;
    std::vector<HistoryEntry> receipts;
    std::string message;
    std::string text() const;
};

// Monitoring can record samples concurrently with history reads and scans.
class HistoryStore {
  public:
    virtual ~HistoryStore() = default;
    virtual History read_history() = 0;
    // A generation-zero preview is never published as a live scan or used for cleanup.
    virtual std::shared_ptr<const Snapshot> cached_inventory(const ScanRequest&,
                                                             const std::stop_token&) {
        return {};
    }
    // Report whether retained receipts include an uncertain cleanup.
    virtual bool record_snapshot(const Snapshot&) = 0;
    virtual void record_volume(const Volume&) = 0;
};

class CleanupJournal {
  public:
    virtual ~CleanupJournal() = default;
    // A Started write must return a nonzero receipt ID for the final update.
    virtual std::int64_t write_receipt(const Finding&, const Outcome&, std::int64_t started = 0) = 0;
};
} // namespace devsweep
