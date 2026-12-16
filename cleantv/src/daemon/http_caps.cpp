#include "daemon/http_caps.hpp"
#include "core/files.hpp"

namespace cleantv {
namespace daemon {
namespace {
std::string join(const std::string &directory, const std::string &name) {
    return directory.empty() || directory[directory.size() - 1] == '/'
               ? directory + name
               : directory + "/" + name;
}
} // namespace

// The Homebrew Channel app compares the version and the marker before it opens the TV app.
Json nativeCapabilities(const std::string &version, const std::string &dataRoot) {
    return Json::object({{"ok", Json::flag(true)},
                         {"version", Json::text(version)},
                         {"fromHomebrewChannel",
                          Json::flag(exists(join(dataRoot, ".from-homebrew-channel")))}});
}
} // namespace daemon
} // namespace cleantv
