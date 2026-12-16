#include "daemon/paths.hpp"
#include <cstdlib>

namespace cleantv {
namespace daemon {
std::string dataDirectory() {
    const char *configured = std::getenv("CLEANTV_DATA_DIR");
    if (configured && *configured)
        return configured;
    return "/var/lib/cleantv";
}

std::string runtimeDirectory() {
    const char *configured = std::getenv("CLEANTV_RUN_DIR");
    if (configured && *configured)
        return configured;
    const char *data = std::getenv("CLEANTV_DATA_DIR");
    if (data && *data)
        return std::string(data) + "/run";
    return "/tmp/cleantv";
}

long environmentNumber(const char *name, long fallback) {
    const char *text = std::getenv(name);
    if (!text || !*text)
        return fallback;
    char *end = nullptr;
    const long value = std::strtol(text, &end, 10);
    return end && !*end && value >= 0 ? value : fallback;
}
} // namespace daemon
} // namespace cleantv
