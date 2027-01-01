#include "core.hpp"
#include <iostream>
#include <source_location>
#include <stdexcept>

namespace {
using namespace devsweep;
void require(bool ok, std::source_location loc = std::source_location::current()) {
    if (!ok) throw std::runtime_error("Core check failed at line " + std::to_string(loc.line()));
}

void test_alerts() {
    Alerts alerts;
    Volume v{42, "/test", 19 * GiB, 100 * GiB, 50 * GiB};
    require(v.gap() == 31 * GiB && alerts.entered(v, {}));
    require(!alerts.entered(v, {}));
    v.available = 21 * GiB;
    require(!alerts.entered(v, {}));
    v.available = 18 * GiB;
    require(!alerts.entered(v, {}));
    v.available = 23 * GiB;
    require(!alerts.entered(v, {}));
    v.capacity = 300 * GiB;
    require(alerts.entered(v, {}));
}

void test_ranking() {
    Snapshot s;
    s.volumes.emplace(1, Volume{1, "/a", GiB, 100 * GiB, 2 * GiB});
    s.volumes.emplace(2, Volume{2, "/b", GiB, 100 * GiB, 5 * GiB});
    auto add = [&](VolumeId id, Bytes bytes) {
        Finding row;
        row.id = DirectoryId{"/", "a", id, 1, 1};
        row.allocated = bytes;
        if (!id) row.category = Category::Docker;
        s.rows.push_back(row);
    };
    add(0, 100);
    add(1, 90);
    add(2, 50);
    add(2, 70);
    rank(s);
    require(s.rows[0].allocated == 70 && s.rows[1].allocated == 50 && s.rows[2].allocated == 90 &&
            s.rows[3].category == Category::Docker);
}
void test_shared_links() {
    Plan p{};
    Finding f;
    f.id = DirectoryId{"/test", "a", 42, 1, 1};
    f.links[2] = {8192, 1, 2};
    p.items.push_back({f, ClearGoBuildCache{}, {}, {}, {}, {}});
    estimate(p);
    require(!p.estimates.at(42));
    f.id = DirectoryId{"/test", "b", 42, 3, 1};
    p.items.push_back({f, ClearGoModuleCache{}, {}, {}, {}, {}});
    estimate(p);
    require(p.estimates.at(42) == 8192);
}
} // namespace

int main() {
    try {
        require(SpaceChange{{}, 20, 10}.delta() == -10);
        require(SpaceChange{{}, 0, 0}.delta() == 0);
        require(SpaceChange{{}, 0, 10}.delta() == 10);
        require(!SpaceChange{{}, 0, {}}.delta());
        require(!SpaceChange{{}, 0, UINT64_MAX}.delta());
        test_alerts();
        test_ranking();
        test_shared_links();
        std::cout << "Alerts and shared links passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
