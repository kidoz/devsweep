#include "changes.hpp"
#include <fstream>
#include <iostream>
#include <unistd.h>
using namespace devsweep;
namespace {
void wait_for(auto predicate) {
    for (int i = 0; i < 100; ++i) {
        if (predicate()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    throw std::runtime_error("Timed out waiting for native filesystem notifications");
}
} // namespace
int main() try {
    using namespace std::chrono_literals;
    RefreshSchedule schedule;
    ScanRequest request;
    auto now = std::chrono::steady_clock::now();
    schedule.scanned(now);
    if (schedule.due(now + 30min, true, request) || !schedule.due(now + 30min, false, request) ||
        !schedule.due(now + 6h, true, request))
        return 1;
    request.docker = true;
    if (!schedule.due(now + 30min, true, request)) return 1;
    schedule.changed(now + 1s);
    if (schedule.due(now + 29s, true, request)) return 1;
    schedule.changed(now + 30s);
    if (schedule.due(now + 31s, true, request) || !schedule.due(now + 32s, true, request)) return 1;
    schedule.scanned(now + 33s);
    if (schedule.due(now + 2min, true, request)) return 1;
    char path[] = "/tmp/devsweep-changes-XXXXXX";
    if (!mkdtemp(path)) return 1;
    auto root = fs::canonical(path);
    fs::create_directories(root / "nested");
    fs::create_directory_symlink(root, root / "nested/link");
    // FSEvents may batch earlier fixture creation into the first delivery.
    // Test filtering independently of unrelated events in that batch.
    for (auto internal : {"/p/.devsweep/settings", "/p/.hg/metadata", "/p/.git/index", "/p/.svn/wc.db"})
        if (!internal_change(internal)) return 1;
    for (auto relevant : {"/p/.git", "/p/.github/workflows", "/p/.devsweep-backup/notes", "/p/src"})
        if (internal_change(relevant)) return 1;
    {
        ChangeFeed feed({root});
        wait_for([&] { return feed.active(); });
        std::ofstream(root / "nested/file") << "one";
        wait_for([&] { return feed.changed(); });
        fs::create_directory(root / "new");
        wait_for([&] { return feed.changed(); });
        wait_for([&] { return feed.active(); });
        feed.changed();
        std::ofstream(root / "new/file") << "two";
        wait_for([&] { return feed.changed(); });
        fs::rename(root / "new/file", root / "new/moved");
        wait_for([&] { return feed.changed(); });
        fs::remove(root / "new/moved");
        wait_for([&] { return feed.changed(); });
    }
    fs::remove_all(root);
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
