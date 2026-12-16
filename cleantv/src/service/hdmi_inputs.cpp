#include "service/hdmi_inputs.hpp"
#include "core/json.hpp"
#include "domain/names.hpp"
#include <string>

namespace cleantv {
namespace service {
namespace {
const char *inputMapKey = "inputMap.videoInputMapIndexInfo0";

} // namespace

Json hdmiBaseInputMap() {
    Json result = Json::object();
    result.set("1", Json::numeric(3));
    result.set("2", Json::numeric(2));
    result.set("3", Json::numeric(1));
    result.set("4", Json::numeric(0));
    return result;
}

Json hdmiInputMapFromConfig(const Json &response) {
    if (!response.isObject() ||
        (response["returnValue"].isBoolean() && !response["returnValue"].boolean()))
        return hdmiBaseInputMap();
    const Json table = response["configs"][inputMapKey];
    const Json assignment = table.isArray() && table.size() > 0
                                ? table[size_t(0)]["assignment"]
                                : Json();
    if (!assignment.isObject())
        return hdmiBaseInputMap();

    Json result = Json::object();
    bool any = false;
    for (unsigned input = 1; input <= 4; ++input) {
        const std::string key = std::to_string(input);
        const Json raw = assignment[names::hdmiKey(input)];
        const std::string value = raw.string();
        if (value.size() == 1 && value[0] >= '0' && value[0] <= '3') {
            result.set(key, Json::numeric(value[0] - '0'));
            any = true;
        } else {
            result.set(key, Json());
        }
    }
    return any ? result : hdmiBaseInputMap();
}

} // namespace service
} // namespace cleantv
