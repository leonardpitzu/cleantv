#include "core/clock.hpp"

#include <chrono>
#include <cmath>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace cleantv {

namespace {
template <typename Clock> long long millisecondsOf() {
    return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                      Clock::now().time_since_epoch())
                                      .count());
}
} // namespace

long long wallMilliseconds() { return millisecondsOf<std::chrono::system_clock>(); }

long long monotonicMilliseconds() { return millisecondsOf<std::chrono::steady_clock>(); }

std::string isoTimestamp(double milliseconds) {
    const char *epoch = "1970-01-01T00:00:00.000Z";
    if (!std::isfinite(milliseconds))
        return epoch;
    const long long rounded = std::llround(milliseconds);
    long long seconds = rounded / 1000;
    long millis = static_cast<long>(rounded % 1000);
    if (millis < 0) {
        --seconds;
        millis += 1000;
    }
    const std::time_t time = static_cast<std::time_t>(seconds);
    std::tm utc{};
    char buffer[24];
    if (!gmtime_r(&time, &utc) ||
        std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S", &utc) == 0)
        return epoch;
    std::ostringstream output;
    output << buffer << '.' << std::setw(3) << std::setfill('0') << millis << 'Z';
    return output.str();
}

} // namespace cleantv
