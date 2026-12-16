#include "daemon/child_process.hpp"
#include "core/text.hpp"
#include "core/clock.hpp"
#include "daemon/adblock_manager.hpp"
#include "daemon/config.hpp"
#include "daemon/devtools_firewall.hpp"
#include "daemon/update_blocker.hpp"
#include "daemon/services_keeper.hpp"
#include "daemon/event_loop.hpp"
#include "daemon/ha_discovery.hpp"
#include "daemon/heartbeat.hpp"
#include "daemon/http_frontdoor.hpp"
#include "daemon/http_server.hpp"
#include "daemon/logger.hpp"
#include "daemon/luna.hpp"
#include "daemon/json_file.hpp"
#include "daemon/mqtt_availability.hpp"
#include "daemon/mqtt_client.hpp"
#include "daemon/mqtt_command_router.hpp"
#include "daemon/ntp_client.hpp"
#include "daemon/paths.hpp"
#include "daemon/mqtt_state_publisher.hpp"
#include "daemon/mqtt_telemetry_publisher.hpp"
#include "daemon/mqtt_topics.hpp"
#include "daemon/remote_battery.hpp"
#include "daemon/remote_buttons.hpp"
#include "daemon/state_subscriptions.hpp"
#include "service/adblock_store.hpp"
#include "service/lg_settings.hpp"
#include "service/oled_care.hpp"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <csignal>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <condition_variable>
#include <deque>
#include <exception>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <sys/mount.h>
#include <unistd.h>

namespace {
using cleantv::Json;
using namespace cleantv::daemon;

volatile std::sig_atomic_t shutdownRequested = 0;

void requestShutdown(int) {
    shutdownRequested = 1;
}

bool installSignalHandlers() {
    struct sigaction action;
    action.sa_handler = requestShutdown;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    return sigaction(SIGTERM, &action, nullptr) == 0 && sigaction(SIGINT, &action, nullptr) == 0;
}

void usage(std::ostream &output) {
    output << "Usage: cleantv-daemon [--config PATH] [--heartbeat PATH] [--workers COUNT]\n"
           << "                         [--listen] [--assets-root PATH]\n"
           << "                         [--proc-root PATH] [--system-root PATH]\n"
           << "                         [--restore-adblock]\n"
           << "       cleantv-daemon --help\n";
}

size_t parseWorkers(const std::string &value) {
    char *end = nullptr;
    const unsigned long parsed = std::strtoul(value.c_str(), &end, 10);
    if (value.empty() || !end || *end || parsed < 1 || parsed > 64)
        throw std::runtime_error("--workers must be between 1 and 64");
    return static_cast<size_t>(parsed);
}

std::string configuredLogLevel(const cleantv::Json &document) {
    const cleantv::Json logging = document["logging"];
    const cleantv::Json level = logging["level"];
    return logging.isObject() && level.isString() ? level.string() : "info";
}

// Every module runs unless the environment switches it off with NAME=0, which
// the tests do to keep the Luna calls they record to the ones they ask for.
bool moduleEnabled(const char *name) {
    const char *value = std::getenv(name);
    return !value || std::string(value) != "0";
}

bool mqttConfigured(const cleantv::Json &document) {
    const cleantv::Json mqtt = document["mqtt"];
    return mqtt["enabled"].boolean() && mqtt["host"].isString() &&
           !mqtt["host"].string().empty();
}

cleantv::daemon::MqttClientOptions mqttOptions(
    const cleantv::Json &document, const std::string &topicPrefix) {
    using namespace cleantv;
    using namespace cleantv::daemon;
    const Json mqtt = document["mqtt"];
    const Json device = document["device"];
    MqttClientOptions options;
    options.host = mqtt["host"].string();
    options.tls = mqtt["tls"].boolean();
    options.port = options.tls ? 8883 : 1883;
    const Json configuredPort = mqtt["port"];
    if (configuredPort.isNumber() && configuredPort.number() >= 1 &&
        configuredPort.number() <= 65535 &&
        static_cast<unsigned short>(configuredPort.number()) == configuredPort.number())
        options.port = static_cast<unsigned short>(configuredPort.number());
    options.tlsRejectUnauthorized =
        !(mqtt["tlsRejectUnauthorized"].isBoolean() &&
          !mqtt["tlsRejectUnauthorized"].boolean());
    // The broker's own CA, where the server always read it: beside config.json.
    const std::string caPath = dataDirectory() + "/mqtt-ca.pem";
    const std::string earlierCaPath = dataDirectory() + "/server/mqtt-ca.pem";
    if (options.tls && access(caPath.c_str(), R_OK) == 0)
        options.caFile = caPath;
    else if (options.tls && access(earlierCaPath.c_str(), R_OK) == 0)
        options.caFile = earlierCaPath;
    options.username = mqtt["username"].string();
    options.password = mqtt["password"].string();
    std::string deviceId = device["id"].string();
    if (deviceId.empty()) deviceId = "lg_b8_tv";
    std::string clientId = mqtt["clientId"].string();
    if (clientId.empty()) clientId = deviceId + "_cleantv";
    options.clientId = clientId;
    options.willTopic = MqttTopics(topicPrefix).status();
    options.willPayload = "offline";
    options.willRetain = true;
    return options;
}

// What the entity filter reads: probes not yet answered are left out.
cleantv::Json mqttDiscoveryCapabilities(const cleantv::Json &userEntities,
                                        const cleantv::Json &probes, bool remoteButtons,
                                        bool isOled) {
    using namespace cleantv;
    Json capabilities = Json::object();
    for (const char *name : {"hasLogoLight", "hasOnTimer", "hasOffTimer"})
        if (probes[name].isBoolean())
            capabilities.set(name, probes[name]);
    capabilities.set("hasRemoteButtons", Json::flag(remoteButtons));
    capabilities.set("isOled", Json::flag(isOled));
    capabilities.set("userEntities", userEntities);
    return capabilities;
}

bool mqttIsOled(const cleantv::Json &config,
                      const std::string &systemRoot,
                      const std::string &detectedModel = std::string()) {
    using namespace cleantv;
    Json forced = config["panel"];
    if (!forced.isString() || forced.string().empty())
        forced = config["device"]["panel"];
    if (forced.isString() && !forced.string().empty()) {
        std::string panel = lower(forced.string());
        return panel.find("oled") != std::string::npos;
    }
    const std::string model = detectedModel.empty()
        ? config["device"]["model"].string() : detectedModel;
    return service::hasOledPanelTypeMarker(systemRoot) ||
           service::oledModel(model) || service::hasOledPanelRecords(systemRoot);
}

class MqttCommandDispatcher {
  public:
    MqttCommandDispatcher(EventLoop &loop, HttpFrontDoor &frontDoor,
                          MqttTelemetryPublisher &telemetry, MqttTopics topics,
                          Logger &logger)
        : loop_(loop), frontDoor_(frontDoor), telemetry_(telemetry),
          topics_(std::move(topics)), logger_(logger) {
        worker_ = std::thread(&MqttCommandDispatcher::run, this);
    }

