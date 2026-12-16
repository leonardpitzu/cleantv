#pragma once

#include <string>

namespace cleantv {
namespace service {

// Injects one supported LG media key into the paired remote's Linux input
// device. procRoot and systemRoot are injectable filesystem roots for tests.
bool injectRemoteMediaKey(const std::string &procRoot,
                          const std::string &systemRoot, unsigned code);
// Injects Linux KEY_LEFTMETA (125), the Home fallback for webOS 3 to 5.
bool injectRemoteHomeKey(const std::string &procRoot,
                         const std::string &systemRoot);

} // namespace service
} // namespace cleantv
