#pragma once
#include "packages.hpp"
#include <nk/widgets/button.h>
#include <nk/widgets/combo_box.h>
#include <nk/widgets/dialog.h>
#include <nk/widgets/text_area.h>

namespace devsweep {
struct LibraryItem {
    PackageEntry entry;
    bool catalog{}, managed{}, enabled{};
    std::string configured;
};
struct PluginLibrary {
    std::vector<LibraryItem> items;
    std::string message;
    void read(PackageService&, const class RuleService&, const Settings&);
};

// UI state lives on the window thread. Only copies of an action and item go to the worker.
class PluginManager {
    std::shared_ptr<nk::ComboBox> selection = nk::ComboBox::create();
    std::shared_ptr<nk::TextArea> details = nk::TextArea::create();
    std::map<std::string, std::shared_ptr<nk::Button>> actions;
    std::vector<nk::ScopedConnection> connections;
    PluginLibrary library;
    void describe();

  public:
    std::shared_ptr<nk::Dialog> dialog = nk::Dialog::create("Local plugins");
    PluginManager(const std::string&, std::function<void(std::string, LibraryItem)>);
    void show(PluginLibrary, const fs::path& selected);
    void working();
};
} // namespace devsweep