    ~MqttCommandDispatcher() {
        stop();
        join();
    }

    MqttCommandDispatcher(const MqttCommandDispatcher &) = delete;
    MqttCommandDispatcher &operator=(const MqttCommandDispatcher &) = delete;

    bool enqueue(const MqttMessage &message) {
        const std::string prefix = topics_.commandPrefix();
        if (message.topic.compare(0, prefix.size(), prefix) != 0 ||
            message.topic.size() - prefix.size() > 256 ||
            message.payload.size() > 16384)
            return false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || pending_.size() >= kQueueLimit)
                return false;
            pending_.push_back(message);
        }
        condition_.notify_one();
        return true;
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            pending_.clear();
        }
        condition_.notify_all();
    }

    bool idle() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return pending_.empty() && !active_;
    }

    void join() {
        if (worker_.joinable())
            worker_.join();
    }

  private:
    static const size_t kQueueLimit = 64;

    void run() {
        for (;;) {
            MqttMessage message;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                condition_.wait(lock, [this]() { return stopping_ || !pending_.empty(); });
                if (pending_.empty() && stopping_)
                    return;
                message = std::move(pending_.front());
                pending_.pop_front();
                active_ = true;
            }

            try {
                const std::string prefix = topics_.commandPrefix();
                const std::string action = message.topic.substr(prefix.size());
                Json lgSettingsRows = Json::array();
                if (action.compare(0, 4, "lgs/") == 0)
                    lgSettingsRows = frontDoor_.collectMqttLgSettings()["rows"];
                const MqttControlCommand command = routeMqttControlTopic(
                    message.topic, prefix, message.payload, lgSettingsRows);
                if (command.valid) {
                    const Json response = frontDoor_.executeMqttControl(command.payload);
                    if (!response["ok"].boolean()) {
                        std::string error = response["error"].string();
                        if (error.empty())
                            error = "control failed";
                        logger_.warning("native MQTT command " + command.action +
                                        " failed: " + error);
                    }
                    if (command.refreshTelemetry) {
                        MqttTelemetryPublisher *telemetry = &telemetry_;
                        if (!loop_.scheduleAfter(EventLoop::Milliseconds(400),
                                [telemetry]() { telemetry->publishSnapshot(); }))
                            logger_.debug(
                                "native MQTT command: telemetry refresh was not scheduled");
                    }
                }
            } catch (const std::exception &error) {
                logger_.warning(std::string("native MQTT command failed: ") + error.what());
            } catch (...) {
                logger_.warning("native MQTT command failed with an unknown error");
            }

            {
                std::lock_guard<std::mutex> lock(mutex_);
                active_ = false;
            }
            condition_.notify_all();
        }
    }

    EventLoop &loop_;
    HttpFrontDoor &frontDoor_;
    MqttTelemetryPublisher &telemetry_;
    MqttTopics topics_;
    Logger &logger_;
    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<MqttMessage> pending_;
    std::thread worker_;
    bool active_ = false;
    bool stopping_ = false;
};

struct MqttDiscoveryRuntime {
    cleantv::daemon::HaDiscoveryOptions options;
    cleantv::Json probedCapabilities = cleantv::Json::object();
    std::string detectedModel;
    unsigned pendingInputs = 0;
    bool lgSettingsReady = false;
    bool capabilitiesReady = false;
    bool isOled = false;
    bool published = false;
    std::string publishedSignature;
    // What this connection has sent, by topic ("" for a cleared one): only a config that
    // differs goes out again. A copy on disk is sent at connect, before the TV is read.
    std::map<std::string, std::string> sent;
    std::string cachePath;
};

void sendDiscoveryMessages(
    const std::shared_ptr<MqttDiscoveryRuntime> &runtime, cleantv::daemon::MqttClient *client,
    const std::vector<std::pair<std::string, std::string>> &messages, size_t &queued,
    bool &accepted) {
    for (const auto &message : messages) {
        const auto found = runtime->sent.find(message.first);
        if (found != runtime->sent.end() && found->second == message.second)
            continue;
        if (!client->publish(message.first, message.second, true)) {
            accepted = false;
            return;
        }
        runtime->sent[message.first] = message.second;
        ++queued;
    }
}

// At connect: the configs last sent, so Home Assistant has its entities before the
// TV's capabilities and LG settings have been read.
void publishCachedMqttDiscovery(
    const std::shared_ptr<MqttDiscoveryRuntime> &runtime,
    cleantv::daemon::MqttClient *client, cleantv::daemon::Logger *logger) {
    using cleantv::Json;
    runtime->sent.clear();
    if (!client || !client->connected() || runtime->cachePath.empty())
        return;
    const Json cached = cleantv::JsonFile(runtime->cachePath, 4 * 1024 * 1024).load().value;
    if (!cached.isObject())
        return;
    std::vector<std::pair<std::string, std::string>> messages;
    for (const std::string &topic : cached.keys())
        if (cached[topic].isString())
            messages.emplace_back(topic, cached[topic].string());
    size_t queued = 0;
    bool accepted = true;
    sendDiscoveryMessages(runtime, client, messages, queued, accepted);
    if (logger)
        logger->info("native MQTT: queued " + std::to_string(queued) +
                     " Home Assistant configs from the last start");
}


