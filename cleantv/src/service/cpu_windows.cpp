#include "service/cpu_windows.hpp"
#include <algorithm>
#include <cmath>

namespace cleantv {
namespace service {

Json SystemCpuWindows::sample(unsigned totalCores, const std::vector<CpuCoreTicks> &cpus) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto last = [this]() {
        Json result = Json::object();
        result.set("cores", lastCores_);
        result.set("overall", lastOverall_);
        return result;
    };
    std::map<std::string, CpuCoreTicks> current;
    for (const CpuCoreTicks &cpu : cpus)
        current[cpu.id] = cpu;
    if (current.empty())
        return last();

    const bool hadPrevious = hasPrevious_;
    const std::map<std::string, CpuCoreTicks> previous = std::move(previous_);
    previous_ = std::move(current);
    hasPrevious_ = true;
    if (!hadPrevious)
        return last();

    Json cores = Json::object();
    double busy = 0;
    uint64_t elapsed = 0;
    for (const auto &entry : previous_) {
        const auto old = previous.find(entry.first);
        if (old == previous.end())
            continue;
        const CpuCoreTicks &now = entry.second;
        const CpuCoreTicks &before = old->second;
        if (now.total <= before.total || now.idle < before.idle)
            continue;
        const uint64_t deltaTotal = now.total - before.total;
        const uint64_t deltaIdle = now.idle - before.idle;
        if (deltaIdle > deltaTotal)
            continue;
        const double percent = std::max(
            0.0, std::min(100.0, std::round(100.0 *
                                            static_cast<double>(deltaTotal - deltaIdle) /
                                            static_cast<double>(deltaTotal))));
        cores.set(entry.first, Json::numeric(percent));
        busy += static_cast<double>(deltaTotal - deltaIdle);
        elapsed = std::max(elapsed, deltaTotal);
    }

    Json overall;
    // Offline cores still count in the denominator.
    const unsigned online = std::max(totalCores, static_cast<unsigned>(previous_.size()));
    if (elapsed > 0 && online > 0)
        overall = Json::numeric(std::max(
            0.0, std::min(100.0, std::round(100.0 * busy /
                                            (static_cast<double>(elapsed) * online)))));
    lastCores_ = cores;
    lastOverall_ = overall;
    return last();
}

} // namespace service
} // namespace cleantv
