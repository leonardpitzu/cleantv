#include "daemon/mqtt_telemetry_publisher.hpp"
#include "service/system_metrics.hpp"
#include <algorithm>
#include <utility>

namespace cleantv {
namespace daemon {
MqttTelemetryPublisher::MqttTelemetryPublisher(EventLoop &loop, state::Cache &cache,
                                               MqttTopics topics, Publish publish,
                                               MqttTelemetryOptions options,
                                               Logger *logger)
    : loop_(loop), cache_(cache), topics_(std::move(topics)),
      publish_(std::move(publish)), options_(std::move(options)),
      logger_(logger), gate_(std::make_shared<CallbackGate>()) {
    gate_->owner = this;
}

MqttTelemetryPublisher::~MqttTelemetryPublisher() {
    stop();
    std::lock_guard<std::mutex> lock(gate_->mutex);
    gate_->owner = nullptr;
}

bool MqttTelemetryPublisher::start() {
    std::lock_guard<std::mutex> lock(gate_->mutex);
    if (started_)
        return !stopped_;
    if (stopped_)
        return false;
    started_ = true;
    const std::weak_ptr<CallbackGate> weakGate(gate_);
    cache_.onChange([weakGate](const state::Event &event) {
        const std::shared_ptr<CallbackGate> gate = weakGate.lock();
        if (!gate)
            return;
        std::lock_guard<std::mutex> lock(gate->mutex);
        if (gate->owner)
            gate->owner->onChange(event);
    });
    if (!options_.systemRoot.empty() && !options_.runtimeRoot.empty()) {
        try {
            systemWorker_ = std::thread(&MqttTelemetryPublisher::systemWorkerLoop, this);
        } catch (...) {
            stopped_ = true;
            if (logger_)
                logger_->error("native MQTT telemetry: system worker could not start");
            return false;
        }
    }
    return true;
}

void MqttTelemetryPublisher::stop() {
    {
        std::lock_guard<std::mutex> lock(gate_->mutex);
        if (stopped_)
            return;
        stopped_ = true;
        if (timer_)
            loop_.cancelTimer(timer_);
        if (systemTimer_)
            loop_.cancelTimer(systemTimer_);
        timer_ = 0;
        systemTimer_ = 0;
        systemTimerIntervalMs_ = 0;
    }
    {
        std::lock_guard<std::mutex> lock(systemWorkerMutex_);
        systemWorkerStop_ = true;
        systemWorkerPending_ = false;
    }
    systemWorkerCondition_.notify_all();
    if (systemWorker_.joinable() && systemWorker_.get_id() != std::this_thread::get_id())
        systemWorker_.join();
}

void MqttTelemetryPublisher::setConnected(bool connected) {
    std::lock_guard<std::mutex> lock(gate_->mutex);
    const bool changed = connected_ != connected;
    connected_ = connected;
    if (!changed || !started_ || stopped_)
        return;
    if (!connected) {
        if (systemTimer_)
            (void)loop_.cancelTimer(systemTimer_);
        systemTimer_ = 0;
        systemTimerIntervalMs_ = 0;
        return;
    }
    collectSystem();
    scheduleSystemTimer();
}

void MqttTelemetryPublisher::publishSnapshot() {
    std::lock_guard<std::mutex> lock(gate_->mutex);
    if (!started_ || stopped_ || !publish_)
        return;
    publishNow();
}

void MqttTelemetryPublisher::onChange(const state::Event &event) {
    if (!started_ || stopped_)
        return;
    if (event.group == "power" && event.key == "systemOn") {
        collectSystem();
        scheduleSystemTimer();
    } else {
        schedulePublish();
    }
}

void MqttTelemetryPublisher::schedulePublish() {
    if (!started_ || stopped_ || !publish_ || timer_)
        return;
    const auto now = std::chrono::steady_clock::now();
    auto delay = std::chrono::milliseconds(300);
    if (lastPublish_ != std::chrono::steady_clock::time_point()) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            lastPublish_ + std::chrono::milliseconds(1500) - now);
        if (remaining > delay)
            delay = remaining;
    }
    const std::weak_ptr<CallbackGate> weakGate(gate_);
    timer_ = loop_.scheduleAfter(delay, [weakGate] {
        const std::shared_ptr<CallbackGate> gate = weakGate.lock();
        if (!gate)
            return;
        std::lock_guard<std::mutex> lock(gate->mutex);
        if (!gate->owner)
            return;
        gate->owner->timer_ = 0;
        if (gate->owner->started_ && !gate->owner->stopped_)
            gate->owner->publishFresh();
    });
    if (!timer_)
        publishFresh();
}