void publishMqttDiscoveryIfReady(
    const std::shared_ptr<MqttDiscoveryRuntime> &runtime,
    cleantv::daemon::MqttClient *client, cleantv::daemon::Logger *logger) {
    using namespace cleantv::daemon;
    using cleantv::Json;
    if (!runtime || !client || !client->connected())
        return;
    if (runtime->pendingInputs != 0 || !runtime->lgSettingsReady ||
        !runtime->capabilitiesReady) {
        if (logger)
            logger->debug("native MQTT: waiting for " +
                          std::to_string(runtime->pendingInputs) +
                          " discovery input reads and LG settings " +
                          (runtime->lgSettingsReady ? "ready" : "pending") +
                          " and capabilities " +
                          (runtime->capabilitiesReady ? "ready" : "pending"));
        return;
    }
    Json signature = Json::object();
    signature.set("topicPrefix", Json::text(runtime->options.topicPrefix));
    signature.set("discoveryPrefix", Json::text(runtime->options.discoveryPrefix));
    signature.set("deviceId", Json::text(runtime->options.deviceId));
    signature.set("device", runtime->options.device);
    signature.set("capabilities", runtime->options.capabilities);
    signature.set("installedApps", runtime->options.installedApps);
    signature.set("inputs", runtime->options.inputs);
    signature.set("pictureModes", runtime->options.pictureModes);
    signature.set("soundOutputs", runtime->options.soundOutputs);
    signature.set("lgSettings", runtime->options.lgSettings);
    const std::string signatureText = signature.dump(false);
    if (runtime->published && runtime->publishedSignature == signatureText)
        return;
    const HaDiscoveryBatch batch = buildHaDiscoveryBatch(runtime->options);
    std::vector<std::pair<std::string, std::string>> messages;
    for (const std::string &topic : batch.clear)
        messages.emplace_back(topic, std::string());
    for (const HaDiscoveryMessage &message : batch.publish)
        messages.emplace_back(message.topic, message.payload);
    size_t queued = 0;
    bool accepted = true;
    sendDiscoveryMessages(runtime, client, messages, queued, accepted);
    runtime->published = true;
    runtime->publishedSignature = signatureText;
    if (accepted && queued > 0 && !runtime->cachePath.empty()) {
        Json record = Json::object();
        for (const auto &message : messages)
            record.set(message.first, Json::text(message.second));
        std::string error;
        if (!cleantv::JsonFile(runtime->cachePath, 4 * 1024 * 1024).save(record, &error) && logger)
            logger->warning("native MQTT: discovery cache: " + error);
    }
    if (logger && accepted)
        logger->info("native MQTT: queued " + std::to_string(queued) + " of " +
                     std::to_string(messages.size()) + " Home Assistant configs (the rest unchanged)");
    else if (logger)
        logger->warning("native MQTT: discovery batch was only partly queued");
}

// Where the MQTT bridge stands, for /api/settings.
class MqttStanding {
  public:
    void set(const std::string &state, const std::string &detail) {
        std::lock_guard<std::mutex> lock(mutex_);
        state_ = state;
        detail_ = detail;
    }

    Json report() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return Json::object({{"state", Json::text(state_)}, {"detail", Json::text(detail_)}});
    }

    // A broker error stays shown until the next connect: a dropped connection
    // does not replace it with "connecting".
    std::atomic<bool> errorActive{false};
    // Each error is logged once between connects.
    std::atomic<bool> errorLogged{false};

  private:
    mutable std::mutex mutex_;
    std::string state_ = "disabled";
    std::string detail_;
};

// What the resident daemon runs. Members are destroyed in reverse order: the HTTP
// server first, then the front door, and the state subscriptions last.
struct Daemon {
    Daemon(EventLoop &loop, LunaClient &luna, ChildProcessRunner &children,
           CommandPolicyExecutor &commandPolicy, Logger &logger,
           const cleantv::daemon::ConfigLoadResult &loaded)
        : loop(loop), luna(luna), children(children), commandPolicy(commandPolicy),
          logger(logger), loaded(loaded), config(loaded.config.document) {}

    // Publishes on the broker connection, once there is one.
    std::function<bool(const std::string &, const std::string &, bool)> mqttPublish() {
        return [this](const std::string &topic, const std::string &payload, bool retained) {
            return mqttClient && mqttClient->publish(topic, payload, retained);
        };
    }

    EventLoop &loop;
    LunaClient &luna;
    ChildProcessRunner &children;
    CommandPolicyExecutor &commandPolicy;
    Logger &logger;
    const cleantv::daemon::ConfigLoadResult &loaded;
    const Json config;
    std::string systemRoot;
    std::string procRoot;
    std::string assetsRoot;

    MqttStanding mqttStanding;
    std::shared_ptr<MqttDiscoveryRuntime> discovery;
    bool stateGroupsStarted = false;
    bool shutdownStarted = false;

    std::unique_ptr<StateSubscriptions> stateSubscriptions;
    std::unique_ptr<MqttClient> mqttClient;
    std::unique_ptr<MqttTopics> mqttTopics;
    std::unique_ptr<MqttStatePublisher> mqttPublisher;
    std::unique_ptr<MqttTelemetryPublisher> mqttTelemetryPublisher;
    std::unique_ptr<MqttAvailabilityPublisher> mqttAvailability;
    std::unique_ptr<RemoteButtonsReader> remoteButtonsReader;
    std::unique_ptr<MqttCommandDispatcher> mqttCommandDispatcher;
    std::unique_ptr<NtpClient> ntpClient;
    std::unique_ptr<RemoteBattery> remoteBattery;
    std::unique_ptr<AdBlockManager> adBlockManager;
    std::unique_ptr<DevtoolsFirewall> devtoolsFirewall;
    std::unique_ptr<ServicesKeeper> servicesKeeper;
    std::unique_ptr<UpdateBlocker> updateBlocker;
    std::unique_ptr<HttpFrontDoor> frontDoor;
    HttpServer httpServer;
};

