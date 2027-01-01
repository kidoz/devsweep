#pragma once
#include "inventory.hpp"

namespace devsweep {
using VisitEntry = std::function<void(const fs::path&, fs::file_type)>;

// Provider I/O only. Implementations must support concurrent reads by scan workers.
class Filesystem {
  public:
    virtual ~Filesystem() = default;
    virtual std::vector<fs::path> user_rules() const = 0;
    virtual fs::path home() const = 0;
    virtual fs::path canonical(const fs::path&) const = 0;
    virtual fs::file_status status(const fs::path&, bool follow = true) const = 0;
    virtual DirectoryId identify(const fs::path& root, const fs::path& path) const = 0;
    virtual Bytes available(const fs::path&) const = 0;
    virtual Volume sample(const fs::path&, const Settings& = {}) const = 0;
    virtual Inventory scan(const fs::path&, const std::stop_token&, const WalkControl&,
                           const std::set<fs::path>& excluded, RuleSet*) const = 0;
    virtual Finding measure(const fs::path&, const std::stop_token&, const WalkControl& = {},
                            bool go_build = false) const = 0;
    virtual std::string installation(const fs::path&) const = 0;
    virtual std::string socket_identity(const fs::path&) const = 0;
    virtual std::string read_regular(const fs::path&, size_t limit) const = 0;
    virtual void check_cargo_locks(const fs::path&) const = 0;
    virtual void visit_tree(const fs::path&, const VisitEntry&) const = 0;
    virtual void temporary(Snapshot&, const std::stop_token&) const = 0;

    bool exists(const fs::path& path) const { return fs::exists(status(path)); }
    bool directory(const fs::path& path) const { return fs::is_directory(status(path)); }
};

class NativeFilesystem final : public Filesystem {
  public:
    fs::path home() const override;
    std::vector<fs::path> user_rules() const override;
    fs::path canonical(const fs::path&) const override;
    fs::file_status status(const fs::path&, bool follow) const override;
    DirectoryId identify(const fs::path&, const fs::path&) const override;
    Bytes available(const fs::path&) const override;
    Volume sample(const fs::path&, const Settings&) const override;
    Inventory scan(const fs::path&, const std::stop_token&, const WalkControl&,
                   const std::set<fs::path>&, RuleSet*) const override;
    Finding measure(const fs::path&, const std::stop_token&, const WalkControl&,
                    bool go_build) const override;
    std::string installation(const fs::path&) const override;
    std::string socket_identity(const fs::path&) const override;
    std::string read_regular(const fs::path&, size_t limit) const override;
    void check_cargo_locks(const fs::path&) const override;
    void visit_tree(const fs::path&, const VisitEntry&) const override;
    void temporary(Snapshot&, const std::stop_token&) const override;
};
} // namespace devsweep
