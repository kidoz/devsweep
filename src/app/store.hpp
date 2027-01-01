#pragma once
#include "state.hpp"

namespace devsweep {
fs::path state_dir();
class LocalStore final : public StateStore {
  public:
    Settings load_settings() override;
    void save_settings(const Settings&) override;
    std::string history() override;
    void record_snapshot(const Snapshot&) override;
    void record_volume(const Volume&) override;
    std::int64_t journal(const Finding&, const Outcome&, std::int64_t started) override;
};

class CleanupLock {
    int fd = -1;

  public:
    CleanupLock();
    ~CleanupLock();
    CleanupLock(const CleanupLock&) = delete;
};
} // namespace devsweep
