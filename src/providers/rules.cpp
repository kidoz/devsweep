#include "rules.hpp"
#include <algorithm>
#include <bit>
#include <charconv>
#include <cstdlib>
#include <stdexcept>
#include <utility>
#ifdef HAVE_LUA
#include <lua.hpp>
#endif

namespace devsweep {
bool valid_plugin_label(std::string_view text) {
    return !(text.empty() || text.size() > 48 || text.front() == ' ' || text.back() == ' ' ||
             text.find_first_not_of(
                 "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 ._+-") != text.npos);
}

bool valid_version(std::string_view version) {
    for (int i = 0; i < 3; ++i) {
        auto dot = version.find('.');
        auto field = version.substr(0, dot);
        if (field.empty() || field.size() > 6 || (field.size() > 1 && field.front() == '0') ||
            field.find_first_not_of("0123456789") != field.npos)
            return false;
        if (dot == version.npos) return i == 2;
        version.remove_prefix(dot + 1);
    }
    return false;
}

bool valid_plugin_key(std::string_view key) {
    return !key.empty() && key.size() <= 32 && key.front() >= 'a' && key.front() <= 'z' &&
           key.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") == key.npos;
}
bool valid_plugin_text(std::string_view text) {
    return text.size() <= 128 &&
           std::all_of(text.begin(), text.end(), [](unsigned char c) { return c >= 32 && c <= 126; });
}

std::string parameter_type(const Parameter& value) {
    return std::holds_alternative<bool>(value)  ? "boolean"
           : std::holds_alternative<int>(value) ? "integer"
                                                : "string";
}
std::string parameter_text(const Parameter& value) {
    if (auto flag = std::get_if<bool>(&value)) return *flag ? "true" : "false";
    if (auto number = std::get_if<int>(&value)) return std::to_string(*number);
    return std::get<std::string>(value);
}
Parameter parse_parameter(std::string_view type, std::string_view text) {
    if (type == "boolean" && (text == "true" || text == "false")) return text == "true";
    if (type == "integer") {
        int n{};
        auto [p, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
        if (ec == std::errc{} && p == text.data() + text.size()) return n;
    }
    if (type == "string" && valid_plugin_text(text)) return std::string(text);
    throw std::runtime_error("Invalid plugin parameter");
}
void apply_saved(InventoryRules& runtime, const fs::path& file, const SavedPlugins& settings) {
    if (!runtime.plugin) return;
    auto saved = settings.find(runtime.plugin->id);
    if (saved == settings.end() || saved->second.file != file) return;
    for (const auto& [key, value] : saved->second.values) {
        auto slot = runtime.parameters.find(key);
        if (slot == runtime.parameters.end() || slot->second.index() != value.index())
            throw std::runtime_error("Saved settings incompatible. Run plugins reset " +
                                     runtime.plugin->id);
        slot->second = value;
    }
}

void PluginBindings::bind(InventoryRules& runtime) {
    if (!runtime.plugin) return;
    const auto& id = runtime.plugin->id;
    auto [slot_status, inserted] = available.emplace(id, false);
    if (!inserted) {
        slot_status->second = false;
        throw std::runtime_error("Duplicate Lua plugin ID " + id);
    }
    auto settings = options.find(id);
    if (settings == options.end()) {
        slot_status->second = true;
        return;
    }
    for (const auto& [key, text] : settings->second) {
        auto slot = runtime.parameters.find(key);
        if (slot == runtime.parameters.end())
            throw std::runtime_error("Unknown plugin parameter for " + id);
        auto& value = slot->second;
        try {
            value = parse_parameter(parameter_type(value), text);
        } catch (const std::runtime_error&) {
            throw std::runtime_error(
                std::string("Invalid value for ").append(id).append(".").append(key));
        }
    }
    slot_status->second = true;
}
std::string PluginBindings::error() const {
    for (const auto& [id, _] : options)
        if (!available.contains(id)) return "No selected plugin for " + id;
    return {};
}

std::uint32_t InventoryRules::marker(std::string_view name) const {
    for (size_t i = 0; i < markers.size() && i < 32; ++i)
        if (markers[i] == name) return std::uint32_t{1} << i;
    return 0;
}

void RuleSet::add(const fs::path& file, std::unique_ptr<InventoryRules> runtime) {
    if (!runtime || entries.size() >= max_rule_files)
        throw std::runtime_error("Invalid inventory rule set");
    bindings.bind(*runtime);
    PluginRun* run = nullptr;
    if (runtime->plugin) {
        run = &runs[runtime->plugin->id];
        run->source = file;
        run->reporting = runtime->reporting;
        if (profile) run->peak_bytes = runtime->peak_bytes();
    }
    auto names = runtime->marker_names();
    for (size_t i = 0; i < names.size() && i < 32; ++i)
        targets[names[i]].push_back({entries.size(), std::uint32_t{1} << i});
    entries.push_back({file, std::move(runtime), run});
}

void RuleSet::observe(MarkerSets& sets, std::string_view name, bool directory) const {
    auto found = targets.find(name);
    if (found == targets.end()) return;
    for (const auto& target : found->second) {
        if (!entries[target.index].runtime) continue;
        auto& set = sets[target.index];
        (directory ? set.directories : set.files) |= target.bit;
    }
}

RuleMatch RuleSet::detect(std::string_view name, const MarkerSets& here, const MarkerSets& parent) {
    for (size_t i = 0; i < entries.size(); ++i) {
        auto& entry = entries[i];
        if (!entry.runtime) continue;
        using Clock = std::chrono::steady_clock;
        const bool measure = profile && entry.run;
        auto start = measure ? Clock::now() : Clock::time_point{};
        auto record = [&] {
            if (!measure) return;
            auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start);
            entry.run->elapsed_ns += static_cast<Bytes>(elapsed.count());
            ++entry.run->calls;
            entry.run->peak_bytes = std::max(entry.run->peak_bytes, entry.runtime->peak_bytes());
        };
        try {
            auto match = entry.runtime->detect(name, here[i], parent[i]);
            if (!entry.runtime->cache_hit()) record();
            if (!match.label.empty())
                return {std::move(match.label), entry.file, std::move(match.plugin)};
        } catch (const std::runtime_error& e) {
            record();
            issues.push_back(display(entry.file.string()) + " • " + e.what());
            if (entry.runtime->plugin) bindings.available.at(entry.runtime->plugin->id) = false;
            entry.runtime.reset();
        }
    }
    return {};
}

#ifdef HAVE_LUA
namespace {

constexpr int hook_interval = 100;
constexpr int instruction_limit = 20000;

struct Budget {
    std::stop_token stop;
    size_t limit;
    size_t used{}, peak{};
    int remaining{};

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters) -- fixed lua_Alloc signature
    static void* allocate(void* context, void* ptr, size_t old, size_t size) {
        auto& budget = *static_cast<Budget*>(context);
        // Lua supplies a type tag instead of the old size for new objects.
        size_t rest = budget.used - (ptr ? old : 0);
        if (!size) {
            std::free(ptr);
            budget.used = rest;
            return nullptr;
        }
        if (size > budget.limit - rest) return nullptr;
        void* result = std::realloc(ptr, size);
        if (result) {
            budget.used = rest + size;
            budget.peak = std::max(budget.peak, budget.used);
        }
        return result;
    }

