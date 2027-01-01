#include "rules.hpp"
#include <cstdlib>
#include <stdexcept>
#include <utility>
#ifdef HAVE_LUA
#include <lua.hpp>
#endif

namespace devsweep {
std::uint32_t InventoryRules::marker(std::string_view name) const {
    for (size_t i = 0; i < markers.size() && i < 32; ++i)
        if (markers[i] == name) return std::uint32_t{1} << i;
    return 0;
}

void RuleSet::add(const fs::path& file, std::unique_ptr<InventoryRules> runtime) {
    if (!runtime || entries.size() >= max_rule_files)
        throw std::runtime_error("Invalid inventory rule set");
    entries.push_back({file, std::move(runtime)});
}

void RuleSet::observe(MarkerSets& sets, std::string_view name, bool directory) const {
    for (size_t i = 0; i < entries.size(); ++i) {
        if (!entries[i].runtime) continue;
        auto& mask = directory ? sets[i].directories : sets[i].files;
        mask |= entries[i].runtime->marker(name);
    }
}

RuleMatch RuleSet::detect(std::string_view name, const MarkerSets& here, const MarkerSets& parent) {
    for (size_t i = 0; i < entries.size(); ++i) {
        auto& entry = entries[i];
        if (!entry.runtime) continue;
        try {
            auto label = entry.runtime->detect(name, here[i], parent[i]);
            if (!label.empty()) return {std::move(label), entry.file};
        } catch (const std::runtime_error& e) {
            issues.push_back(display(entry.file.string()) + " • " + e.what());
            entry.runtime.reset();
        }
    }
    return {};
}

#ifdef HAVE_LUA
namespace {
constexpr size_t memory_limit = size_t{1024} * 1024;
constexpr int hook_interval = 100;
constexpr int instruction_limit = 20000;

struct Budget {
    std::stop_token stop;
    size_t used{};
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
        if (size > memory_limit - rest) return nullptr;
        void* result = std::realloc(ptr, size);
        if (result) budget.used = rest + size;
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

class LuaRules final : public InventoryRules {
    Budget budget;
    std::unique_ptr<lua_State, decltype(&lua_close)> state;
    std::string_view name;
    RuleMarkers here{}, parent{};

    // Keep allocating API calls inside protected C callbacks. Lua errors can
    // jump out of these frames, so no C++ objects needing destruction live here.
    static int initialize(lua_State* l) {
        lua_call(l, 0, 1);
        if (!lua_istable(l, 1)) return 0;
        lua_getfield(l, 1, "api_version");
        if (!lua_isnil(l, -1) && (!lua_isinteger(l, -1) || lua_tointeger(l, -1) != rule_api_version)) {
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
        return 2;
    }

    void push_markers(lua_State* l, const char* field, std::uint32_t mask) const {
        lua_newtable(l);
        for (size_t i = 0; i < markers.size(); ++i) {
            if (!(mask & (std::uint32_t{1} << i))) continue;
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
        lua_call(l, 1, 1);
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
    LuaRules(std::string_view source, std::stop_token stop)
        : budget{std::move(stop)},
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
        call(1, 2);
        if (lua_isboolean(l, 1))
            throw std::runtime_error("Unsupported Lua api_version (expected integer 1)");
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
        lua_pop(l, 1); // The function stays rooted at slot 1.
    }

    std::string detect(std::string_view basename, RuleMarkers current, RuleMarkers above) override {
        name = basename;
        here = current;
        parent = above;
        auto l = state.get();
        lua_pushcfunction(l, evaluate);
        lua_pushlightuserdata(l, this);
        lua_pushvalue(l, 1);
        call(2, 1);
        std::string label;
        if (!lua_isnil(l, -1)) {
            if (lua_type(l, -1) != LUA_TSTRING)
                throw std::runtime_error("Lua detector must return a label or nil");
            size_t length{};
            auto data = lua_tolstring(l, -1, &length);
            std::string_view text(data, length);
            if (text.empty() || text.size() > 48 || text.front() == ' ' || text.back() == ' ' ||
                text.find_first_not_of(
                    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 ._+-") != text.npos)
                throw std::runtime_error("Invalid Lua inventory label");
            label = text;
        }
        lua_pop(l, 1);
        return label;
    }
};
} // namespace
#endif

RuleFactory lua_rules() {
#ifdef HAVE_LUA
    return [](std::string_view source, std::stop_token stop) {
        return std::make_unique<LuaRules>(source, std::move(stop));
    };
#else
    return {};
#endif
}
} // namespace devsweep
