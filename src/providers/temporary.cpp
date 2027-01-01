#include "filesystem.hpp"
#include <sys/stat.h>
#include <unistd.h>

namespace devsweep {
void NativeFilesystem::temporary(Snapshot& snap, const std::stop_token& stop) const {
    const auto dir = home() / ".devsweep/tmp";
    if (!fs::is_directory(dir) || fs::canonical(dir) != dir) return;
    for (auto& e : fs::directory_iterator(dir)) {
        if (stop.stop_requested()) return;
        auto name = e.path().filename().string();
        if (!name.starts_with("devsweep-") || !name.ends_with(".tmp")) continue;
        struct stat st{};
        if (lstat(e.path().c_str(), &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
            st.st_nlink != 1 || st.st_mtime > std::time(nullptr) - 7LL * 86400)
            continue;
        auto id = identify(dir, dir);
        id.inode = st.st_ino;
        id.relative = name;
        Finding f;
        f.id = id;
        f.path = e.path();
        f.kind = "Temporary";
        f.category = Category::Temporary;
        f.allocated = Bytes(st.st_blocks) * 512;
        f.logical = st.st_size;
        f.latest = st.st_mtime;
        f.evidence = "DevSweep temporary file older than seven days";
        f.consequence = "Inspect only. Inactivity cannot be guaranteed.";
        snap.rows.push_back(std::move(f));
    }
}
} // namespace devsweep
