#pragma once

#include "core/json.hpp"
#include <functional>
#include <memory>
#include <string>

namespace cleantv {
namespace state {
class Cache;
}
namespace daemon {
class EventLoop;
class Logger;
class LunaClient;
class TvCore;
class MqttClient;
class MqttTopics;
class MqttStatePublisher;
class MqttTelemetryPublisher;
class MqttAvailabilityPublisher;
class RemoteButtonsReader;
class MqttCommandDispatcher;
class MqttStanding;
struct MqttDiscoveryRuntime;

// mqtt.enabled with a broker host.
bool mqttConfigured(const Json &config);

// The MQTT side of the daemon: the broker connection, the live state and
// telemetry it publishes, Home Assistant discovery, the remote's buttons as
// events, and the commands that come in, which go to the core.
class MqttBridge {
  public:
    MqttBridge(EventLoop &loop, LunaClient &luna, state::Cache &cache, const Json &config,
               const std::string &systemRoot, Logger &logger);
    ~MqttBridge();
    MqttBridge(const MqttBridge &) = delete;
    MqttBridge &operator=(const MqttBridge &) = delete;

    // Commands, telemetry and the settings report go through the core from here on.
    void attachCore(TvCore &core);
    // On the loop: the reads discovery waits for, then the broker connection.
    // inputsRead runs once they have all answered.
    void start(std::function<void()> inputsRead);
    void setSystemOn(bool on);

    // Shutdown, in this order: stop taking commands; wait until idle(); stop
    // publishing; once the loop has stopped, stop() joins the threads.
    void stopTakingCommands();
    bool idle() const;
    void stopPublishing();
    void stop();

  private:
    bool publish(const std::string &topic, const std::string &payload, bool retained);
    void setUpRemoteButtons();
    void readDiscoveryInputs();
    void discoveryInputRead(const std::string &label);
    void discoveryFromStats(const Json &system);
    void publishDiscoveryIfReady();
    void onConnected();
    void connect();

    EventLoop &loop_;
    LunaClient &luna_;
    const Json config_;
    const std::string systemRoot_;
    Logger &logger_;
    TvCore *core_ = nullptr;
    std::function<void()> inputsRead_;

    std::unique_ptr<MqttStanding> standing_;
    std::shared_ptr<MqttDiscoveryRuntime> discovery_;
    std::unique_ptr<MqttTopics> topics_;
    std::unique_ptr<MqttClient> client_;
    std::unique_ptr<MqttAvailabilityPublisher> availability_;
    std::unique_ptr<MqttStatePublisher> statePublisher_;
    std::unique_ptr<MqttTelemetryPublisher> telemetry_;
    std::unique_ptr<RemoteButtonsReader> remoteButtons_;
    std::unique_ptr<MqttCommandDispatcher> dispatcher_;
};
} // namespace daemon
} // namespace cleantv
