#pragma once

#include "core/json.hpp"
#include <string>

namespace cleantv {
namespace daemon {

// Keep the {"app": ..., "app_id": ...} snapshot of the last app in front.
bool validateLastAppSnapshot(const Json &snapshot, std::string *error = nullptr);
bool recordLastApp(const std::string &path, const Json &snapshot,
                   std::string *error = nullptr);

} // namespace daemon
} // namespace cleantv