void startStateGroups(Daemon &d) {
    if (d.stateGroupsStarted)
        return;
    d.stateGroupsStarted = true;
    if (!d.stateSubscriptions || !d.stateSubscriptions->start())
        return;
    if (d.remoteBattery && !d.remoteBattery->start())
        d.logger.warning("remote battery: could not start native poller");
}

// One of the reads discovery waits for. The state groups start once all have
// answered, so their subscriptions do not hold the workers the reads need.
void discoveryInputRead(Daemon &d, const std::string &label) {
    MqttDiscoveryRuntime &runtime = *d.discovery;
    if (runtime.pendingInputs > 0)
        --runtime.pendingInputs;
    d.logger.debug("native MQTT: read " + label);
    if (runtime.pendingInputs == 0)
        startStateGroups(d);
    publishMqttDiscoveryIfReady(d.discovery, d.mqttClient.get(), &d.logger);
}

struct DiscoveryRead {
    const char *uri;
    Json payload;
    const char *what;
    std::function<void(const Json &response)> apply;
    // Stands in for the answer when the call could not be queued.
    std::function<void()> unavailable;
};

// The capabilities only a Luna call shows. The inputs, apps and picture modes
// come from the stats read, which discovery waits for anyway.
std::vector<DiscoveryRead> discoveryReads(MqttDiscoveryRuntime *runtime) {
    const auto capability = [runtime](const char *name, bool present) {
        runtime->probedCapabilities.set(name, Json::flag(present));
    };
    return {
        {"com.webos.service.tv.systemproperty/getSystemProperties",
         Json::object({{"keys", Json::array({Json::text("tv.model.logoLight"),
                                             Json::text("modelName")})}}),
         "logo-light and model",
         [runtime, capability](const Json &response) {
             const Json logo = response["tv.model.logoLight"];
             capability("hasLogoLight", logo.isBoolean() && logo.boolean());
             if (response["modelName"].isString())
                 runtime->detectedModel = response["modelName"].string();
         },
         [capability]() { capability("hasLogoLight", false); }},
        {"com.webos.service.settings/getSystemSettings",
         Json::object({{"category", Json::text("time")},
                       {"keys", Json::array({Json::text("onTimerEnable"), Json::text("onTimerHour"),
                                             Json::text("offTimerEnable"),
                                             Json::text("offTimerHour")})}}),
         "power timers",
         [capability](const Json &response) {
             if (!response["returnValue"].boolean())
                 return;
             const Json settings = response["settings"];
             capability("hasOnTimer", settings.has("onTimerEnable") && settings.has("onTimerHour"));
             capability("hasOffTimer",
                        settings.has("offTimerEnable") && settings.has("offTimerHour"));
         },
         nullptr},
    };
}

void readDiscoveryInputs(Daemon &d) {
    Daemon *daemon = &d;
    std::vector<DiscoveryRead> reads = discoveryReads(d.discovery.get());
    d.discovery->pendingInputs = static_cast<unsigned>(reads.size());

    for (const DiscoveryRead &read : reads) {
        const std::function<void(const Json &)> apply = read.apply;
        const std::string what = read.what;
        if (d.luna.call(read.uri, read.payload, [daemon, apply, what](const LunaReply &reply) {
                apply(reply.response);
                discoveryInputRead(*daemon, what);
            }))
            continue;
        d.logger.warning("native MQTT: " + what + " read was not queued");
        if (read.unavailable)
            read.unavailable();
        discoveryInputRead(d, what + " unavailable");
    }
}

std::shared_ptr<MqttDiscoveryRuntime> discoveryRuntime(const Daemon &d,
                                                       const std::string &prefix) {
    const Json mqttConfig = d.config["mqtt"];
    const auto runtime = std::make_shared<MqttDiscoveryRuntime>();
    runtime->cachePath = dataDirectory() + "/discovery.json";
    runtime->isOled = mqttIsOled(d.config, d.systemRoot);
    HaDiscoveryOptions &options = runtime->options;
    options.topicPrefix = prefix;
    options.discoveryPrefix = mqttConfig["discoveryPrefix"].string();
    if (options.discoveryPrefix.empty())
        options.discoveryPrefix = "homeassistant";
    options.deviceId = d.config["device"]["id"].string();
    if (options.deviceId.empty())
        options.deviceId = "lg_b8_tv";
    options.serverVersion = CLEANTV_SERVER_VERSION;
    options.applyCapabilities = true;
    options.installedApps = Json::array();
    options.inputs = Json::array();
    options.pictureModes = Json::array();
    options.device = Json::object();
    for (const char *key : {"name", "model", "manufacturer", "sw_version"}) {
        const Json value = d.config["device"][key];
        if (value.isString() && !value.string().empty())
            options.device.set(key, value);
    }
    return runtime;
}

// After each stats read: what it found goes into discovery.
void discoveryFromStats(Daemon &d, const Json &system) {
    MqttDiscoveryRuntime &runtime = *d.discovery;
    runtime.isOled = mqttIsOled(d.config, d.systemRoot, runtime.detectedModel);
    // The network address goes into the device's own record, where Home Assistant
    // shows it and its Wake-on-LAN integration can take it from: the one way to
    // reach the TV once it is asleep.
    const Json mac = system["net"]["mac"];
    if (mac.isString() && !mac.string().empty() && !runtime.options.device.has("connections"))
        runtime.options.device.set(
            "connections", Json::array({Json::array({Json::text("mac"), mac})}));
    const Json inputs = d.frontDoor ? d.frontDoor->mqttDiscoveryInputs() : Json();
    if (inputs.isObject()) {
        for (const char *key : {"model", "sw_version", "hw_version"}) {
            const Json value = inputs["device"][key];
            if (value.isString() && !value.string().empty())
                runtime.options.device.set(key, value);
        }
        if (inputs["pictureModes"].size() > 0)
            runtime.options.pictureModes = inputs["pictureModes"];
        if (inputs["soundOutputs"].size() > 0)
            runtime.options.soundOutputs = inputs["soundOutputs"];
        // The Input select follows apps installed and devices plugged in.
        if (inputs["apps"].size() > 0)
            runtime.options.installedApps = inputs["apps"];
        if (inputs["inputs"].size() > 0)
            runtime.options.inputs = inputs["inputs"];
    }
    runtime.options.capabilities = mqttDiscoveryCapabilities(
        d.config["mqtt"]["entities"], runtime.probedCapabilities,
        RemoteButtonsReader::isSupported(), runtime.isOled);
    runtime.capabilitiesReady = true;
    publishMqttDiscoveryIfReady(d.discovery, d.mqttClient.get(), &d.logger);
}

