#include "core.hpp"
#include <algorithm>
#include <iomanip>
#include <limits>
#include <sstream>
namespace devsweep {
std::string size_label(Bytes bytes) {
    double size = static_cast<double>(bytes);
    const char* units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
    unsigned unit = 0;
    while (size >= 1024 && unit < 6) {
        size /= 1024;
        ++unit;
    }
    std::ostringstream out;
    out << std::fixed << std::setprecision(unit ? 1 : 0) << size << ' ' << units[unit];
    return out.str();
}

std::optional<std::int64_t> SpaceChange::delta() const {
    if (!before || !after) return {};
    auto distance = *after >= *before ? *after - *before : *before - *after;
    if (distance > Bytes(std::numeric_limits<std::int64_t>::max())) return {};
    auto value = static_cast<std::int64_t>(distance);
    return *after >= *before ? value : -value;
}
std::string SpaceChange::text(std::string_view separator) const {
    auto label = [](auto bytes) { return bytes ? size_label(*bytes) : "unknown"; };
    std::string result = "Estimated " + label(estimated);
    result.append(separator).append("Available " + label(before) + " → " + label(after));
    result.append(separator).append("Observed change ");
    auto change = delta();
    if (!change) return result + "unknown";
    return result +
           (*change < 0   ? "-"
            : *change > 0 ? "+"
                          : "") +
           size_label(Bytes(*change < 0 ? -*change : *change));
}

std::string display(std::string_view text) {
    std::ostringstream out;
    for (unsigned char c : text) {
        if (c < 32 || c == 127)
            out << "\\x" << std::hex << std::setfill('0') << std::setw(2) << int(c);
        else if (c == '\\')
            out << "\\\\";
        else
            out << c;
    }
    return out.str();
}

VolumeId Finding::volume() const {
    if (auto d = std::get_if<DirectoryId>(&id)) return d->volume;
    if (auto c = std::get_if<ToolCache>(&id)) return c->directory.volume;
    return 0;
}
std::string Finding::status() const {
    if (partial) return "Partial";
    if (pinned) return "Pinned";
    if (kind == "Docker volume") return "Protected";
    return action && !unsafe ? "Review" : "Inspect";
}
bool within(const fs::path& path, const fs::path& root) {
    return !root.empty() &&
           std::mismatch(root.begin(), root.end(), path.begin(), path.end()).first == root.end();
}
bool eligible(const Finding& f, Policy policy) {
    return f.action && !f.custom && !f.plugin && !f.pinned && !f.partial && !f.unsafe &&
           (f.category != Category::Projects ||
            (f.latest && f.latest <= std::time(nullptr) - 86400LL * policy.days));
}
void rank(Snapshot& inventory) {
    std::sort(inventory.rows.begin(), inventory.rows.end(), [&](const auto& a, const auto& b) {
        if (a.category != b.category &&
            (a.category == Category::Docker || b.category == Category::Docker))
            return b.category == Category::Docker;
        if (inventory.volumes.size() > 1 && a.category != Category::Docker && a.volume() != b.volume()) {
            auto left = inventory.volumes.at(a.volume()).gap();
            auto right = inventory.volumes.at(b.volume()).gap();
            if (left != right) return left > right;
        }
        if (a.allocated != b.allocated) return a.allocated > b.allocated;
        auto left_score = a.plugin ? a.plugin->score : 0U;
        auto right_score = b.plugin ? b.plugin->score : 0U;
        if (left_score != right_score) return left_score > right_score;
        return a.path < b.path;
    });
}
void estimate(Plan& plan) {
    plan.estimates.clear();
    std::map<std::pair<VolumeId, std::uint64_t>, Link> shared;
    for (auto& item : plan.items) {
        auto& f = item.finding;
        if (f.category == Category::Docker) continue;
        plan.estimates[f.volume()] += f.recovery;
        for (auto& [inode, link] : f.links) {
            if (link.count == link.total) continue;
            auto& sum = shared[{f.volume(), inode}];
            sum.blocks = link.blocks;
            sum.count += link.count;
            sum.total = link.total;
        }
    }
    for (auto& [key, link] : shared)
        if (link.count == link.total) plan.estimates[key.first] += link.blocks;
}
bool Alerts::entered(const Volume& v, const MonitorOptions& opts) {
    if (!v.capacity) return false;
    double ratio = double(v.available) / double(v.capacity);
    if (v.available < opts.minimum || ratio < opts.fraction) return low.insert(v.id).second;
    if (v.available >= opts.minimum + opts.margin && ratio >= opts.fraction + opts.fraction_margin)
        low.erase(v.id);
    return false;
}
std::string summary(const Volume& v) {
    return size_label(v.gap()) + " needed   " + display(v.root.string()) + "   " +
           size_label(v.available) + " available of " + size_label(v.capacity) + "   Target " +
           size_label(v.target);
}
std::string details(const Finding& f) {
    std::string s = display(f.path.string()) + "\n" + display(f.evidence);
    for (auto& owner : f.owners)
        s += "\nOwner " + display(owner.string());
    return s + "\n" + f.consequence + "\n" + f.status();
}
std::string review(const Plan& plan, const Snapshot& snap) {
    std::ostringstream s;
    s << "Review " << plan.revision << " • No undo. Confirm only while all affected tools are idle.\n";
    std::map<std::string, std::vector<const PlanItem*>> groups;
    for (auto& item : plan.items)
        groups[item.finding.consequence].push_back(&item);
    for (auto& [cost, items] : groups) {
        s << "\n" << cost << "\n";
        for (auto ptr : items) {
            auto& item = *ptr;
            auto& f = item.finding;
            s << f.kind << "  " << display(f.path.string()) << "  " << size_label(f.recovery)
              << (f.category == Category::Docker ? " in engine" : " estimated") << "\n"
              << display(f.evidence) << "\n";
            if (auto op = std::get_if<CargoProfileClean>(&item.operation))
                s << "Cargo clean profile " << op->profile << " in " << display(op->target.string())
                  << "\n";
            for (auto& owner : f.owners)
                s << "Owner " << display(owner.string()) << "\n";
            for (auto& p : item.scope)
                s << "  " << display(p.string()) << "\n";
        }
    }
    for (auto& [id, n] : plan.estimates) {
        auto& v = snap.volumes.at(id);
        s << summary(v) << "\n"
          << size_label(n) << " estimated, " << (n >= v.gap() ? "may cover gap" : "short of goal")
          << "\n";
    }
    return s.str() + "Shared blocks, snapshots and other writes can change the result.";
}
} // namespace devsweep
