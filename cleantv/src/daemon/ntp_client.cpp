#include "daemon/ntp_client.hpp"
#include "core/clock.hpp"
#include "daemon/logger.hpp"
#include "daemon/luna.hpp"
#include "domain/names.hpp"
#include <cmath>
#include <exception>
#include <iomanip>
#include <memory>
#include <sstream>
#include <utility>

namespace cleantv {
namespace daemon {
namespace {
// The time service can accept a time and leave the clock where it was (a TV that took every
// hourly set and stayed 6940 s out, reported to Glasshouse). So the clock is read back after
// each set, and one still this far from the time given did not take it. getSystemTime's utc is
// whole seconds.
const double kNotTakenMilliseconds = 5000.0;

std::string signedSeconds(double milliseconds) {
    std::ostringstream text;
    text << (milliseconds >= 0 ? "+" : "") << std::fixed << std::setprecision(3)
         << milliseconds / 1000.0;
    return text.str();
}
} // namespace

NtpClient::NtpClient(EventLoop &loop, LunaClient &luna, Logger *logger)
    : loop_(loop), luna_(luna), logger_(logger) {}

bool NtpClient::start(const Json &config) {
    stop();
    service::NtpSettings settings;
    if (!service::readNtpSettings(config, settings))
        return false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        settings_ = settings;
        running_ = true;
        powerStateKnown_ = false;
        powerWasOn_ = false;
        generation_++;
    }
    if (logger_) {
        logger_->info("ntp: setting the clock from " + settings.server +
                      (settings.port != 123 ? ":" + std::to_string(settings.port) : ""));
    }
    Json powerRequest = Json::object();
    powerRequest.set("subscribe", Json::flag(true));
    LunaSubscriptionHandlers handlers;
    handlers.message = [this](const Json &response) {
        Json rawState = response["state"];
        if (!rawState.isString() || rawState.string().empty())
            rawState = response["processing"];
        if (!rawState.isString() || rawState.string().empty())
            return;
        const bool isOn = names::powerState(rawState)["systemOn"].boolean();
        bool transitionedOn = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!running_)
                return;
            transitionedOn = isOn && powerStateKnown_ && !powerWasOn_;
            powerStateKnown_ = true;
            powerWasOn_ = isOn;
        }
        if (transitionedOn)
            sync();
    };
    std::shared_ptr<LunaSubscription> subscription = luna_.subscribe(
        "com.webos.service.tvpower/power/getPowerState", powerRequest, "", handlers);
    if (subscription && subscription->start()) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (running_)
            powerSubscription_ = subscription;
        else
            subscription->stop();
    }
    syncOnLoop();
    return true;
}

void NtpClient::sync() {
    const bool posted = loop_.post([this] { syncOnLoop(); });
    if (!posted && logger_)
        logger_->warning("ntp: sync request was dropped because the event loop is stopping");
}

void NtpClient::stop() {
    EventLoop::TimerId timer = 0;
    std::shared_ptr<LunaSubscription> subscription;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++generation_;
        running_ = false;
        busy_ = false;
        appliedOnce_ = false;
        powerStateKnown_ = false;
        powerWasOn_ = false;
        error_.clear();
        settings_ = service::NtpSettings();
        timer = timer_;
        timer_ = 0;
        subscription.swap(powerSubscription_);
    }
    if (timer)
        loop_.cancelTimer(timer);
    if (subscription)
        subscription->stop();
}

void NtpClient::syncOnLoop() {
    service::NtpSettings settings;
    unsigned long long generation = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_ || busy_)
            return;
        busy_ = true;
        settings = settings_;
        generation = generation_;
    }
    const std::shared_ptr<service::NtpResult> result =
        std::make_shared<service::NtpResult>();
    const bool queued = loop_.submitBlocking(
        [settings, result] { *result = service::queryNtp(settings); },
        [this, generation, result](std::exception_ptr failure) {
            if (failure) {
                std::string message = "NTP query failed";
                try {
                    std::rethrow_exception(failure);
                } catch (const std::exception &error) {
                    message += ": ";
                    message += error.what();
                } catch (...) {
                }
                syncFailed(generation, message);
                return;
            }
            completeQuery(generation, *result);
        });
    if (!queued)
        syncFailed(generation, "could not queue an NTP query");
}

