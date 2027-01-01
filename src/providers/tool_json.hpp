#pragma once
#include <json.h>
#include <memory>
#include <string>
#include <vector>

namespace devsweep {
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;
Json parse(const std::string&);
json_object* field(json_object*, const char*);
std::string value(json_object*, const char*);
std::vector<json_object*> array(json_object*, const char*);
} // namespace devsweep
