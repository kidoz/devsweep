#include "application.hpp"
#include "controller.hpp"
#include "report.hpp"
#include <iostream>
#include <nk/platform/application.h>
#include <nk/platform/window.h>

int main(int argc, char** argv) {
    try {
        devsweep::Application application;
        auto opts = application.parse(argc, argv, true);
        nk::Application app(argc, argv);
        nk::Window window({.title = "DevSweep", .app_id = "devsweep", .width = 1360, .height = 740});
        devsweep::Diagnostics diagnostics(std::cerr);
        auto controller =
            devsweep::dashboard(app, window, std::move(opts),
                                {application.session(), application.settings(), application.history(),
                                 diagnostics, application.rules(), application.packages()});
        window.present();
        return app.run();
    } catch (const std::exception& e) {
        std::cerr << e.what()
                  << "\nUsage: devsweep-desktop ROOT... [--trust-cargo] [--rules FILE]... "
                     "[--user-rules] [--plugin-option ID.KEY=VALUE] [--profile-plugins] [--caches] "
                     "[--docker] [--temp] "
                     "[--log-json]\n";
        return 2;
    }
}
