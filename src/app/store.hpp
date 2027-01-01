#pragma once
#include "state.hpp"
#include <mutex>

namespace devsweep {
fs::path state_dir();
class LocalStore final : public SettingsStore, public HistoryStore, public CleanupJournal {
    struct SnapshotWriter;
    std::mutex write_guard;
    std::shared_ptr<SnapshotWriter> writer;

  public:
    Settings load_settings() override;
    void save_settings(SettingsChange) override;
    History read_history() override;
    std::shared_ptr<const Snapshot> cached_inventory(const ScanRequest&,
                                                     const std::stop_token&) override;
    bool record_snapshot(const Snapshot&) override;
    void record_volume(const Volume&) override;
    std::int64_t write_receipt(const Finding&, const Outcome&, std::int64_t started) override;
};

class CleanupLock {
    int fd = -1;

  public:
    CleanupLock();
    ~CleanupLock();
    CleanupLock(const CleanupLock&) = delete;
};
} // namespace devsweep
