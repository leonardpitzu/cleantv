#include "service/js_values.hpp"

namespace nativetv {
namespace service {

bool javascriptTruthy(const Json &value) {
    if (!value.valid())
        return false;
    if (value.isBoolean())
        return value.boolean();
    if (value.isNumber())
        return value.number() != 0;
    if (value.isString())
        return !value.string().empty();
    return true;
}

std::string javascriptString(const Json &value) {
    if (!value.valid())
        return "undefined";
    if (value.isString())
        return value.string();
    if (value.isBoolean())
        return value.boolean() ? "true" : "false";
    if (value.isNumber()) {
        std::string number = value.dump();
        if (number.size() > 2 && number.compare(number.size() - 2, 2, ".0") == 0)
            number.erase(number.size() - 2);
        return number;
    }
    if (value.isObject())
        return "[object Object]";
    if (!value.isArray())
        return "null";

    std::string result;
    const std::vector<Json> values = value.items();
    for (size_t i = 0; i < values.size(); ++i) {
        if (i)
            result.push_back(',');
        if (!values[i].valid())
            continue;
        if (values[i].isArray() || values[i].isObject())
            result += javascriptString(values[i]);
        else if (values[i].isString())
            result += values[i].string();
        else
            result += values[i].dump();
    }
    return result;
}

} // namespace service
} // namespace nativetv
