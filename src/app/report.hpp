#pragma once
#include "options.hpp"
#include "state.hpp"

namespace devsweep {
bool matches_age(const Finding&, const Options&);
std::string report(const History&);
std::string report(const Event&);
std::string report(const Options&, const Snapshot&, const Plan* = nullptr, const Receipt* = nullptr,
                   const Snapshot* after = nullptr, bool cancelled = false);
std::string error_report(const char*);

// Diagnostics never include paths, raw provider output or exception text.
void diagnose(const Snapshot&);
void diagnose(const Receipt&);
void diagnostic(const char* event, const char* status, size_t count = 0);
} // namespace devsweep
