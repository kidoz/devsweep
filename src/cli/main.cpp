#include "discovery.hpp"
#include "options.hpp"
#include "session.hpp"
#include "store.hpp"
#include <algorithm>
#include <atomic>
#include <csignal>
#include <iomanip>
#include <iostream>
#include <thread>
#include <unistd.h>

namespace {
using namespace devsweep;
static_assert(std::atomic_bool::is_always_lock_free);
std::atomic_bool interrupted{false};
void render(const Snapshot& s, const Options& options) {
    for (auto& [_, v] : s.volumes)
        std::cout << summary(v) << '\n';
    for (auto& [name, status] : s.providers)
        std::cout << name << "  " << display(status) << '\n';
    std::cout << std::setw(12) << "Allocated" << std::setw(12) << "Logical"
              << "  Type    Path / estimate / age / status\n";
    size_t count = 0;
    for (auto& f : s.rows) {
        if (options.old_only &&
            (!f.latest || f.latest > std::time(nullptr) - 86400LL * options.policy.days))
            continue;
        ++count;
        std::cout << std::setw(12) << (f.size_known ? size_label(f.allocated) : "unknown")
                  << std::setw(12) << (f.size_known ? size_label(f.logical) : "unknown") << "  "
                  << std::left << std::setw(8) << f.kind << std::right << "  "
                  << display(f.path.string()) << "  " << (f.action ? size_label(f.recovery) : "unknown")
                  << (f.category == Category::Docker ? " in engine" : "") << "  "
                  << (f.latest ? std::to_string((std::time(nullptr) - f.latest) / 86400) + " days"
                               : "unknown")
                  << "  "
                  << (f.action && !eligible(f, options.policy) && f.status() == "Review" ? "Recent"
                                                                                         : f.status())
                  << "\n    " << display(f.evidence) << " • " << f.consequence << '\n';
        for (auto& owner : f.owners)
            std::cout << "    Owner " << display(owner.string()) << '\n';
    }
    std::cout << count << " matches. Sizes may share blocks. Scan age "
              << std::time(nullptr) - s.finished << "s. "
              << (s.interrupted ? "Interrupted"
                  : s.errors    ? "Partial"
                                : "Complete")
              << "\nSkipped links: " << s.links_skipped << ", other devices: " << s.mounts_skipped
              << ", errors: " << s.errors << '\n';
    if (s.changes) std::cout << *s.changes << " resources changed since previous scan.\n";
    for (auto& issue : s.issues)
        std::cerr << display(issue) << '\n';
}
} // namespace
int main(int argc, char** argv) {
    try {
        LocalResources resources;
        LocalStore store;
        auto o = options(argc, argv, resources, store);
        Session session(resources, store);
        if (o.command == "history") {
            std::cout << store.history() << '\n';
            return 0;
        }
        std::signal(SIGINT, [](int) { interrupted = true; });
        std::stop_source source;
        std::jthread watch([&](std::stop_token token) {
            while (!token.stop_requested() && !interrupted)
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            if (interrupted) source.request_stop();
        });
        auto stop = source.get_token();
        if (o.command == "monitor") {
            session.monitor({o.request.roots}, stop, [&](Event e) {
                if (e.sample)
                    e.sample->target = o.request.settings.targets.contains(e.sample->id)
                                           ? o.request.settings.targets.at(e.sample->id)
                                           : 50 * GiB;
                std::cout << e.message << " " << (e.sample ? summary(*e.sample) : "") << std::endl;
            });
            return 0;
        }
        auto progress = [&](Event e) {
            if (o.progress) std::cerr << e.message << " " << e.entries << '\n';
        };
        auto snap = session.scan(o.request, stop, progress);
        render(snap, o);
        if (snap.errors || snap.interrupted) return 1;
        if (o.command == "scan") return 0;
        std::vector<ResourceId> ids;
        for (auto& key : o.selections) {
            auto match =
                std::find_if(snap.rows.begin(), snap.rows.end(), [&](auto& f) { return f.path == key; });
            if (match == snap.rows.end()) throw std::runtime_error("Unknown selection " + key);
            ids.push_back(match->id);
        }
        auto plan = session.preview(snap.generation, ids, o.policy, stop);
        std::cout << review(plan, snap) << '\n';
        if (o.command == "preview") return 0;
        if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
            throw std::runtime_error("Interactive terminal required");
        std::string answer, phrase = "CLEAN " + std::to_string(plan.revision);
        std::cout << "Type " << phrase << " to confirm this plan: " << std::flush;
        if (!std::getline(std::cin, answer) || answer != phrase) {
            std::cout << "Cancelled\n";
            return 1;
        }
        bool ok = true;
        for (auto& out : session.apply(plan.revision, {plan.revision, true}, stop, progress)) {
            ok &= out.state == "Completed";
            std::cout << out.state << "  " << display(out.resource.string()) << "  "
                      << display(out.reason);
            if (out.before && out.after)
                std::cout << "  Available " << size_label(*out.before) << " → "
                          << size_label(*out.after);
            std::cout << '\n';
        }
        if (!stop.stop_requested()) {
            auto after = session.scan(o.request, stop, progress);
            render(after, o);
            ok &= !after.interrupted && !after.errors;
        }
        return ok ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr
            << display(e.what())
            << "\nUsage: devsweep scan|monitor|preview|clean ROOT... [--select PATH_OR_ID] "
               "[--caches] [--docker] [--temp] [--trust-cargo] [--days N] [--pin PATH] [--unpin PATH] "
               "[--target-gib N] [--progress] [--timeout-ms N]\n       devsweep history\n";
        return 2;
    }
}
