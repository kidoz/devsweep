#include "tool_json.hpp"
#include <stdexcept>
#include <string_view>

namespace devsweep {
Json parse(const std::string& text) {
    std::unique_ptr<json_tokener, decltype(&json_tokener_free)> tok(json_tokener_new(),
                                                                    json_tokener_free);
    json_tokener_set_flags(tok.get(), JSON_TOKENER_STRICT);
    Json data(json_tokener_parse_ex(tok.get(), text.c_str(), int(text.size() + 1)), json_object_put);
    if (!data || json_tokener_get_error(tok.get()) != json_tokener_success)
        throw std::runtime_error("Invalid tool JSON");
    return data;
}
json_object* field(json_object* obj, const char* key) {
    json_object* result = nullptr;
    if (!json_object_object_get_ex(obj, key, &result))
        throw std::runtime_error("Missing field " + std::string(key));
    return result;
}
std::string value(json_object* obj, const char* key) {
    auto v = field(obj, key);
    if (!json_object_is_type(v, json_type_string)) throw std::runtime_error("Invalid string");
    std::string s = json_object_get_string(v);
    if (s.size() != size_t(json_object_get_string_len(v))) throw std::runtime_error("Invalid text");
    return s;
}
std::vector<json_object*> array(json_object* obj, const char* key) {
    auto a = field(obj, key);
    if (!a && (std::string_view(key) == "Mounts" || std::string_view(key) == "Volumes" ||
               std::string_view(key) == "Images"))
        return {};
    if (!json_object_is_type(a, json_type_array)) throw std::runtime_error("Invalid array");
    std::vector<json_object*> result;
    result.reserve(json_object_array_length(a));
    for (size_t i = 0; i < json_object_array_length(a); ++i)
        result.push_back(json_object_array_get_idx(a, i));
    return result;
}
} // namespace devsweep
