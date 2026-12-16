#pragma once

#include "core/json.hpp"
#include <string>
#include <vector>

namespace cleantv {
namespace say {
// text with each {name} that variables holds replaced by its value.
std::string fill(const std::string &text, const Json &variables);
std::string list(const std::vector<std::string> &items);
} // namespace say
} // namespace cleantv