// Telemetry is the whole stats read, not the live state and the system snapshot
// alone; each read also feeds discovery.
MqttTelemetryOptions telemetryOptions(Daemon &d) {
    Daemon *daemon = &d;
    MqttTelemetryOptions options;
    options.systemRoot = d.systemRoot;
    options.dataRoot = dataDirectory();
    double interval = d.config["mqtt"]["telemetryIntervalMs"].number(30000);
    if (!std::isfinite(interval) || interval < 1000 || interval > 3600000)
        interval = 30000;
    options.intervalMs = static_cast<unsigned>(interval);
    options.onPublished = [daemon]() {
        daemon->mqttStanding.set("connected", "");
    };
    options.collectExtra = [daemon]() {
        return daemon->frontDoor ? daemon->frontDoor->collectMqttLgSettings() : Json::object();
    };
    options.compose = [daemon](const Json &system, const Json &extra) {
        return daemon->frontDoor ? daemon->frontDoor->composeMqttTelemetry(system, extra)
                                 : Json();
    };
    options.onCollected = [daemon](const Json &, const Json &extra) {
        MqttDiscoveryRuntime &runtime = *daemon->discovery;
        const Json rows = extra["rows"];
        runtime.options.lgSettings = rows.isArray() ? rows : Json::array();
        runtime.lgSettingsReady = true;
        daemon->logger.debug("native MQTT: read " +
                             std::to_string(runtime.options.lgSettings.size()) +
                             " LG settings rows");
        publishMqttDiscoveryIfReady(daemon->discovery, daemon->mqttClient.get(),
                                    &daemon->logger);
    };
    options.onSystemCollected = [daemon](const Json &system) {
        discoveryFromStats(*daemon, system);
    };
    return options;
}

// The remote's buttons go to Home Assistant as events.
void setUpRemoteButtons(Daemon &d) {
    RemoteButtonsReaderOptions options;
    if (const char *inputDirectory = std::getenv("CLEANTV_REMOTE_INPUT_DIRECTORY")) {
        options.inputDirectory = inputDirectory;
        options.sysInputDirectory.clear();
    }
    if (const char *devicesPath = std::getenv("CLEANTV_REMOTE_INPUT_DEVICES"))
        options.inputDevicesPath = devicesPath;
    if (const char *logPath = std::getenv("CLEANTV_REMOTE_INPUT_LOG"))
        options.inputLogPath = logPath;
    Daemon *daemon = &d;
    d.remoteButtonsReader.reset(new RemoteButtonsReader(
        [daemon](const RemoteButtonEvent &event) {
            if (event.type != RemoteButtonEventType::Button || !event.pressed ||
                !daemon->mqttClient || !daemon->mqttTopics)
                return;
            const Json payload = Json::object({{"event_type", Json::text(event.button)},
                                               {"button", Json::text(event.button)}});
            (void)daemon->mqttClient->publish(daemon->mqttTopics->eventsButton(),
                                              payload.dump(), false);
        },
        std::move(options)));
}

void setUpMqtt(Daemon &d) {
    std::string prefix = d.config["mqtt"]["topicPrefix"].string();
    if (prefix.empty())
        prefix = "lgtv";
    d.mqttTopics.reset(new MqttTopics(prefix));
    d.mqttClient.reset(new MqttClient(mqttOptions(d.config, prefix)));
    Daemon *daemon = &d;
    d.mqttAvailability.reset(new MqttAvailabilityPublisher(
        *d.mqttTopics, d.mqttPublish(), [daemon](const std::string &payload) {
            return daemon->mqttClient && daemon->mqttClient->setWill(payload);
        }));
    d.discovery = discoveryRuntime(d, prefix);
    d.mqttPublisher.reset(new MqttStatePublisher(d.stateSubscriptions->cache(), *d.mqttTopics,
                                                 d.mqttPublish()));
    d.mqttTelemetryPublisher.reset(new MqttTelemetryPublisher(
        d.loop, d.stateSubscriptions->cache(), *d.mqttTopics, d.mqttPublish(),
        telemetryOptions(d), &d.logger));
    setUpRemoteButtons(d);
}

void onMqttConnected(Daemon &d) {
    d.mqttStanding.errorActive.store(false, std::memory_order_release);
    d.mqttStanding.errorLogged.store(false, std::memory_order_release);
    Daemon *daemon = &d;
    const bool queued = d.loop.post([daemon]() {
        Daemon &d = *daemon;
        if (!d.mqttClient || !d.mqttPublisher || !d.mqttTelemetryPublisher ||
            !d.mqttAvailability)
            return;
        d.discovery->published = false;
        publishCachedMqttDiscovery(d.discovery, d.mqttClient.get(), &d.logger);
        d.mqttAvailability->onConnected();
        d.mqttStanding.set("connected", "");
        d.mqttPublisher->publishSnapshot();
        d.mqttTelemetryPublisher->setConnected(true);
        publishMqttDiscoveryIfReady(d.discovery, d.mqttClient.get(), &d.logger);
    });
    if (!queued)
        d.logger.warning("native MQTT: could not queue connect snapshot");
}

