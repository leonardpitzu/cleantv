#pragma once

#include "daemon/config.hpp"
#include "daemon/command_policy.hpp"
#include "daemon/http_auth.hpp"
#include "daemon/hostname_cache.hpp"
#include "daemon/http_proxy.hpp"
#include "daemon/http_static_assets.hpp"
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
class HistoryRecorder;
class PiccapStatus;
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
class DevtoolsFirewall;
class UpdateBlocker;
class StatsCollector;




class HttpFrontDoor {
  public:
    HttpFrontDoor(ServerConfig config, std::string version, std::string dataRoot,
                  std::string configPath, HttpProxy proxy, LunaClient &luna,
                  ChildProcessRunner &children, std::string assetsRoot,
                  std::string procRoot = "/proc", std::string systemRoot = "/",
                  unsigned cpuWindowMs = 5000, Logger *logger = nullptr,
                  service::HistoryRecorder *historyRecorder = nullptr,
                  CommandPolicyExecutor *commandPolicy = nullptr,
                  StateSubscriptions *stateSubscriptions = nullptr,
                  AdBlockManager *adBlockManager = nullptr,
                  DevtoolsFirewall *devtoolsFirewall = nullptr, EventLoop *eventLoop = nullptr);
    ~HttpFrontDoor();
    void handle(HttpExchange &exchange) const;
    // A live state event: the next stats read is made afresh, and the cached
    // reads the event's group makes stale are dropped.
    void expireStats(const std::string &group) const;
    // An app was installed or removed outside an HTTP request: the next stats read lists the
    // apps again.
    void noteInstalledAppsChanged() const;
    // What Node's private routes answer, for a start with no Node (see NodeFreeHooks).
    bool nodeFreeRestart(bool checkOnly, int &status, std::string &body, std::string &error) const;
    bool nodeFreeHistoryOverlay(int64_t fromMs, int64_t toMs, const Json &ids, Json &overlay,
                                std::string &error) const;
    // The retained telemetry payload for Home Assistant from one system read
    // and LG's settings rows (legacy lib/mqtt-state.js publishPayload).
    // Blocking: run on a worker. Invalid when the read failed.
    Json composeMqttTelemetry(const Json &system, const Json &extra) const;
    // The device record, picture modes and sound outputs of the last stats read, for
    // Home Assistant's discovery; invalid before a read has run.
    Json mqttDiscoveryInputs() const;
    // The firmware update block: blockTvUpdates switches it, and /api/updates reads it.
    void setUpdateBlocker(UpdateBlocker *blocker) { updateBlocker_ = blocker; }
    // Binds (or removes) the stub over a switched-off background service's
    // programs, and its jail's copy where it has one.
    bool setServiceStubs(const service::BackgroundServiceInfo &info, const std::string &id,
                         bool stubbed, std::string &error) const;
    // What the server did once at start that the daemon now owns: restage the
    // active screen saver from the current assets, adopt a saver an earlier
    // run launched, and read the Home tile titles. Blocks; run on a worker.
    void runStartupTasks() const;
    // LG's own start-up writes the log upload settings on again (a C5 on webOS
    // 11.2 has debug log upload back on after every start), so an off chosen on
    // the Privacy tab is recorded in lgsettings-held.json and written again: 60 s
    // after the daemon starts, hourly, and at each switch-on, when a read finds it on.
    void rememberHeldSetting(const service::LgSettingWrite &write) const;
    void reapplyHeldSettings() const;
    void scheduleHeldSettings() const;
    // Live NTP and syslog status for /api/update. The forwarders belong to the
    // daemon's main scope, so it hands the front door their accessors.
    void setStatusProviders(std::function<Json()> ntp, std::function<Json()> syslog);
    // Whether GitHub has a newer release: the Server tab's Check button, and
    // the opt-in daily check (checkReleaseIfDue, run hourly).
    // Where the MQTT bridge stands, when the daemon owns it: {state, detail,
    // sinceMs, lastPublishMs, latencyMs}. Without it /api/settings asks Node.
    void setMqttStatusProvider(std::function<Json()> provider) { mqttStatus_ = std::move(provider); }
    // Clears the retained topics the MQTT client published and disconnects it;
    // returns how many it cleared. Called on uninstall, from Node.
    void setMqttForget(std::function<size_t()> forget) { mqttForget_ = std::move(forget); }
    // Switching and triggering the screen saver; null until the managers it
    // needs are present.
    Json collectMqttLgSettings() const;
    Json executeMqttControl(const Json &payload) const;