void MqttTelemetryPublisher::scheduleSystemTimer() {
    if (!started_ || stopped_ || !connected_ || options_.systemRoot.empty() ||
        options_.runtimeRoot.empty())
        return;
    const Json power = cache_.snapshot()["power"];
    const Json systemOn = power["systemOn"];
    const bool asleep = systemOn.isBoolean() && !systemOn.boolean();
    asleep_.store(asleep);
    const unsigned interval = asleep ? 60000U : std::max(1000U, options_.intervalMs);
    if (systemTimer_ && systemTimerIntervalMs_ == interval)
        return;
    if (systemTimer_)
        (void)loop_.cancelTimer(systemTimer_);
    systemTimer_ = 0;
    systemTimerIntervalMs_ = interval;
    const std::weak_ptr<CallbackGate> weakGate(gate_);
    systemTimer_ = loop_.scheduleEvery(EventLoop::Milliseconds(interval), [weakGate] {
        const std::shared_ptr<CallbackGate> gate = weakGate.lock();
        if (!gate)
            return;
        std::lock_guard<std::mutex> lock(gate->mutex);
        if (!gate->owner)
            return;
        if (gate->owner->logger_)
            gate->owner->logger_->debug("native MQTT telemetry: system refresh timer fired");
        gate->owner->collectSystem();
    });
    if (!systemTimer_) {
        systemTimerIntervalMs_ = 0;
        if (logger_)
            logger_->warning("native MQTT telemetry: system refresh timer could not be scheduled");
    }
}

void MqttTelemetryPublisher::publishNow() {
    if (!started_ || stopped_ || !publish_)
        return;
    if (timer_) {
        (void)loop_.cancelTimer(timer_);
        timer_ = 0;
    }
    lastPublish_ = std::chrono::steady_clock::now();
    if (!payload_.valid())
        return;
    if (publish_(topics_.telemetry(), payload_.dump(), true) && options_.onPublished)
        options_.onPublished();
}

// A change the TV reports: the payload is read afresh, as most of it does not
// come from the live state.
void MqttTelemetryPublisher::publishFresh() {
    lastPublish_ = std::chrono::steady_clock::now();
    collectSystem();
}

void MqttTelemetryPublisher::collectSystem() {
    if (!connected_ || stopped_ || options_.systemRoot.empty() || options_.runtimeRoot.empty())
        return;
    if (systemReadInFlight_) {
        // A change during a read goes out after it, as that read may have
        // seen the value from before.
        collectAgain_ = true;
        if (logger_)
            logger_->debug("native MQTT telemetry: system refresh skipped; read still in flight");
        return;
    }
    systemReadInFlight_ = true;
    {
        std::lock_guard<std::mutex> lock(systemWorkerMutex_);
        if (systemWorkerStop_) {
            systemReadInFlight_ = false;
            return;
        }
        systemWorkerPending_ = true;
    }
    if (logger_)
        logger_->debug("native MQTT telemetry: system refresh queued");
    systemWorkerCondition_.notify_one();
}