    static void tick(lua_State* state, lua_Debug*) {
        void* context{};
        lua_getallocf(state, &context);
        auto& budget = *static_cast<Budget*>(context);
        budget.remaining -= hook_interval;
        if (budget.remaining <= 0 || budget.stop.stop_requested()) {
            lua_pushnil(state);
            lua_error(state);
        }
    }
};

std::string_view string_at(lua_State* l, int index) {
    if (lua_type(l, index) != LUA_TSTRING) throw std::runtime_error("Expected a Lua string");
    size_t size{};
    auto text = lua_tolstring(l, index, &size);
    return {text, size};
}

std::string identifier(lua_State* l, int index) {
    auto key = string_at(l, index);
    if (!valid_plugin_key(key)) throw std::runtime_error("Invalid plugin ID or parameter name");
    return std::string(key);
}

std::string label_at(lua_State* l, int index) {
    auto text = string_at(l, index);
    if (!valid_plugin_label(text)) throw std::runtime_error("Invalid Lua inventory label");
    return std::string(text);
}

Parameter parameter(lua_State* l) {
    if (lua_isboolean(l, -1)) return lua_toboolean(l, -1) != 0;
    if (lua_isinteger(l, -1) && std::in_range<int>(lua_tointeger(l, -1)))
        return static_cast<int>(lua_tointeger(l, -1));
    if (lua_type(l, -1) == LUA_TSTRING && valid_plugin_text(string_at(l, -1)))
        return std::string(string_at(l, -1));
    throw std::runtime_error("Expected a boolean, 32-bit integer or short text parameter");
}

// Inspect only existing stack values outside protected calls. No string coercion or Lua allocation.
void read_plugin(lua_State* l, InventoryRules& rules) {
    PluginIdentity info;
    lua_pushnil(l);
    while (lua_next(l, 3)) {
        auto field = string_at(l, -2);
        if (field == "id")
            info.id = identifier(l, -1);
        else if (field == "name")
            info.name = label_at(l, -1);
        else if (field == "version") {
            auto version = string_at(l, -1);
            if (!valid_version(version)) throw std::runtime_error("Invalid plugin version");
            info.version = version;
        } else if (field == "parameters") {
            if (!lua_istable(l, -1)) throw std::runtime_error("Expected plugin parameters table");
            lua_pushnil(l);
            while (lua_next(l, -2)) {
                if (rules.parameters.size() >= max_plugin_parameters)
                    throw std::runtime_error("Too many plugin parameters");
                rules.parameters.emplace(identifier(l, -2), parameter(l));
                lua_pop(l, 1);
            }
        } else if (field != "api_version" && field != "markers" && field != "detect" &&
                   field != "test" && field != "report" && field != "incremental")
            throw std::runtime_error("Unknown plugin field");
        lua_pop(l, 1);
    }
    if (info.id.empty() || info.version.empty() || info.name.empty())
        throw std::runtime_error("Plugin requires id, name and version");
    if (!lua_isnil(l, 4) && !lua_isfunction(l, 4)) throw std::runtime_error("Invalid plugin test");
    if (!lua_isnil(l, 5) && !lua_isfunction(l, 5)) throw std::runtime_error("Invalid plugin report");
    rules.reporting = lua_isfunction(l, 5);
    rules.plugin = std::move(info);
}

Detection plugin_result(lua_State* l, const PluginIdentity& identity) {
    if (!lua_istable(l, -1)) throw std::runtime_error("Expected a plugin finding or nil");
    std::string label, classification;
    std::optional<unsigned> score;
    lua_pushnil(l);
    while (lua_next(l, -2)) {
        auto field = string_at(l, -2);
        if (field == "label")
            label = label_at(l, -1);
        else if (field == "classification")
            classification = label_at(l, -1);
        else if (field == "score") {
            auto n = lua_tointeger(l, -1);
            if (!lua_isinteger(l, -1) || n < 0 || n > 100)
                throw std::runtime_error("Expected integer score from 0 to 100");
            score = static_cast<unsigned>(n);
        } else
            throw std::runtime_error("Unknown plugin finding field");
        lua_pop(l, 1);
    }
    if (label.empty() || classification.empty() || !score)
        throw std::runtime_error("Plugin finding requires label, classification and score");
    return {std::move(label), PluginFinding{identity, std::move(classification), *score}};
}

class LuaRules final : public InventoryRules {
    Budget budget;
    std::unique_ptr<lua_State, decltype(&lua_close)> state;
    std::string_view name;
    RuleMarkers here{}, parent{};
    PluginTotals totals;

