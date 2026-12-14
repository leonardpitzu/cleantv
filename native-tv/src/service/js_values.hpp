#pragma once

#include "core/json.hpp"
#include <string>

namespace nativetv {
namespace service {

// JavaScript's truthiness and String() of a JSON value, which the settings the
// dashboard once wrote in JavaScript still follow.
bool javascriptTruthy(const Json &value);
std::string javascriptString(const Json &value);

} // namespace service
} // namespace nativetv
