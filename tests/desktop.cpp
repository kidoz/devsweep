#include "application.hpp"
#include "cleanup_fixture.hpp"
#include "controller.hpp"
#include "report.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <nk/model/abstract_list_model.h>
#include <nk/model/selection_model.h>
#include <nk/platform/application.h>
#include <nk/platform/events.h>
#include <nk/platform/window.h>
#include <nk/platform/window_inspector.h>
#include <nk/render/snapshot_context.h>
#include <nk/widgets/button.h>
#include <nk/widgets/chart_view.h>
#include <nk/widgets/check_box.h>
#include <nk/widgets/combo_box.h>
#include <nk/widgets/data_table.h>
#include <nk/widgets/dialog.h>
#include <nk/widgets/label.h>
#include <nk/widgets/progress_bar.h>
#include <nk/widgets/text_area.h>
#include <nk/widgets/text_field.h>
#include <source_location>
#include <sstream>
#include <unistd.h>
#include <utility>
#include <vector>

using namespace devsweep;
namespace {
struct FakeFeed final : ChangeSource {
    bool pending{};
    bool active() const override { return true; }
    bool changed() override { return std::exchange(pending, false); }
};
template <class T> T* find(nk::Widget* widget, std::string_view label = {}) {
    if (!widget) return nullptr;
    if (auto match = dynamic_cast<T*>(widget)) {
        if constexpr (std::is_same_v<T, nk::Button> || std::is_same_v<T, nk::CheckBox>) {
            if (match->label() == label) return match;
        } else if constexpr (std::is_same_v<T, nk::Label>) {
            if (match->text().starts_with(label)) return match;
        } else if constexpr (std::is_same_v<T, nk::TextArea> || std::is_same_v<T, nk::TextField>) {
            if (label.empty() || match->ensure_accessible().name() == label) return match;
        } else
            return match;
    }
    for (auto& child : widget->children())
        if (auto* match = find<T>(child.get(), label)) return match;
    return nullptr;
}
void require(bool ok, std::source_location loc = std::source_location::current()) {
    if (!ok) throw std::runtime_error("Dashboard check failed at " + std::to_string(loc.line()));
}

std::vector<nk::Point> text_positions(const nk::Widget& widget) {
    nk::SnapshotContext context;
    widget.snapshot(context);
    std::vector<nk::Point> positions;
    auto collect = [&](auto& self, const nk::RenderNode& node) -> void {
        if (node.kind() == nk::RenderNodeKind::Text) positions.push_back(node.bounds().origin());
        for (const auto& child : node.children())
            self(self, *child);
    };
    collect(collect, *context.take_root());
    return positions;
}
} // namespace
int main(int argc, char** argv) try {
    CleanupFixture fixture;
    char path[] = "/tmp/devsweep-dashboard-XXXXXX";
    require(mkdtemp(path) != nullptr);
    auto root = fs::canonical(path);
    auto file = root / "go-build/ab/file";
    fs::create_directories(file.parent_path());
    fs::create_directories(root / "project/node_modules");
    std::ofstream(root / "project/package.json") << "{}";
    std::ofstream(file) << "generated";
    std::ofstream(root / "go") << R"(#!/bin/sh
case "$1" in
env) echo "{\"GOCACHE\":\"$HOME/go-build\",\"GOMODCACHE\":\"$HOME/mod\"}";;
version) echo test;;
clean) [ "$2" = "-cache" ] && /bin/rm "$HOME/go-build/ab/file";;
*) exit 1;;
esac
)";
    fs::permissions(root / "go", fs::perms::owner_all);
    setenv("HOME", root.c_str(), 1);
    setenv("PATH", root.c_str(), 1);
    nk::Application app(argc, argv);
    nk::Window window({.title = "DevSweep dashboard test", .width = 1360, .height = 740});
    Options opts;
    opts.request.roots = {root / "project"};
    opts.request.caches = true;
#ifdef TEST_LUA
    auto user_rule = root / ".devsweep/rules/extra.lua";
    fs::create_directories(user_rule.parent_path());
    fs::permissions(root / ".devsweep", fs::perms::owner_all);
    std::ofstream(user_rule) << R"(return {api_version=3})";
    auto catalog = root / ".devsweep/catalog";
    fs::create_directory(catalog);
    auto create_package = [&](const std::string& version) {
        std::ofstream(catalog / ("demo-" + version + ".lua"))
            << R"(-- devsweep-package {"format":1,"id":"demo","name":"Demo","version":")" << version
            << R"(","api_version":2,"requires":[]}
