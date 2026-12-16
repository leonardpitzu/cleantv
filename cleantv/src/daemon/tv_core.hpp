#pragma once

#include "daemon/config.hpp"
#include "core/clock.hpp"
#include "daemon/command_policy.hpp"
#include "core/json.hpp"
#include "service/cpu_windows.hpp"
#include "service/lg_settings.hpp"
#include "service/network_rates.hpp"
#include <atomic>
#include <chrono>
#include <functional>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace cleantv {
namespace service {
struct BackgroundServiceInfo;
}
namespace daemon {
class LunaClient;
class LunaSubscription;
class EventLoop;
class ChildProcessRunner;
class AdBlockManager;
class Logger;
class StateSubscriptions;
class UpdateBlocker;
class StatsCollector;
class ControlActions;
struct LunaReply;

// An answer with the HTTP status the TV app's route gives it.
struct CoreAnswer {
    int status;
    Json body;
    static CoreAnswer error(int status, const std::string &message) {
        return {status, Json::object({{"ok", Json::flag(false)}, {"error", Json::text(message)}})};
    }
};

// What the server does for the TV app and for MQTT alike: the reads, the
// controls, the settings and the caches in front of LG's services. The HTTP
// front door and the MQTT bridge are adapters over it.
class TvCore {
  public:
    TvCore(ServerConfig config, std::string version, std::string dataRoot,
           std::string configPath, LunaClient &luna, ChildProcessRunner &children,
           std::string procRoot = "/proc", std::string systemRoot = "/",
           Logger *logger = nullptr, CommandPolicyExecutor *commandPolicy = nullptr,
           StateSubscriptions *stateSubscriptions = nullptr,
           AdBlockManager *adBlockManager = nullptr, EventLoop *eventLoop = nullptr);
    ~TvCore();

    Json capabilities() const;
    Json privacyReport() const;
    Json backgroundServicesReport() const;
    CoreAnswer setBackgroundService(const Json &payload) const;
    bool updateBlockAvailable() const;
    Json updateBlockReport() const;
    // {"blocked": true|false} switches the block; {"check": true} runs the full check now.
    CoreAnswer setUpdateBlock(const Json &payload) const;
    Json settingsReport() const;
    // Writes config.json and restarts the server to apply it.
    CoreAnswer saveSettings(const Json &input) const;
    bool adBlockCustomAvailable() const;
    CoreAnswer setAdBlockCustom(const Json &payload) const;
    // One control command, from the TV app or MQTT: {ok, error?, ...}.
    Json runControl(const Json &payload) const;
    // A write the TV accepted: the next stats read is made afresh.
    void invalidateStatsAfterWrite() const;
    // A live state event: the next stats read is made afresh, and the cached
    // reads the event's group makes stale are dropped.
    void expireStats(const std::string &group) const;
    // The retained telemetry payload for Home Assistant from one system read
    // and LG's settings rows.
    // Blocking: run on a worker. Invalid when the read failed.
    Json composeMqttTelemetry(const Json &system, const Json &extra) const;
    // The device record, picture modes and sound outputs of the last stats read, for
    // Home Assistant's discovery; invalid before a read has run.
    Json mqttDiscoveryInputs() const;
    // The firmware update block, which /api/updates reads and switches.
    void setUpdateBlocker(UpdateBlocker *blocker) { updateBlocker_ = blocker; }
    void runStartupTasks() const;
    // LG's own start-up writes the log upload settings on again (a C5 on webOS
    // 11.2 has debug log upload back on after every start), so an off chosen on
    // the Privacy tab is recorded in lgsettings-held.json and written again: 60 s
    // after the daemon starts, hourly, and at each switch-on, when a read finds it on.
    void rememberHeldSetting(const service::LgSettingWrite &write) const;
    void reapplyHeldSettings() const;
    void scheduleHeldSettings() const;
    // Where the MQTT bridge stands, when the daemon owns it: {state, detail}.
    // Without it the bridge stands as disabled.
    void setMqttStatusProvider(std::function<Json()> provider) { mqttStatus_ = std::move(provider); }
    // LG's settings rows the MQTT telemetry carries.
    Json collectMqttLgSettings() const;
    // An MQTT command: runControl, then the stats are read afresh.
    Json executeMqttControl(const Json &payload) const;
    // Bluetooth reconnect. LG makes one A2DP connect attempt at switch-on and
    // plays through the TV's speaker when a speaker is still waking, so the
    // paired speaker or headphones chosen here (bluetooth-reconnect.json) are
    // connected and the output put on them, every 10 s for a minute: after a
    // switch-on or a boot, when they are chosen, and when the output leaves
    // Bluetooth in the 2 minutes after a switch-on.
    // {ok, reconnect: address or "off", devices: [{address, name, connected}]}.
    Json bluetoothReport() const;
    // {address, name}, invalid when none is chosen.
    Json bluetoothChoice() const;
    void bluetoothSwitchedOn() const;
    void soundOutputChanged(const std::string &display) const;

