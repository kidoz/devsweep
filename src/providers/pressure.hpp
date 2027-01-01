#pragma once
#include <array>
#include <charconv>
#include <fcntl.h>
#include <string_view>
#include <unistd.h>

namespace devsweep {
// Linux pressure stall information reports the share of time that
// runnable work had to wait for CPU or storage, in percent.
inline bool pressured(std::string_view line, double threshold) {
    constexpr std::string_view prefix = "some avg10=";
    if (!line.starts_with(prefix)) return false;
    double average{};
    auto [end, error] = std::from_chars(line.data() + prefix.size(), line.data() + line.size(), average);
    return error == std::errc{} && end != line.data() + line.size() && *end == ' ' &&
           average >= threshold;
}

struct Pressure {
    bool cpu{}, io{};

    static Pressure sample() { return {busy("/proc/pressure/cpu", 20), busy("/proc/pressure/io", 10)}; }

  private:
    static bool busy(const char* path, double threshold) {
        int fd = ::open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        std::array<char, 96> line;
        auto bytes = ::read(fd, line.data(), line.size());
        close(fd);
        return bytes > 0 && pressured({line.data(), size_t(bytes)}, threshold);
    }
};
} // namespace devsweep