void MqttTelemetryPublisher::systemWorkerLoop() {
    const std::string systemRoot = options_.systemRoot;
    const std::string runtimeRoot = options_.runtimeRoot;
    const std::weak_ptr<CallbackGate> weakGate(gate_);
    while (true) {
        {
            std::unique_lock<std::mutex> lock(systemWorkerMutex_);
            systemWorkerCondition_.wait(lock, [this] {
                return systemWorkerStop_ || systemWorkerPending_;
            });
            if (systemWorkerStop_)
                return;
            systemWorkerPending_ = false;
        }

        const auto started = std::chrono::steady_clock::now();
        std::shared_ptr<Json> snapshot = std::make_shared<Json>();
        std::shared_ptr<Json> extra = std::make_shared<Json>();
        bool extraFresh = false;
        std::exception_ptr failure;
        try {
            if (logger_)
                logger_->debug("native MQTT telemetry: system read started");
            *snapshot = service::collectSystem(systemRoot, runtimeRoot);
        } catch (...) {
            failure = std::current_exception();
        }
        if (options_.collectExtra) {
            const auto now = std::chrono::steady_clock::now();
            const bool never = extraCollectedAt_ == std::chrono::steady_clock::time_point();
            const bool expired = never ||
                (!asleep_.load() && now - extraCollectedAt_ >= std::chrono::seconds(120));
            if (expired) {
                extraFresh = true;
                extraCollectedAt_ = now;
            }
        }
        if (options_.collectExtra && extraFresh) {
            try {
                cachedExtra_ = options_.collectExtra();
            } catch (const std::exception &error) {
                cachedExtra_ = Json::object();
                if (logger_)
                    logger_->warning("native MQTT telemetry: extra collection failed: " +
                                     std::string(error.what()));
            } catch (...) {
                cachedExtra_ = Json::object();
                if (logger_)
                    logger_->warning("native MQTT telemetry: extra collection failed");
            }
        }
        if (options_.collectExtra)
            *extra = cachedExtra_;
        std::shared_ptr<Json> full = std::make_shared<Json>();
        if (options_.compose && !failure && (*snapshot)["ok"].boolean()) {
            try {
                *full = options_.compose(*snapshot, *extra);
            } catch (const std::exception &error) {
                if (logger_)
                    logger_->warning("native MQTT telemetry: payload failed: " +
                                     std::string(error.what()));
            } catch (...) {
                if (logger_)
                    logger_->warning("native MQTT telemetry: payload failed");
            }
        }
        if (logger_) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started).count();
            logger_->debug("native MQTT telemetry: system read finished in " +
                           std::to_string(elapsed) + "ms");
        }

        const bool posted = loop_.post([weakGate, snapshot, extra, full, extraFresh, failure] {
            const std::shared_ptr<CallbackGate> gate = weakGate.lock();
            if (!gate)
                return;
            std::lock_guard<std::mutex> lock(gate->mutex);
            if (!gate->owner)
                return;
            MqttTelemetryPublisher *owner = gate->owner;
            owner->systemReadInFlight_ = false;
            const bool again = owner->collectAgain_;
            owner->collectAgain_ = false;
            if (owner->connected_ && !owner->stopped_) {
                bool updated = false;
                if (full->valid()) {
                    owner->payload_ = *full;
                    updated = true;
                }
                if (!failure && (*snapshot)["ok"].boolean()) {
                    if (owner->logger_)
                        owner->logger_->debug(
                            "native MQTT telemetry: system refresh completed");
                    updated = true;
                } else if (owner->logger_) {
                    owner->logger_->warning(
                        "native MQTT telemetry: system refresh failed or became stale");
                }
                if (!failure && (*snapshot)["ok"].boolean() &&
                    owner->options_.onSystemCollected) {
                    try {
                        owner->options_.onSystemCollected(*snapshot);
                    } catch (...) {
                        if (owner->logger_)
                            owner->logger_->warning(
                                "native MQTT telemetry: system callback failed");
                    }
                }
                if (owner->options_.onCollected &&
                    (extraFresh || !owner->extraCallbackDelivered_)) {
                    try {
                        owner->options_.onCollected(*snapshot, *extra);
                        owner->extraCallbackDelivered_ = true;
                    } catch (...) {
                        if (owner->logger_)
                            owner->logger_->warning(
                                "native MQTT telemetry: collection callback failed");
                    }
                }
                if (updated)
                    owner->publishNow();
                if (again)
                    owner->collectSystem();
            } else if (owner->logger_ && !owner->stopped_) {
                owner->logger_->debug(
                    "native MQTT telemetry: collection finished while disconnected");
            }
        });
        if (!posted) {
            const std::shared_ptr<CallbackGate> gate = weakGate.lock();
            if (gate) {
                std::lock_guard<std::mutex> lock(gate->mutex);
                if (gate->owner) {
                    gate->owner->systemReadInFlight_ = false;
                    if (gate->owner->logger_ && !gate->owner->stopped_)
                        gate->owner->logger_->warning(
                            "native MQTT telemetry: system refresh completion could not be queued");
                }
            }
        }
    }
}

} // namespace daemon
} // namespace cleantv
