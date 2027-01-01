#include "providers.hpp"
#include "tool_json.hpp"
#include <algorithm>
#include <cstdlib>
#include <sys/stat.h>

namespace devsweep {
namespace {
std::string endpoint(const Tools& tools) {
    if (getenv("DOCKER_HOST") || getenv("DOCKER_TLS_VERIFY"))
        throw std::runtime_error("Docker endpoint override disabled");
    auto host = tools.run("docker", {"context", "inspect", "--format", "{{.Endpoints.docker.Host}}"});
    if (!host.starts_with("unix:///") || host.find_first_of("\r\n") != std::string::npos)
        throw std::runtime_error("Only local Docker sockets are supported");
    return host;
}
Json engine(const Tools& tools, const std::string& host, const std::string& url) {
    return parse(tools.run("curl", {"-q", "--noproxy", "*", "--unix-socket", host.substr(7), "-fsS",
                                    "http://localhost/" + url}));
}
std::int64_t number(json_object* obj, const char* key) {
    auto v = field(obj, key);
    if (!json_object_is_type(v, json_type_int)) throw std::runtime_error("Invalid engine size");
    return json_object_get_int64(v);
}
std::string json_text(json_object* obj, const char* key) {
    return json_object_to_json_string_ext(field(obj, key), JSON_C_TO_STRING_PLAIN);
}
void inspect_engine(Snapshot& snap, const Tools& tools, const std::string& host) {
    auto info = engine(tools, host, "info");
    auto id = value(info.get(), "ID");
    if (id.empty()) throw std::runtime_error("Missing engine identity");
    auto engine_id = host + " " + id;
    struct stat socket{};
    if (!stat(host.substr(7).c_str(), &socket))
        engine_id += " " + std::to_string(socket.st_ino) + ":" + std::to_string(socket.st_ctime);
    auto usage = engine(tools, host, "system/df");
    // Include stopped containers explicitly even on engines with abbreviated df output.
    auto containers = engine(tools, host, "containers/json?all=1");
    if (!json_object_is_type(containers.get(), json_type_array))
        throw std::runtime_error("Missing containers");
    std::map<std::string, std::vector<fs::path>> refs;
    for (size_t i = 0; i < json_object_array_length(containers.get()); ++i) {
        auto container = json_object_array_get_idx(containers.get(), i);
        auto cid = value(container, "Id");
        refs[value(container, "ImageID")].emplace_back(cid);
        for (auto mount : array(container, "Mounts"))
            if (value(mount, "Type") == "volume") refs[value(mount, "Name")].emplace_back(cid);
    }
    std::vector<Finding> rows;
    for (auto image : array(usage.get(), "Images")) {
        auto name = value(image, "Id");
        if (!name.starts_with("sha256:") || name.size() != 71 ||
            name.find_first_not_of("0123456789abcdef", 7) != std::string::npos)
            throw std::runtime_error("Invalid image ID");
        auto tags = json_text(image, "RepoTags");
        auto shared = number(image, "SharedSize"), size = number(image, "Size");
        Finding f;
        f.category = Category::Docker;
        f.kind = "Docker image";
        f.id = DockerObject{engine_id, f.kind, name,
                            tags + " " + json_text(image, "RepoDigests") + " " + std::to_string(shared)};
        f.path = name;
        f.owners = refs[name];
        f.size_known = size >= 0;
        f.allocated = f.logical = std::max<std::int64_t>(0, size);
        f.recovery = shared >= 0 && shared <= size ? size - shared : 0;
        f.evidence =
            "Tags " + tags + " • shared layers " + (shared < 0 ? "unknown" : size_label(shared));
        f.consequence = "May be an unpushed local build. Removing the image may lose it permanently.";
        if (f.owners.empty() && number(image, "Containers") == 0 && shared >= 0 && shared <= size)
            f.action = RemoveImage{name};
        rows.push_back(std::move(f));
    }
    for (auto volume : array(usage.get(), "Volumes")) {
        Finding f;
        f.category = Category::Docker;
        f.kind = "Docker volume";
        auto name = value(volume, "Name");
        f.path = name;
        f.evidence = value(volume, "Driver") + " • " + json_text(volume, "Labels");
        f.id = DockerObject{engine_id, f.kind, name, f.evidence + " " + value(volume, "CreatedAt")};
        f.owners = refs[name];
        auto usage_info = field(volume, "UsageData");
        auto size = usage_info ? number(usage_info, "Size") : -1;
        f.size_known = size >= 0;
        f.allocated = f.logical = std::max<std::int64_t>(0, size);
        f.consequence = "Persistent data. May hold the only copy. Removal disabled.";
        rows.push_back(std::move(f));
    }
    snap.rows.insert(snap.rows.end(), rows.begin(), rows.end());
    snap.providers["Docker"] = "Available";
}
} // namespace

void docker(Snapshot& snap, const Tools& tools) {
    auto host = endpoint(tools);
    try {
        inspect_engine(snap, tools, host);
    } catch (const Timeout&) {
        throw;
    } catch (const std::exception&) {
        // Aggregate text is display-only, even if it includes reclaimable sizes.
        auto summary = tools.run("docker", {"--host", host, "system", "df"});
        snap.providers["Docker"] = "Summary only\n" + summary.substr(0, 4096);
    }
}

void docker_execute(const PlanItem& item, const RemoveImage& op, const Tools& tools) {
    auto host = endpoint(tools);
    if (!std::get<DockerObject>(item.finding.id).engine.starts_with(host + " "))
        throw std::runtime_error("Context changed");
    tools.run(item.executable, {"--host", host, "image", "rm", "--no-prune", op.id});
}
} // namespace devsweep
