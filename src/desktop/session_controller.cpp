#include "changes.hpp"
#include "controller.hpp"
#include "plugin_manager.hpp"
#include "report.hpp"
#include "rule_service.hpp"
#include "session.hpp"
#include "state.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <iomanip>
#include <nk/model/abstract_list_model.h>
#include <nk/model/selection_model.h>
#include <nk/platform/application.h>
#include <nk/platform/events.h>
#include <nk/platform/window.h>
#include <nk/widgets/box.h>
#include <nk/widgets/button.h>
#include <nk/widgets/chart_view.h>
#include <nk/widgets/check_box.h>
#include <nk/widgets/data_table.h>
#include <nk/widgets/dialog.h>
#include <nk/widgets/label.h>
#include <nk/widgets/progress_bar.h>
#include <nk/widgets/scroll_area.h>
#include <nk/widgets/text_area.h>
#include <nk/widgets/text_field.h>
#include <sstream>
#include <thread>

namespace devsweep {
namespace {
using namespace std::chrono_literals;
auto box(nk::Orientation direction = nk::Orientation::Vertical) {
    return nk::Box::create(direction, 10);
}
auto text_panel(std::string name, int lines) {
    auto panel = nk::TextArea::create();
    panel->set_editable(false);
    panel->set_visible_rows(lines);
    panel->ensure_accessible().set_name(std::move(name));
    return panel;
}
void show_latest(nk::TextArea& panel, std::string text) {
    panel.set_text(std::move(text));
    // NodalKit places the caret at the end on replacement. History is newest first.
    panel.handle_key_event(
        {.type = nk::KeyEvent::Type::Press, .key = nk::KeyCode::Home, .modifiers = nk::Modifiers::Ctrl});
}
std::string folded(std::string text) {
    for (auto& c : text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}
struct PerformanceForm {
    std::array<std::shared_ptr<nk::TextField>, 4> inputs;
    std::shared_ptr<nk::CheckBox> background = nk::CheckBox::create("Use background priority");
    std::shared_ptr<nk::CheckBox> adaptive = nk::CheckBox::create("Slow down under high system load");
    std::vector<nk::ScopedConnection> connections;

    std::optional<ScanLimits> read() const {
        ScanLimits result;
        std::array fields{&result.workers, &result.entries_per_second, &result.lua_kib,
                          &result.cache_dirs};
        for (size_t i = 0; i < fields.size(); ++i) {
            auto text = inputs[i]->text();
            auto [last, error] = std::from_chars(text.data(), text.data() + text.size(), *fields[i]);
            if (error != std::errc{} || last != text.data() + text.size()) return {};
        }
        result.adaptive = adaptive->is_checked();
        result.background = background->is_checked();
        if (result.workers < 1 || result.workers > ScanLimits::max_workers ||
            result.entries_per_second > 1000000 || result.lua_kib < 64 || result.lua_kib > 1024 ||
            result.cache_dirs > 65536)
            return {};
        return result;
    }
};

struct RulePicker {
    std::vector<std::pair<fs::path, std::shared_ptr<nk::CheckBox>>> choices;
    std::shared_ptr<nk::Button> save = nk::Button::create("Save options");
    std::shared_ptr<nk::Button> validate = nk::Button::create("Validate selected");
    std::shared_ptr<nk::TextArea> results = text_panel("Rule diagnostics", 4);
    std::shared_ptr<nk::TextArea> parameters = nk::TextArea::create();
    std::shared_ptr<nk::CheckBox> profile = nk::CheckBox::create("Profile plugin calls");
    std::shared_ptr<nk::CheckBox> remember =
        nk::CheckBox::create("Save user file selection for --user-rules");
    std::vector<fs::path> user_files;
    PluginOptions options() const {
        std::istringstream input(std::string{parameters->text()});
        PluginOptions parsed;
        for (std::string line; std::getline(input, line);)
            if (!line.empty()) add_plugin_option(parsed, line);
        return parsed;
    }
    std::vector<nk::ScopedConnection> connections;

    std::vector<fs::path> selected() const {
        std::vector<fs::path> files;
        for (const auto& [file, check] : choices)
            if (check->is_checked()) files.push_back(file);
        return files;
    }

    void update(nk::Dialog& dialog, bool running = false) {
        auto count = selected().size();
        for (auto& [file, check] : choices)
            check->set_sensitive(!running);
        parameters->set_sensitive(!running && count);
        remember->set_sensitive(!running);
        profile->set_sensitive(!running);
        save->set_sensitive(false);
        if (!running && count) {
            try {
                save->set_sensitive(count <= max_rule_files && !options().empty());
            } catch (const std::runtime_error& e) {
                validate->set_sensitive(false);
                dialog.set_response_enabled(nk::DialogResponse::Accept, false);
                results->set_text(e.what());
                return;
            }
        }
        validate->set_sensitive(!running && count && count <= max_rule_files);
        dialog.set_response_enabled(nk::DialogResponse::Accept, !running && count <= max_rule_files);
        results->set_text(running ? "Validating…"
                          : count > max_rule_files
                              ? "Select at most 16 files."
                              : std::to_string(count) +
                                    " selected for this window. Clear all checks to disable rules.");
    }
};

struct Controller : Dashboard, std::enable_shared_from_this<Controller> {
    nk::Application& app;
    nk::Window& window;
    Options opts;
    DashboardServices services;
    std::shared_ptr<const Snapshot> data = std::make_shared<Snapshot>();
    // Monitoring updates the visible samples independently of immutable scan results.
    std::map<VolumeId, Volume> volumes;
    std::vector<ResourceId> chosen;
    std::vector<size_t> visible;
    std::optional<size_t> focused;
    std::vector<nk::ScopedConnection> connections;
    nk::ScopedConnection response;
    std::shared_ptr<nk::Button> rules_button, plugins_button;
    std::unique_ptr<PluginManager> manager;
    bool library_refresh{};
    std::vector<fs::path> explicit_rules;
    RulePicker picker;
    PerformanceForm performance;
    std::shared_ptr<nk::Button> performance_button;
    std::shared_ptr<nk::Label> header = nk::Label::create("Measuring available space"),
                               status = nk::Label::create(), alert = nk::Label::create(),
                               coverage = nk::Label::create();
    std::shared_ptr<nk::Button> scan_button, review_button, toggle, pin, days;
    std::shared_ptr<nk::DataTable> table = nk::DataTable::create();
    std::shared_ptr<nk::SelectionModel> selection = std::make_shared<nk::SelectionModel>();
    std::shared_ptr<nk::TextArea> receipts = text_panel("Cleanup receipts", 7);
    std::shared_ptr<nk::TextArea> panel = text_panel("Resource details", 12);
    std::shared_ptr<nk::TextField> target = nk::TextField::create();
    std::vector<std::shared_ptr<nk::Button>> filters;
    std::shared_ptr<nk::TextField> folder = nk::TextField::create();
    std::vector<std::shared_ptr<nk::CheckBox>> providers;
    std::map<VolumeId, std::string> warnings;
    std::string scan_notes;
    int filter = -1;
    size_t epoch{};
    bool busy = false;
    std::shared_ptr<nk::TextField> search = nk::TextField::create();
    std::shared_ptr<nk::ProgressBar> usage = nk::ProgressBar::create();
    std::shared_ptr<nk::Label> capacity = nk::Label::create(), chart_title = nk::Label::create();
    std::shared_ptr<nk::ChartView> chart = nk::ChartView::create();
    std::shared_ptr<nk::Button> next_volume;
    std::optional<VolumeId> volume;
    bool viewing_history{};
    std::unique_ptr<ChangeSource> feed;
    std::unique_ptr<ChangeSource> rule_feed;
    RefreshSchedule schedule;
    std::jthread worker, monitor;

    Controller(nk::Application& app, nk::Window& window, Options o, DashboardServices services)
        : app(app), window(window), opts(std::move(o)), services(std::move(services)) {}
    ~Controller() {
        worker.request_stop();
        monitor.request_stop();
    }
    auto button(const std::shared_ptr<nk::Box>& parent, std::string title,
                std::function<void()> action) {
        auto b = nk::Button::create(std::move(title));
        b->set_horizontal_size_policy(nk::SizePolicy::Expanding);
        connections.emplace_back(b->on_clicked().connect([this, action = std::move(action)] {
            try {
                action();
            } catch (const std::exception& e) {
                status->set_text(e.what());
            }
        }));
        parent->append(b);
        return b;
    }
    bool checked(const Finding& f) const {
        return std::find(chosen.begin(), chosen.end(), f.id) != chosen.end();
    }
    void controls() {
        for (auto& check : providers)
            check->set_sensitive(!busy);
        performance_button->set_sensitive(!busy && chosen.empty());
        if (rules_button) rules_button->set_sensitive(!busy);
        if (plugins_button) plugins_button->set_sensitive(!busy && chosen.empty());
        scan_button->set_label(busy ? "Cancel" : "Scan");
        review_button->set_label("Review (" + std::to_string(chosen.size()) + ")");
        review_button->set_sensitive(!busy && !chosen.empty() && !data->errors);
        toggle->set_sensitive(!busy && focused && eligible(data->rows[*focused], opts.policy));
        toggle->set_label(focused && checked(data->rows[*focused]) ? "Remove from review"
                                                                   : "Add to review");
        pin->set_sensitive(!busy && focused && data->rows[*focused].category == Category::Projects &&
                           (!data->rows[*focused].pinned ||
                            opts.request.settings.pins.contains(data->rows[*focused].owners.front())));
        pin->set_label(focused && data->rows[*focused].pinned ? "Unpin project" : "Pin project");
    }
    void focus(size_t source) {
        if (!data->generation || source >= visible.size()) return;
        focused = visible[source];
        auto& f = data->rows[*focused];
        table->ensure_accessible().set_name("Storage resources • " + f.kind + " " +
                                            display(f.path.string()) + " • " + f.status());
        panel->set_text(details(f) + (f.plugin ? "\n" + plugin_notes(*data) : ""));
        controls();
    }
    void show_history() {
        auto records = services.history.read_history();
        if (!volume && !records.samples.empty()) volume = records.samples.front().volume;
        std::vector<nk::ChartPoint> points;
        for (auto it = records.samples.rbegin(); it != records.samples.rend(); ++it) {
            if (it->volume != volume) continue;
            std::tm local{};
            char label[32]{};
            if (localtime_r(&it->time, &local))
                std::strftime(label, sizeof(label), "%m/%d %H:%M:%S", &local);
            points.push_back({label, static_cast<double>(it->available) / GiB});
        }
        auto heading = !volume || points.empty()
                           ? std::string("No samples for this volume")
                           : "Available GiB • volume " + std::to_string(*volume) + " • oldest first";
        chart_title->set_text(heading);
        chart->ensure_accessible().set_name(heading);
        chart->set_points(std::move(points));
        viewing_history = true;
        focused.reset();
        selection->clear();
        table->set_visible(false);
        chart_title->set_visible(true);
        chart->set_visible(!chart->points().empty());
        std::ostringstream samples;
        samples << "Volume samples\n";
        for (const auto& sample : records.samples) {
            std::tm local{};
            if (localtime_r(&sample.time, &local))
                samples << "\n" << std::put_time(&local, "%Y-%m-%d %H:%M:%S") << "\n";
            samples << sample.volume << "  •  " << size_label(sample.available) << " available\n";
        }
        panel->ensure_accessible().set_name("Volume samples");
        show_latest(*panel, records.samples.empty() ? "No recorded volume samples" : samples.str());
        records.samples.clear();
        show_latest(*receipts, records.receipts.empty() ? "No cleanup receipts" : records.text());
        receipts->set_visible(true);
        status->set_text("Choose a resource category or type in the filter to return.");
        controls();
    }
    void refresh() {
        if (viewing_history) status->set_text("Select a resource to inspect it.");
        viewing_history = false;
        receipts->set_visible(false);
        panel->ensure_accessible().set_name("Resource details");
        chart_title->set_visible(false);
        chart->set_visible(false);
        table->set_visible(true);
        focused.reset();
        selection->clear();
        table->ensure_accessible().set_name("Storage resources");
        panel->set_text(scan_notes.empty() ? "No items selected." : scan_notes);
        days->set_label(opts.old_only ? "Show all ages" : "Age filter");
        table->set_model(nullptr);
        visible.clear();
        std::vector<std::string> paths;
        const auto query = folded(std::string(search->text()));
        auto matches = [&](const std::string& value) {
            return folded(value).find(query) != std::string::npos;
        };
        for (size_t i = 0; i < data->rows.size(); ++i) {
            auto& f = data->rows[i];
            if (filter == 4 ? eligible(f, opts.policy) : (filter >= 0 && int(f.category) != filter))
                continue;
            if (!matches_age(f, opts)) continue;
            if (!query.empty() && !matches(f.kind) && !matches(f.path.string()) &&
                !matches(f.status() == "Review" && !eligible(f, opts.policy) ? "Recent" : f.status()) &&
                std::none_of(f.owners.begin(), f.owners.end(),
                             [&](const auto& owner) { return matches(owner.string()); }))
                continue;
            visible.push_back(i);
            paths.push_back(display(f.path.string()));
        }
        table->set_model(std::make_shared<nk::StringListModel>(std::move(paths)));
        table->set_selection_model(selection);
        title();
        controls();
    }
    void title() {
        next_volume->set_visible(volumes.size() > 1);
        usage->set_visible(!volumes.empty());
        capacity->set_visible(!volumes.empty());
        if (!volumes.empty()) {
            if (!volume || !volumes.contains(*volume)) volume = volumes.begin()->first;
            const auto& v = volumes.at(*volume);
            header->set_text(summary(v));
            double used = v.capacity ? 1.0 - static_cast<double>(std::min(v.capacity, v.available)) /
                                                 static_cast<double>(v.capacity)
                                     : 0;
            usage->set_fraction(static_cast<float>(used));
            auto label = std::to_string(static_cast<unsigned>(used * 100)) + "% used • " +
                         size_label(v.capacity) + " total";
            usage->ensure_accessible().set_name(label);
            capacity->set_text(label);
        }
        if (data->finished)
            coverage->set_text(
                (filter < 0 ? "All resources" : std::string(filters[filter]->label())) + "   •   " +
                std::to_string(visible.size()) + " of " + std::to_string(data->rows.size()) +
                " shown   •   " +
                (data->changes ? std::to_string(*data->changes) + " changed   •   " : "") +
                (!data->generation                                  ? "Cached • awaiting live scan"
                 : data->errors                                     ? "Partial coverage"
                 : (data->reused_roots || data->reused_directories) ? "Incremental refresh"
                                                                    : "Complete walk") +
                "   •   Last scan " + std::to_string((std::time(nullptr) - data->finished) / 60) +
                " min ago");
    }
    void show(std::shared_ptr<const Snapshot> result) {
        const auto& s = *result;
        if (opts.log_json) services.diagnostics.scan(s);
        if (s.interrupted) {
            status->set_text("Interrupted. Previous results retained. Scan again before review.");
            for (auto& [name, msg] : s.providers)
                if (msg != "Available") panel->set_text(std::string(name).append("  ").append(msg));
            return;
        }
        table->set_model(nullptr);
        data = std::move(result);
        volumes = data->volumes;
        auto notes = plugin_notes(*data);
        for (auto& issue : data->issues)
            notes.append(issue).push_back('\n');
        std::set<int> errors;
        for (auto& [name, msg] : data->providers) {
            notes.append(name).append("  ").append(msg).push_back('\n');
            if (msg != "Available" && msg != "No populated cache")
                errors.insert(name == "Docker"                                                 ? 2
                              : (name == "Cargo" || name == "Lua" || name.starts_with("Lua/")) ? 0
                              : name == "Temporary"                                            ? 3
                                                                                               : 1);
        }
        int i = 0;
        for (auto label : {"Projects", "Package caches", "Docker", "Temporary files", "Protected"}) {
            filters[i]->set_label(std::string(label) + (errors.contains(i) ? " (!)" : ""));
            ++i;
        }
        status->set_text(data->errors ? "Some paths could not be inspected. Cleanup disabled."
                                      : "Select a resource to inspect it.");
        scan_notes = std::move(notes);
        refresh();
        if (data->uncertain_cleanup && !data->errors)
            status->set_text("Uncertain cleanup outcome. Open History before cleaning again.");
    }
    // Only the UI thread reads widget state. Worker results carry a request
    // number, so callbacks left in the event queue cannot replace newer data.
    using Update = std::function<void(Controller&)>;
    void launch(std::function<Update(const std::stop_token&, const EventSink&)> job) {
        if (busy) return;
        busy = true;
        controls();
        auto post = [weak = weak_from_this(), serial = ++epoch, &loop = app.event_loop()](auto update,
                                                                                          bool done) {
            loop.post([weak, serial, update = std::move(update), done] {
                if (auto self = weak.lock(); self && self->epoch == serial) {
                    if (done) self->busy = false;
                    update(*self);
                    self->controls();
                }
            });
        };
        worker = std::jthread([job = std::move(job), post](const std::stop_token& token) {
            try {
                // Bound pending progress to one UI callback even if rendering stalls.
                auto pending = std::make_shared<std::atomic_bool>(false);
                auto progress = [post, pending](Event e) {
                    if (pending->exchange(true)) return;
                    post(
                        [e = std::move(e), pending](Controller& c) {
                            pending->store(false);
                            if (e.cached && !c.data->generation) {
                                c.table->set_model(nullptr);
                                c.data = e.cached;
                                c.scan_notes = "Cached sizes may be outdated.\n"
                                               "Review requires a live scan.";
                                c.refresh();
                            } else if (e.sample)
                                c.header->set_text(e.message);
                            else
                                c.status->set_text(
                                    e.message +
                                    (e.entries ? "  " + std::to_string(e.entries) + " entries" : ""));
                        },
                        false);
                };
                post(job(token, progress), true);
            } catch (const std::exception& e) {
                post(
                    [msg = std::string(e.what())](Controller& c) {
                        if (c.opts.log_json) c.services.diagnostics.event("operation", 0, "error");
                        c.status->set_text(msg);
                    },
                    true);
            }
        });
    }
    void scan(std::set<fs::path> dirty = {}) {
        if (busy) {
            worker.request_stop();
            return;
        }
        if (opts.request.roots.empty()) {
            fs::path path(folder->text());
            if (!path.is_absolute() || !fs::is_directory(path))
                throw std::runtime_error("Enter an absolute project folder");
            opts.request.roots = {fs::canonical(path)};
            folder->set_visible(false);
            header->set_visible(true);
            start_monitor();
        }
        // This walk covers queued events. Events during the walk stay pending.
        if (feed && dirty.empty()) feed->changed();
        if (rule_feed) rule_feed->changed();
        schedule.scanned(services.now(), dirty.empty());
        chosen.clear();
        auto* startup = data->generation ? nullptr : feed.get();
        launch([this, startup, req = opts.request,
                dirty = std::move(dirty)](const std::stop_token& token, const EventSink& sink) {
            if (startup) startup->synchronize_startup(token);
            const EventJournal* events = nullptr;
#ifdef __APPLE__
            if (feed && feed->active()) events = &native_journal;
#endif
            auto result = services.session.scan_shared(req, token, sink, dirty, events);
            return [s = std::move(result)](Controller& c) mutable { c.show(std::move(s)); };
        });
    }
    void open_performance() {
        performance = {};
        dialog = nk::Dialog::create("Scan performance");
        dialog->set_minimum_panel_width(520);
        auto content = box();
        const auto& limits = opts.request.limits;
        if (data->generation && !data->interrupted) {
            const auto& stats = data->stats;
            auto visited = data->entries - stats.reused_entries;
            auto speed = stats.scan_ms > 0 ? size_t(double(visited) * 1000 / stats.scan_ms) : 0;
            auto decimal = [](double value) {
                std::ostringstream text;
                text << std::fixed << std::setprecision(1) << value;
                return text.str();
            };
            content->append(nk::Label::create("Last scan  " + decimal(stats.scan_ms) + " ms  •  " +
                                              std::to_string(speed) + " entries/s  •  " +
                                              (stats.background ? "Background" : "Standard priority")));
            content->append(nk::Label::create(
                "Process peak  " + decimal(double(stats.peak_rss) / 1048576) + " MiB  •  History  " +
                (data->providers.contains("History") ? "unavailable"
                                                     : decimal(stats.history_ms) + " ms")));
            if (stats.directory_hints)
                content->append(
                    nk::Label::create("Directory read hints  " + std::to_string(stats.directory_hints)));
            content->append(nk::Label::create("Reused " + std::to_string(stats.reused_entries) + " of " +
                                              std::to_string(data->entries) + " entries  •  " +
                                              std::to_string(stats.manifest_hits) + " manifests  •  " +
                                              std::to_string(stats.rule_hits) + " Lua results"));
        }
        const std::array values{limits.workers, limits.entries_per_second, limits.lua_kib,
                                limits.cache_dirs};
        const std::array labels{
            ScanLimits::max_workers == 4 ? "Scan workers (1–4)" : "Volume workers (1–2)",
            "Entries per second (0–1000000, 0 unlimited)", "Lua heap per rule in KiB (64–1024)",
            "Cached directories (0–65536, 0 off)"};
        for (size_t i = 0; i < values.size(); ++i) {
            auto row = box(nk::Orientation::Horizontal);
            auto title = nk::Label::create(labels[i]);
            title->set_horizontal_size_policy(nk::SizePolicy::Expanding);
            row->append(title);
            auto& field = performance.inputs[i];
            field = nk::TextField::create();
            field->set_text(std::to_string(values[i]));
            field->ensure_accessible().set_name(labels[i]);
            performance.connections.emplace_back(field->on_text_changed().connect([this](
                                                                                      std::string_view) {
                dialog->set_response_enabled(nk::DialogResponse::Accept, performance.read().has_value());
            }));
            row->append(field);
            content->append(row);
        }
        performance.adaptive->set_checked(limits.adaptive);
        content->append(performance.adaptive);
        performance.background->set_checked(limits.background);
        content->append(performance.background);
        content->append(nk::Label::create("Changes apply to this window and restart the scan."));
        dialog->set_content(content);
        dialog->add_button("Cancel", nk::DialogResponse::Cancel);
        dialog->add_button("Apply", nk::DialogResponse::Accept);
        dialog->set_default_response(nk::DialogResponse::Cancel);
        response = nk::ScopedConnection(dialog->on_response().connect([this](auto result) {
            if (result != nk::DialogResponse::Accept || busy) return;
            auto next = performance.read();
            if (!next || opts.request.limits == *next) return;
            opts.request.limits = *next;
            if (!opts.request.roots.empty()) scan();
        }));
        dialog->present(window);
    }
    void validate_selection(bool save = false) {
        auto files = picker.selected();
        if (busy || files.empty() || files.size() > max_rule_files) return;
        picker.update(*dialog, true);
        launch([this, files = std::move(files), options = picker.options(), save,
                settings = opts.request.settings, kib = opts.request.limits.lua_kib](
                   const std::stop_token& token, const EventSink&) mutable {
            std::string message;
            bool saved = false;
            try {
                auto result =
                    services.rules.validate_rules(files, token, options, settings.saved_plugins, kib);
                message = result.text();
                if (save && result.valid() && !token.stop_requested()) {
                    auto next = settings;
                    remember_options(next, result);
                    services.settings.save_settings({settings, next});
                    settings = std::move(next);
                    saved = true;
                    message = "Options saved. Apply to refresh this window.\n" + message;
                }
            } catch (const std::exception& e) {
                message = display(e.what());
            }
            return [message = std::move(message), saved, settings = std::move(settings)](Controller& c) {
                if (saved) c.opts.request.settings = settings;
                if (!c.dialog->is_presented()) return;
                c.picker.update(*c.dialog);
                c.picker.results->set_text(message);
            };
        });
    }

    void open_library() {
        auto notes = plugin_notes(*data);
        for (const auto& issue : data->plugin_issues)
            notes.append(issue).append("\n");
        for (const auto& [provider, state] : data->providers)
            if (provider == "Lua" || provider.starts_with("Lua/"))
                notes.append(provider).append(" • ").append(state).append("\n");
        manager = std::make_unique<PluginManager>(std::move(notes),
                                                  [this](std::string action, LibraryItem item) {
                                                      manage_package(std::move(action), std::move(item));
                                                  });
        dialog = manager->dialog;
        response = nk::ScopedConnection(dialog->on_response().connect([this](auto) {
            if (!busy && library_refresh && !opts.request.roots.empty()) scan();
        }));
        library_refresh = false;
        dialog->present(window);
        manage_package("", {});
    }

    void manage_package(std::string action, LibraryItem item) {
        if (busy) return;
        manager->working();
        launch([this, action = std::move(action), item = std::move(item),
                settings = opts.request.settings](const std::stop_token&, const EventSink&) mutable {
            PluginLibrary library;
            auto file = item.entry.file;
            bool changed = false;
            try {
                if (action == "toggle" || action == "reset") {
                    auto next = settings;
                    if (action == "reset") {
                        std::erase_if(next.saved_plugins,
                                      [&](const auto& pair) { return pair.second.file == file; });
                    } else if (item.enabled)
                        next.disabled_rules.insert(file.filename());
                    else
                        next.disabled_rules.erase(file.filename());
                    services.settings.save_settings({settings, next});
                    settings = std::move(next);
                    changed = true;
                    library.message = action == "reset" ? "Saved options cleared."
                                      : item.enabled    ? "Disabled for user scans."
                                                        : "Enabled for user scans.";
                } else if (!action.empty()) {
                    const auto& id = item.entry.manifest.value().plugin.id;
                    auto argument = action == "install" || action == "update" ? file.string() : id;
                    auto outcome = services.packages.execute({action, {argument}});
                    if (action != "uninstall") file = outcome.entries.at(0).file;
                    changed = true;
                    library.message = action == "uninstall"  ? outcome.text()
                                      : action == "rollback" ? "Restored previous version."
                                      : action == "install"
                                          ? "Installed. Select the file in Rules to run it."
                                          : "Updated successfully.";
                }
            } catch (const std::exception& e) {
                library.message = display(e.what());
            }
            library.read(services.packages, services.rules, settings);
            return [state = std::move(library), file, settings = std::move(settings), changed,
                    detach = action == "uninstall" || (action == "toggle" && item.enabled),
                    reset = action == "reset", removed = action == "uninstall"](Controller& c) mutable {
                auto& req = c.opts.request;
                if (changed) {
                    if (reset || detach) {
                        for (const auto& [id, run] : c.data->plugins)
                            if (run.source == file) req.plugin_options.erase(id);
                        for (const auto& [id, plugin] : req.settings.saved_plugins)
                            if (plugin.file == file) req.plugin_options.erase(id);
                    }
                    req.settings = std::move(settings);
                    if (removed) std::erase(c.explicit_rules, file);
                    if (std::find(req.rules.begin(), req.rules.end(), file) != req.rules.end()) {
                        c.library_refresh = true;
                        if (detach) {
                            std::erase(req.rules, file);
                            c.rule_feed = c.services.watch_rules(req.rules);
                            if (req.rules.empty()) req.plugin_options.clear();
                        }
                    }
                }
                if (c.dialog->is_presented())
                    c.manager->show(std::move(state), file);
                else if (c.library_refresh && !req.roots.empty())
                    c.scan();
            };
        });
    }
    void open_rules(const std::vector<fs::path>& user_files, const std::string& issue) {
        picker = {};
        picker.user_files = user_files;
        auto files = explicit_rules;
        for (const auto& file : user_files)
            if (std::find(files.begin(), files.end(), file) == files.end()) files.push_back(file);
        dialog = nk::Dialog::create("Inventory rules and plugins");
        dialog->set_minimum_panel_width(680);
        auto content = box();
        content->append(nk::Label::create(
            "Choose reviewed Lua files. Saved edits to selected files trigger a rescan."));
        if (!issue.empty()) content->append(nk::Label::create(issue));
        auto& active = opts.request.rules;
        for (const auto& file : active)
            if (std::find(files.begin(), files.end(), file) == files.end()) files.push_back(file);
        for (const auto& file : files) {
            auto check = nk::CheckBox::create(display(file.string()));
            check->set_checked(std::find(active.begin(), active.end(), file) != active.end());
            if (std::find(user_files.begin(), user_files.end(), file) != user_files.end() &&
                opts.request.settings.disabled_rules.contains(file.filename()))
                check->set_label(display(file.string()) + "  •  Disabled for --user-rules");
            picker.connections.emplace_back(
                check->on_toggled().connect([this](bool) { picker.update(*dialog); }));
            content->append(check);
            picker.choices.emplace_back(file, check);
        }
        picker.connections.emplace_back(
            picker.validate->on_clicked().connect([this] { validate_selection(); }));
        if (!user_files.empty()) content->append(picker.remember);
        content->append(nk::Label::create(
            "One id.key=value per line • Save options validates and persists these values"));
        picker.parameters->set_horizontal_size_policy(nk::SizePolicy::Expanding);
        picker.parameters->set_visible_rows(2);
        picker.parameters->set_placeholder("site.priority=80");
        picker.parameters->ensure_accessible().set_name("Plugin options");
        // A saved setting is bound to a file. Never turn it into a window-wide override.
        std::string values;
        for (const auto& [id, params] : opts.request.plugin_options)
            for (const auto& [key, value] : params)
                values.append(id).append(".").append(key).append("=").append(value).append("\n");
        picker.parameters->set_text(values);
        picker.connections.emplace_back(
            picker.parameters->on_text_changed().connect([this] { picker.update(*dialog); }));
        content->append(picker.parameters);
        picker.profile->set_checked(opts.request.profile_plugins);
        content->append(picker.profile);
        auto actions = box(nk::Orientation::Horizontal);
        actions->append(picker.validate);
        actions->append(picker.save);
        picker.connections.emplace_back(
            picker.save->on_clicked().connect([this] { validate_selection(true); }));
        content->append(actions);
        picker.results->set_horizontal_size_policy(nk::SizePolicy::Expanding);
        content->append(picker.results);
        auto scroll = nk::ScrollArea::create();
        scroll->set_content(content);
        dialog->set_content(scroll);
        dialog->add_button("Cancel", nk::DialogResponse::Cancel);
        dialog->add_button("Apply", nk::DialogResponse::Accept);
        dialog->set_default_response(nk::DialogResponse::Cancel);
        picker.update(*dialog);
        if (files.empty()) picker.results->set_text("No rules found. Add .lua files and reopen Rules.");
        response = nk::ScopedConnection(dialog->on_response().connect([this](auto result) {
            if (busy) {
                worker.request_stop();
                return;
            }
            if (result != nk::DialogResponse::Accept) return;
            try {
                auto selected = picker.selected();
                auto options = selected.empty() ? PluginOptions{} : picker.options();
                if (picker.remember->is_checked()) {
                    auto& settings = opts.request.settings;
                    auto next = settings;
                    for (const auto& file : picker.user_files) {
                        if (std::find(selected.begin(), selected.end(), file) != selected.end())
                            next.disabled_rules.erase(file.filename());
                        else
                            next.disabled_rules.insert(file.filename());
                    }
                    if (next != settings) services.settings.save_settings({settings, next});
                    settings = std::move(next);
                }
                if (selected != opts.request.rules) rule_feed = services.watch_rules(selected);
                opts.request.profile_plugins = picker.profile->is_checked();
                opts.request.rules = std::move(selected);
                opts.request.plugin_options = std::move(options);
                if (!opts.request.roots.empty()) scan();
            } catch (const std::exception& e) {
                status->set_text(display(e.what()));
            }
        }));
        dialog->present(window);
    }

    void manage_rules() {
        launch([this](const std::stop_token&, const EventSink&) {
            std::string issue;
            std::vector<fs::path> files;
            try {
                files = services.rules.user_rules();
            } catch (const std::exception& e) {
                issue = display(e.what());
            }
            return [files = std::move(files), issue](Controller& c) { c.open_rules(files, issue); };
        });
    }

    void apply(PlanId id) {
        chosen.clear();
        schedule.scanned(services.now());
        launch([this, id, req = opts.request](const std::stop_token& token, const EventSink& sink) {
            auto receipt = services.session.apply(id, {id, true}, token, sink);
            if (opts.log_json) services.diagnostics.cleanup(receipt);
            auto after = services.session.scan_shared(req, token, sink);
            return [after = std::move(after), receipt = std::move(receipt)](Controller& c) mutable {
                c.filter = -1;
                c.opts.old_only = false;
                c.show(std::move(after));
                std::string message;
                for (auto& r : receipt) {
                    message +=
                        r.state + "  " + display(r.resource.string()) + "  " + display(r.reason) + "\n";
                    message += r.space.text("\n") + "\n\n";
                    if (r.state == "Rejected")
                        for (size_t i = 0; i < c.visible.size(); ++i)
                            if (c.data->rows[c.visible[i]].id == r.id ||
                                c.data->rows[c.visible[i]].path == r.resource) {
                                c.table->reveal_row(i);
                                c.selection->select(i);
                            }
                }
                show_latest(*c.panel, std::move(message));
                c.status->set_text("Review the cleanup results in Details.");
            };
        });
    }
    void confirm(const Plan& plan) {
        dialog = nk::Dialog::create("Review cleanup");
        auto text = text_panel("Exact cleanup scope and consequences", 17);
        text->set_text(review(plan, *data));
        dialog->set_minimum_panel_width(760);
        dialog->set_content(text);
        dialog->add_button("Cancel", nk::DialogResponse::Cancel);
        dialog->add_button("Clean reviewed items", nk::DialogResponse::Accept,
                           nk::DialogButtonStyle::Destructive);
        dialog->set_default_response(nk::DialogResponse::Cancel);
        response =
            nk::ScopedConnection(dialog->on_response().connect([this, id = plan.revision](auto result) {
                if (result == nk::DialogResponse::Accept) apply(id);
            }));
        services.present(*dialog, window);
    }
    void start_monitor() {
        feed = services.watch(opts.request.roots);
        monitor = std::jthread(
            [this, weak = weak_from_this(), roots = opts.request.roots,
             interval = opts.request.settings.monitor_interval](const std::stop_token& token) {
                services.session.monitor({roots, interval}, token, [&](Event e) {
                    if (opts.log_json)
                        services.diagnostics.event("monitor", 0, e.sample ? e.message.c_str() : "error");
                    app.event_loop().post([weak, e = std::move(e)] {
                        auto c = weak.lock();
                        if (!c || !e.sample) return;
                        auto& v = *e.sample;
                        if (c->volumes.contains(v.id)) {
                            auto& current = c->volumes.at(v.id);
                            current.available = v.available;
                            current.capacity = v.capacity;
                            c->title();
                        }
                        if (e.message == "Sample") return;
                        if (e.message == "Low space")
                            c->warnings[v.id] =
                                "Low space on " + display(v.root.string()) + " • Scan to refresh";
                        else
                            c->warnings.erase(v.id);
                        std::string message;
                        for (auto& [_, warning] : c->warnings)
                            message += warning + "  ";
                        c->alert->set_text(message);
                    });
                });
            });
    }
    void setup() {
        auto root = box();
        root->set_margin(nk::Insets::uniform(18));
        auto top = box(nk::Orientation::Horizontal);
        top->set_horizontal_size_policy(nk::SizePolicy::Expanding);
        header->set_horizontal_size_policy(nk::SizePolicy::Expanding);
        header->add_style_class("heading");
        coverage->add_style_class("muted");
        top->append(header);
        if (opts.request.roots.empty()) {
            header->set_visible(false);
            folder->set_horizontal_size_policy(nk::SizePolicy::Expanding);
            folder->set_placeholder("Absolute path to a project folder");
            folder->ensure_accessible().set_name("Project folder");
            top->append(folder);
        }
        if (services.rules.rules_enabled()) {
            explicit_rules = opts.request.rules;
            rule_feed = services.watch_rules(explicit_rules);
            rules_button = button(top, "Rules", [this] { manage_rules(); });
            rules_button->set_horizontal_size_policy(nk::SizePolicy::Fixed);
            plugins_button = button(top, "Plugins", [this] { open_library(); });
            plugins_button->set_horizontal_size_policy(nk::SizePolicy::Fixed);
        }
        performance_button = button(top, "Performance", [this] { open_performance(); });
        performance_button->set_horizontal_size_policy(nk::SizePolicy::Fixed);
        scan_button = button(top, "Scan", [this] { scan(); });
        scan_button->set_horizontal_size_policy(nk::SizePolicy::Fixed);
        scan_button->add_style_class("suggested");
        root->append(top);
        auto storage = box(nk::Orientation::Horizontal);
        usage->set_horizontal_size_policy(nk::SizePolicy::Expanding);
        storage->append(usage);
        storage->append(capacity);
        next_volume = button(storage, "Next volume", [this] {
            if (volumes.empty()) return;
            auto next = volumes.upper_bound(volume.value_or(0));
            volume = (next == volumes.end() ? volumes.begin() : next)->first;
            title();
            if (viewing_history) show_history();
        });
        usage->set_visible(false);
        capacity->set_visible(false);
        next_volume->set_visible(false);
        root->append(storage);
        root->append(coverage);
        root->append(alert);
        auto body = box(nk::Orientation::Horizontal);
        body->set_vertical_size_policy(nk::SizePolicy::Expanding);
        body->set_horizontal_size_policy(nk::SizePolicy::Expanding);
        auto side = box();
        button(side, "All resources", [this] {
            filter = -1;
            refresh();
        });
        for (auto label : {"Projects", "Package caches", "Docker", "Temporary files", "Protected"}) {
            filters.push_back(button(side, label, [this, i = int(filters.size())] {
                filter = i;
                refresh();
            }));
        }
        days = button(side, "Age filter", [this] {
            opts.old_only = !opts.old_only;
            refresh();
        });
        days->set_tooltip("Only resources unchanged for " + std::to_string(opts.policy.days) + " days");
        button(side, "History", [this] {
            if (!busy) show_history();
        });
        side->append(nk::Label::create("Include in scan"));
        auto provider = [&](std::string label, bool& enabled) {
            auto check = nk::CheckBox::create(std::move(label));
            check->set_checked(enabled);
            connections.emplace_back(check->on_toggled().connect([this, &enabled](bool on) {
                enabled = on;
                if (!opts.request.roots.empty()) scan();
            }));
            side->append(check);
            providers.push_back(check);
        };
        provider("Trust Cargo projects", opts.request.trust_cargo);
        providers.back()->set_tooltip("Run Cargo metadata in every workspace under the selected roots");
        provider("Package tools", opts.request.caches);
        provider("Local Docker", opts.request.docker);
        provider("DevSweep temp", opts.request.temporary);
        body->append(side);
        table->set_horizontal_size_policy(nk::SizePolicy::Expanding);
        table->set_vertical_size_policy(nk::SizePolicy::Expanding);
        table->set_row_height(35);
        table->ensure_accessible().set_name("Storage resources");
        std::vector<nk::DataTableColumn> columns;
        int n = 0;
        for (auto label : {"Resource", "Owner", "Allocated", "Estimate", "Age", "Status"}) {
            nk::DataTableColumn col;
            col.id = label;
            col.title = label;
            col.width = std::array{186.f, 104.f, 104.f, 98.f, 76.f, 88.f}[n];
            col.expand = n == 0 ? 1 : 0;
            col.text = [this, n](auto&, size_t i) -> std::string {
                auto& f = data->rows[visible.at(i)];
                if (!data->generation && n == 5) return "Cached";
                switch (n) {
                case 0:
                    return (checked(f) ? "✓ " : "") + f.kind + "  " +
                           display(f.path.filename().string());
                case 1:
                    return f.owners.empty() ? "—" : display(f.owners.front().filename().string());
                case 2:
                    return f.size_known ? size_label(f.allocated) : "Unknown";
                case 3:
                    return f.action ? size_label(f.recovery) : "—";
                case 4:
                    return f.latest ? std::to_string((std::time(nullptr) - f.latest) / 86400) + " d"
                                    : "—";
                default:
                    return f.status() == "Review" && !eligible(f, opts.policy) ? "Recent" : f.status();
                }
            };
            if (n >= 2 && n <= 4)
                col.less = [this, n](auto&, size_t i, size_t j) {
                    auto& a = data->rows[visible.at(i)];
                    auto& b = data->rows[visible.at(j)];
                    return n == 2   ? a.allocated < b.allocated
                           : n == 3 ? a.recovery < b.recovery
                                    : a.latest > b.latest;
                };
            columns.push_back(std::move(col));
            ++n;
        }
        table->set_columns(std::move(columns));
        connections.emplace_back(selection->on_selection_changed().connect([this] {
            if (!selection->selected_rows().empty()) focus(*selection->selected_rows().begin());
        }));
        connections.emplace_back(table->on_row_activated().connect([this](size_t i) { focus(i); }));
        auto center = box();
        center->set_horizontal_size_policy(nk::SizePolicy::Expanding);
        center->set_vertical_size_policy(nk::SizePolicy::Expanding);
        search->set_placeholder("Filter by type, path, owner or status");
        search->ensure_accessible().set_name("Filter resources");
        search->set_horizontal_size_policy(nk::SizePolicy::Expanding);
        connections.emplace_back(
            search->on_text_changed().connect([this](std::string_view) { refresh(); }));
        center->append(search);
        center->append(table);
        chart->set_horizontal_size_policy(nk::SizePolicy::Expanding);
        chart->set_vertical_size_policy(nk::SizePolicy::Expanding);
        chart->set_visible(false);
        chart_title->set_visible(false);
        center->append(chart_title);
        center->append(chart);
        receipts->set_visible(false);
        receipts->set_horizontal_size_policy(nk::SizePolicy::Expanding);
        receipts->set_vertical_size_policy(nk::SizePolicy::Expanding);
        center->append(receipts);
        body->append(center);
        auto detail = box();
        detail->append(nk::Label::create("Details"));
        detail->set_vertical_size_policy(nk::SizePolicy::Expanding);
        panel->set_vertical_size_policy(nk::SizePolicy::Expanding);
        detail->append(panel);
        pin = button(detail, "Pin project", [this] {
            if (!focused || busy) return;
            auto& f = data->rows[*focused];
            auto next = opts.request.settings;
            auto& pins = next.pins;
            if (f.pinned)
                pins.erase(f.owners.front());
            else
                pins.insert(f.owners.front());
            services.settings.save_settings({opts.request.settings, next});
            opts.request.settings = std::move(next);
            scan();
        });
        toggle = button(detail, "Add to review", [this] {
            if (!focused || busy) return;
            auto& f = data->rows[*focused];
            if (checked(f))
                std::erase(chosen, f.id);
            else if (eligible(f, opts.policy))
                chosen.push_back(f.id);
            controls();
            table->queue_redraw();
        });
        review_button = button(detail, "Review", [this] {
            launch([this, ids = chosen, id = data->generation,
                    p = opts.policy](const std::stop_token& stop, const EventSink&) {
                auto plan = services.session.preview(id, ids, p, stop);
                if (opts.log_json) services.diagnostics.event("preview", plan.items.size(), "ready");
                return [plan = std::move(plan)](Controller& c) { c.confirm(plan); };
            });
        });
        target->set_horizontal_size_policy(nk::SizePolicy::Expanding);
        target->set_placeholder("Free space target in GiB");
        target->ensure_accessible().set_name("Target available GiB");
        detail->append(target);
        button(detail, "Set target for shown volumes", [this] {
            if (busy) return;
            auto s = target->text();
            unsigned v{};
            auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
            if (ec != std::errc{} || p != s.data() + s.size() || v > Settings::max_target_gib)
                throw std::runtime_error("Enter whole GiB");
            auto next = opts.request.settings;
            for (auto& [id, _] : volumes)
                next.targets[id] = GiB * v;
            services.settings.save_settings({opts.request.settings, next});
            opts.request.settings = std::move(next);
            scan();
        });
        body->append(detail);
        root->append(body);
        root->append(status);
        auto frame = box();
        root->set_vertical_size_policy(nk::SizePolicy::Expanding);
        root->set_horizontal_size_policy(nk::SizePolicy::Expanding);
        frame->append(root);
        window.set_child(frame);
        connections.emplace_back(window.on_close_requested().connect([this] { app.quit(); }));
        controls();
        if (!opts.request.roots.empty()) {
            start_monitor();
            scan();
        }
        (void)app.event_loop().set_interval(1min, [weak = weak_from_this()] {
            if (auto c = weak.lock(); c && !c->busy) c->title();
        });
        (void)app.event_loop().set_interval(1s, [weak = weak_from_this()] {
            if (auto c = weak.lock(); c && !c->busy) {
                if (c->viewing_history || !c->chosen.empty() || (c->dialog && c->dialog->is_presented()))
                    return;
                if (!c->opts.request.roots.empty() && c->rule_feed && c->rule_feed->changed()) {
                    c->scan();
                    return;
                }
                if (!c->feed) return;
                auto now = c->services.now();
                c->schedule.changed(now, c->feed->take());
                if (c->data->finished && !c->focused &&
                    c->schedule.due(now, c->feed->active(), c->opts.request))
                    c->scan(c->schedule.dirty(now, c->feed->active(), c->opts.request));
            }
        });
    }
};
} // namespace
void present_review(nk::Dialog& dialog, nk::Window& window) {
    dialog.present(window);
}
std::shared_ptr<Dashboard> dashboard(nk::Application& app, nk::Window& window, Options opts,
                                     DashboardServices services) {
    auto controller = std::make_shared<Controller>(app, window, std::move(opts), std::move(services));
    controller->setup();
    return controller;
}
} // namespace devsweep
