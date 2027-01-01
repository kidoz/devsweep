#include "inventory.hpp"
#include "providers.hpp"
#include "tool_json.hpp"
#include <algorithm>
#include <map>
#include <sstream>

namespace devsweep {
namespace {
struct Layout {
    fs::path workspace, target, build;
    std::set<std::string> artifacts;
    std::string metadata;
};
Layout layout(const fs::path& dir, const Tools& tools) {
    auto manifest = dir / "Cargo.toml";
    if (tools.files.canonical(manifest) != manifest) throw std::runtime_error("Linked manifest");
    auto text = tools.run("cargo",
                          {"metadata", "--format-version", "1", "--no-deps", "--frozen",
                           "--manifest-path", manifest.string()},
                          dir, Diagnostics::Quiet);
    auto data = parse(text);
    Layout l{value(data.get(), "workspace_root"),
             value(data.get(), "target_directory"),
             {},
             {},
             std::move(text)};
    json_object* build = nullptr;
    l.build = json_object_object_get_ex(data.get(), "build_directory", &build)
                  ? fs::path(value(data.get(), "build_directory"))
                  : l.target;
    for (auto pkg : array(data.get(), "packages")) {
        for (auto target : array(pkg, "targets")) {
            auto name = value(target, "name");
            l.artifacts.insert(name);
            l.artifacts.insert(name + ".d");
            l.artifacts.insert("lib" + name + ".rlib");
            l.artifacts.insert("lib" + name + ".d");
        }
    }
    return l;
}
Args command(const CargoProfileClean& op) {
    return {"clean",
            "--profile",
            op.profile,
            "--verbose",
            "--frozen",
            "--manifest-path",
            (op.workspace / "Cargo.toml").string(),
            "--target-dir",
            op.target.string()};
}
// Rust 1.75 can emit shorter base-36 object names. Require the exact
// length-prefixed, terminated filename in the same session's compiler index.
using ShortObjects = std::map<fs::path, std::set<std::string>>;
void verify_short_objects(const ShortObjects& objects, const Tools& tools) {
    size_t remaining = 16ULL * 1024 * 1024;
    for (const auto& [session, names] : objects) {
        if (tools.stop.stop_requested()) throw Timeout("Cancelled");
        const auto index = tools.files.read_regular(session / "work-products.bin", remaining);
        remaining -= index.size();
        auto missing = names;
        for (size_t i = 0; i < index.size() && !missing.empty(); ++i) {
            const auto length = static_cast<unsigned char>(index[i]);
            if ((length == 17 || length == 18) && i + length + 1 < index.size() &&
                static_cast<unsigned char>(index[i + length + 1]) == 0xc1)
                missing.erase(index.substr(i + 1, length));
        }
        if (!missing.empty())
            throw std::runtime_error("Unrecognized Cargo content: " +
                                     (session / *missing.begin()).string());
    }
}

bool recognized(const fs::path& relative, bool dir, const Layout& l, ShortObjects& objects) {
    if (relative == ".") return dir;
    auto first = relative.begin()->string();
    auto name = relative.filename().string();
    if (relative == first) {
        if (dir)
            return first == "deps" || first == "build" || first == "incremental" ||
                   first == ".fingerprint" || first == "examples";
        return l.artifacts.contains(name) || name == ".cargo-lock" || name == ".cargo-build-lock" ||
               name == ".cargo-artifact-lock";
    }
    if (dir) {
        auto parent = relative.parent_path();
        auto hex = [](const std::string& str) {
            return str.size() == 16 && str.find_first_not_of("0123456789abcdef") == std::string::npos;
        };
        if (first == "incremental")
            return parent == first ? name.find('-') != std::string::npos : name.starts_with("s-");
        if (first == ".fingerprint")
            return parent == first && hex(name.substr(name.find_last_of('-') + 1));
        if (first != "build") return false;
        if (parent == first)
            return name.find_first_not_of(
                       "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
                   std::string::npos;
        if (parent.parent_path() == first) return hex(name);
        return (name == "fingerprint" || name == "out") && hex(parent.filename().string());
    }
    if (first == ".fingerprint" ||
        (first == "build" && relative.parent_path().filename() == "fingerprint")) {
        for (auto prefix :
             {"bin-", "lib-", "test-", "dep-", "output-", "build-script-", "run-build-script-"})
            if (name.starts_with(prefix) &&
                (relative.extension().empty() || relative.extension() == ".json"))
                return true;
        return name == "invoked.timestamp";
    }
    if (first == "incremental" && name.ends_with(".o") && (name.size() == 17 || name.size() == 18)) {
        auto session = relative.parent_path();
        if (session.parent_path().parent_path() != first ||
            !session.filename().string().starts_with("s-") ||
            relative.stem().string().find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz") !=
                std::string::npos)
            return false;
        objects[l.target / "debug" / session].insert(name);
        return true;
    }
    if (first == "incremental")
        return name == "dep-graph.bin" || name == "query-cache.bin" || name == "work-products.bin" ||
               (name.size() >= 24 && name.ends_with(".o")) ||
               (name.starts_with("s-") && name.ends_with(".lock")) || name.ends_with(".pre-lto.bc");
    if (first == "build" && relative.parent_path().filename() != "out") return false;
    if (first == "build") return l.artifacts.contains(name) || name.ends_with(".rcgu.o");
    if (first != "deps") return false;
    auto stem = relative.stem().string();
    auto hash = stem.substr(stem.find_last_of('-') + 1);
    auto ext = relative.extension();
    return hash.size() == 16 && hash.find_first_not_of("0123456789abcdef") == std::string::npos &&
           (ext.empty() || ext == ".d" || ext == ".rlib" || ext == ".rmeta" || ext == ".so" ||
            ext == ".dylib");
}
} // namespace
void cargo_owners(Snapshot& snap, const Tools& tools) {
    std::map<fs::path, std::set<fs::path>> owners;
    std::set<fs::path> split;
    bool unresolved = false;
    for (auto& dir : snap.manifests) {
        try {
            auto l = layout(dir, tools);
            for (auto& target : {l.target, l.build}) {
                if (!target.is_absolute() || !tools.files.directory(target) ||
                    tools.files.canonical(target) != target)
                    continue;
                owners[target].insert(l.workspace);
                if (l.target != l.build) split.insert(target);
            }
        } catch (const Timeout&) {
            throw;
        } catch (const std::exception&) {
            unresolved = true;
        }
    }
    snap.providers["Cargo"] = unresolved ? "Unresolved workspace, inspection only" : "Available";
    for (auto& [target, projects] : owners) {
        for (auto profile : {"debug", "release"}) {
            auto path = target / profile;
            if (!tools.files.directory(path) || tools.files.canonical(path) != path) continue;
            auto it = std::find_if(snap.rows.begin(), snap.rows.end(),
                                   [&](auto& f) { return !f.custom && within(path, f.path); });
            if (it == snap.rows.end()) {
                if (!(tools.files.directory(path / ".fingerprint") &&
                      tools.files.directory(path / "deps")) &&
                    !(fs::is_regular_file(tools.files.status(path / ".cargo-lock")) &&
                      tools.files.directory(path / "build") &&
                      tools.files.directory(path / "incremental")))
                    continue;
                auto row = tools.files.measure(path, tools.stop);
                row.kind = "Cargo";
                row.evidence = "Configured Cargo directory and profile markers";
                row.consequence = "Recompile workspace";
                // Metadata may reveal an out-of-tree Cargo profile after the walk.
                std::erase_if(snap.rows, [&](const auto& f) {
                    return f.custom && (within(path, f.path) || within(f.path, path));
                });
                snap.rows.push_back(std::move(row));
                it = std::prev(snap.rows.end());
            }
            if (it->path != path || it->kind != "Cargo") continue;
            it->owners.assign(projects.begin(), projects.end());
            if (projects.size() != 1)
                it->evidence += " • shared target";
            else if (split.contains(target))
                it->evidence += " • separate build directory";
            else if (!unresolved && path.filename() == "debug" &&
                     target == *projects.begin() / "target") {
                it->action = CargoProfileClean{*projects.begin(), target, "dev"};
            }
        }
    }
}

PlanItem cargo_preview(const Finding& f, const Tools& tools) {
    if (!f.action) throw std::runtime_error("Missing Cargo operation");
    const auto& op = std::get<CargoProfileClean>(*f.action);
    auto tool = tools.runner.executable("cargo");
    auto l = layout(op.workspace, tools);
    if (l.target != op.target || l.build != l.target || l.workspace != op.workspace ||
        f.path != l.target / "debug" || f.owners.size() != 1 || tools.files.canonical(f.path) != f.path)
        throw std::runtime_error("Ambiguous Cargo scope");
    tools.files.check_cargo_locks(f.path);
    for (auto dir = op.target; dir != dir.root_path(); dir = dir.parent_path()) {
        for (auto vcs : {".hg", ".svn"})
            if (tools.files.exists(dir / vcs)) throw std::runtime_error("Unsupported VCS");
        if (tools.files.exists(dir / ".git")) {
            if (dir == op.target ||
                !tools
                     .run("git", {"--no-optional-locks", "ls-files", "-z", "--", "target/debug"},
                          op.workspace, Diagnostics::Quiet)
                     .empty())
                throw std::runtime_error("Tracked files or nested repository");
            break;
        }
    }
    ShortObjects objects;
    std::set<fs::path> expected{f.path};
    size_t bytes = f.path.string().size() + 1;
    tools.files.visit_tree(f.path, [&](const fs::path& p, fs::file_type type) {
        if (tools.stop.stop_requested()) throw Timeout("Cancelled");
        const bool directory = type == fs::file_type::directory;
        if ((!directory && type != fs::file_type::regular) ||
            p.string().find_first_of("\r\n") != std::string::npos ||
            !recognized(p.lexically_relative(f.path), directory, l, objects))
            throw std::runtime_error("Unrecognized Cargo content: " + p.string());
        bytes += p.string().size() + 1;
        if (bytes > 16ULL * 1024 * 1024) throw std::runtime_error("Cargo scope exceeds preview limit");
        expected.insert(p);
    });
    verify_short_objects(objects, tools);
    auto args = command(op);
    args.insert(args.begin() + 1, "--dry-run");
    std::istringstream lines(tools.run(tool, args, op.workspace, Diagnostics::CargoPreview));
    std::set<fs::path> proposed;
    for (std::string line; std::getline(lines, line);) {
        if (!expected.contains(line) || !proposed.insert(line).second)
            throw std::runtime_error("Unexpected Cargo dry-run path");
    }
    if (proposed != expected) throw std::runtime_error("Incomplete Cargo dry run");
    tools.files.check_cargo_locks(f.path);
    auto stamp = tools.files.installation(tool) + tools.run(tool, {"--version"}, op.workspace) +
                 tools.files.installation(op.workspace / "Cargo.toml") + l.metadata;
    return {f, op, tool, std::move(stamp), {expected.begin(), expected.end()}, {}};
}
void cargo_execute(const PlanItem& item, const Tools& tools) {
    const auto& op = std::get<CargoProfileClean>(item.operation);
    tools.files.check_cargo_locks(item.finding.path);
    tools.run(item.executable, command(op), op.workspace);
}
} // namespace devsweep
