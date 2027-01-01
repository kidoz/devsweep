#pragma once
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

// Coordinate independent build directories and packaged tests. The application's
// nonblocking cleanup lock remains separate and is exercised by workflows.py.
class CleanupFixture {
    int fd;

  public:
    CleanupFixture() {
        auto path = "/tmp/devsweep-fixture-" + std::to_string(geteuid()) + ".lock";
        fd = open(path.c_str(), O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
        struct stat st{};
        if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
            st.st_nlink != 1 || flock(fd, LOCK_EX)) {
            if (fd >= 0) close(fd);
            throw std::runtime_error("Cannot lock cleanup fixture");
        }
    }
    ~CleanupFixture() { close(fd); }
    CleanupFixture(const CleanupFixture&) = delete;
    CleanupFixture& operator=(const CleanupFixture&) = delete;
};