    // Keep allocating API calls inside protected C callbacks. Lua errors can
    // jump out of these frames, so no C++ objects needing destruction live here.
    static int initialize(lua_State* l) {
        lua_call(l, 0, 1);
        if (!lua_istable(l, 1)) return 0;
        lua_getfield(l, 1, "api_version");
        bool plugin = lua_isinteger(l, -1) && lua_tointeger(l, -1) == plugin_api_version;
        if (!plugin && !lua_isnil(l, -1) &&
            (!lua_isinteger(l, -1) || lua_tointeger(l, -1) != rule_api_version)) {
            lua_pushboolean(l, 0);
            lua_pushnil(l);
            return 2;
        }
        lua_pop(l, 1);
        lua_getfield(l, 1, "detect");
        lua_getfield(l, 1, "markers");
        if (!lua_isfunction(l, 2) || !lua_istable(l, 3)) return 0;
        lua_Integer count = 0;
        lua_pushnil(l);
        while (lua_next(l, 3)) {
            if (++count > 32 || !lua_isinteger(l, -2) || lua_type(l, -1) != LUA_TSTRING) return 0;
            lua_pop(l, 1);
        }
        for (lua_Integer i = 1; i <= count; ++i) {
            if (lua_rawgeti(l, 3, i) != LUA_TSTRING) return 0;
            lua_pop(l, 1);
        }
        if (plugin) {
            lua_pushvalue(l, 1);
            lua_getfield(l, 1, "test");
            lua_getfield(l, 1, "report");
        } else {
            lua_pushnil(l);
            lua_pushnil(l);
            lua_pushnil(l);
        }
        lua_getfield(l, 1, "incremental");
        return 6;
    }