return {api_version=2,id="demo",name="Demo",version=")"
            << version << R"(",markers={},detect=function() end})";
    };
    create_package("1.0.0");
    create_package("2.0.0");
    auto plugin = user_rule.parent_path() / "site.lua";
    std::ofstream(plugin) << R"(return {api_version=2,id="site",name="Site plugin",version="1.0.0",
      parameters={priority=15},markers={},detect=function(d,p) if d.name=="generated" then
        return {label="Generated site",classification="Output",score=p.priority} end end,
      report=function(t,p) return {summary=t.matches.." site outputs"} end,
      test=function(detect,p) return p.priority==83 end})";
    opts.request.rules = {root / "rules.lua"};
    std::ofstream(opts.request.rules.front())
        << R"(return {markers={},detect=function(d) if d.name=="generated" then return "Site" end end})";
#endif
    Application application;
    auto& session = application.session();
    std::ostringstream logs;
    Diagnostics diagnostics(logs);
    opts.log_json = true;
    DashboardServices services{session,     application.settings(), application.history(),
                               diagnostics, application.rules(),    application.packages()};
    auto now = std::chrono::steady_clock::now();
    services.now = [&] { return now; };
    FakeFeed* feed = nullptr;
    services.watch = [&](const std::vector<fs::path>& roots) {
        require(roots == opts.request.roots);
        auto fake = std::make_unique<FakeFeed>();
        feed = fake.get();
        return fake;
    };
    int presentations = 0;
    services.present = [&](nk::Dialog& dialog, nk::Window& host) {
        present_review(dialog, host);
        // Native deactivation clears focus before the next timer tick.
        auto* cancel = find<nk::Button>(&dialog, "Cancel");
        require(cancel && nk::has_flag(cancel->state_flags(), nk::StateFlags::Focused));
        ++presentations;
    };
    auto dashboard_owner = dashboard(app, window, opts, std::move(services));
    require(feed != nullptr);
    window.present();
    auto click = [&](std::string_view label) {
        auto* b = find<nk::Button>(window.child(), label);
        require(b && b->is_sensitive());
        b->on_clicked().emit();
    };
    int stage = -2;
    SnapshotId previous{};
    (void)app.event_loop().set_interval(std::chrono::milliseconds(100), [&] {
        auto* table = find<nk::DataTable>(window.child());
        if (!table || !table->model() || !find<nk::Button>(window.child(), "Scan")) return;
        if (stage < 0) {
            click("Performance");
            auto* dialog = dashboard_owner->dialog.get();
            require(dialog && dialog->is_presented());
            auto* workers = find<nk::TextField>(dialog);
            auto* apply = find<nk::Button>(dialog, "Apply");
            auto* background = find<nk::CheckBox>(dialog, "Use background priority");
            auto* adaptive = find<nk::CheckBox>(dialog, "Slow down under high system load");
            auto* rate = find<nk::TextField>(dialog, "Entries per second (0–1000000, 0 unlimited)");
            auto* heap = find<nk::TextField>(dialog, "Lua heap per rule in KiB (64–1024)");
            auto* cache = find<nk::TextField>(dialog, "Cached directories (0–65536, 0 off)");
            require(workers && apply && background && adaptive && rate && heap && cache);
            require(find<nk::Label>(dialog, "Last scan") && find<nk::Label>(dialog, "Process peak") &&
                    find<nk::Label>(dialog, "Reused "));
            if (stage == -2) {
                require(!background->is_checked());
                workers->set_text(std::to_string(ScanLimits::max_workers + 1));
                require(!apply->is_sensitive());
                workers->set_text(std::to_string(ScanLimits::max_workers));
                require(apply->is_sensitive());
                background->set_checked(true);
                adaptive->set_checked(true);
                struct LimitCase {
                    nk::TextField* field;
                    const char *invalid, *valid;
                };
                for (auto [field, invalid, valid] :
                     {LimitCase{workers, "0", "1"}, LimitCase{rate, "1000001", "20000"},
                      LimitCase{heap, "63", "256"}, LimitCase{cache, "65537", "128"}}) {
                    field->set_text(invalid);
                    require(!apply->is_sensitive());
                    field->set_text(valid);
                    require(apply->is_sensitive());
                }
                require(bool(window.inspector().capture_debug_screenshot()));
                previous = session.snapshot().generation;
                dialog->close(nk::DialogResponse::Accept);
            } else {
                require(background->is_checked() && adaptive->is_checked());
                require(rate->text() == "20000" && heap->text() == "256" && cache->text() == "128");
                require(workers->text() == "1" && session.snapshot().generation > previous);
                dialog->close(nk::DialogResponse::Cancel);
            }
            ++stage;
            return;
        }
        if (stage == 0) {
            require(table->model()->row_count() == 2);
            require(session.snapshot().rows.size() == 2);
            require(!find<nk::Button>(window.child(), "Review (0)")->is_sensitive());
            click("Package caches (!)");
            require(table->model()->row_count() == 1);
            auto* search = find<nk::TextField>(window.child());
            require(search && search->ensure_accessible().name() == "Filter resources");
            search->grab_focus();
            require(!nk::has_flag(table->state_flags(), nk::StateFlags::Focused));
            const auto before = text_positions(*table);
            require(before.size() > table->columns().size());
            const auto body = table->allocation();
            for (auto type : {nk::MouseEvent::Type::Press, nk::MouseEvent::Type::Release}) {
                window.dispatch_mouse_event(
                    {.type = type,
                     .x = body.x + 20,
                     .y = body.y + table->header_height() + table->row_height() / 2,
                     .button = 1});
            }
            require(nk::has_flag(table->state_flags(), nk::StateFlags::Focused));
            require(table->selection_model()->is_selected(0));
            require(text_positions(*table) == before);
            search->grab_focus();
            require(!nk::has_flag(table->state_flags(), nk::StateFlags::Focused));
            require(text_positions(*table) == before);
            require(table->ensure_accessible().name().find("go-build") != std::string_view::npos);
            click("Add to review");
            require(!find<nk::Button>(window.child(), "Performance")->is_sensitive());
            click("All resources");
            require(table->ensure_accessible().name() == "Storage resources");
            require(find<nk::TextArea>(window.child(), "Resource details")->text().find("go-build") ==
                    std::string::npos);
            require(!find<nk::Button>(window.child(), "Add to review")->is_sensitive());
            search->set_text("NoDe_MoDuLeS");
            require(table->model()->row_count() == 1);
            search->set_text("no-such-resource");
            require(table->model()->row_count() == 0);
            search->set_text("");
            require(table->model()->row_count() == 2);
            auto* bar = find<nk::ProgressBar>(window.child());
            require(bar && bar->fraction() >= 0 && bar->fraction() <= 1);
            click("Age filter");
            click("Show all ages");
            table->sort_by_column(2, nk::DataTableSortDirection::Descending);
            click("Review (1)");
            ++stage;
        } else if (stage < 3) {
            auto* dialog = dashboard_owner->dialog.get();
            if (!dialog || !dialog->is_presented()) return;
            require(find<nk::TextArea>(dialog)->text().find(file.parent_path().parent_path().string()) !=
                    std::string::npos);
            require(presentations == stage);
            require(bool(window.inspector().capture_debug_screenshot()));
            if (stage == 1) {
                require(dialog->handle_key_event(
                    {.type = nk::KeyEvent::Type::Press, .key = nk::KeyCode::Return}));
                require(!dialog->is_presented());
                require(fs::exists(file));
                click("Review (1)");
            } else
                dialog->close(nk::DialogResponse::Accept);
            ++stage;
        } else if (stage == 3) {
            require(!fs::exists(file) && fs::exists(root / "project/package.json"));
            require(find<nk::Button>(window.child(), "Review (0)") != nullptr);
            application.history().record_volume({99999, root, 1000000000000000ULL, 0, 0});
            click("History");
            auto* chart = find<nk::ChartView>(window.child());
            require(chart && chart->is_visible() && !table->is_visible() && chart->points().size() >= 2);
            for (const auto& point : chart->points())
                require(point.value < 1000000000000000.0 / GiB);
            require(bool(window.inspector().capture_debug_screenshot()));
            auto* receipts = find<nk::TextArea>(window.child(), "Cleanup receipts");
            require(receipts && receipts->is_visible() && receipts->cursor_position() == 0);
            auto* samples = find<nk::TextArea>(window.child(), "Volume samples");
            require(samples && samples->text().find("available") != std::string::npos);
            for (auto label : {"Completed", "Estimated", "Available", "Observed change", "go-build"})
                require(receipts->text().find(label) != std::string::npos);
            click("All resources");
            require(table->is_visible() && !chart->is_visible() && !receipts->is_visible());
            fs::create_directories(root / "project/new/__pycache__");
            std::ofstream(root / "project/new/a.py") << "pass";
            std::ofstream(root / "project/new/__pycache__/a.pyc") << "fixture";
            fs::create_directories(root / "project/generated");
            previous = session.snapshot().generation;
            feed->pending = true;
            now += std::chrono::minutes(1);
            ++stage;
        } else {
            if (feed->pending) return;
            now += std::chrono::seconds(3);
            if (session.snapshot().generation == previous) return;
            require(std::any_of(session.snapshot().rows.begin(), session.snapshot().rows.end(),
                                [](const auto& row) { return row.kind == "Python bytecode"; }));
#ifdef TEST_LUA
            if (stage == 4) {
                auto* search = find<nk::TextField>(window.child());
                search->set_text("generated");
                require(table->model()->row_count() == 1);
                table->selection_model()->select(0);
                require(!find<nk::Button>(window.child(), "Add to review")->is_sensitive());
                require(
                    find<nk::TextArea>(window.child(), "Resource details")->text().find("Lua: Site") !=
                    std::string::npos);
                click("Rules");
                ++stage;
                return;
            }
            auto* dialog = dashboard_owner->dialog.get();
            if (stage == 5 || stage == 6) {
                require(dialog && dialog->is_presented());
                auto* first = find<nk::CheckBox>(dialog, opts.request.rules.front().string());
                auto* extra = find<nk::CheckBox>(dialog, user_rule.string());
                auto* validation = find<nk::Button>(dialog, "Validate selected");
                require(first && first->is_checked() && extra && validation);
                auto* site = find<nk::CheckBox>(dialog, plugin.string());
                auto* options = find<nk::TextArea>(dialog, "Plugin options");
                require(site && options);
                if (stage == 5) {
                    require(!site->is_checked());
                    site->set_checked(true);
                    options->set_text("missing-equals");
                    require(!validation->is_sensitive());
                    options->set_text("site.priority=83");
                    require(!extra->is_checked());
                    extra->set_checked(true);
                    require(validation->is_sensitive());
                    validation->on_clicked().emit();
                } else {
                    auto info = find<nk::TextArea>(dialog, "Rule diagnostics")->text();
                    require(info.find("Test passed") != std::string::npos);
                    require(info.find("OK") != std::string::npos &&
                            info.find("api_version") != std::string::npos);
                    require(bool(window.inspector().capture_debug_screenshot()));
                    first->set_checked(false);
                    extra->set_checked(false);
                    auto* remember =
                        find<nk::CheckBox>(dialog, "Save user file selection for --user-rules");
                    require(remember && !remember->is_checked());
                    remember->set_checked(true);
                    auto* profile = find<nk::CheckBox>(dialog, "Profile plugin calls");
                    require(profile && !profile->is_checked());
                    profile->set_checked(true);
                    previous = session.snapshot().generation;
                    dialog->close(nk::DialogResponse::Accept);
                }
                ++stage;
                return;
            }
            if (stage == 7) {
                require(table->model()->row_count() == 1);
                table->selection_model()->select(0);
                require(find<nk::TextArea>(window.child(), "Resource details")
                            ->text()
                            .find("Score 83/100") != std::string::npos);
                require(!find<nk::Button>(window.child(), "Add to review")->is_sensitive());
                require(application.settings().load_settings().disabled_rules ==
                        std::set<fs::path>{"extra.lua"});
                const auto& run = session.snapshot().plugins.at("site");
                require(run.advice.summary == "1 site outputs" && run.calls > 0 && run.peak_bytes > 0);
                require(find<nk::TextArea>(window.child(), "Resource details")
                            ->text()
                            .find(run.advice.summary) != std::string::npos);
                previous = session.snapshot().generation;
                std::ifstream input(plugin);
                std::ostringstream stream;
                stream << input.rdbuf();
                auto code = stream.str();
                std::string score = "score=p.priority";
                code.replace(code.find(score), score.size(), "score=92");
                auto replacement = root / "replacement.lua";
                std::ofstream(replacement) << code;
                fs::rename(replacement, plugin);
                ++stage;
                return;
            }
            if (stage == 8) {
                require(
                    std::any_of(session.snapshot().rows.begin(), session.snapshot().rows.end(),
                                [](const auto& row) { return row.plugin && row.plugin->score == 92; }));
                click("Plugins");
                ++stage;
                return;
            }
            if (stage == 9) {
                auto* stats = find<nk::TextArea>(dialog, "Plugin diagnostics");
                require(stats && stats->text().find("bytes peak") != std::string::npos);
                require(stats->text().find("NuGet") == std::string::npos);
                require(bool(window.inspector().capture_debug_screenshot()));
                dialog->close(nk::DialogResponse::Close);
                click("Rules");
                ++stage;
                return;
            }
            if (stage == 10) {
                auto* save = find<nk::Button>(dialog, "Save options");
                require(save && save->is_sensitive());
                save->on_clicked().emit();
                ++stage;
                return;
            }
            if (stage == 11) {
                require(std::get<int>(
                            application.settings().load_settings().saved_plugins.at("site").values.at(
                                "priority")) == 83);
                require(dialog && dialog->is_presented());
                auto* site = find<nk::CheckBox>(dialog, plugin.string());
                require(site && site->is_checked());
                site->set_checked(false);
                require(!find<nk::Button>(dialog, "Validate selected")->is_sensitive());
                previous = session.snapshot().generation;
                dialog->close(nk::DialogResponse::Accept);
                ++stage;
                return;
            }
            require(table->model()->row_count() == 0 && !session.snapshot().providers.contains("Lua"));
            if (stage == 12) {
                click("Plugins");
                ++stage;
                return;
            }
            auto* library = find<nk::ComboBox>(dialog);
            require(library && dialog->is_presented());
            auto select = [&](std::string_view name) {
                for (size_t i = 0; i < library->item_count(); ++i)
                    if (library->item(i).find(name) != std::string::npos) {
                        library->set_selected_index(static_cast<int>(i));
                        return;
                    }
                require(false);
            };
            auto act = [&](std::string_view label) {
                auto* button = find<nk::Button>(dialog, label);
                require(button && button->is_sensitive());
                button->on_clicked().emit();
                ++stage;
            };
            if (stage == 13) {
                select("site.lua");
                act("Reset options");
                return;
            }
            if (stage == 14) {
                require(application.settings().load_settings().saved_plugins.empty());
                select("Demo  1.0.0");
                act("Install");
                return;
            }
            if (stage == 15) {
                select("Installed");
                act("Disable");
                return;
            }
            if (stage == 16) {
                require(application.settings().load_settings().disabled_rules.contains("demo.lua"));
                act("Enable");
                return;
            }
            if (stage == 17) {
                select("Demo  2.0.0");
                act("Update");
                return;
            }
            if (stage == 18) {
                require(library->selected_text().find("2.0.0") != std::string::npos);
                require(bool(window.inspector().capture_debug_screenshot()));
                act("Roll back");
                return;
            }
            if (stage == 19) {
                require(library->selected_text().find("1.0.0") != std::string::npos);
                act("Uninstall");
                return;
            }
            require(application.settings().load_settings().disabled_rules ==
                    std::set<fs::path>{"extra.lua"});
            require(!fs::exists(root / ".devsweep/plugins/demo.lua"));
            dialog->close(nk::DialogResponse::Close);
#else
            require(!find<nk::Button>(window.child(), "Rules"));
#endif
            std::cout
                << "Selection, sort, filter, modal cancellation and confirmed fixture cleanup passed\n";
            app.quit();
        }
    });
    (void)app.event_loop().set_timeout(std::chrono::seconds(12), [&] {
        std::cerr << "Timed out in stage " << stage << '\n';
        app.quit(1);
    });
    int result = app.run();
    dashboard_owner.reset();
    require(logs.str().find("\"type\":\"cleanup\"") != std::string::npos);
    require(logs.str().find(root.string()) == std::string::npos);
    fs::remove_all(root);
    return result;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