void startMqttBridge(Daemon &d) {
    if (!d.mqttPublisher->start()) {
        d.logger.warning("native MQTT: state publisher could not start");
        return;
    }
    if (!d.mqttTelemetryPublisher->start())
        d.logger.warning("native MQTT: telemetry publisher could not start");
    Daemon *daemon = &d;
    d.mqttClient->setHandlers(
        [daemon](const MqttMessage &message) {
            const std::string prefix = daemon->mqttTopics->commandPrefix();
            if (daemon->mqttCommandDispatcher &&
                message.topic.compare(0, prefix.size(), prefix) == 0 &&
                !daemon->mqttCommandDispatcher->enqueue(message))
                daemon->logger.warning(
                    "native MQTT: command queue is full or the message is invalid");
        },
        [daemon]() { onMqttConnected(*daemon); },
        [daemon]() {
            daemon->mqttTelemetryPublisher->setConnected(false);
            if (!daemon->mqttStanding.errorActive.load(std::memory_order_acquire))
                daemon->mqttStanding.set("connecting", "connection dropped, retrying");
        },
        [daemon](const std::string &error) {
            daemon->mqttStanding.errorActive.store(true, std::memory_order_release);
            daemon->mqttStanding.set("error", error);
            if (!daemon->mqttStanding.errorLogged.exchange(true, std::memory_order_acq_rel))
                daemon->logger.warning("native MQTT: " + error);
        });
    d.mqttStanding.set("connecting", "");
    if (!d.mqttClient->start()) {
        d.mqttStanding.errorActive.store(true, std::memory_order_release);
        d.mqttStanding.set("error", "client could not start");
        d.logger.warning("native MQTT: client could not start");
    } else if (d.remoteButtonsReader && !d.remoteButtonsReader->start()) {
        d.logger.warning("native MQTT: remote button reader unavailable");
    }
}

// On the loop once it runs: with MQTT, the discovery reads first and the state
// groups after them; then the bridge.
void startStateAndMqtt(Daemon &d) {
    if (d.discovery)
        readDiscoveryInputs(d);
    else
        startStateGroups(d);
    if (d.mqttClient)
        startMqttBridge(d);
}

void watchStateChanges(Daemon &d) {
    Daemon *daemon = &d;
    d.stateSubscriptions->cache().onChange([daemon](const cleantv::state::Event &event) {
        Daemon &d = *daemon;
        if (d.frontDoor)
            d.frontDoor->expireStats(event.group);
        const bool systemOn = event.group == "power" && event.key == "systemOn" &&
                              event.value.isBoolean();
        // LG's own start-up switches some settings on again.
        if (systemOn && event.value.boolean())
            (void)d.loop.submitBlocking([daemon]() {
                if (daemon->frontDoor)
                    daemon->frontDoor->reapplyHeldSettings();
            });
        if (d.remoteBattery && systemOn)
            d.remoteBattery->setPowerOn(event.value.boolean());
        if (d.mqttAvailability && systemOn)
            d.mqttAvailability->setSystemOn(event.value.boolean());
    });
}

void createFrontDoor(Daemon &d) {
    d.frontDoor.reset(new HttpFrontDoor(
        d.loaded.config, CLEANTV_SERVER_VERSION, dataDirectory(), d.loaded.path, d.luna,
        d.children, d.assetsRoot, d.procRoot, d.systemRoot, &d.logger,
        &d.commandPolicy, d.stateSubscriptions.get(),
        d.adBlockManager.get(), &d.loop));
    Daemon *daemon = &d;
    if (d.mqttClient)
        d.frontDoor->setMqttStatusProvider(
            [daemon]() { return daemon->mqttStanding.report(); });
    if (d.mqttClient) {
        d.mqttCommandDispatcher.reset(new MqttCommandDispatcher(
            d.loop, *d.frontDoor, *d.mqttTelemetryPublisher, *d.mqttTopics, d.logger));
        if (!d.mqttClient->subscribe(d.mqttTopics->commandPrefix() + "#", 0))
            d.logger.warning("native MQTT: could not subscribe to command topics");
    }
}

// Background services held off: retire old entries, bind the stubs of the
// services switched off, and stop one that came back.
void startServicesKeeper(Daemon &d) {
    Daemon *daemon = &d;
    ServicesKeeperDeps deps;
    deps.systemRoot = d.systemRoot;
    deps.dataRoot = dataDirectory();
    deps.procRoot = d.procRoot;
    deps.run = [daemon](const std::string &program, const std::vector<std::string> &arguments) {
        ChildOptions options;
        options.arguments.push_back(program);
        options.arguments.insert(options.arguments.end(), arguments.begin(), arguments.end());
        options.timeout = std::chrono::milliseconds(12000);
        options.maximumOutputBytes = 16 * 1024;
        return daemon->children.run(options).succeeded();
    };
    deps.bindStubs = [daemon](const cleantv::service::BackgroundServiceInfo &info,
                              const std::string &id) {
        std::string error;
        return daemon->frontDoor && daemon->frontDoor->setServiceStubs(info, id, true, error);
    };
    deps.terminate = [](int pid) { (void)kill(pid, SIGTERM); };
    deps.later = [daemon](std::chrono::milliseconds delay, std::function<void()> task) {
        (void)daemon->loop.scheduleAfter(delay, std::move(task));
    };
    deps.log = [daemon](const std::string &message) { daemon->logger.info(message); };
    d.servicesKeeper.reset(new ServicesKeeper(std::move(deps)));
    (void)d.loop.submitBlocking([daemon]() { (void)daemon->servicesKeeper->start(); });
    const auto enforce = [daemon]() {
        (void)daemon->loop.submitBlocking(
            [daemon]() { (void)daemon->servicesKeeper->enforce(); });
    };
    (void)d.loop.scheduleAfter(std::chrono::milliseconds(30000), enforce);
    (void)d.loop.scheduleEvery(std::chrono::minutes(5), enforce);
}

