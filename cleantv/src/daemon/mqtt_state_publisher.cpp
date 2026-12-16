#include "daemon/mqtt_state_publisher.hpp"
#include "core/js_values.hpp"
#include <algorithm>
#include <utility>

namespace cleantv {
namespace daemon {

MqttStatePublisher::MqttStatePublisher(state::Cache &cache, MqttTopics topics,
                                       Publish publish)
    : cache_(cache), topics_(std::move(topics)),
      publish_(std::move(publish)), gate_(std::make_shared<CallbackGate>()) {
    gate_->owner = this;
}

MqttStatePublisher::~MqttStatePublisher() {
    stop();
    std::lock_guard<std::mutex> lock(gate_->mutex);
    gate_->owner = nullptr;
}

bool MqttStatePublisher::start() {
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
    return true;
}

void MqttStatePublisher::stop() {
    std::lock_guard<std::mutex> lock(gate_->mutex);
    if (stopped_)
        return;
    stopped_ = true;
}

void MqttStatePublisher::publishSnapshot() {
    std::lock_guard<std::mutex> lock(gate_->mutex);
    if (!started_ || stopped_ || !publish_)
        return;
    const Json snapshot = cache_.snapshot();
    std::vector<std::string> groups = snapshot.keys();
    std::sort(groups.begin(), groups.end());
    for (const std::string &group : groups) {
        if (group == "media") continue;  // the daemon's own player snapshot, not a state topic
        const Json values = snapshot[group];
        std::vector<std::string> keys = values.keys();
        std::sort(keys.begin(), keys.end());
        for (const std::string &key : keys)
            publishValue(group, key, values[key]);
    }
}

void MqttStatePublisher::onChange(const state::Event &event) {
    if (!started_ || stopped_)
        return;
    publishValue(event.group, event.key, event.value);
}

void MqttStatePublisher::publishValue(const std::string &group,
                                      const std::string &key,
                                      const Json &value) {
    if (!value.valid() || !publish_ || group == "media")
        return;
    (void)publish_(topics_.state(group + "/" + key), scalar(value), true);
    if (group == "power" && key == "screenOn") {
        bool screenOn = javascriptTruthy(value);
        const Json power = cache_.snapshot()["power"];
        if (power["systemOn"].isBoolean() && !power["systemOn"].boolean())
            screenOn = false;
        (void)publish_(topics_.state("screen"), screenOn ? "ON" : "OFF", true);
    }
}

std::string MqttStatePublisher::scalar(const Json &value) {
    if (value.isString())
        return value.string();
    if (value.isBoolean())
        return value.boolean() ? "true" : "false";
    return value.dump();
}

} // namespace daemon
} // namespace cleantv
