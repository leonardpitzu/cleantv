#include "service/network_rates.hpp"
#include <cmath>

namespace cleantv {
namespace service {
Json SystemNetworkRates::sample(int64_t atMs, const NetworkCounters &counters) {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool hadPrevious = hasPrevious_;
    const int64_t previousAtMs = previousAtMs_;
    const NetworkCounters previous = previous_;
    previousAtMs_ = atMs;
    previous_ = counters;
    hasPrevious_ = true;
    if (!hadPrevious || atMs <= previousAtMs || counters.iface != previous.iface ||
        counters.rx < previous.rx)
        return Json();

    const double seconds = static_cast<double>(atMs - previousAtMs) / 1000.0;
    Json rate = Json::object();
    rate.set("rx", Json::numeric(std::round(
                          static_cast<double>(counters.rx - previous.rx) / seconds)));
    // A TX counter that went back gives a negative rate rather than none.
    const double txDelta = static_cast<double>(counters.tx) - static_cast<double>(previous.tx);
    rate.set("tx", Json::numeric(std::round(txDelta / seconds)));
    return rate;
}

} // namespace service
} // namespace cleantv