// FW Block's layers against firmware updates: the full check at start and every
// 10 minutes, the look for a download every 30 s.
void startUpdateBlocker(Daemon &d) {
    Daemon *daemon = &d;
    UpdateBlockerDeps deps;
    deps.systemRoot = d.systemRoot;
    deps.dataRoot = dataDirectory();
    deps.luna = [daemon](const std::string &uri, const Json &payload) {
        LunaReply reply;
        return callAndWait(daemon->luna, uri, payload, reply, std::chrono::seconds(8),
                           std::chrono::milliseconds(5000))
            ? reply.response : Json();
    };
    deps.run = [daemon](const std::vector<std::string> &arguments) {
        ChildOptions options;
        options.arguments = arguments;
        options.timeout = std::chrono::milliseconds(8000);
        options.maximumOutputBytes = 16 * 1024;
        const ChildResult result = daemon->children.run(options);
        return result.error.empty() && !result.timedOut ? result.exitCode : -1;
    };
    deps.blockHosts = [daemon](bool blocked) {
        return daemon->adBlockManager &&
               daemon->adBlockManager->setTvUpdatesBlocked(blocked)["ok"].boolean(false);
    };
    deps.bindMount = [](const std::string &source, const std::string &target) {
        return ::mount(source.c_str(), target.c_str(), nullptr, MS_BIND, nullptr) == 0;
    };
    deps.unmount = [](const std::string &target) { return ::umount2(target.c_str(), 0) == 0; };
    deps.now = []() { return static_cast<int64_t>(std::time(nullptr)); };
    deps.log = [daemon](const std::string &message) { daemon->logger.info(message); };
    d.updateBlocker.reset(new UpdateBlocker(std::move(deps)));
    d.frontDoor->setUpdateBlocker(d.updateBlocker.get());
    const auto check = [daemon]() {
        (void)daemon->loop.submitBlocking([daemon]() { (void)daemon->updateBlocker->check(); });
    };
    check();
    (void)d.loop.scheduleEvery(std::chrono::minutes(10), check);
    (void)d.loop.scheduleEvery(std::chrono::seconds(30), [daemon]() {
        (void)daemon->loop.submitBlocking([daemon]() { daemon->updateBlocker->guard(); });
    });
}

// Builds and starts everything the --listen daemon runs, before the loop runs.
void startModules(Daemon &d, bool mqttEnabled, bool stateEnabled) {
    d.devtoolsFirewall.reset(new DevtoolsFirewall(d.children, d.systemRoot, d.procRoot,
                                                  &d.logger));
    d.adBlockManager.reset(new AdBlockManager(d.loop, d.luna, dataDirectory(), d.systemRoot,
                                              &d.logger));
    std::string adBlockError;
    if (!d.adBlockManager->start(&adBlockError))
        throw std::runtime_error("could not restore the ad-block hosts table" +
                                 (adBlockError.empty() ? std::string() : ": " + adBlockError));
    if (moduleEnabled("CLEANTV_NTP")) {
        d.ntpClient.reset(new NtpClient(d.loop, d.luna, &d.logger));
        (void)d.ntpClient->start(d.config);
    }
    d.stateSubscriptions.reset(new StateSubscriptions(
        d.loop, d.luna, cleantv::state::MappingOptions(), &d.logger));
    if (mqttEnabled)
        setUpMqtt(d);
    d.remoteBattery.reset(new RemoteBattery(d.loop, d.luna, dataDirectory(), d.systemRoot,
                                            &d.logger));
    watchStateChanges(d);
    createFrontDoor(d);

    std::string serverError;
    HttpServerOptions httpOptions;
    httpOptions.port = static_cast<unsigned short>(d.loaded.config.port);
    httpOptions.workerCount = 32;
    Daemon *daemon = &d;
    if (!d.httpServer.start(
            httpOptions, [daemon](HttpExchange &exchange) { daemon->frontDoor->handle(exchange); },
            serverError))
        throw std::runtime_error("could not start HTTP front door: " + serverError);

    // Settings LG's own start-up switches back on are written off again.
    (void)d.loop.submitBlocking([daemon]() { daemon->frontDoor->runStartupTasks(); });
    if (moduleEnabled("CLEANTV_SERVICES"))
        startServicesKeeper(d);
    // Developer Mode opens WebAppMgr's DevTools on port 9998 to the whole
    // network; the rule that closes it is lost at every reboot.
    const bool debuggerAllowed = d.config["allowNetworkDebugger"].isBoolean() &&
                                 d.config["allowNetworkDebugger"].boolean();
    (void)d.loop.submitBlocking([daemon, debuggerAllowed]() {
        (void)daemon->devtoolsFirewall->setNetworkAllowed(debuggerAllowed);
    });
    if (moduleEnabled("CLEANTV_UPDATE_BLOCK"))
        startUpdateBlocker(d);
    if (stateEnabled && !d.loop.post([daemon]() { startStateAndMqtt(*daemon); }))
        throw std::runtime_error("could not schedule native state subscriptions");
}

// Called every 250 ms once a shutdown is asked for: stops taking MQTT commands,
// and once the one running has finished, what holds Luna children, then the loop.
void shutdownStep(Daemon &d) {
    if (!d.shutdownStarted) {
        d.shutdownStarted = true;
        if (d.remoteButtonsReader)
            d.remoteButtonsReader->stop();
        if (d.mqttClient)
            d.mqttClient->stop();
        if (d.mqttCommandDispatcher)
            d.mqttCommandDispatcher->stop();
    }
    // A command can be waiting for a Luna completion on this loop.
    if (d.mqttCommandDispatcher && !d.mqttCommandDispatcher->idle())
        return;
    // Luna children are cancelled on the loop thread; its worker pool drains
    // them as the loop stops.
    if (d.remoteBattery)
        d.remoteBattery->stop();
    if (d.adBlockManager)
        d.adBlockManager->stop();
    if (d.mqttPublisher)
        d.mqttPublisher->stop();
    if (d.mqttTelemetryPublisher)
        d.mqttTelemetryPublisher->stop();
    if (d.stateSubscriptions)
        d.stateSubscriptions->stop();
    d.loop.stop();
}

// After the loop has stopped: the threads that run outside it.
void stopThreads(Daemon &d) {
    if (d.mqttCommandDispatcher)
        d.mqttCommandDispatcher->join();
    if (d.remoteButtonsReader)
        d.remoteButtonsReader->stop();
    if (d.mqttClient)
        d.mqttClient->stop();
    if (d.mqttPublisher)
        d.mqttPublisher->stop();
    if (d.mqttTelemetryPublisher)
        d.mqttTelemetryPublisher->stop();
    if (d.ntpClient)
        d.ntpClient->stop();
    d.httpServer.stop();
}
} // namespace