    void push_parameters(lua_State* l) const {
        lua_createtable(l, 0, static_cast<int>(parameters.size()));
        for (const auto& [key, value] : parameters) {
            if (auto flag = std::get_if<bool>(&value))
                lua_pushboolean(l, *flag);
            else if (auto number = std::get_if<int>(&value))
                lua_pushinteger(l, *number);
            else {
                const auto& text = std::get<std::string>(value);
                lua_pushlstring(l, text.data(), text.size());
            }
            lua_setfield(l, -2, key.c_str());
        }
    }

    static int run_report(lua_State* l) {
        auto* self = static_cast<LuaRules*>(lua_touserdata(l, 1));
        lua_createtable(l, 0, 3);
        lua_pushinteger(l, static_cast<lua_Integer>(self->totals.matches));
        lua_setfield(l, -2, "matches");
        lua_pushinteger(l, static_cast<lua_Integer>(self->totals.allocated));
        lua_setfield(l, -2, "allocated_bytes");
        lua_pushinteger(l, static_cast<lua_Integer>(self->totals.logical));
        lua_setfield(l, -2, "logical_bytes");
        self->push_parameters(l);
        lua_call(l, 2, 1);
        return 1;
    }

    static int run_test(lua_State* l) {
        auto* self = static_cast<LuaRules*>(lua_touserdata(l, 1));
        self->push_parameters(l);
        lua_call(l, 2, 1);
        return 1;
    }

    void push_markers(lua_State* l, const char* field, std::uint32_t mask) const {
        // Validation supplies an all-bits mask even for a shorter marker list.
        if (markers.size() < 32) mask &= (std::uint32_t{1} << markers.size()) - 1U;
        lua_createtable(l, 0, std::popcount(mask));
        while (mask) {
            auto i = std::countr_zero(mask);
            mask &= mask - 1U;
            lua_pushboolean(l, 1);
            lua_setfield(l, -2, markers[i].c_str());
        }
        lua_setfield(l, -2, field);
    }

    static int evaluate(lua_State* l) {
        auto& self = *static_cast<LuaRules*>(lua_touserdata(l, 1));
        lua_createtable(l, 0, 5);
        lua_pushlstring(l, self.name.data(), self.name.size());
        lua_setfield(l, -2, "name");
        self.push_markers(l, "files", self.here.files);
        self.push_markers(l, "dirs", self.here.directories);
        self.push_markers(l, "parent_files", self.parent.files);
        self.push_markers(l, "parent_dirs", self.parent.directories);
        if (self.plugin) self.push_parameters(l);
        lua_call(l, self.plugin ? 2 : 1, 1);
        return 1;
    }

    void call(int args, int results) {
        if (budget.stop.stop_requested()) throw std::runtime_error("Lua rules cancelled");
        budget.remaining = instruction_limit;
        auto l = state.get();
        lua_sethook(l, Budget::tick, LUA_MASKCOUNT, hook_interval);
        auto status = lua_pcall(l, args, results, 0);
        if (status == LUA_OK) return;
        if (budget.stop.stop_requested()) throw std::runtime_error("Lua rules cancelled");
        if (budget.remaining <= 0) throw std::runtime_error("Lua instruction limit exceeded");
        if (status == LUA_ERRMEM) throw std::runtime_error("Lua memory limit exceeded");
        throw std::runtime_error("Lua inventory rule failed");
    }

