#pragma once
#include "filesystem.hpp"
#include <stdexcept>
#include <utility>

namespace devsweep {
using Args = std::vector<std::string>;
struct Timeout : std::runtime_error {
    using runtime_error::runtime_error;
};
enum class Diagnostics : std::uint8_t { Ignore, Quiet, CargoPreview };
struct Command {
    fs::path tool;
    Args args;
    fs::path cwd;
    Diagnostics diagnostics;
};
class ProcessRunner {
  public:
    virtual ~ProcessRunner() = default;
    virtual fs::path executable(const std::string&) const = 0;
    virtual std::string run(Command, const std::stop_token&,
                            std::chrono::milliseconds timeout) const = 0;
};
class NativeProcessRunner final : public ProcessRunner {
  public:
    fs::path executable(const std::string&) const override;
    std::string run(Command, const std::stop_token&, std::chrono::milliseconds timeout) const override;
};
struct Tools {
    const Filesystem& files;
    const ProcessRunner& runner;
    std::stop_token stop;
    std::chrono::milliseconds timeout;
    std::string run(fs::path tool, Args args, fs::path cwd = "/",
                    Diagnostics diagnostics = Diagnostics::Ignore) const {
        if (stop.stop_requested()) throw Timeout("Cancelled");
        return runner.run({std::move(tool), std::move(args), std::move(cwd), diagnostics}, stop,
                          timeout);
    }
};
} // namespace devsweep