int main(int argc, char **argv) {
    using namespace cleantv;
    using namespace cleantv::daemon;
    const auto processStartedAt = std::chrono::steady_clock::now();
    // Milliseconds since main() began, for the start-up milestones in the log.
    auto sinceStart = [processStartedAt]() {
        return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now() - processStartedAt)
                                  .count()) +
               " ms";
    };

    try {
        ConfigLoadOptions configOptions;
        std::string heartbeatPath = "/var/run/cleantv.beat";
        std::string assetsRoot = "/var/lib/cleantv/assets";
        std::string procRoot = "/proc";
        std::string systemRoot = "/";
        size_t workerCount = 8;
        bool listen = false;
        bool restoreAdBlock = false;
        for (int index = 1; index < argc; ++index) {
            const std::string argument = argv[index];
            if (argument == "--help" || argument == "-h") {
                usage(std::cout);
                return 0;
            }
            if ((argument == "--config" || argument == "--heartbeat" || argument == "--workers" ||
                 argument == "--assets-root" ||
                 argument == "--proc-root" || argument == "--system-root") &&
                index + 1 >= argc)
                throw std::runtime_error(argument + " requires a value");
            if (argument == "--config")
                configOptions.overridePath = argv[++index];
            else if (argument == "--heartbeat")
                heartbeatPath = argv[++index];
            else if (argument == "--workers")
                workerCount = parseWorkers(argv[++index]);
            else if (argument == "--assets-root")
                assetsRoot = argv[++index];
            else if (argument == "--proc-root")
                procRoot = argv[++index];
            else if (argument == "--system-root")
                systemRoot = argv[++index];
            else if (argument == "--listen")
                listen = true;
            else if (argument == "--restore-adblock")
                restoreAdBlock = true;
            else
                throw std::runtime_error("unknown argument: " + argument);
        }

        if (restoreAdBlock) {
            if (listen)
                throw std::runtime_error(
                    "--restore-adblock cannot be combined with another operation");
            service::AdBlockStore adBlock(dataDirectory(), systemRoot);
            std::string error;
            if (!adBlock.restoreAtBoot(true, &error))
                throw std::runtime_error("could not restore ad-block hosts table" +
                                         (error.empty() ? std::string() : ": " + error));
            return 0;
        }
        const ConfigLoadResult loaded = ConfigLoader::load(configOptions);
        const char *supervisedValue = std::getenv("CLEANTV_SUPERVISED");
        const bool supervised = supervisedValue && std::string(supervisedValue) == "1";
        const pid_t supervisorPid = getppid();
        LoggerOptions loggerOptions;
        loggerOptions.configLevel = configuredLogLevel(loaded.config.document);
        Logger logger(std::move(loggerOptions));
        for (const std::string &warning : loaded.warnings)
            logger.warning(warning);

        const bool stateEnabled = moduleEnabled("CLEANTV_STATE");
        const bool mqttRequested = moduleEnabled("CLEANTV_MQTT");
        // MQTT publishes the live state, so it needs the state subscriptions.
        const bool mqttEnabled = mqttRequested && stateEnabled &&
            mqttConfigured(loaded.config.document);
        // Only MQTT switched on without a broker is worth a warning.
        if (listen && mqttRequested && stateEnabled && !mqttEnabled &&
            loaded.config.document["mqtt"]["enabled"].boolean())
            logger.warning("MQTT requires an enabled broker with a host");

        // Each live Luna subscription holds a worker for as long as it runs: eight
        // of them with the state groups on, and a one-shot call queued behind a
        // full set waits for a subscription to end, which it never does.
        const size_t stateWorkerFloor = 12;
        if (stateEnabled && workerCount < stateWorkerFloor) {
            logger.info("native state raises the blocking workers to " +
                        std::to_string(stateWorkerFloor) + " for its Luna subscriptions");
            workerCount = stateWorkerFloor;
        }

        if (!installSignalHandlers())
            throw std::runtime_error("could not install SIGTERM/SIGINT handlers");

        EventLoop loop(workerCount, 64, 256, [&logger](std::exception_ptr error) {
            try {
                if (error)
                    std::rethrow_exception(error);
            } catch (const std::exception &exception) {
                logger.error(std::string("event loop callback failed: ") + exception.what());
            } catch (...) {
                logger.error("event loop callback failed with an unknown exception");
            }
        });
        ChildProcessRunner children;
        LunaClient luna(loop, children, &logger);
        // A stand-in luna-send (the tests) keeps every call on luna-send.
        const char *lunaSend = std::getenv("CLEANTV_LUNA_SEND");
        if (moduleEnabled("CLEANTV_LUNA_BUS") && !(lunaSend && *lunaSend))
            luna.useBus(LunaBus::start(&logger));
        CommandPolicyExecutor commandPolicy(luna, &logger);
        Heartbeat heartbeat(loop, heartbeatPath);
        Daemon daemon(loop, luna, children, commandPolicy, logger, loaded);
        daemon.systemRoot = systemRoot;
        daemon.procRoot = procRoot;
        daemon.assetsRoot = assetsRoot;
        if (listen) {
            startModules(daemon, mqttEnabled, stateEnabled);
            logger.info("startup: HTTP front door listening " + sinceStart() + " after main()");
        }

        const EventLoop::TimerId signalPoll = loop.scheduleEvery(
            EventLoop::Milliseconds(250), [&daemon, supervised, supervisorPid]() {
                if (shutdownRequested || (supervised && getppid() != supervisorPid))
                    shutdownStep(daemon);
            });
        if (!signalPoll || !heartbeat.start())
            throw std::runtime_error("could not initialize daemon timers");

        logger.info(std::string("starting resident runtime; config=") + loaded.path +
                    ", port=" + std::to_string(loaded.config.port) +
                    ", workers=" + std::to_string(workerCount) +
                    (listen ? ", HTTP front door=active" : ", HTTP front door=disabled") +
                    (supervised ? ", parent supervision=active" : "") +
                    ", HTTP engine=CivetWeb/" + HttpServer::libraryVersion());
        logger.info("startup: event loop running " + sinceStart() + " after main()");
        loop.run();
        stopThreads(daemon);
        heartbeat.stop();
        if (heartbeat.failed()) {
            logger.error("heartbeat write failed; stopping daemon");
            return 1;
        }
        logger.info("resident runtime stopped");
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "cleanTV daemon: %s\n", error.what());
        return 2;
    }
}