  private:
    void handleHdmiSeen(HttpExchange &exchange) const;
    void handleLastApp(HttpExchange &exchange) const;
    void handleMqttForget(HttpExchange &exchange) const;
    void handleInstalledApps(HttpExchange &exchange) const;
    std::string collectCpuMetrics() const;
    Json withStatsWindows(const Json &system, const std::string &reader) const;
    void sendLogs(HttpExchange &exchange) const;
    void sendHdmiInputs(HttpExchange &exchange) const;
    Json serverStatus() const;
    // /api/stats built here rather than by Node; null until the managers it
    // needs are present.
    StatsCollector *statsCollector() const;
    // What the main Home profile is called until the owner renames it: the TV's own series.
    std::string mainProfileName() const;
    void dispatch(HttpExchange &exchange) const;
    service::PiccapStatus *piccapStatus() const;
    // The cached reverse-DNS name of an address; a stale one is looked up behind
    // the answer, so a caller never waits on DNS.
    std::string localHostname(const std::string &address) const;
    // The TV's model: config.json's device.model, else what the TV reports (kept
    // once it has answered), as the server filled it in at start.
    std::string tvModelName() const;
    // What /api/settings and the backup export need beyond the config file: the
    // MQTT bridge's standing, the Home Assistant catalogue, the Home layout and
    // the display version. False only if the standing is Node's and Node is down.
    bool collectSettingsContext(Json &context, std::string &error, bool withStatus = true) const;
    // The fields of GET /api/apps that are not the app list itself: tile hiding,
    // services, preloading, Quick Access and the Home screen's parts and tiles.
    // The release version with the matching git build commit deploy.sh wrote.
    std::string displayVersion() const;
    // Restarts the server through cleantvctl after delayMs, as the port change
    // and setup need; false (with the reason) while a package is installing or
    // when cleantvctl is missing.
    bool restartServer(unsigned delayMs, std::string &error) const;
    // The Server tab's switches, each answered with serverStatus(). Returns
    // false for an action that is not one of them.
    bool serverSettingControl(const std::string &action, const Json &value,
                              Json &response) const;
    // config.json as it is now. config_ is read once at start, so settings
    // written since (by this daemon or by hand) show only through this.
    Json currentConfigDocument() const;
    void sendOledCare(HttpExchange &exchange) const;
    void sendPrivacyProjection(HttpExchange &exchange) const;
    void sendBackgroundServices(HttpExchange &exchange) const;
    void setBackgroundService(HttpExchange &exchange) const;
    void sendUpdateBlock(HttpExchange &exchange) const;
    void setUpdateBlock(HttpExchange &exchange) const;
    bool applyBackgroundServiceState(
        const service::BackgroundServiceInfo &info, const std::string &id,
        bool disabled, Json &result, std::string &error) const;
    void setNativeDevtools(HttpExchange &exchange) const;
    void invalidateOledCareCache() const;
    void invalidatePrivacyCache() const;
    // A write the TV accepted, from the dashboard or MQTT: the next stats read is made afresh.
    void invalidateStatsAfterWrite() const;
    void sendLgSettings(HttpExchange &exchange) const;
    Json collectLgSettingsData(const std::vector<std::string> &sections) const;
    Json lgSettingsInputNames() const;
    void invalidateLgSettingsCache() const;
    void setControl(HttpExchange &exchange) const;
    void setConsentControl(HttpExchange &exchange, const Json &value) const;
    void setAcrControl(HttpExchange &exchange, const Json &value) const;
    void setLgAdsControl(HttpExchange &exchange, const Json &value) const;
    Json applyConsentChange(const std::string &key, bool enabled) const;
    void invalidateNodeControlCaches() const;
    void setLimitAdTrackingControl(HttpExchange &exchange, const Json &value) const;
    void clearAdCookiesControl(HttpExchange &exchange) const;
    void resetAdIdControl(HttpExchange &exchange) const;
    void setAdBlockCustom(HttpExchange &exchange) const;
    void setPiccapControl(HttpExchange &exchange, const Json &value) const;
    void sendDashboardSettings(HttpExchange &exchange) const;
    void setDashboardSettings(HttpExchange &exchange) const;
    Json hdmiInputDevices() const;
    Json hdmiReceiverMap() const;

