#pragma once
#include "core.hpp"
#include <stdexcept>

namespace devsweep {
using Args = std::vector<std::string>;
struct Timeout : std::runtime_error {
    using runtime_error::runtime_error;
};
enum class Diagnostics { Ignore, Quiet, CargoPreview };
struct Tools {
    std::stop_token stop;
    std::chrono::milliseconds timeout;
    std::string run(fs::path tool, Args args, fs::path cwd = "/",
                    Diagnostics diagnostics = Diagnostics::Ignore) const;
};
fs::path executable(const std::string&);
std::string installation(const fs::path&);
} // namespace devsweep
