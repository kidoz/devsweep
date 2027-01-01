#pragma once
#include "core.hpp"
#include <atomic>
#include <memory>
#include <thread>

namespace devsweep {
// VCS marker creation itself still matters for cleanup eligibility.
bool internal_change(std::string_view path);
class ChangeSource {
  public:
    virtual ~ChangeSource() = default;
    virtual bool active() const = 0;
    virtual bool changed() = 0;
};
using ChangeFactory = std::function<std::unique_ptr<ChangeSource>(const std::vector<fs::path>&)>;
std::unique_ptr<ChangeSource> native_changes(const std::vector<fs::path>&);

// All decisions run on the UI thread. Pending changes survive a busy window.
class RefreshSchedule {
    using Clock = std::chrono::steady_clock;
    Clock::time_point last_scan{};
    std::optional<Clock::time_point> last_event;

  public:
    void scanned(Clock::time_point now) {
        last_scan = now;
        last_event.reset();
    }
    void changed(Clock::time_point now) { last_event = now; }
    bool due(Clock::time_point now, bool native, const ScanRequest& request) const {
        using namespace std::chrono_literals;
        const auto elapsed = now - last_scan;
        const bool external =
            request.caches || request.docker || request.temporary || request.trust_cargo;
        return elapsed >= (native && !external ? 6h : 30min) ||
               (last_event && elapsed >= 30s && now - *last_event >= 2s);
    }
};

// A hint to refresh the inventory. No event authorizes a cleanup.
class ChangeFeed final : public ChangeSource {
    std::atomic_bool dirty{}, ready{};
    std::jthread worker;
    void watch(const std::vector<fs::path>&, const std::stop_token&);

  public:
    explicit ChangeFeed(std::vector<fs::path>);
    bool active() const override { return ready.load(); }
    bool changed() override { return dirty.exchange(false); }
};
} // namespace devsweep
