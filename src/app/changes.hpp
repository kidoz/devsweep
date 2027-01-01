#pragma once
#include "core.hpp"
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace devsweep {
// VCS marker creation itself still matters for cleanup eligibility.
bool internal_change(std::string_view path);
struct RootChanges {
    bool all{};
    static constexpr size_t max_paths = 256;
    std::set<fs::path> paths;
    explicit operator bool() const { return all || !paths.empty(); }
    void add(const fs::path* path) {
        if (all) return;
        if (path) paths.insert(*path);
        if (!path || paths.size() > max_paths) {
            all = true;
            paths.clear();
        }
    }
};
#ifdef __APPLE__
RestartIndex checkpoint(const DirectoryId&);
RootChanges replay_changes(const fs::path&, const fs::path& state, const RestartIndex&,
                           const std::stop_token&);
struct EventJournal {
    decltype(&checkpoint) capture;
    decltype(&replay_changes) replay;
};
inline constexpr EventJournal native_journal{checkpoint, replay_changes};
#endif
class ChangeSource {
  public:
    virtual ~ChangeSource() = default;
    virtual bool active() const = 0;
    virtual void synchronize_startup(const std::stop_token&) {}
    virtual bool changed() = 0;
    virtual RootChanges take() { return {changed(), {}}; }
};
using ChangeFactory = std::function<std::unique_ptr<ChangeSource>(const std::vector<fs::path>&)>;
std::unique_ptr<ChangeSource> rule_changes(const std::vector<fs::path>&);
std::unique_ptr<ChangeSource> native_changes(const std::vector<fs::path>&);

// All decisions run on the UI thread. Pending changes survive a busy window.
class RefreshSchedule {
    using Clock = std::chrono::steady_clock;
    Clock::time_point last_scan{}, last_full{};
    RootChanges pending;
    bool reconcile(Clock::time_point now, bool native, const ScanRequest& request) const {
        using namespace std::chrono_literals;
        const bool external =
            request.caches || request.docker || request.temporary || request.trust_cargo;
        return now - last_full >= (native && !external ? 6h : 30min);
    }
    std::optional<Clock::time_point> last_event;

  public:
    void scanned(Clock::time_point now, bool full = true) {
        last_scan = now;
        if (full) last_full = now;
        last_event.reset();
        pending = {};
    }
    void changed(Clock::time_point now, const RootChanges& delta = {true, {}}) {
        if (!delta) return;
        last_event = now;
        if (delta.all) pending.add(nullptr);
        for (const auto& path : delta.paths)
            pending.add(&path);
    }
    bool due(Clock::time_point now, bool native, const ScanRequest& request) const {
        using namespace std::chrono_literals;
        return reconcile(now, native, request) ||
               (last_event && now - last_scan >= 30s && now - *last_event >= 2s);
    }
    std::set<fs::path> dirty(Clock::time_point now, bool native, const ScanRequest& request) const {
        if (!native || pending.all ||
            (!request.limits.cache_dirs && (request.roots.size() < 2 || !request.rules.empty())) ||
            request.caches || request.docker || request.temporary || request.trust_cargo ||
            reconcile(now, native, request))
            return {};
        return pending.paths;
    }
};

// A hint to refresh the inventory. No event authorizes a cleanup.
class ChangeFeed final : public ChangeSource {
    std::atomic_bool ready{};
    std::mutex guard;
    RootChanges pending;
    std::condition_variable_any registered;
    bool reconcile_on_ready{};
    void watching();
    std::vector<fs::path> watched;
    void mark(const fs::path* path = nullptr);
    std::jthread worker;
    void watch(const std::vector<fs::path>&, const std::stop_token&);

  public:
    explicit ChangeFeed(std::vector<fs::path>);
    bool active() const override { return ready.load(); }
    void synchronize_startup(const std::stop_token&) override;
    bool changed() override { return bool(take()); }
    RootChanges take() override {
        std::lock_guard lock(guard);
        return std::exchange(pending, {});
    }
};
} // namespace devsweep
