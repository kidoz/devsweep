#include "application.hpp"
#include "cleanup_fixture.hpp"
#include <fstream>
#include <iostream>
#include <unistd.h>
namespace {
using namespace devsweep;
void require(bool ok) {
    if (!ok) throw std::runtime_error("Plan assertion failed");
}
template <class F> void reject(F attempt) {
    try {
        attempt();
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error("Expected rejection");
}
} // namespace
int main() try {
    CleanupFixture fixture;
    char path[] = "/tmp/devsweep-plan-XXXXXX";
    require(mkdtemp(path) != nullptr);
    auto root = fs::canonical(path);
    auto file = root / "go-build/ab/file";
    fs::create_directories(file.parent_path());
    fs::create_directory(root / "project");
    std::ofstream(file) << "generated";
    std::ofstream(root / "go") << R"(#!/bin/sh
case "$1" in
env) echo "{\"GOCACHE\":\"$HOME/go-build\",\"GOMODCACHE\":\"$HOME/mod\"}";;
version) echo test;;
*) echo "$@" > "$HOME/action";;
esac
)";
    fs::permissions(root / "go", fs::perms::owner_all);
    setenv("HOME", root.c_str(), 1);
    setenv("PATH", root.c_str(), 1);
    Application application;
    auto& s = application.session();
    ScanRequest req;
    req.roots = {root / "project"};
    req.caches = true;
    auto snap = s.scan(req);
    std::vector ids{snap.rows.at(0).id};
    auto p = s.preview(snap.generation, ids, {});
    auto second = s.preview(snap.generation, ids, {});
    reject([&] { s.apply(p.revision, {p.revision, true}); });
    reject([&] { s.apply(second.revision, {second.revision, false}); });
    reject([&] { s.apply(second.revision, {p.revision, true}); });
    s.scan(req);
    reject([&] { s.apply(second.revision, {second.revision, true}); });
    reject([&] { s.preview(snap.generation, ids, {}); });
    auto plan = s.preview(s.snapshot().generation, ids, {});
    plan.items.front().operation = ClearGoModuleCache{};
    plan.items.front().finding.path = root;
    auto receipt = s.apply(plan.revision, {plan.revision, true});
    std::string action;
    std::getline(std::ifstream(root / "action"), action);
    require(action == "clean -cache" && receipt.front().resource == file.parent_path().parent_path());
    reject([&] { s.apply(plan.revision, {plan.revision, true}); });
    fs::remove_all(root);
    std::cout << "Wrong confirmation, stale plans, edited copies and replay checked\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
