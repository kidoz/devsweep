#pragma once
#include "options.hpp"
#include <memory>
namespace nk {
class Application;
class Window;
class Dialog;
} // namespace nk
namespace devsweep {
class Session;
class HistoryStore;
struct Dashboard {
    std::shared_ptr<nk::Dialog> dialog;
};
std::shared_ptr<Dashboard> dashboard(nk::Application&, nk::Window&, Options, Session&, SettingsStore&,
                                     HistoryStore&);
} // namespace devsweep
