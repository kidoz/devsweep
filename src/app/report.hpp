#pragma once
#include "options.hpp"
#include "state.hpp"
#include <mutex>
#include <ostream>

namespace devsweep {
struct RuleReport;
std::string report(const PackageResult&);
std::string plugin_notes(const Snapshot&);
std::string plugin_report(const ScanRequest&);
std::string report(const RuleReport&);
bool matches_age(const Finding&, const Options&);
std::string report(const History&);
std::string report(const Event&);
std::string report(const Options&, const Snapshot&, const Plan* = nullptr, const Receipt* = nullptr,
                   const Snapshot* after = nullptr, bool cancelled = false);
std::string error_report(const char*);

// Diagnostics never include paths, raw provider output or exception text.
class Diagnostics {
    std::ostream& output;
    std::function<std::time_t()> now;
    std::mutex guard;

  public:
    explicit Diagnostics(
        std::ostream& output, std::function<std::time_t()> now = [] { return std::time(nullptr); })
        : output(output), now(std::move(now)) {}
    void scan(const Snapshot&);
    void cleanup(const Receipt&);
    void event(const char* type, size_t count, const char* status, const std::string& provider = {});
};
} // namespace devsweep
