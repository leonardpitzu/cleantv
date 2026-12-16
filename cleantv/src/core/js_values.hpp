#pragma once

#include "core/json.hpp"
#include <string>

namespace cleantv {

// JavaScript's truthiness and String() of a JSON value, which config.json files
// written by the earlier JavaScript server still follow.
bool javascriptTruthy(const Json &value);
std::string javascriptString(const Json &value);

} // namespace cleantv
