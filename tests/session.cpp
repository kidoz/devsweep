#include "application.hpp"
#include <atomic>
#include <barrier>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>
using namespace devsweep;
void require(bool ok) {
    if (!ok) throw std::runtime_error("session assertion failed");
}
int main() try {
    char path[] = "/tmp/devsweep-tests-XXXXXX";
    require(mkdtemp(path) != nullptr);
    setenv("HOME", path, 1);
    Application application;
    auto& s = application.session();
    ScanRequest req;
    req.roots = {path};
    auto first = s.scan(req);
    std::stop_source source;
    source.request_stop();
    auto cancelled = s.scan(req, source.get_token());
    require(cancelled.interrupted && s.snapshot().generation == first.generation);
    auto root = fs::path(path);
    auto missing = req;
    missing.roots = {root / "deleted"};
    require(s.scan(missing, source.get_token()).interrupted);
    std::stop_source during;
    auto stopped = s.scan(req, during.get_token(), [&](const Event& e) {
        if (e.sample) during.request_stop();
    });
    require(stopped.interrupted && !stopped.entries && s.snapshot().generation == first.generation);
    fs::create_directories(root / "node_modules/lib");
    std::ofstream(root / "package.json") << "{}";
    auto file = root / "node_modules/lib/deep";
    std::ofstream(file) << "a";
    require(s.scan(req).changes == 1);
    require(s.scan(req).changes == 0);
    std::ofstream(file) << "change";
    require(s.scan(req).changes == 1);
    std::stop_source monitor;
    int samples = 0;
    s.monitor({req.roots}, monitor.get_token(), [&](const Event& e) {
        if (e.sample) ++samples;
        monitor.request_stop();
    });
    require(samples == 1);
    // Two windows editing the same old settings may not overwrite each other's pins.
    const auto previous = application.settings().load_settings();
    std::barrier start(2);
    std::atomic_int written{};
    auto save = [&](const char* pin) {
        auto next = previous;
        next.pins.insert(pin);
        start.arrive_and_wait();
        try {
            application.settings().save_settings({previous, next});
            ++written;
        } catch (const std::runtime_error& error) {
            require(std::string_view(error.what()).starts_with("Settings changed"));
        }
    };
    {
        std::jthread a(save, "/first"), b(save, "/second");
    }
    auto saved = application.settings().load_settings();
    require(written == 1 && saved.pins.size() == 1);
    fs::remove_all(path);
    std::cout << "Cancellation, change tracking and monitoring passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
