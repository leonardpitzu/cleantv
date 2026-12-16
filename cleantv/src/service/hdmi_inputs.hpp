#pragma once

#include "core/json.hpp"

namespace cleantv {
namespace service {
Json hdmiBaseInputMap();
Json hdmiInputMapFromConfig(const Json &response);
} // namespace service
} // namespace cleantv
