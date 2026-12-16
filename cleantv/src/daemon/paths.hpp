#pragma once

#include <string>

namespace cleantv {
namespace daemon {
// CLEANTV_DATA_DIR is the daemon's relocatable state root. The TV install keeps
// the legacy location unless a test or runtime explicitly supplies it.
std::string dataDirectory();
// A number from the environment, for the tests to shorten a wait that is seconds on a TV.
long environmentNumber(const char *name, long fallback);
} // namespace daemon
} // namespace cleantv
