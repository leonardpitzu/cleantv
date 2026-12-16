#pragma once

#include <string>

namespace cleantv {
namespace daemon {

// Set the media_seen marker once: the TV has reported a player state, so an idle
// player is reported too. Written once per TV, so it is left in flash.
bool markMediaSeen(const std::string &path, std::string *error = nullptr);

} // namespace daemon
} // namespace cleantv