void NtpClient::completeQuery(unsigned long long generation,
                              const service::NtpResult &result) {
    if (!result.ok) {
        syncFailed(generation, result.error.empty() ? "NTP query failed" : result.error);
        return;
    }
    bool shouldSet = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_ || generation != generation_)
            return;
        shouldSet = !appliedOnce_ || std::abs(result.answer.offsetMs) >= 1000.0;
        if (!shouldSet)
            busy_ = false;
    }
    if (shouldSet) {
        setClock(generation, result.answer);
        return;
    }
    setError(generation, "");
    schedule(std::chrono::hours(1));
}

void NtpClient::setClock(unsigned long long generation,
                         const service::NtpAnswer &answer) {
    const Json payload = service::ntpSetTimePayload(answer);
    const bool queued = luna_.call(
        "com.webos.service.systemservice/clock/setTime", payload,
        [this, generation, answer](const LunaReply &reply) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!running_ || generation != generation_)
                    return;
            }
            if (!reply.error.empty() || !reply.response.isObject()) {
                syncFailed(generation, "the time service did not answer");
                return;
            }
            const Json returned = reply.response["returnValue"];
            if (!returned.isBoolean() || !returned.boolean()) {
                syncFailed(generation, "the time service refused the time: " +
                                            reply.response.dump());
                return;
            }
            // Still busy: a sync that measured before the read-back would set again.
            checkClockTaken(generation, answer);
        });
    if (!queued)
        syncFailed(generation, "could not queue a clock update");
}

// Reads the clock back after a set the service accepted. With no usable answer the set counts as
// done, as it did before the check.
void NtpClient::checkClockTaken(unsigned long long generation,
                                const service::NtpAnswer &answer) {
    const bool queued = luna_.call(
        "com.webos.service.systemservice/time/getSystemTime", Json::object(),
        [this, generation, answer](const LunaReply &reply) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!running_ || generation != generation_)
                    return;
            }
            const Json utc = reply.response["utc"];
            if (reply.error.empty() && utc.isNumber()) {
                const double outMs = answer.atMs +
                                     (monotonicMilliseconds() - answer.atMonoMs) -
                                     utc.number() * 1000.0;
                if (std::abs(outMs) >= kNotTakenMilliseconds) {
                    const Json source = reply.response["systemTimeSource"];
                    clockNotTaken(generation, outMs, source.isString() ? source.string() : "");
                    return;
                }
            }
            clockSet(generation, answer);
        });
    if (!queued)
        clockSet(generation, answer);
}

void NtpClient::clockSet(unsigned long long generation, const service::NtpAnswer &answer) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_ || generation != generation_)
            return;
        busy_ = false;
        appliedOnce_ = true;
    }
    setError(generation, "");
    if (logger_) {
        service::NtpSettings settings;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            settings = settings_;
        }
        logger_->info("ntp: set the clock from " + settings.server +
                      " (stratum " + std::to_string(answer.stratum) +
                      "), " + signedSeconds(answer.offsetMs) + " s");
    }
    schedule(std::chrono::hours(1));
}

// The service said yes and the clock did not move: logged, not counted as set, and tried
// again at the next hourly sync, since asking again sooner would get the same answer.
void NtpClient::clockNotTaken(unsigned long long generation, double outMs,
                              const std::string &source) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_ || generation != generation_)
            return;
        busy_ = false;
    }
    setError(generation, "the TV accepted the time but its clock stayed " +
                             signedSeconds(outMs) + " s out" +
                             (source.empty() ? "" : ", on its " + source + " time"));
    schedule(std::chrono::hours(1));
}

void NtpClient::syncFailed(unsigned long long generation, const std::string &message) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_ || generation != generation_)
            return;
        busy_ = false;
    }
    setError(generation, message);
    schedule(std::chrono::seconds(30));
}

void NtpClient::setError(unsigned long long generation, const std::string &message) {
    bool changed = false;
    bool cleared = false;
    std::string server;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_ || generation != generation_ || error_ == message)
            return;
        changed = true;
        cleared = !message.empty() ? false : !error_.empty();
        error_ = message;
        server = settings_.server;
    }
    if (!changed || !logger_)
        return;
    if (!message.empty())
        logger_->error("ntp: " + message);
    else if (cleared)
        logger_->info("ntp: syncing with " + server + " again");
}

void NtpClient::schedule(std::chrono::milliseconds delay) {
    EventLoop::TimerId previous = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_)
            return;
        previous = timer_;
        timer_ = 0;
    }
    if (previous)
        loop_.cancelTimer(previous);
    const EventLoop::TimerId timer = loop_.scheduleAfter(delay, [this] {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            timer_ = 0;
        }
        syncOnLoop();
    });
    if (timer) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (running_)
            timer_ = timer;
        else
            loop_.cancelTimer(timer);
    }
}

} // namespace daemon
} // namespace cleantv
