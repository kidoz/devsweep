#include "changes.hpp"
#include <fstream>
#include <iostream>
#include <sys/stat.h>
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
    request.docker = false;
    request.roots = {"/a", "/b"};
    schedule.scanned(now);
    schedule.changed(now + 1s, {false, {"/a"}});
    schedule.changed(now + 2s, {false, {"/b"}});
    if (schedule.dirty(now + 30s, true, request) != std::set<fs::path>{"/a", "/b"} ||
        !schedule.dirty(now + 30s, false, request).empty())
        return 1;
    schedule.scanned(now + 30s, false);
    schedule.changed(now + 40s, {false, {"/a"}});
    if (!schedule.due(now + 6h, true, request) || !schedule.dirty(now + 6h, true, request).empty())
        return 1;
    schedule.changed(now + 42s);
    if (!schedule.dirty(now + 1min, true, request).empty()) return 1;
    request.roots = {"/a"};
    request.limits.cache_dirs = 16;
    request.rules = {"/rules/site.lua"};
    schedule.scanned(now);
    schedule.changed(now + 3s, {false, {"/a/src/f"}});
    if (schedule.dirty(now + 30s, true, request) != std::set<fs::path>{"/a/src/f"}) return 1;
    for (size_t i = 0; i < RootChanges::max_paths; ++i)
        schedule.changed(now + 4s, {false, {fs::path("/a") / std::to_string(i)}});
    if (!schedule.dirty(now + 30s, true, request).empty()) return 1;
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
        feed.synchronize_startup({});
        wait_for([&] { return feed.active(); });
        auto observed = [&](const fs::path& path) {
            auto delta = feed.take();
            return delta.all || delta.paths.contains(path);
        };
        std::ofstream(root / "nested/file") << "one";
        wait_for([&] { return observed(root / "nested/file"); });
        fs::create_directory(root / "new");
        wait_for([&] { return observed(root / "new"); });
        wait_for([&] { return feed.active(); });
        feed.changed();
        std::ofstream(root / "new/file") << "two";
        wait_for([&] { return observed(root / "new/file"); });
        fs::rename(root / "new/file", root / "new/moved");
        wait_for([&] { return feed.changed(); });
        fs::remove(root / "new/moved");
        wait_for([&] { return feed.changed(); });
    }
    {
        auto a = root / "nested", b = root / "new";
        ChangeFeed feed({a, b});
        wait_for([&] { return feed.active(); });
        std::ofstream(a / "only-here") << "write";
        wait_for([&] { return feed.take().paths.contains(a / "only-here"); });
        std::ofstream(b / "only-there") << "write";
        wait_for([&] { return feed.take().paths.contains(b / "only-there"); });
    }
#ifdef __APPLE__
    {
        auto project = root / "new", state = root / "state";
        fs::create_directory(state);
        fs::permissions(state, fs::perms::owner_all);
        struct stat st{};
        if (stat(project.c_str(), &st)) return 1;
        auto saved = checkpoint({project, {}, VolumeId(st.st_dev), st.st_ino});
        saved.leaves.emplace("leaf", DirectorySummary{});
        std::ofstream(project / "offline") << "changed";
        auto replay = replay_changes(project, state, saved, {});
        if (!replay.all && !replay.paths.contains(project / "offline")) return 1;
        if (!fs::is_empty(state) || !replay_changes(project, project, saved, {}).all) return 1;
        std::stop_source cancelled;
        cancelled.request_stop();
        if (!replay_changes(project, state, saved, cancelled.get_token()).all) return 1;
    }
#endif
    fs::remove_all(root);
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
