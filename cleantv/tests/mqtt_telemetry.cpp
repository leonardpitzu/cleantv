#include "daemon/mqtt_telemetry_publisher.hpp"
#include <cassert>
#include <cstdlib>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
using namespace cleantv;
using namespace cleantv::daemon;

struct Published {
    std::string topic;
    Json payload;
    bool retained;
    std::chrono::steady_clock::time_point at = std::chrono::steady_clock::now();
};

size_t telemetryCount(const std::vector<Published> &messages) {
    size_t count = 0;
    for (const Published &message : messages)
        if (message.topic == "test/tv/telemetry")
            ++count;
    return count;
}
} // namespace

int main() {
    char rootTemplate[] = "/tmp/cleantv-telemetry-XXXXXX";
    assert(mkdtemp(rootTemplate));
    const std::string root = rootTemplate;

    EventLoop loop(1, 8, 32);
    state::Cache cache;
    std::mutex mutex;
    std::condition_variable condition;
    std::vector<Published> messages;
    MqttTelemetryOptions options;
    options.systemRoot = root;
    options.runtimeRoot = root;
    // The payload as the daemon's front door composes it, reduced to what the
    // checks below read: the live state at the time of the read.
    options.compose = [&cache](const Json &system, const Json &) {
        const Json live = cache.snapshot();
        Json payload = Json::object();
        payload.set("ok", system["ok"]);
        payload.set("volume", live["audio"]["volume"]);
        const Json systemOn = live["power"]["systemOn"];
        payload.set("tvOff", Json::flag(systemOn.isBoolean() && !systemOn.boolean()));
        return payload;
    };
    MqttTelemetryPublisher publisher(loop, cache, MqttTopics("test/tv"),
        [&](const std::string &topic, const std::string &payload, bool retained) {
            std::lock_guard<std::mutex> lock(mutex);
            messages.push_back({topic, Json::parse(payload), retained});
            condition.notify_all();
            return true;
        }, options);
    assert(publisher.start());
    std::thread loopThread([&] { loop.run(); });

    std::int64_t time = 1;
    const auto update = [&](const std::string &group, const std::string &key,
                            const Json &value) {
        assert(cache.update({group, key, value, time++, false, true}));
    };
    const auto waitFor = [&](size_t count, std::chrono::seconds limit) {
        std::unique_lock<std::mutex> lock(mutex);
        return condition.wait_for(lock, limit, [&] { return telemetryCount(messages) >= count; });
    };

    // Connecting reads and publishes at once.
    publisher.setConnected(true);
    assert(waitFor(1, std::chrono::seconds(2)));
    {
        std::lock_guard<std::mutex> lock(mutex);
        assert(messages.back().topic == "test/tv/telemetry");
        assert(messages.back().retained);
        assert(messages.back().payload["ok"].boolean());
    }

    // A live change is read afresh: the payload has the new value.
    update("audio", "volume", Json::numeric(22));
    assert(waitFor(2, std::chrono::seconds(4)));
    {
        std::lock_guard<std::mutex> lock(mutex);
        assert(telemetryCount(messages) == 2);
        assert(messages.back().payload["volume"].number() == 22);
    }

    // The TV going to sleep is read at once, without the gap below.
    update("power", "systemOn", Json::flag(false));
    assert(waitFor(3, std::chrono::seconds(2)));
    std::chrono::steady_clock::time_point thirdAt;
    {
        std::lock_guard<std::mutex> lock(mutex);
        assert(messages.back().payload["tvOff"].boolean());
        thirdAt = messages.back().at;
    }

    // test-state-push.js: a change soon after a publish goes out no sooner than the
    // gap after it (1.5 s), and changes close together go out as one.
    update("audio", "volume", Json::numeric(30));
    update("audio", "volume", Json::numeric(31));
    update("audio", "volume", Json::numeric(32));
    assert(waitFor(4, std::chrono::seconds(4)));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    {
        std::lock_guard<std::mutex> lock(mutex);
        assert(telemetryCount(messages) == 4);  // three changes, one publish
        assert(messages.back().payload["volume"].number() == 32);
        assert(messages.back().at - thirdAt >= std::chrono::milliseconds(1300));
    }

    publisher.stop();
    loop.stop();
    loopThread.join();
    (void)rmdir(root.c_str());
    return 0;
}
