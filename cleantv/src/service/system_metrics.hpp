#pragma once
#include "core/json.hpp"
#include <string>

namespace cleantv {
namespace service {
Json collectSystem(const std::string &root = "/",
                   const std::string &runtimeRoot = "/tmp/cleantv");
} // namespace service
} // namespace cleantv
