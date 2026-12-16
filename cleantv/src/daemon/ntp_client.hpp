#pragma once

#include "core/json.hpp"
#include "daemon/event_loop.hpp"
#include "service/ntp.hpp"
#include <memory>
#include <mutex>
#include <functional>
#include <string>

namespace cleantv {
namespace daemon {
class Logger;
class LunaClient;
class LunaSubscription;

class NtpClient {
  public:
    NtpClient(EventLoop &loop, LunaClient &luna, Logger *logger = nullptr);
    NtpClient(const NtpClient &) = delete;
    NtpClient &operator=(const NtpClient &) = delete;

    bool start(const Json &config);
    void sync();
    void stop();

  private:
    void syncOnLoop();
    void completeQuery(unsigned long long generation,
                       const service::NtpResult &result);
    void setClock(unsigned long long generation,
                  const service::NtpAnswer &answer);
    void checkClockTaken(unsigned long long generation,
                         const service::NtpAnswer &answer);
    void clockSet(unsigned long long generation, const service::NtpAnswer &answer);
    void clockNotTaken(unsigned long long generation, double outMs,
                       const std::string &source);
    void syncFailed(unsigned long long generation, const std::string &message);
    void setError(unsigned long long generation, const std::string &message);
    void schedule(std::chrono::milliseconds delay);

    EventLoop &loop_;
    LunaClient &luna_;
    Logger *logger_;
    std::mutex mutex_;
    std::shared_ptr<LunaSubscription> powerSubscription_;
    service::NtpSettings settings_;
    EventLoop::TimerId timer_ = 0;
    unsigned long long generation_ = 0;
    bool running_ = false;
    bool busy_ = false;
    bool appliedOnce_ = false;
    bool powerStateKnown_ = false;
    bool powerWasOn_ = false;
    std::string error_; // the last error logged, so a repeat is not logged again
};
} // namespace daemon
} // namespace cleantv
