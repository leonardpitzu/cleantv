#include "daemon/mqtt_bridge.hpp"
#include "core/text.hpp"
#include "daemon/event_loop.hpp"
#include "daemon/ha_discovery.hpp"
#include "daemon/logger.hpp"
#include "daemon/luna.hpp"
#include "daemon/mqtt_availability.hpp"
#include "daemon/mqtt_client.hpp"
#include "daemon/mqtt_command_router.hpp"
#include "daemon/mqtt_state_publisher.hpp"
#include "daemon/mqtt_telemetry_publisher.hpp"
#include "daemon/mqtt_topics.hpp"
#include "daemon/paths.hpp"
#include "daemon/remote_buttons.hpp"
#include "daemon/tv_core.hpp"
#include "service/oled_care.hpp"
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace cleantv {
namespace daemon {

bool mqttConfigured(const Json &config) {
    const Json mqtt = config["mqtt"];
    return mqtt["enabled"].boolean() && mqtt["host"].isString() &&
           !mqtt["host"].string().empty();
}

namespace {
MqttClientOptions mqttOptions(
    const Json &document, const std::string &topicPrefix) {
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
    if (options.tls && access(caPath.c_str(), R_OK) == 0)
        options.caFile = caPath;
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
Json mqttDiscoveryCapabilities(const Json &userEntities,
                                        const Json &probes, bool remoteButtons,
                                        bool isOled) {
    Json capabilities = Json::object();
    for (const char *name : {"hasLogoLight", "hasOnTimer", "hasOffTimer"})
        if (probes[name].isBoolean())
            capabilities.set(name, probes[name]);
    capabilities.set("hasRemoteButtons", Json::flag(remoteButtons));
    capabilities.set("isOled", Json::flag(isOled));
    capabilities.set("userEntities", userEntities);
    return capabilities;
}

bool mqttIsOled(const Json &config, const std::string &systemRoot,
                const std::string &detectedModel = std::string()) {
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

} // namespace

class MqttCommandDispatcher {
  public:
    MqttCommandDispatcher(EventLoop &loop, const TvCore &core,
                          MqttTelemetryPublisher &telemetry, MqttTopics topics,
                          Logger &logger)
        : loop_(loop), core_(core), telemetry_(telemetry),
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
                    lgSettingsRows = core_.collectMqttLgSettings()["rows"];
                const MqttControlCommand command = routeMqttControlTopic(
                    message.topic, prefix, message.payload, lgSettingsRows);
                if (command.valid) {
                    const Json response = core_.executeMqttControl(command.payload);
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
    const TvCore &core_;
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
    HaDiscoveryOptions options;
    Json probedCapabilities = Json::object();
    std::string detectedModel;
    unsigned pendingInputs = 0;
    bool lgSettingsReady = false;
    bool capabilitiesReady = false;
    bool isOled = false;
    bool published = false;
    std::string publishedSignature;
    // What this connection has sent, by topic ("" for a cleared one): only a config that
    // differs goes out again. The broker retains them, so Home Assistant keeps its
    // entities while a new connection waits for the TV to be read.
    std::map<std::string, std::string> sent;
};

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


namespace {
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

} // namespace

MqttBridge::MqttBridge(EventLoop &loop, LunaClient &luna, state::Cache &cache,
                       const Json &config, const std::string &systemRoot, Logger &logger)
    : loop_(loop), luna_(luna), config_(config), systemRoot_(systemRoot), logger_(logger),
      standing_(new MqttStanding()) {
    std::string prefix = config_["mqtt"]["topicPrefix"].string();
    if (prefix.empty())
        prefix = "lgtv";
    topics_.reset(new MqttTopics(prefix));
    client_.reset(new MqttClient(mqttOptions(config_, prefix)));
    const auto publisher = [this](const std::string &topic, const std::string &payload,
                                  bool retained) { return publish(topic, payload, retained); };
    availability_.reset(new MqttAvailabilityPublisher(
        *topics_, publisher,
        [this](const std::string &payload) { return client_->setWill(payload); }));

    discovery_ = std::make_shared<MqttDiscoveryRuntime>();
    discovery_->isOled = mqttIsOled(config_, systemRoot_);
    HaDiscoveryOptions &options = discovery_->options;
    options.topicPrefix = prefix;
    options.discoveryPrefix = config_["mqtt"]["discoveryPrefix"].string();
    if (options.discoveryPrefix.empty())
        options.discoveryPrefix = "homeassistant";
    options.deviceId = config_["device"]["id"].string();
    if (options.deviceId.empty())
        options.deviceId = "lg_b8_tv";
    options.serverVersion = CLEANTV_SERVER_VERSION;
    options.applyCapabilities = true;
    options.installedApps = Json::array();
    options.inputs = Json::array();
    options.pictureModes = Json::array();
    options.device = Json::object();
    for (const char *key : {"name", "model", "manufacturer", "sw_version"}) {
        const Json value = config_["device"][key];
        if (value.isString() && !value.string().empty())
            options.device.set(key, value);
    }

    statePublisher_.reset(new MqttStatePublisher(cache, *topics_, publisher));

    // Telemetry is the whole stats read, not the live state and the system snapshot
    // alone; each read also feeds discovery.
    MqttTelemetryOptions telemetry;
    telemetry.systemRoot = systemRoot_;
    telemetry.runtimeRoot = runtimeDirectory();
    double interval = config_["mqtt"]["telemetryIntervalMs"].number(30000);
    if (!std::isfinite(interval) || interval < 1000 || interval > 3600000)
        interval = 30000;
    telemetry.intervalMs = static_cast<unsigned>(interval);
    telemetry.onPublished = [this]() { standing_->set("connected", ""); };
    telemetry.collectExtra = [this]() {
        return core_ ? core_->collectMqttLgSettings() : Json::object();
    };
    telemetry.compose = [this](const Json &system, const Json &extra) {
        return core_ ? core_->composeMqttTelemetry(system, extra) : Json();
    };
    telemetry.onCollected = [this](const Json &, const Json &extra) {
        const Json rows = extra["rows"];
        discovery_->options.lgSettings = rows.isArray() ? rows : Json::array();
        discovery_->lgSettingsReady = true;
        logger_.debug("native MQTT: read " +
                      std::to_string(discovery_->options.lgSettings.size()) +
                      " LG settings rows");
        publishDiscoveryIfReady();
    };
    telemetry.onSystemCollected = [this](const Json &system) { discoveryFromStats(system); };
    telemetry_.reset(new MqttTelemetryPublisher(loop_, cache, *topics_, publisher,
                                                std::move(telemetry), &logger_));
    setUpRemoteButtons();
}

MqttBridge::~MqttBridge() = default;

bool MqttBridge::publish(const std::string &topic, const std::string &payload, bool retained) {
    return client_->publish(topic, payload, retained);
}

// The remote's buttons go to Home Assistant as events.
void MqttBridge::setUpRemoteButtons() {
    RemoteButtonsReaderOptions options;
    if (const char *inputDirectory = std::getenv("CLEANTV_REMOTE_INPUT_DIRECTORY")) {
        options.inputDirectory = inputDirectory;
        options.sysInputDirectory.clear();
    }
    if (const char *devicesPath = std::getenv("CLEANTV_REMOTE_INPUT_DEVICES"))
        options.inputDevicesPath = devicesPath;
    if (const char *logPath = std::getenv("CLEANTV_REMOTE_INPUT_LOG"))
        options.inputLogPath = logPath;
    remoteButtons_.reset(new RemoteButtonsReader(
        [this](const RemoteButtonEvent &event) {
            if (event.type != RemoteButtonEventType::Button || !event.pressed)
                return;
            const Json payload = Json::object({{"event_type", Json::text(event.button)},
                                               {"button", Json::text(event.button)}});
            (void)client_->publish(topics_->eventsButton(), payload.dump(), false);
        },
        std::move(options)));
}

void MqttBridge::attachCore(TvCore &core) {
    core_ = &core;
    MqttStanding *standing = standing_.get();
    core.setMqttStatusProvider([standing]() { return standing->report(); });
    dispatcher_.reset(new MqttCommandDispatcher(loop_, core, *telemetry_, *topics_, logger_));
    if (!client_->subscribe(topics_->commandPrefix() + "#", 0))
        logger_.warning("native MQTT: could not subscribe to command topics");
}

void MqttBridge::start(std::function<void()> inputsRead) {
    inputsRead_ = std::move(inputsRead);
    readDiscoveryInputs();
    connect();
}

void MqttBridge::setSystemOn(bool on) {
    availability_->setSystemOn(on);
}

// One of the reads discovery waits for. The state groups start once all have
// answered, so their subscriptions do not hold the workers the reads need.
void MqttBridge::discoveryInputRead(const std::string &label) {
    MqttDiscoveryRuntime &runtime = *discovery_;
    if (runtime.pendingInputs > 0)
        --runtime.pendingInputs;
    logger_.debug("native MQTT: read " + label);
    if (runtime.pendingInputs == 0 && inputsRead_)
        inputsRead_();
    publishDiscoveryIfReady();
}

void MqttBridge::readDiscoveryInputs() {
    std::vector<DiscoveryRead> reads = discoveryReads(discovery_.get());
    discovery_->pendingInputs = static_cast<unsigned>(reads.size());

    for (const DiscoveryRead &read : reads) {
        const std::function<void(const Json &)> apply = read.apply;
        const std::string what = read.what;
        if (luna_.call(read.uri, read.payload, [this, apply, what](const LunaReply &reply) {
                apply(reply.response);
                discoveryInputRead(what);
            }))
            continue;
        logger_.warning("native MQTT: " + what + " read was not queued");
        if (read.unavailable)
            read.unavailable();
        discoveryInputRead(what + " unavailable");
    }
}

// After each stats read: what it found goes into discovery.
void MqttBridge::discoveryFromStats(const Json &system) {
    MqttDiscoveryRuntime &runtime = *discovery_;
    runtime.isOled = mqttIsOled(config_, systemRoot_, runtime.detectedModel);
    // The network address goes into the device's own record, where Home Assistant
    // shows it and its Wake-on-LAN integration can take it from: the one way to
    // reach the TV once it is asleep.
    const Json mac = system["net"]["mac"];
    if (mac.isString() && !mac.string().empty() && !runtime.options.device.has("connections"))
        runtime.options.device.set(
            "connections", Json::array({Json::array({Json::text("mac"), mac})}));
    const Json inputs = core_ ? core_->mqttDiscoveryInputs() : Json();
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
        if (inputs["bluetoothDevices"].isArray())
            runtime.options.bluetoothDevices = inputs["bluetoothDevices"];
        // The Input select follows apps installed and devices plugged in.
        if (inputs["apps"].size() > 0)
            runtime.options.installedApps = inputs["apps"];
        if (inputs["inputs"].size() > 0)
            runtime.options.inputs = inputs["inputs"];
    }
    runtime.options.capabilities = mqttDiscoveryCapabilities(
        config_["mqtt"]["entities"], runtime.probedCapabilities,
        RemoteButtonsReader::isSupported(), runtime.isOled);
    runtime.capabilitiesReady = true;
    publishDiscoveryIfReady();
}

void MqttBridge::publishDiscoveryIfReady() {
    MqttDiscoveryRuntime &runtime = *discovery_;
    if (!client_->connected())
        return;
    if (runtime.pendingInputs != 0 || !runtime.lgSettingsReady || !runtime.capabilitiesReady) {
        logger_.debug("native MQTT: waiting for " + std::to_string(runtime.pendingInputs) +
                      " discovery input reads and LG settings " +
                      (runtime.lgSettingsReady ? "ready" : "pending") + " and capabilities " +
                      (runtime.capabilitiesReady ? "ready" : "pending"));
        return;
    }
    Json signature = Json::object();
    signature.set("topicPrefix", Json::text(runtime.options.topicPrefix));
    signature.set("discoveryPrefix", Json::text(runtime.options.discoveryPrefix));
    signature.set("deviceId", Json::text(runtime.options.deviceId));
    signature.set("device", runtime.options.device);
    signature.set("capabilities", runtime.options.capabilities);
    signature.set("installedApps", runtime.options.installedApps);
    signature.set("inputs", runtime.options.inputs);
    signature.set("pictureModes", runtime.options.pictureModes);
    signature.set("soundOutputs", runtime.options.soundOutputs);
    signature.set("bluetoothDevices", runtime.options.bluetoothDevices);
    signature.set("lgSettings", runtime.options.lgSettings);
    const std::string signatureText = signature.dump(false);
    if (runtime.published && runtime.publishedSignature == signatureText)
        return;
    const HaDiscoveryBatch batch = buildHaDiscoveryBatch(runtime.options);
    std::vector<std::pair<std::string, std::string>> messages;
    for (const std::string &topic : batch.clear)
        messages.emplace_back(topic, std::string());
    for (const HaDiscoveryMessage &message : batch.publish)
        messages.emplace_back(message.topic, message.payload);
    size_t queued = 0;
    bool accepted = true;
    for (const auto &message : messages) {
        const auto found = runtime.sent.find(message.first);
        if (found != runtime.sent.end() && found->second == message.second)
            continue;
        if (!client_->publish(message.first, message.second, true)) {
            accepted = false;
            break;
        }
        runtime.sent[message.first] = message.second;
        ++queued;
    }
    runtime.published = true;
    runtime.publishedSignature = signatureText;
    if (accepted)
        logger_.info("native MQTT: queued " + std::to_string(queued) + " of " +
                     std::to_string(messages.size()) +
                     " Home Assistant configs (the rest unchanged)");
    else
        logger_.warning("native MQTT: discovery batch was only partly queued");
}

void MqttBridge::onConnected() {
    standing_->errorActive.store(false, std::memory_order_release);
    standing_->errorLogged.store(false, std::memory_order_release);
    const bool queued = loop_.post([this]() {
        discovery_->published = false;
        discovery_->sent.clear();
        availability_->onConnected();
        standing_->set("connected", "");
        statePublisher_->publishSnapshot();
        telemetry_->setConnected(true);
        publishDiscoveryIfReady();
    });
    if (!queued)
        logger_.warning("native MQTT: could not queue connect snapshot");
}

void MqttBridge::connect() {
    if (!statePublisher_->start()) {
        logger_.warning("native MQTT: state publisher could not start");
        return;
    }
    if (!telemetry_->start())
        logger_.warning("native MQTT: telemetry publisher could not start");
    client_->setHandlers(
        [this](const MqttMessage &message) {
            const std::string prefix = topics_->commandPrefix();
            if (dispatcher_ && message.topic.compare(0, prefix.size(), prefix) == 0 &&
                !dispatcher_->enqueue(message))
                logger_.warning("native MQTT: command queue is full or the message is invalid");
        },
        [this]() { onConnected(); },
        [this]() {
            telemetry_->setConnected(false);
            if (!standing_->errorActive.load(std::memory_order_acquire))
                standing_->set("connecting", "connection dropped, retrying");
        },
        [this](const std::string &error) {
            standing_->errorActive.store(true, std::memory_order_release);
            standing_->set("error", error);
            if (!standing_->errorLogged.exchange(true, std::memory_order_acq_rel))
                logger_.warning("native MQTT: " + error);
        });
    standing_->set("connecting", "");
    if (!client_->start()) {
        standing_->errorActive.store(true, std::memory_order_release);
        standing_->set("error", "client could not start");
        logger_.warning("native MQTT: client could not start");
    } else if (!remoteButtons_->start()) {
        logger_.warning("native MQTT: remote button reader unavailable");
    }
}

void MqttBridge::stopTakingCommands() {
    remoteButtons_->stop();
    client_->stop();
    if (dispatcher_)
        dispatcher_->stop();
}

// A command can be waiting for a Luna completion on the loop.
bool MqttBridge::idle() const {
    return !dispatcher_ || dispatcher_->idle();
}

void MqttBridge::stopPublishing() {
    statePublisher_->stop();
    telemetry_->stop();
}

void MqttBridge::stop() {
    if (dispatcher_)
        dispatcher_->join();
    remoteButtons_->stop();
    client_->stop();
    stopPublishing();
}

} // namespace daemon
} // namespace cleantv
