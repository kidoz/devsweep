#pragma once
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace devsweep {
namespace fs = std::filesystem;
using Bytes = std::uint64_t;
using VolumeId = std::uint64_t;
using SnapshotId = std::uint64_t;
using PlanId = std::uint64_t;
constexpr Bytes GiB = 1ULL << 30U;

struct DirectoryId {
    fs::path root, relative;
    VolumeId volume{};
    std::uint64_t inode{}, root_inode{};
    bool operator==(const DirectoryId&) const = default;
};
struct ToolCache {
    fs::path executable;
    std::string kind;
    DirectoryId directory;
    std::string installation;
    bool operator==(const ToolCache&) const = default;
};
struct DockerObject {
    std::string engine, kind, name, metadata;
    bool operator==(const DockerObject&) const = default;
};
using ResourceId = std::variant<DirectoryId, ToolCache, DockerObject>;
struct CargoProfileClean {
    fs::path workspace, target;
    std::string profile;
    bool operator==(const CargoProfileClean&) const = default;
};
struct ClearNuGetCache {
    std::string kind;
    bool operator==(const ClearNuGetCache&) const = default;
};
struct ClearNpmCache {
    bool operator==(const ClearNpmCache&) const = default;
};
struct ClearGoBuildCache {
    bool operator==(const ClearGoBuildCache&) const = default;
};
struct ClearGoModuleCache {
    bool operator==(const ClearGoModuleCache&) const = default;
};
struct RemoveImage {
    std::string id;
    bool operator==(const RemoveImage&) const = default;
};
using Operation = std::variant<CargoProfileClean, ClearNuGetCache, ClearNpmCache, ClearGoBuildCache,
                               ClearGoModuleCache, RemoveImage>;
enum class Category : std::uint8_t { Projects, Caches, Docker, Temporary };
struct Link {
    Bytes blocks{}, count{}, total{};
};
struct PluginIdentity {
    std::string id, name, version;
    bool operator==(const PluginIdentity&) const = default;
};
struct PluginTotals {
    Bytes matches{}, allocated{}, logical{};
};
struct PluginAdvice {
    std::string summary, recommendation;
};
struct PluginRun {
    fs::path source;
    PluginTotals totals;
    PluginAdvice advice;
    Bytes calls{}, elapsed_ns{}, peak_bytes{};
    bool reporting{};
};
struct PluginFinding {
    PluginIdentity provider;
    std::string classification;
    unsigned score{};
    bool operator==(const PluginFinding&) const = default;
};
using Parameter = std::variant<bool, int, std::string>;
struct SavedPlugin {
    fs::path file;
    std::map<std::string, Parameter> values;
    bool operator==(const SavedPlugin&) const = default;
};
using SavedPlugins = std::map<std::string, SavedPlugin>;
using PluginOptions = std::map<std::string, std::map<std::string, std::string>>;
struct Finding {
    ResourceId id;
    fs::path path;
    std::string kind, evidence, consequence;
    std::vector<fs::path> owners;
    Category category = Category::Projects;
    Bytes allocated{}, logical{}, recovery{}, fingerprint{}, entries{};
    std::map<std::uint64_t, Link> links;
    std::time_t latest{};
    bool partial{}, unsafe{}, pinned{}, size_known{true}, custom{};
    std::optional<Operation> action;
    std::optional<PluginFinding> plugin;
    VolumeId volume() const;
    std::string status() const;
};
struct Inventory {
    std::vector<Finding> rows;
    std::size_t errors{}, links_skipped{}, mounts_skipped{}, entries{};
    std::vector<std::string> issues;
    std::vector<fs::path> manifests;
};
struct Volume {
    VolumeId id{};
    fs::path root;
    Bytes available{}, capacity{}, target{};
    Bytes gap() const { return target > available ? target - available : 0; }
};
struct Settings {
    static constexpr Bytes default_target = 50 * GiB;
    static constexpr unsigned max_target_gib = 1000000;
    static constexpr std::chrono::seconds default_interval{300};
    static constexpr bool valid_interval(std::chrono::seconds interval) {
        return interval >= std::chrono::seconds(5) && interval <= std::chrono::hours(24);
    }
    std::set<fs::path> pins;
    std::set<fs::path> disabled_rules;
    SavedPlugins saved_plugins;
    std::map<VolumeId, Bytes> targets;
    std::chrono::seconds monitor_interval{default_interval};
    Bytes target(VolumeId id) const {
        auto found = targets.find(id);
        return found == targets.end() ? default_target : found->second;
    }
    bool operator==(const Settings&) const = default;
};
inline constexpr size_t max_rule_files = 16;
inline constexpr int rule_api_version = 1;
inline constexpr int plugin_api_version = 2;
struct ScanLimits {
#ifdef __linux__
    static constexpr unsigned max_workers = 4;
#else
    static constexpr unsigned max_workers = 2;
#endif
    unsigned workers{2};
    unsigned entries_per_second{};
    unsigned lua_kib{1024};
    unsigned cache_dirs{};
    bool adaptive{}, background{};
    bool parallel_background(unsigned cpus, double load_per_cpu, bool cpu_pressure,
                             bool io_pressure) const {
        return workers > 1 && cpus > 1 && load_per_cpu < 0.75 && !cpu_pressure && !io_pressure;
    }
    unsigned rate_for(double load_per_cpu, bool cpu_pressure = false, bool io_pressure = false) const {
        if (!adaptive || (load_per_cpu < 0.75 && !cpu_pressure && !io_pressure))
            return entries_per_second;
        const unsigned cap = load_per_cpu >= 1.0 || io_pressure ? 5000 : 20000;
        return entries_per_second && entries_per_second < cap ? entries_per_second : cap;
    }
    bool operator==(const ScanLimits&) const = default;
};
struct ScanRequest {
    ScanLimits limits;
    std::vector<fs::path> roots;
    Settings settings;
    std::vector<fs::path> rules;
    PluginOptions plugin_options;
    bool profile_plugins{};
    bool caches{}, docker{}, temporary{}, trust_cargo{};
    std::chrono::milliseconds timeout{10000};
};
// Scheduling hints only. These carry no file sizes, actions or authority
// to skip a subtree after a gap in filesystem notifications.
using DirectoryHints = std::map<std::string, std::uint64_t, std::less<>>;
// Only complete, independently countable subtrees can be reused. A measured
// subtree contributes to its outer finding, excluding the directory itself.
struct DirectorySummary {
    size_t regular_files{};
    std::uint64_t inode{};
    size_t entries{}, links{}, mounts{};
    bool measured{}, unsafe{}, node{};
    Bytes logical{}, allocated{}, fingerprint{}, recorded{};
    std::time_t latest{};
};
// Each root already owns the absolute prefix. Store only relative native bytes.
using DirectoryIndex = std::map<std::string, DirectorySummary, std::less<>>;
// Only flat, inspect-only Node measurements can cross a process boundary.
struct RestartIndex {
    std::string epoch;
    std::uint64_t cursor{};
    DirectoryIndex leaves;
};
inline constexpr size_t restart_min_entries = 262144;
// Per-root counts let a desktop refresh reuse findings without a per-file index.
struct RuleCache;
struct RootSummary {
    DirectoryId identity;
    std::shared_ptr<const DirectoryIndex> index;
    std::shared_ptr<const RuleCache> decisions;
    size_t entries{}, links{}, mounts{}, manifest_start{}, manifest_count{};
};
struct NodeEvidence {
    std::string stamp;
    unsigned flags{};
};
using NodeIndex = std::map<fs::path, NodeEvidence>;
struct ScanStats {
    size_t directory_hints{}, source_files{}, reused_entries{}, manifest_hits{}, rule_hits{},
        lazy_rules{};
    double scan_ms{}, history_ms{};
    Bytes peak_rss{};
    bool background{};
};
struct Snapshot : Inventory {
    ScanStats stats;
    NodeIndex node_evidence;
    DirectoryHints wide_directories;
    RestartIndex restart;
    std::map<fs::path, RootSummary> summaries;
    size_t reused_roots{}, reused_directories{};
    std::vector<std::string> indexed_rules;
    SnapshotId generation{};
    std::vector<fs::path> roots;
    std::map<VolumeId, Volume> volumes;
    std::map<std::string, std::string> providers;
    std::map<std::string, PluginRun> plugins;
    std::set<std::string> plugin_issues;
    bool profiled{};
    std::time_t started{}, finished{};
    bool interrupted{};
    bool uncertain_cleanup{};
    std::optional<size_t> changes;
};
struct Policy {
    unsigned days{30};
};
struct PlanItem {
    Finding finding;
    Operation operation;
    fs::path executable;
    std::string tool_identity;
    std::vector<fs::path> scope;
    std::chrono::steady_clock::time_point expiry;
};
struct Plan {
    PlanId revision{};
    SnapshotId generation{};
    std::vector<PlanItem> items;
    std::map<VolumeId, Bytes> estimates;
};
struct Confirmation {
    PlanId revision{};
    bool accepted{};
};
struct SpaceChange {
    std::optional<Bytes> estimated, before, after;
    std::optional<std::int64_t> delta() const;
    std::string text(std::string_view separator = "  •  ") const;
};
struct Outcome {
    ResourceId id;
    std::string state, reason;
    SpaceChange space;
    std::time_t time{};
    fs::path resource;
};
using Receipt = std::vector<Outcome>;
struct Event {
    SnapshotId generation;
    std::string message;
    std::size_t entries{};
    std::optional<Volume> sample{};
    std::shared_ptr<const Snapshot> cached{};
};
using EventSink = std::function<void(Event)>;
struct MonitorOptions {
    std::vector<fs::path> roots;
    std::chrono::milliseconds interval{Settings::default_interval};
    Bytes minimum{20 * GiB}, margin{2 * GiB};
    double fraction{0.10}, fraction_margin{0.02};
};
class Alerts {
    std::set<VolumeId> low;

  public:
    bool active(VolumeId id) const { return low.contains(id); }
    bool entered(const Volume&, const MonitorOptions&);
};
bool within(const fs::path& path, const fs::path& root);
bool eligible(const Finding&, Policy);
void rank(Snapshot&);
void estimate(Plan&);
std::string size_label(Bytes);
std::string display(std::string_view);
std::string summary(const Volume&);
std::string details(const Finding&);
std::string review(const Plan&, const Snapshot&);
} // namespace devsweep