    ServerConfig config_;
    std::string version_;
    mutable std::mutex appReposMutationMutex_;
    std::string dataRoot_;
    std::string configPath_;
    std::string hdmiSeenPath_;
    std::string lastAppPath_;
    std::string hiddenAppsPath_;
    std::string proxySecret_;
    mutable std::mutex hdmiSeenMutex_;
    mutable std::mutex hdmiInputMutex_;
    mutable Json hdmiInputDevices_ = Json::array();
    mutable std::chrono::steady_clock::time_point hdmiInputScannedAt_;
    mutable bool hdmiInputScanComplete_ = false;
    mutable std::mutex lastAppMutex_;
    std::function<size_t()> mqttForget_;
    mutable bool mqttLastAppLoaded_ = false;
    mutable std::string mqttLastApp_;
    mutable std::string mqttLastAppId_;
    mutable std::mutex utcOffsetMutex_;
    mutable long long utcOffsetReadAt_ = 0;
    mutable int utcOffsetMinutes_ = 0;
    mutable std::mutex appsStateMutex_;
    mutable std::mutex appElevationRunMutex_;
    mutable std::mutex pendingBackupAppsMutex_;
    mutable std::mutex dailyBackupMutex_;
    HttpProxy proxy_;
    LunaClient &luna_;
    ChildProcessRunner &children_;
    Logger *logger_;
    service::HistoryRecorder *historyRecorder_;
    CommandPolicyExecutor *commandPolicy_;
    StateSubscriptions *stateSubscriptions_;
    AdBlockManager *adBlockManager_;
    DevtoolsFirewall *devtoolsFirewall_;
    UpdateBlocker *updateBlocker_ = nullptr;
    EventLoop *eventLoop_;
    mutable std::unique_ptr<StatsCollector> statsCollector_;
    // Counts the writes invalidateStatsAfterWrite saw, so the OLED readings kept beside the
    // collector know to read again.
    mutable std::atomic<unsigned long long> statsWrites_{0};
    mutable std::once_flag statsCollectorOnce_;
    mutable std::unique_ptr<service::PiccapStatus> piccapStatus_;
    mutable std::once_flag piccapStatusOnce_;
    mutable HostnameCache hostnames_;
    mutable std::mutex powerOnMutex_;
    mutable Json powerOnFacts_;
    mutable long long powerOnReadAt_ = 0;
    mutable std::string powerOnState_;
    mutable std::mutex tvModelMutex_;
    mutable std::string tvModel_;
    mutable std::mutex liveConfigMutex_;
    mutable Json liveConfig_;
    mutable std::string liveConfigStamp_;
    std::function<Json()> ntpStatus_;
    std::function<Json()> mqttStatus_;
    std::function<Json()> syslogStatus_;
    std::chrono::steady_clock::time_point startedAt_ = std::chrono::steady_clock::now();
    long long startedAtMs_ = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    std::string assetsRoot_;
    HttpStaticAssets staticAssets_;
    std::string procRoot_;
    std::string systemRoot_;
    unsigned cpuWindowMs_;
    mutable service::SystemCpuWindows statsCpuWindows_;
    mutable service::SystemNetworkRates statsNetworkRates_;
    mutable std::mutex cpuMetricsMutex_;
    mutable std::condition_variable cpuMetricsCondition_;
    mutable bool cpuMetricsInFlight_ = false;
    mutable uint64_t cpuMetricsGeneration_ = 0;
    mutable std::string cpuMetricsResponse_;
    mutable std::mutex hdmiReceiverMutex_;
    mutable std::condition_variable hdmiReceiverCondition_;
    mutable bool hdmiReceiverLoading_ = false;
    mutable bool hdmiReceiverLoaded_ = false;
    mutable Json hdmiReceiverMap_;
    mutable std::mutex volumeControlMutex_;
    mutable std::mutex muteControlMutex_;
    mutable std::mutex piccapControlMutex_;
    mutable std::mutex remoteInputControlMutex_;
    mutable std::mutex notificationControlMutex_;
    mutable bool mediaAcbAbsent_ = false;
    mutable std::mutex screenOffControlMutex_;
    mutable std::mutex screenOnControlMutex_;
    mutable std::mutex powerControlMutex_;
    mutable std::mutex inputControlMutex_;
    mutable std::mutex systemSettingsControlMutex_;
    // Set when sam answered the block of Alexa's view "exist in listLaunchPoint" (a C3 on webOS
    // 11.2): it is not asked again from this start, and the Alexa button is not offered.
    mutable std::atomic<bool> alexaBlockRefused_{false};
    mutable std::mutex oledControlMutex_;
    mutable std::mutex oledCareCacheMutex_;
    mutable Json oledCareCache_;
    mutable bool oledCareCacheValid_ = false;
    mutable std::chrono::steady_clock::time_point oledCareCachedAt_{};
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
    mutable std::mutex inputNameCacheMutex_;
    mutable Json inputNameCache_;
    mutable bool inputNameCacheValid_ = false;
    mutable std::chrono::steady_clock::time_point inputNameCachedAt_;
    mutable std::mutex applicationControlMutex_;
    mutable std::mutex heldSettingsMutex_;
};
} // namespace daemon
} // namespace cleantv
