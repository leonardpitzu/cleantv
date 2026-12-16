#pragma once

#include <string>

namespace cleantv {
namespace daemon {
// Where the settings live: /var/lib/cleantv, flash, or CLEANTV_DATA_DIR.
std::string dataDirectory();
// Where readings kept between server starts live: /tmp/cleantv, in RAM, so they
// cost the flash nothing and are gone at a reboot. CLEANTV_RUN_DIR moves it; with
// only CLEANTV_DATA_DIR set (the tests) it is that folder's run/.
std::string runtimeDirectory();
// A number from the environment, for the tests to shorten a wait that is seconds on a TV.
long environmentNumber(const char *name, long fallback);
} // namespace daemon
} // namespace cleantv
