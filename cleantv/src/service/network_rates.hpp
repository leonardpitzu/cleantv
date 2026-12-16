#pragma once

#include "core/json.hpp"
#include <cstdint>
#include <mutex>
#include <string>

namespace cleantv {
namespace service {

struct NetworkCounters {
    std::string iface;
    uint64_t rx = 0;
    uint64_t tx = 0;
};

// Bytes a second since the previous sample, {rx, tx}, or null for the first
// sample, a new interface or a counter that went back.
class SystemNetworkRates {
  public:
    Json sample(int64_t atMs, const NetworkCounters &counters);

  private:
    std::mutex mutex_;
    bool hasPrevious_ = false;
    int64_t previousAtMs_ = 0;
    NetworkCounters previous_;
};

} // namespace service
} // namespace cleantv
