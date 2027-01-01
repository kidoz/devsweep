#include "controller.hpp"
#include "discovery.hpp"
#include "session.hpp"
#include "store.hpp"
#include <iostream>
#include <nk/platform/application.h>
#include <nk/platform/window.h>

int main(int argc, char** argv) {
    try {
        devsweep::LocalResources resources;
        devsweep::LocalStore store;
        auto opts = devsweep::options(argc, argv, resources, store, true);
        devsweep::Session session(resources, store);
        nk::Application app(argc, argv);
        nk::Window window({.title = "DevSweep", .app_id = "devsweep", .width = 1360, .height = 740});
        auto controller = devsweep::dashboard(app, window, std::move(opts), session, store);
        window.present();
        return app.run();
    } catch (const std::exception& e) {
        std::cerr
            << e.what()
            << "\nUsage: devsweep-desktop ROOT... [--trust-cargo] [--caches] [--docker] [--temp]\n";
        return 2;
    }
}
