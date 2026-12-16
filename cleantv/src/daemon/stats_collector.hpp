#pragma once

#include "core/json.hpp"
#include <functional>
#include <map>
#include <mutex>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace cleantv {
namespace daemon {

// Everything the collector reads or asks for. Nothing here is the collector's
// own: the daemon passes its modules in, and a test passes scripted ones.
struct StatsDeps {
    // One Luna call; true when the bus answered (the reply may still say
    // returnValue false).
    std::function<bool(const std::string &uri, const Json &payload, Json &reply)> luna;
    // Whether a live subscription group is connected and delivering.
    std::function<bool(const std::string &group)> liveGroup;
    // The last answer a live subscription to uri delivered, or an invalid Json when none is
    // live: the collector then asks the TV itself.
    std::function<Json(const std::string &uri)> liveReply;
    // config.json as it is now.
    std::function<Json()> config;
    std::string systemRoot = "/";
    // The HDMI receiver behind each input: {"1": 3, "2": 2, ...}.
    std::function<Json()> hdmiReceiverMap;
    // The player state from the live subscription, when it delivers; invalid
    // Json when it does not (the collector then asks the TV).
    std::function<Json()> liveMedia;
    std::function<Json()> adBlock; // {enabled}
    // Whether the panel is OLED, settled once known (false while undecided).
    std::function<bool()> isOled;
    // The OLED panel's wear figures; only asked on an OLED.
    std::function<Json(const Json &pictureSettings, const Json &powerState)> oledStats;
    std::function<void()> noteMediaSeen;
    std::function<bool()> hasMediaState;
    std::function<long long()> nowMs;
    std::function<std::string(long long ms)> isoTime;
};

// The TV's readings behind the MQTT telemetry and discovery, from the system
// snapshot and the TV's services.
class StatsCollector {
  public:
    explicit StatsCollector(StatsDeps deps);

    // One collection from the supplied system snapshot. Blocking; a collection
    // within 1.5 s of the last returns it.
    Json collect(const Json &system);
    // A live event or a control write: the next collection reads afresh.
    void expire();
    // A write that changes more than one read: the reads it bears on are dropped.
    void clearCache();
    // Drops the cached Luna reads whose key holds any of the given strings.
    void forget(const std::vector<std::string> &substrings);
    // An app was installed or removed, or another came to the front: the next collection
    // reads the app list again.
    void forgetInstalledApps();
    // The TV refused a volume or mute change on the route it is on.
    void noteVolumeRefused();

    // The TV's id and name as the settings page shows them: detected once a
    // collection has run, from config.json before that.
    // Detects it on the first ask when no collection has, unless one is running.
    Json deviceIdentity();
    // What Home Assistant's discovery takes from the stats read, as of the last
    // collection: {device:{name,model,sw_version}, pictureModes, soundOutputs}
    // (output ids), or an invalid Json before one has run. Copies.
    Json discoveryInputs() const;

  private:
    struct Cached {
        long long at = 0;
        Json reply;
    };
    struct Pending {
        bool expire = false;
        bool clear = false;
        bool forgetAll = false;
        bool volumeRefused = false;
        bool apps = false;
        std::vector<std::string> forget;
    };
    void applyPending();
    bool cached(const std::string &uri, const Json &payload, long long ttlMs, Json &reply);
    bool liveOrCached(const std::string &uri, long long ttlMs, Json &reply);
    long long liveTtl(const std::string &group, long long pollMs, long long liveMs);
    bool media(Json &out);
    void detectDevice();
    void detectHardware();
    Json remoteInfo(const Json &system);
    void refreshInputNames();
    void readInstalledApps();
    void readPictureModes();
    void readSoundOutputs(const std::string &current);
    bool probeLightSensor(Json &out);
    // The parts of collect(), in the order their keys appear in the stats.
    Json readPowerState();
    void readBluetoothAudio();
    Json systemFacts(const Json &system);
    void addTimers(Json &out);
    void addOwnerSettings(Json &out);
    void addSound(Json &out);
    void addMedia(Json &out);
    Json addForeground(Json &out, const Json &powerState, bool screenSaver,
                       const Json &receiverMap, const Json &facts);
    Json addPicture(Json &out, const Json &app, const Json &powerState);
    void shareDiscoveryInputs();

    StatsDeps deps_;
    // mutex_ is held for a whole collection; pendingMutex_ only ever briefly.
    std::mutex mutex_;
    std::mutex pendingMutex_;
    Pending pending_;
    std::map<std::string, Cached> cache_;
    Json lastStats_;
    // The last reading taken while the TV was on, which stands in while it is off.
    Json lastAwake_;
    Json lastAwakePicture_;
    long long lastStatsAt_ = 0;
    mutable std::mutex deviceMutex_;
    Json deviceShared_;
    Json discoveryShared_;
    long long bootEpoch_ = 0;
    Json inputNames_ = Json::object();
    Json inputAliases_ = Json::object();
    long long lastInputScan_ = 0;
    // The same reads as Home Assistant's Input select takes them.
    Json sourceApps_ = Json::array();
    Json sourcePorts_ = Json::array();
    Json appTitles_ = Json::object();
    long long lastAppsScan_ = 0;
    Json lastPictureModes_ = Json::array();
    Json lastRemoteFacts_;
    Json lastSoundInput_;
    Json lastSoundOutputs_ = Json::array();
    bool btAudioKnown_ = false;
    bool btAudio_ = false;
    Json pairedBluetoothAudio_;
    int masterVolumeSupported_ = -1;
    int soundFormatSupported_ = -1;
    std::string lastSoundRoute_;
    bool haveVolumeRefusedRoute_ = false;
    std::string volumeRefusedRoute_;
    bool hasLightSensor_ = false;
    int lightSensorFailures_ = 0;
    long long lastLightSensorProbe_ = 0;
    bool alwaysReadyScreenOn_ = false;
    Json powerTimersSeen_;
    bool deviceDetected_ = false;
    Json device_ = Json::object();
    Json hardware_ = Json::object();
};
} // namespace daemon
} // namespace cleantv
