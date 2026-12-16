#pragma once

#include "core/json.hpp"
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace cleantv {
namespace service {

struct CpuCoreTicks {
    std::string id;
    uint64_t total = 0;
    uint64_t idle = 0;
};

// CPU use since the previous sample: {cores: {id: percent}, overall}. The first
// sample, and one with no cores, give the last result.
class SystemCpuWindows {
  public:
    Json sample(unsigned totalCores, const std::vector<CpuCoreTicks> &cpus);

  private:
    std::mutex mutex_;
    bool hasPrevious_ = false;
    std::map<std::string, CpuCoreTicks> previous_;
    Json lastCores_ = Json::object();
    Json lastOverall_;
};

} // namespace service
} // namespace cleantv
