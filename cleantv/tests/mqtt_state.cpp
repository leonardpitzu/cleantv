#include "daemon/mqtt_state_publisher.hpp"
#include <cassert>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace cleantv;
using namespace cleantv::daemon;

struct Published {
    std::string topic;
    std::string payload;
    bool retained;
};

Json text(const std::string &input) {
    Json value = Json::parse(input);
    if (!value.valid())
        throw std::runtime_error("invalid test JSON");
    return value;
}

bool contains(const std::vector<Published> &messages, const std::string &topic,
              const std::string &payload, size_t *index = nullptr) {
    for (size_t i = 0; i < messages.size(); ++i) {
        if (messages[i].topic == topic && messages[i].payload == payload &&
            messages[i].retained) {
            if (index)
                *index = i;
            return true;
        }
    }
    return false;
}
} // namespace

int main() {
    const MqttTopics topics("test/tv");
    assert(topics.status() == "test/tv/status");
    assert(topics.telemetry() == "test/tv/telemetry");
    assert(topics.commandPrefix() == "test/tv/command/");
    assert(topics.command("volume") == "test/tv/command/volume");
    assert(topics.state("power/screenOn") == "test/tv/state/power/screenOn");
    assert(topics.eventsButton() == "test/tv/events/button");
    assert(MqttTopics().status() == "lgtv/status");

    state::Cache cache;
    std::mutex mutex;
    std::vector<Published> messages;
    MqttStatePublisher publisher(cache, topics,
        [&](const std::string &topic, const std::string &payload, bool retained) {
            std::lock_guard<std::mutex> lock(mutex);
            messages.push_back({topic, payload, retained});
            return true;
        });
    assert(publisher.start());

    const auto update = [&](const std::string &group, const std::string &key,
                            const std::string &value, std::int64_t time) {
        assert(cache.update({group, key, text(value), time, false, true}));
    };

    update("application", "app_id", "\"netflix\"", 1);
    update("power", "systemOn", "true", 2);
    update("power", "screenOn", "true", 3);
    {
        std::lock_guard<std::mutex> lock(mutex);
        assert(contains(messages, "test/tv/state/application/app_id", "netflix"));
        assert(contains(messages, "test/tv/state/power/systemOn", "true"));
        assert(contains(messages, "test/tv/state/power/screenOn", "true"));
        assert(contains(messages, "test/tv/state/screen", "ON"));
        for (const Published &message : messages)
            assert(message.retained);
    }

    update("power", "systemOn", "false", 7);
    update("power", "screenOn", "false", 8);
    assert(contains(messages, "test/tv/state/screen", "OFF"));
    // A transient screenOn while the system is off stays OFF.
    update("power", "screenOn", "true", 9);
    {
        std::lock_guard<std::mutex> lock(mutex);
        std::string last;
        for (const Published &message : messages)
            if (message.topic == "test/tv/state/screen") last = message.payload;
        assert(last == "OFF");
    }
    // The daemon's player snapshot is its own state, not a topic the server
    // publishes (a B3 showed it on the user's broker).
    update("media", "snapshot", "\"{\\\"state\\\":\\\"idle\\\"}\"", 10);
    publisher.publishSnapshot();
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const Published &message : messages)
            assert(message.topic.find("/state/media/") == std::string::npos);
    }

    publisher.stop();
    return 0;
}