  public:
    LuaRules(std::string_view source, std::stop_token stop, unsigned kib)
        : budget{std::move(stop), size_t{kib} * 1024},
          state(lua_newstate(Budget::allocate, &budget, luaL_makeseed(nullptr)), lua_close) {
        auto l = state.get();
        if (!l) throw std::runtime_error("Cannot initialize Lua");
        // No standard libraries, package loader, debug API or host functions.
        lua_pushcfunction(l, initialize);
        auto status = luaL_loadbufferx(l, source.data(), source.size(), "=rules", "t");
        if (status == LUA_ERRMEM) throw std::runtime_error("Lua memory limit exceeded");
        if (status != LUA_OK) {
            // Keep the source line number, but never echo script text or Lua error payloads.
            std::string message = "Invalid Lua rule source";
            if (lua_type(l, -1) == LUA_TSTRING) {
                std::string_view detail(lua_tostring(l, -1));
                if (detail.starts_with("rules:")) {
                    detail.remove_prefix(6);
                    auto end = detail.find_first_not_of("0123456789");
                    if (end > 0 && end <= 6 && detail[end] == ':')
                        message += " at line " + std::string(detail.substr(0, end));
                }
            }
            throw std::runtime_error(message);
        }
        call(1, 6);
        if (lua_isboolean(l, 1))
            throw std::runtime_error("Unsupported Lua api_version (expected integer 1 or 2)");
        if (!lua_isfunction(l, 1))
            throw std::runtime_error("Expected Lua detect function and up to 32 markers");
        for (size_t i = 1; i <= lua_rawlen(l, 2); ++i) {
            lua_rawgeti(l, 2, static_cast<lua_Integer>(i));
            size_t length{};
            auto data = lua_tolstring(l, -1, &length);
            std::string_view key(data, length);
            if (key.empty() || key.size() > 128 || key == "." || key == ".." ||
                key.find('/') != key.npos || key.find('\0') != key.npos || marker(key))
                throw std::runtime_error("Invalid or duplicate Lua marker");
            markers.emplace_back(key);
            lua_pop(l, 1);
        }
        if (lua_istable(l, 3)) read_plugin(l, *this);
        if (!lua_isnil(l, 6)) {
            if (!lua_isboolean(l, 6)) throw std::runtime_error("Expected boolean incremental");
            incremental = lua_toboolean(l, 6) != 0;
        }
        lua_pop(l, 1);
        // Root detect, test and report at slots 1, 2 and 3.
        lua_remove(l, 3);
        lua_remove(l, 2);
        // Directory and parameter tables usually die after one call.
        // Allow two live heaps of allocation between minor collections,
        // always subject to the allocator's hard limit.
        lua_gc(l, LUA_GCPARAM, LUA_GCPMINORMUL, 200);
        lua_gc(l, LUA_GCGEN);
    }

    Bytes peak_bytes() const override { return budget.peak; }

    PluginAdvice report(const PluginTotals& input) override {
        if (!reporting) return {};
        if (input.allocated > static_cast<Bytes>(LUA_MAXINTEGER) ||
            input.logical > static_cast<Bytes>(LUA_MAXINTEGER))
            throw std::runtime_error("Plugin totals out of range");
        totals = input;
        auto l = state.get();
        lua_pushcfunction(l, run_report);
        lua_pushlightuserdata(l, this);
        lua_pushvalue(l, 3);
        call(2, 1);
        if (!lua_istable(l, -1)) throw std::runtime_error("Expected a plugin report table");
        PluginAdvice result;
        lua_pushnil(l);
        while (lua_next(l, -2)) {
            auto key = string_at(l, -2);
            auto text = string_at(l, -1);
            if (text.empty() || !valid_plugin_text(text))
                throw std::runtime_error("Invalid plugin report text");
            if (key == "summary")
                result.summary = text;
            else if (key == "recommendation")
                result.recommendation = text;
            else
                throw std::runtime_error("Unknown plugin report field");
            lua_pop(l, 1);
        }
        lua_pop(l, 1);
        if (result.summary.empty()) throw std::runtime_error("Missing plugin summary");
        return result;
    }

    bool self_test() override {
        auto l = state.get();
        if (!plugin || lua_isnil(l, 2)) return false;
        lua_pushcfunction(l, run_test);
        lua_pushlightuserdata(l, this);
        lua_pushvalue(l, 2);
        lua_pushvalue(l, 1);
        call(3, 1);
        if (!lua_isboolean(l, -1) || !lua_toboolean(l, -1))
            throw std::runtime_error("Plugin self-test must return true");
        lua_pop(l, 1);
        return true;
    }

    Detection detect(std::string_view basename, RuleMarkers current, RuleMarkers above) override {
        name = basename;
        here = current;
        parent = above;
        auto l = state.get();
        lua_pushcfunction(l, evaluate);
        lua_pushlightuserdata(l, this);
        lua_pushvalue(l, 1);
        call(2, 1);
        Detection result;
        if (!lua_isnil(l, -1)) {
            if (plugin)
                result = plugin_result(l, *plugin);
            else {
                if (lua_type(l, -1) != LUA_TSTRING)
                    throw std::runtime_error("Lua detector must return a label or nil");
                result.label = label_at(l, -1);
            }
        }
        lua_pop(l, 1);
        return result;
    }
};
} // namespace
#endif

RuleFactory lua_rules() {
#ifdef HAVE_LUA
    return [](std::string_view source, std::stop_token stop, unsigned kib) {
        if (kib < 64 || kib > 1024) throw std::runtime_error("Invalid Lua memory limit");
        return std::make_unique<LuaRules>(source, std::move(stop), kib);
    };
#else
    return {};
#endif
}
} // namespace devsweep