  private:
    friend class ControlActions;
    Json withStatsWindows(const Json &system) const;
    // The TV readings behind the MQTT telemetry.
    StatsCollector *statsCollector() const;
    // The MQTT bridge's standing for /api/settings.
    Json mqttStatusReport() const;
    // The release version with the matching git build commit deploy.sh wrote.
    std::string displayVersion() const;
    // Restarts the server through cleantvctl after delayMs, as a settings save
    // needs; false (with the reason) while a package is installing or when
    // cleantvctl is missing.
    bool restartServer(unsigned delayMs, std::string &error) const;
    Json privacyAllOff() const;
    Json rebootTv() const;
    // config.json as it is now. config_ is read once at start, so settings
    // written since (by this daemon or by hand) show only through this.
    Json currentConfigDocument() const;
    void invalidatePrivacyCache() const;
    Json collectLgSettingsData(const std::vector<std::string> &sections) const;
    void invalidateLgSettingsCache() const;
    CommandPolicyContext controlPolicy() const;
    // A Luna command through the command policy; true when it answered returnValue true.
    bool sendCommand(const CommandPolicySpec &command, LunaReply &reply) const;
    bool readSystemSettings(const std::string &category, const std::vector<std::string> &keys,
                            LunaReply &reply) const;
    bool writeSystemSettings(const std::string &action, const std::string &category,
                             const Json &settings, LunaReply &reply) const;
    Json applyConsentChange(const std::string &key, bool enabled) const;
    Json hdmiReceiverMap() const;
    bool setBluetoothChoice(const Json &choice, std::string &error) const;
    void keepBluetoothConnected(const std::string &why, std::chrono::milliseconds delay) const;
    void bluetoothAttempt() const;
    bool reconnectBluetoothOnce(const std::string &address) const;

    ServerConfig config_;
    std::string version_;
    std::string dataRoot_;
    std::string configPath_;
    std::string lastAppPath_;
    mutable std::mutex lastAppMutex_;
    mutable bool mqttLastAppLoaded_ = false;
    mutable std::string mqttLastApp_;
    mutable std::string mqttLastAppId_;
    LunaClient &luna_;
    ChildProcessRunner &children_;
    Logger *logger_;
    CommandPolicyExecutor *commandPolicy_;
    StateSubscriptions *stateSubscriptions_;
    AdBlockManager *adBlockManager_;
    UpdateBlocker *updateBlocker_ = nullptr;
    EventLoop *eventLoop_;
    mutable std::unique_ptr<StatsCollector> statsCollector_;
    // Counts the writes invalidateStatsAfterWrite saw, so the OLED readings kept beside the
    // collector know to read again.
    mutable std::atomic<unsigned long long> statsWrites_{0};
    mutable std::once_flag statsCollectorOnce_;
    mutable std::mutex liveConfigMutex_;
    mutable Json liveConfig_;
    mutable std::string liveConfigStamp_;
    std::function<Json()> mqttStatus_;
    long long startedAtMs_ = wallMilliseconds();
    std::string procRoot_;
    std::string systemRoot_;
    mutable service::SystemCpuWindows statsCpuWindows_;
    mutable service::SystemNetworkRates statsNetworkRates_;
    mutable std::mutex hdmiReceiverMutex_;
    mutable std::condition_variable hdmiReceiverCondition_;
    mutable bool hdmiReceiverLoading_ = false;
    mutable bool hdmiReceiverLoaded_ = false;
    mutable Json hdmiReceiverMap_;
    mutable std::mutex volumeControlMutex_;
    mutable std::mutex muteControlMutex_;
    mutable std::mutex remoteInputControlMutex_;
    mutable std::mutex notificationControlMutex_;
    mutable bool mediaAcbAbsent_ = false;
    mutable std::mutex screenOffControlMutex_;
    mutable std::mutex screenOnControlMutex_;
    mutable std::mutex powerControlMutex_;
    mutable std::mutex systemSettingsControlMutex_;
    mutable std::mutex oledControlMutex_;
    mutable std::mutex privacyCacheMutex_;
    mutable Json privacyCache_;
    mutable bool privacyCacheValid_ = false;
    mutable std::chrono::steady_clock::time_point privacyCachedAt_{};
    // Bumped by each invalidation, so a read that began before a write does
    // not cache its older answer after it.
    mutable unsigned long long privacyGeneration_ = 0;
    mutable std::mutex lgSettingsCacheMutex_;
    mutable Json lgSettingsCacheSettings_;
    mutable Json lgSettingsCacheDescriptions_;
    mutable Json lgSettingsCacheDescriptionCoverage_;
    mutable Json lgSettingsCacheDimensions_;
    mutable std::map<std::string, std::chrono::steady_clock::time_point>
        lgSettingsCategoryCachedAt_;
    mutable std::mutex applicationControlMutex_;
    mutable std::mutex heldSettingsMutex_;
    mutable std::mutex bluetoothMutex_;
    mutable bool bluetoothChoiceLoaded_ = false;
    mutable Json bluetoothChoice_;
    mutable bool bluetoothRunning_ = false;
    mutable int bluetoothAttempts_ = 0;
    mutable std::chrono::steady_clock::time_point switchedOnAt_{};
};
} // namespace daemon
} // namespace cleantv
