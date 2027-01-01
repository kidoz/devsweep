#include "plugin_manager.hpp"
#include "rule_service.hpp"
#include <nk/widgets/box.h>
#include <nk/widgets/label.h>
#include <nk/widgets/scroll_area.h>
#include <utility>
namespace devsweep {
void PluginLibrary::read(PackageService& packages, const RuleService& rules, const Settings& settings) {
    auto add = [&](PackageEntry entry, bool catalog, bool managed) {
        bool enabled = !settings.disabled_rules.contains(entry.file.filename());
        auto configured = saved_options_text(settings.saved_plugins, std::span(&entry.file, 1));
        items.push_back({std::move(entry), catalog, managed, enabled, std::move(configured)});
    };
    auto issue = [&](const std::exception& e) { message.append("\n").append(display(e.what())); };
    try {
        for (auto& entry : packages.execute({"installed", {}}).entries)
            add(std::move(entry), false, true);
        for (const auto& file : rules.user_rules())
            if (file.parent_path().filename() == "rules") add({file, {}, {}, false}, false, false);
    } catch (const std::exception& e) {
        issue(e);
    }
    try {
        for (auto& entry : packages.execute({"catalog", {}}).entries)
            add(std::move(entry), true, true);
    } catch (const std::exception& e) {
        issue(e);
    }
}

PluginManager::PluginManager(const std::string& notes,
                             std::function<void(std::string, LibraryItem)> submit) {
    dialog->set_minimum_panel_width(700);
    auto body = nk::Box::create(nk::Orientation::Vertical, 10);
    body->append(
        nk::Label::create("Installed files and ~/.devsweep/catalog • Choose a reviewed plugin"));
    selection->set_searchable(true);
    selection->ensure_accessible().set_name("Plugin library");
    selection->set_horizontal_size_policy(nk::SizePolicy::Expanding);
    connections.emplace_back(selection->on_selection_changed().connect([this](int) { describe(); }));
    body->append(selection);
    details->set_editable(false);
    details->set_visible_rows(6);
    details->ensure_accessible().set_name("Plugin compatibility");
    details->set_horizontal_size_policy(nk::SizePolicy::Expanding);
    body->append(details);
    auto row = nk::Box::create(nk::Orientation::Horizontal, 8);
    auto add = [&](std::string key, std::string label) {
        auto button = nk::Button::create(std::move(label));
        actions.emplace(key, button);
        connections.emplace_back(button->on_clicked().connect([this, key, submit] {
            auto index = selection->selected_index();
            if (index >= 0 && static_cast<size_t>(index) < library.items.size())
                submit(key, library.items[static_cast<size_t>(index)]);
        }));
        row->append(button);
    };
    add("install", "Install");
    add("update", "Update");
    add("rollback", "Roll back");
    add("toggle", "Disable");
    add("reset", "Reset options");
    add("uninstall", "Uninstall");
    body->append(row);
    body->append(
        nk::Label::create("Changes are saved immediately. Use Rules to select files for this window."));
    auto heading = nk::Label::create("Last scan");
    heading->add_style_class("heading");
    body->append(heading);
    auto stats = nk::TextArea::create();
    stats->set_editable(false);
    stats->set_visible_rows(4);
    stats->ensure_accessible().set_name("Plugin diagnostics");
    stats->set_horizontal_size_policy(nk::SizePolicy::Expanding);
    stats->set_text(notes.empty() ? "Select plugins in Rules and enable profiling to measure calls."
                                  : notes);
    body->append(stats);
    auto scroll = nk::ScrollArea::create();
    scroll->set_content(body);
    dialog->set_content(scroll);
    dialog->add_button("Close", nk::DialogResponse::Close);
    dialog->set_default_response(nk::DialogResponse::Close);
}
void PluginManager::working() {
    for (auto& [_, button] : actions)
        button->set_sensitive(false);
    selection->set_sensitive(false);
    dialog->set_response_enabled(nk::DialogResponse::Close, false);
    details->set_text("Checking local files…");
}
void PluginManager::show(PluginLibrary state, const fs::path& selected) {
    library = std::move(state);
    std::vector<std::string> labels;
    int index = library.items.empty() ? -1 : 0;
    for (const auto& item : library.items) {
        const auto& entry = item.entry;
        if (entry.file == selected) index = static_cast<int>(labels.size());
        std::string label = item.catalog ? "Catalog" : item.managed ? "Installed" : "User rule";
        label += "  •  ";
        if (entry.manifest) {
            const auto& plugin = entry.manifest->plugin;
            label += plugin.name + "  " + plugin.version;
        } else
            label += display(entry.file.filename().string());
        if (!item.catalog) label += item.enabled ? "  •  Enabled" : "  •  Disabled";
        if (!entry.error.empty()) label += "  •  Incompatible";
        labels.push_back(std::move(label));
    }
    selection->set_items(std::move(labels));
    selection->set_selected_index(index);
    selection->set_sensitive(index >= 0);
    dialog->set_response_enabled(nk::DialogResponse::Close, true);
    describe();
}
void PluginManager::describe() {
    for (auto& [_, button] : actions)
        button->set_sensitive(false);
    auto index = selection->selected_index();
    std::string text = library.message;
    if (!text.empty()) text += '\n';
    if (index < 0 || static_cast<size_t>(index) >= library.items.size()) {
        details->set_text(text +
                          "Place reviewed Lua packages in ~/.devsweep/catalog and reopen Plugins.");
        return;
    }
    const auto& item = library.items[static_cast<size_t>(index)];
    const auto& entry = item.entry;
    if (entry.manifest) {
        auto& m = *entry.manifest;
        text += m.plugin.id + " • API " + std::to_string(m.api) + " • " + m.plugin.version;
        if (!entry.installed_version.empty()) text += " • Installed " + entry.installed_version;
        if (!entry.rollback_version.empty()) text += " • Previous " + entry.rollback_version;
        text += '\n';
        for (const auto& [id, version] : m.dependencies)
            text.append("Requires ").append(id).append("@").append(version).append("\n");
    }
    if (!entry.error.empty())
        text += entry.error + "\n";
    else if (item.managed)
        text += "Compatible manifest • Installation and updates run Lua self-tests.\n";
    if (!item.configured.empty()) text += "Saved options\n" + item.configured;
    text += display(entry.file.string());
    details->set_text(text);
    bool available = item.catalog && entry.error.empty() && !entry.installed;
    actions.at("install")->set_sensitive(available && entry.installed_version.empty());
    actions.at("update")->set_sensitive(available && !entry.installed_version.empty());
    actions.at("rollback")->set_sensitive(!entry.rollback_version.empty());
    actions.at("toggle")->set_label(item.enabled ? "Disable" : "Enable");
    actions.at("toggle")->set_sensitive(!item.catalog);
    actions.at("reset")->set_sensitive(!item.catalog && !item.configured.empty());
    actions.at("uninstall")->set_sensitive(!item.catalog && item.managed && entry.manifest.has_value());
}
} // namespace devsweep
