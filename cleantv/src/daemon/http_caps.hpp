#pragma once

#include "core/json.hpp"
#include <string>

namespace cleantv {
namespace daemon {
Json nativeCapabilities(const std::string &version, const std::string &dataRoot);
} // namespace daemon
} // namespace cleantv
