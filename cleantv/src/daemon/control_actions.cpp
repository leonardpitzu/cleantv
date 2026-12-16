// The control commands of the TV app and MQTT: one method per action, found by name.
#include "daemon/tv_core.hpp"
#include "core/files.hpp"
#include "core/text.hpp"
#include "daemon/adblock_manager.hpp"
#include "daemon/logger.hpp"
#include "daemon/luna.hpp"
#include "daemon/state_subscriptions.hpp"
#include "daemon/stats_collector.hpp"
#include "daemon/update_blocker.hpp"
#include "domain/names.hpp"
#include "domain/say.hpp"
#include "service/control_commands.hpp"
#include "service/lg_settings.hpp"
#include "service/privacy_consent.hpp"
#include "service/privacy_service.hpp"
#include "service/remote_input.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <thread>

namespace cleantv {
namespace daemon {
namespace {
using std::chrono::milliseconds;

const milliseconds kCommandTimeout(5000);
const char kLaunch[] = "com.webos.applicationManager/launch";
const char kSendKey[] = "com.webos.service.networkinput/test/sendKeyCode";
const char kMasterVolume[] = "com.webos.service.audio/master/getVolume";
const char kPowerState[] = "com.webos.service.tvpower/power/getPowerState";
const char kHomeApp[] = "com.webos.app.home";

Json failure(const std::string &error) {
    return Json::object({{"ok", Json::flag(false)}, {"error", Json::text(error)}});
}

Json strings(const std::vector<std::string> &values) {
    Json result = Json::array();
    for (const std::string &value : values)
        result.add(Json::text(value));
    return result;
}

std::string onOff(bool on) { return on ? "on" : "off"; }

std::string firstNonEmpty(std::initializer_list<std::string> candidates) {
    for (const std::string &candidate : candidates)
        if (!candidate.empty()) return candidate;
    return std::string();
}

// Asking LG's ad manager anything starts it where it is not running.
bool adManagerStopped(const std::string &systemRoot, const std::string &procRoot) {
    return service::privacyServiceWouldStart(systemRoot, procRoot, "com.webos.service.admanager");
}

std::string adStoppedMessage() {
    return "LG’s advertising service is not running, and this would start it.";
}

// LG's ad manager answers some calls without a returnValue: only an explicit
// false is a refusal.
bool notRefused(const LunaReply &reply) {
    const Json returnValue = reply.response["returnValue"];
    return !(returnValue.isBoolean() && !returnValue.boolean());
}

// An on/off switch that is one LG system setting.
struct Switch {
    const char *action;
    const char *policyAction;
    const char *label;
    const char *category;
    const char *key;
    const char *on;
    const char *off;
};

const Switch kSwitches[] = {
    {"standbyLight", "control.standby-light", "standby light", "option", "standByLight", "on", "off"},
    {"logoLight", "control.logo-light", "logo light", "option", "logoLight", "on", "off"},
    {"screenShift", "control.screen-shift", "screen shift", "picture", "screenShift", "on", "off"},
};
} // namespace

// The actions, with the front door's state. Each takes the request's value and
// returns the answer; the ones that change the TV end in settle().
class ControlActions {
  public:
    ControlActions(const TvCore &core, const Json &value) : core_(core), value_(value) {}
    Json run(const std::string &action);
    // One try at the chosen Bluetooth device: true once there is nothing more to
    // do (the TV is off, or its sound already goes to Bluetooth).
    bool reconnectBluetooth(const std::string &address);

  private:
    struct Result {
        bool ok = false;
        std::string error;             // in the answer when the action failed
        Json extra = Json::object();   // further members of the answer
        bool settingsTouched = false;  // the LG settings cache is dropped even on a failure
        bool unconfirmed = false;      // accepted, but the TV does not show the change yet
    };
    using Handler = Json (ControlActions::*)();

    LunaClient &luna() const { return core_.luna_; }
    Json settle(const std::string &description, const Result &result) const;
    Json settle(const std::string &description, bool ok) const {
        Result result;
        result.ok = ok;
        return settle(description, result);
    }
    bool command(const std::string &action, const std::string &uri, const Json &payload,
                 const std::string &resource, LunaReply &reply) const;
    bool pressKey(const std::string &action, milliseconds timeout,
                  const std::function<bool()> &press, LunaReply &reply) const;
    Json volumeAnswer(const std::string &description, bool ok, const LunaReply &reply) const;
    bool soundRoute(std::string &route) const;
    bool connectBluetoothSpeaker(const std::string &preferred) const;
    std::string currentSoundOutput() const;
    void readPlayState(std::string &playState, std::string &playerType) const;
    Json switchSetting(const Switch &setting);
    Json screen(bool off);
    Json refresher(bool schedule);

    Json screensaver();
    Json volume();
    Json volumeStep();
    Json mute();
    Json powerOff();
    Json powerOn();
    Json screenOff() { return screen(true); }
    Json screenOn() { return screen(false); }
    Json launchApp();
    Json refresherSchedule() { return refresher(true); }
    Json refresherCancel() { return refresher(false); }
    Json toast();
    Json remoteKey();
    Json homeKey();
    Json media();
    Json pictureMode();
    Json energySaving();
    Json backlight();
    Json logoDimming();
    Json lgSetting();
    Json sleepTimer();
    Json powerTimer();
    Json soundOutput();
    Json bluetoothChoice();
    Json consent();
    Json acr();
    Json lgAds();
    Json limitAdTracking();
    Json clearAdCookies();
    Json resetAdId();
    Json hostsTableAnswer(const CommandDecision &decision, const LunaReply &reply,
                          const Json &result) const;
    Json adBlock();

    const TvCore &core_;
    const Json value_;
};

Json ControlActions::run(const std::string &action) {
    struct Entry {
        const char *name;
        Handler handler;
    };
    static const Entry kActions[] = {
        {"screensaver", &ControlActions::screensaver},
        {"volume", &ControlActions::volume},
        {"volumeStep", &ControlActions::volumeStep},
        {"mute", &ControlActions::mute},
        {"powerOff", &ControlActions::powerOff},
        {"powerOn", &ControlActions::powerOn},
        {"screenOff", &ControlActions::screenOff},
        {"screenOn", &ControlActions::screenOn},
        {"launch_app", &ControlActions::launchApp},
        {"refresherSchedule", &ControlActions::refresherSchedule},
        {"refresherCancel", &ControlActions::refresherCancel},
        {"toast", &ControlActions::toast},
        {"rcu", &ControlActions::remoteKey},
        {"playback", &ControlActions::media},
        {"picture_mode", &ControlActions::pictureMode},
        {"energySaving", &ControlActions::energySaving},
        {"backlight", &ControlActions::backlight},
        {"logoDimming", &ControlActions::logoDimming},
        {"lgSetting", &ControlActions::lgSetting},
        {"sleepTimer", &ControlActions::sleepTimer},
        {"powerTimer", &ControlActions::powerTimer},
        {"sound_output", &ControlActions::soundOutput},
        {"bluetooth_reconnect", &ControlActions::bluetoothChoice},
        {"consent", &ControlActions::consent},
        {"acr", &ControlActions::acr},
        {"lgAds", &ControlActions::lgAds},
        {"limitAdTracking", &ControlActions::limitAdTracking},
        {"clearAdCookies", &ControlActions::clearAdCookies},
        {"resetAdId", &ControlActions::resetAdId},
    };
    for (const Entry &entry : kActions)
        if (action == entry.name) return (this->*entry.handler)();
    for (const Switch &setting : kSwitches)
        if (action == setting.action) return switchSetting(setting);
    if (action == "adblock" || action == "setAdBlock")
        return adBlock();
    core_.invalidateLgSettingsCache();
    return failure("unknown action");
}

Json ControlActions::settle(const std::string &description, const Result &result) const {
    if (core_.logger_)
        core_.logger_->info("control: " + description +
                            (!result.ok ? " refused or unavailable"
                             : result.unconfirmed ? " accepted, not yet in effect" : " applied"));
    if (result.ok || result.settingsTouched) core_.invalidateLgSettingsCache();
    if (result.ok) core_.invalidatePrivacyCache();
    Json answer = Json::object({{"ok", Json::flag(result.ok)}});
    if (!result.ok && !result.error.empty()) answer.set("error", Json::text(result.error));
    for (const std::string &key : result.extra.keys())
        answer.set(key, result.extra[key]);
    return answer;
}

bool ControlActions::command(const std::string &action, const std::string &uri,
                             const Json &payload, const std::string &resource,
                             LunaReply &reply) const {
    return core_.sendCommand(CommandPolicySpec(action, uri, resource, kCommandTimeout, payload),
                             reply);
}

// A key press on the TV's own input device, through the command policy.
bool ControlActions::pressKey(const std::string &action, milliseconds timeout,
                              const std::function<bool()> &press, LunaReply &reply) const {
    const CommandPolicySpec spec(action, "native/input/writeKey", "remote-input", timeout);
    const CommandDecision decision = core_.commandPolicy_->executeLocal(
        spec, core_.controlPolicy(), false, press, reply);
    return decision.kind == CommandDecisionKind::Allowed &&
           reply.response["returnValue"].boolean();
}

Json ControlActions::screensaver() {
    // LG's own screen saver, as its idle timer starts it; the TV refuses it
    // over Live TV and HDMI inputs.
    LunaReply reply;
    if (callAndWait(luna(), "com.webos.service.tvpower/power/turnOnScreenSaver", Json::object(),
                    reply) &&
        reply.response["returnValue"].boolean())
        return Json::object({{"ok", Json::flag(true)}});
    return failure(firstNonEmpty({reply.response["errorText"].string(),
                                  "the TV would not start its screen saver here"}));
}

// A volume write the TV refused because of the sound output's scenario is
// counted, and answered without being logged as a refusal.
Json ControlActions::volumeAnswer(const std::string &description, bool ok,
                                  const LunaReply &reply) const {
    const bool answered = !reply.timedOut && reply.error.empty() && reply.response.isObject();
    if (answered && service::volumeScenarioUnsupported(reply.response)) {
        core_.statsCollector()->noteVolumeRefused();
        return Json::object({{"ok", Json::flag(false)}});
    }
    return settle(description, ok);
}

Json ControlActions::volume() {
    std::lock_guard<std::mutex> lock(core_.volumeControlMutex_);
    const int target = service::controlVolumeTarget(value_);
    LunaReply reply;
    const bool ok = command("control.volume", "com.webos.audio/setVolume",
                            Json::object({{"volume", Json::numeric(target)}}), "audio-volume",
                            reply);
    return volumeAnswer("volume " + std::to_string(target), ok, reply);
}

Json ControlActions::volumeStep() {
    // A step reads the current level before writing its target, so it must
    // serialize with direct volume changes for the whole read-modify-write.
    std::lock_guard<std::mutex> lock(core_.volumeControlMutex_);
    const int step = service::controlVolumeStep(value_);
    const std::string description = "volume step " + std::to_string(step);
    LunaReply reply;
    if (step == 1 || step == -1) {
        bool ok = command("control.volume-step", kSendKey,
                          Json::object({{"keyCode", Json::numeric(step == 1 ? 115 : 114)}}),
                          "audio-volume", reply);
        if (!ok)
            ok = command("control.volume-step",
                         step == 1 ? "com.webos.audio/volumeUp" : "com.webos.audio/volumeDown",
                         Json::object(), "audio-volume", reply);
        return settle(description, ok);
    }
    double current = 10;
    LunaReply read;
    if (callAndWait(luna(), kMasterVolume, Json::object(), read) &&
        read.response["volumeStatus"]["volume"].isNumber())
        current = read.response["volumeStatus"]["volume"].number();
    else if (callAndWait(luna(), "com.webos.audio/getVolume", Json::object(), read) &&
             read.response["volume"].isNumber())
        current = read.response["volume"].number();
    const double target = std::max(0.0, std::min(100.0, current + step));
    const bool ok = command("control.volume-step", "com.webos.audio/setVolume",
                            Json::object({{"volume", Json::numeric(target)}}), "audio-volume",
                            reply);
    return volumeAnswer(description, ok, reply);
}

Json ControlActions::mute() {
    std::lock_guard<std::mutex> lock(core_.muteControlMutex_);
    const bool mute = service::controlMuteTarget(value_);
    LunaReply reply;
    service::MuteRoute route = service::MuteRoute::SetMuted;
    if (callAndWait(luna(), kMasterVolume, Json::object(), reply))
        route = service::controlMuteRoute(reply.response["volumeStatus"], mute);
    bool ok = route == service::MuteRoute::AlreadySet;
    if (route == service::MuteRoute::RemoteKey &&
        !(ok = command("control.mute", kSendKey, Json::object({{"keyCode", Json::numeric(113)}}),
                       "audio-mute", reply)))
        route = service::MuteRoute::SetMuted;
    if (route == service::MuteRoute::SetMuted)
        ok = command("control.mute", "com.webos.audio/setMuted",
                     Json::object({{"muted", Json::flag(mute)}}), "audio-mute", reply);
    return volumeAnswer(std::string("mute ") + (mute ? "enabled" : "disabled"), ok, reply);
}

Json ControlActions::powerOff() {
    std::lock_guard<std::mutex> lock(core_.powerControlMutex_);
    const char uri[] = "com.webos.service.tvpower/power/powerOff";
    Result result;
    LunaReply first;
    result.ok = command("control.power-off", uri,
                        Json::object({{"reason", Json::text("remoteKey")}}), "tv-power", first);
    if (result.ok) return settle("power off", result);
    // The TV can go off even when the call reports a failure, so the state is
    // checked before a second try.
    std::this_thread::sleep_for(milliseconds(1500));
    LunaReply state;
    const bool stateAnswered = callAndWait(luna(), kPowerState, Json::object(), state);
    const Json power = names::powerState(Json::text(state.response["state"].string()));
    if (stateAnswered && power["display"].string() != "Unknown" && !power["systemOn"].boolean()) {
        result.ok = true;
        return settle("power off", result);
    }
    LunaReply retry;
    result.ok = command("control.power-off", uri,
                        Json::object({{"reason", Json::text("localKey")}}), "tv-power", retry);
    const std::string error = retry.response["errorText"].string();
    if (!result.ok && contains(lower(error), "power is busy")) result.ok = true;
    result.error = firstNonEmpty({error, first.response["errorText"].string(), retry.error});
    return settle("power off", result);
}

Json ControlActions::powerOn() {
    std::lock_guard<std::mutex> lock(core_.powerControlMutex_);
    Result result;
    LunaReply reply;
    result.ok = command("control.power-on", "com.webos.service.tvpower/power/powerOn",
                        Json::object({{"reason", Json::text("remoteKey")}}), "tv-power", reply);
    if (result.ok) return settle("power on", result);
    (void)command("control.power-on.cancel", "com.webos.service.tv.power/cancelPowerOff",
                  Json::object(), "tv-power", reply);
    std::this_thread::sleep_for(milliseconds(1500));
    LunaReply state;
    if (callAndWait(luna(), kPowerState, Json::object(), state) &&
        state.response["state"].string() == "Active") {
        result.ok = true;
        return settle("power on", result);
    }
    result.ok = command("control.power-on.screen-fallback",
                        "com.webos.service.tvpower/power/turnOnScreen", Json::object(),
                        "tv-power", reply);
    result.error = "the TV stayed in standby";
    return settle("power on", result);
}

Json ControlActions::screen(bool off) {
    std::lock_guard<std::mutex> lock(off ? core_.screenOffControlMutex_
                                         : core_.screenOnControlMutex_);
    LunaReply reply;
    const bool ok = command(off ? "control.screen-off" : "control.screen-on",
                            off ? "com.webos.service.tvpower/power/turnOffScreen"
                                : "com.webos.service.tvpower/power/turnOnScreen",
                            Json::object(), "tv-screen", reply);
    return settle(off ? "screen off" : "screen on", ok);
}

Json ControlActions::launchApp() {
    const std::string requested = service::controlAppId(value_);
    if (requested.empty()) return failure("missing app id");
    std::lock_guard<std::mutex> lock(core_.applicationControlMutex_);
    LunaReply list;
    if (!callAndWait(luna(), "com.webos.applicationManager/listApps", Json::object(), list) ||
        !list.response["returnValue"].boolean() || !list.response["apps"].isArray())
        return failure("the app list is unavailable");
    // An installed app's id, else the app whose title it is, in any case.
    const std::vector<Json> apps = list.response["apps"].items();
    std::string appId = requested;
    if (std::none_of(apps.begin(), apps.end(),
                     [&](const Json &app) { return app["id"].string() == requested; })) {
        const std::string wanted = lower(requested);
        for (const Json &app : apps)
            if (lower(app["title"].string()) == wanted) {
                appId = app["id"].string();
                break;
            }
    }
    LunaReply reply;
    const bool ok = command("control.launch-app", kLaunch,
                            Json::object({{"id", Json::text(appId)}}), "application-manager",
                            reply);
    return settle("launch app " + appId, ok);
}

Json ControlActions::refresher(bool schedule) {
    std::lock_guard<std::mutex> lock(core_.oledControlMutex_);
    LunaReply reply;
    const bool ok = command(schedule ? "control.refresher-schedule" : "control.refresher-cancel",
                            "com.webos.service.tv.display/requestClearPanelNoise",
                            Json::object({{"mode", Json::text(schedule ? "schedule"
                                                                       : "cancel_schedule")}}),
                            "oled-panel", reply);
    return settle(schedule ? "OLED pixel refresher schedule" : "OLED pixel refresher cancel", ok);
}

Json ControlActions::toast() {
    std::lock_guard<std::mutex> lock(core_.notificationControlMutex_);
    CommandPolicySpec spec("control.toast", "com.webos.notification/createToast",
                           "notifications", kCommandTimeout,
                           Json::object({
                               {"sourceId", Json::text(kHomeApp)},
                               {"message", Json::text(service::controlToastMessage(value_))},
                           }));
    spec.appId = kHomeApp;
    Result result;
    LunaReply reply;
    result.ok = core_.sendCommand(spec, reply);
    result.error = firstNonEmpty({reply.response["errorText"].string(), reply.error});
    return settle("toast", result);
}

Json ControlActions::remoteKey() {
    if (service::controlRemoteHome(value_)) return homeKey();
    const int keyCode = service::controlRemoteKeyCode(value_);
    if (keyCode <= 0) {
        core_.invalidateLgSettingsCache();
        const std::string name = value_.isString() ? value_.string()
            : value_.isNumber() ? compactNumber(value_.number()) : std::string();
        return failure("unknown key: " + lower(trim(name)));
    }
    std::lock_guard<std::mutex> lock(core_.remoteInputControlMutex_);
    CommandPolicySpec spec("control.remote-key", kSendKey, "remote-input", kCommandTimeout,
                           Json::object({{"keyCode", Json::numeric(keyCode)}}));
    spec.urgent = true;
    LunaReply reply;
    const bool ok = core_.sendCommand(spec, reply);
    return settle("remote key code " + std::to_string(keyCode), ok);
}

Json ControlActions::homeKey() {
    std::lock_guard<std::mutex> lock(core_.remoteInputControlMutex_);
    CommandPolicySpec spec("control.remote-home-app", kLaunch, "remote-input", kCommandTimeout,
                           Json::object({{"id", Json::text(kHomeApp)}}));
    spec.appId = kHomeApp;
    spec.urgent = true;
    LunaReply reply;
    bool ok = core_.sendCommand(spec, reply);
    if (!ok)
        ok = pressKey("control.remote-home-key", milliseconds(2500), [this]() {
            return service::injectRemoteHomeKey(core_.procRoot_, core_.systemRoot_);
        }, reply);
    return settle("remote Home", ok);
}

// What plays in the foreground, from the live subscription when it runs.
void ControlActions::readPlayState(std::string &playState, std::string &playerType) const {
    playState.clear();
    playerType.clear();
    StateSubscriptions *subscriptions = core_.stateSubscriptions_;
    if (subscriptions && subscriptions->isLive("media")) {
        const Json encoded = subscriptions->snapshot()["media"]["snapshot"];
        if (encoded.isString()) {
            const Json media = Json::parse(encoded.string());
            playState = media["state"].string();
            playerType = media["playerType"].string();
        }
        return;
    }
    if (!core_.mediaAcbAbsent_) {
        LunaReply acb;
        if (callAndWait(luna(), "com.webos.service.acb/getForegroundAppInfo", Json::object(),
                        acb)) {
            const Json pipes = acb.response["acbs"];
            const Json returnValue = acb.response["returnValue"];
            if (pipes.isArray() && (!returnValue.isBoolean() || returnValue.boolean())) {
                if (hasText(pipes[0]["playStateNow"])) {
                    playState = pipes[0]["playStateNow"].string();
                    playerType = scalarText(pipes[0]["playerType"]);
                }
                return;
            }
            if (contains(acb.response["errorText"].string(), "Service does not exist"))
                core_.mediaAcbAbsent_ = true;
        }
    }
    LunaReply media;
    if (!callAndWait(luna(), "com.webos.media/getForegroundAppInfo", Json::object(), media))
        return;
    const Json apps = media.response["foregroundAppInfo"];
    const Json returnValue = media.response["returnValue"];
    if (!apps.isArray() || (returnValue.isBoolean() && !returnValue.boolean())) return;
    for (const Json &app : apps.items())
        if (hasText(app["playState"])) {
            playState = app["playState"].string();
            playerType = scalarText(app["type"]);
            return;
        }
}

Json ControlActions::media() {
    std::lock_guard<std::mutex> lock(core_.remoteInputControlMutex_);
    std::string playState;
    std::string playerType;
    if (value_.isString() && (value_.string() == "playPause" || value_.string() == "playpause"))
        readPlayState(playState, playerType);
    const int keyCode = service::controlMediaKeyCode(value_, playState, playerType);
    LunaReply reply;
    const bool ok = keyCode > 0 &&
        pressKey("control.media-key", milliseconds(3500), [this, keyCode]() {
            return service::injectRemoteMediaKey(core_.procRoot_, core_.systemRoot_,
                                                 static_cast<unsigned>(keyCode));
        }, reply);
    return settle("media key code " + std::to_string(keyCode), ok);
}

Json ControlActions::switchSetting(const Switch &setting) {
    std::lock_guard<std::mutex> lock(core_.systemSettingsControlMutex_);
    const bool on = service::controlIndicatorLightTarget(value_);
    LunaReply reply;
    const bool ok = core_.writeSystemSettings(
        setting.policyAction, setting.category,
        Json::object({{setting.key, Json::text(on ? setting.on : setting.off)}}), reply);
    return settle(std::string(setting.label) + " " + onOff(on), ok);
}

Json ControlActions::pictureMode() {
    const std::string mode = service::controlPictureModeTarget(value_);
    if (mode.empty()) return failure("missing picture mode");
    std::lock_guard<std::mutex> lock(core_.systemSettingsControlMutex_);
    LunaReply current;
    (void)core_.readSystemSettings("picture", {"pictureMode"}, current);
    const Json dimension = current.response["dimension"];
    if (dimension["input"].string() == "gallery") {
        if (core_.logger_) core_.logger_->info("control: picture mode refused while in Gallery");
        return failure("picture mode is locked while in Gallery");
    }
    Json write = Json::object({
        {"category", Json::text("picture")},
        {"settings", Json::object({{"pictureMode", Json::text(mode)}})},
    });
    if (dimension.isObject()) write.set("dimension", dimension);
    LunaReply reply;
    const bool ok = command("control.picture-mode",
                            "com.webos.service.settings/setSystemSettings", write,
                            "system-settings", reply);
    return settle("picture mode " + mode, ok);
}

Json ControlActions::energySaving() {
    std::string level;
    if (!service::controlEnergySavingTarget(value_, level))
        return failure("energy saving must be one of auto, off, min, med, max, screen_off");
    std::lock_guard<std::mutex> lock(core_.systemSettingsControlMutex_);
    LunaReply reply;
    const bool ok = core_.writeSystemSettings(
        "control.energy-saving", "picture",
        Json::object({{"energySaving", Json::text(level)},
                      {"energySavingModified", Json::text("true")}}),
        reply);
    return settle("energy saving " + level, ok);
}

Json ControlActions::backlight() {
    int level = 0;
    if (!service::controlBacklightTarget(value_, level))
        return failure("backlight must be between 0 and 100");
    std::lock_guard<std::mutex> lock(core_.systemSettingsControlMutex_);
    LunaReply reply;
    const bool ok = core_.writeSystemSettings(
        "control.backlight", "picture",
        Json::object({{"backlight", Json::text(std::to_string(level))}}), reply);
    return settle("backlight " + std::to_string(level), ok);
}

Json ControlActions::logoDimming() {
    std::string level;
    if (!service::controlLogoDimmingTarget(value_, level))
        return failure("logo dimming takes off, light, strong");
    std::lock_guard<std::mutex> lock(core_.systemSettingsControlMutex_);
    LunaReply reply;
    const bool ok = core_.writeSystemSettings(
        "control.logo-dimming", "picture",
        Json::object({{"logoLuminanceAdjust", Json::text(level)}}), reply);
    return settle("logo dimming " + level, ok);
}

Json ControlActions::lgSetting() {
    const service::LgSettingWrite write = service::lgSettingWrite(value_);
    if (!write.handled) {
        core_.invalidateLgSettingsCache();
        return failure(value_.isObject() && value_["id"].isString()
            ? "Unknown setting"
            : std::string("lgSetting needs an id"));
    }
    if (!write.valid) return failure(write.error);
    std::lock_guard<std::mutex> lock(core_.systemSettingsControlMutex_);
    LunaReply reply;
    const bool ok = core_.writeSystemSettings("control.lg-setting", write.category,
                                              Json::object({{write.key, write.storedValue}}),
                                              reply);
    if (ok) core_.rememberHeldSetting(write);
    return settle("LG setting " + write.id, ok);
}

Json ControlActions::sleepTimer() {
    std::string minutes;
    if (!service::controlSleepTimerTarget(value_, minutes))
        return failure("sleep timer must be one of off, 10, 30, 60, 90, 120");
    std::lock_guard<std::mutex> lock(core_.systemSettingsControlMutex_);
    LunaReply reply;
    // LG's own Timers menu and quick settings start it this way, 0 cancelling.
    bool ok = command("control.sleep-timer", "com.webos.service.tvReservationAgent/timer/sleep/add",
                      Json::object({{"sleepTimeMinute",
                                     Json::numeric(minutes == "off" ? 0
                                                                    : std::atoi(minutes.c_str()))}}),
                      "system-settings", reply);
    // Writing the sleepTimer setting does not start LG's countdown on webOS
    // 11.2; it is kept for a TV whose agent lacks the method.
    if (!ok)
        ok = core_.writeSystemSettings("control.sleep-timer", "time",
                                       Json::object({{"sleepTimer", Json::text(minutes)}}), reply);
    return settle("sleep timer " + minutes, ok);
}

Json ControlActions::powerTimer() {
    service::PowerTimerChange timer;
    std::string error;
    if (!service::controlPowerTimerChange(value_, timer, error)) return failure(error);
    std::lock_guard<std::mutex> lock(core_.systemSettingsControlMutex_);
    LunaReply current;
    (void)core_.readSystemSettings("time", {timer.enableKey, "onTimerAppId", "onTimerChannel"},
                                   current);
    const Json now = current.response["settings"];
    // A copy: json-c values are shared, and this one may gain the Home app below.
    Json settings = Json::object();
    for (const std::string &key : timer.settings.keys())
        settings.set(key, timer.settings[key]);
    LunaReply reply;
    const auto write = [this, &reply](const Json &values) {
        return core_.writeSystemSettings("control.power-timer", "time", values, reply);
    };
    bool ok = false;
    if (timer.disable || (!timer.enable && now[timer.enableKey].string() != "on")) {
        if (timer.disable) settings.set(timer.enableKey, Json::text("off"));
        ok = write(settings);
    } else {
        const Json channel = now["onTimerChannel"];
        // A channel the TV gives as an object counts as one chosen.
        const bool channelSelected = channel.valid() &&
            !(channel.isString() && (channel.string().empty() || channel.string() == "noChannel"));
        LunaReply home;
        if (timer.timer == "on" && now["onTimerAppId"].string() == "com.webos.app.livetv" &&
            !channelSelected &&
            callAndWait(luna(), "com.webos.applicationManager/getAppInfo",
                        Json::object({{"id", Json::text(kHomeApp)}}), home) &&
            home.response["returnValue"].boolean())
            settings.set("onTimerAppId", Json::text(kHomeApp));
        // The timer is switched off for the change and on again after it.
        ok = write(Json::object({{timer.enableKey, Json::text("off")}})) &&
             (settings.keys().empty() || write(settings)) &&
             write(Json::object({{timer.enableKey, Json::text("on")}}));
    }
    return settle("power timer " + timer.timer, ok);
}

// The sound route the TV reports, to see a new output take.
bool ControlActions::soundRoute(std::string &route) const {
    LunaReply reply;
    if (callAndWait(luna(), kMasterVolume, Json::object(), reply) &&
        reply.response["volumeStatus"].isObject()) {
        const Json status = reply.response["volumeStatus"];
        route = status["soundOutput"].dump() + "," + status["adjustVolume"].dump() + "," +
                status["externalDeviceControl"].dump();
        return true;
    }
    if (callAndWait(luna(), "com.webos.audio/getVolume", Json::object(), reply)) {
        route = reply.response["scenario"].dump() + "," + reply.response["volume"].dump();
        return true;
    }
    route.clear();
    return false;
}

// The output the TV's sound goes to now, as its raw id.
std::string ControlActions::currentSoundOutput() const {
    LunaReply reply;
    if (callAndWait(luna(), kMasterVolume, Json::object(), reply) &&
        reply.response["volumeStatus"].isObject())
        return reply.response["volumeStatus"]["soundOutput"].string();
    if (!callAndWait(luna(), "com.webos.audio/getVolume", Json::object(), reply)) return "";
    std::string scenario = reply.response["scenario"].string();
    const std::string prefix = "mastervolume_";
    if (scenario.compare(0, prefix.size(), prefix) == 0) scenario.erase(0, prefix.size());
    return scenario;
}

// Choosing Bluetooth output with no device connected opens the TV's pairing
// prompt, so a paired device is connected first, as LG's own Bluetooth menu
// does: `preferred` when it is paired, else the first. True when one is
// connected after.
bool ControlActions::connectBluetoothSpeaker(const std::string &preferred) const {
    const char status[] = "com.webos.service.bluetooth2/device/getStatus";
    LunaReply reply;
    if (!callAndWait(luna(), status, Json::object(), reply)) return false;
    const service::BluetoothSpeaker speaker = service::bluetoothSpeaker(reply.response, preferred);
    if (speaker.connected) return true;
    if (speaker.address.empty()) return false;
    LunaReply connect;
    (void)command("control.bluetooth-connect", "com.webos.service.bluetooth2/a2dp/connect",
                  Json::object({{"address", Json::text(speaker.address)}}), "bluetooth",
                  connect);
    // The answer may come only once the speaker is connected, after the command's
    // timeout, so only a refusal ends the wait early. A speaker that was asleep
    // takes a few seconds to answer.
    const Json returnValue = connect.response["returnValue"];
    const bool refused = returnValue.isBoolean() && !returnValue.boolean();
    bool connected = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!refused && std::chrono::steady_clock::now() < deadline) {
        if (callAndWait(luna(), status, Json::object(), reply) &&
            service::bluetoothSpeaker(reply.response).connected) {
            connected = true;
            break;
        }
        std::this_thread::sleep_for(milliseconds(500));
    }
    if (core_.logger_)
        core_.logger_->info(std::string("control: Bluetooth speaker ") +
                            (connected ? "connected"
                             : refused ? "connect refused: " + connect.response["errorText"].string()
                                       : "did not connect within 10 s"));
    return connected;
}

Json ControlActions::soundOutput() {
    const std::string target = service::controlSoundOutputTarget(value_);
    if (target.empty()) return failure("missing sound output");
    std::lock_guard<std::mutex> lock(core_.systemSettingsControlMutex_);
    if (service::soundOutputUsesBluetooth(target))
        (void)connectBluetoothSpeaker(core_.bluetoothChoice()["address"].string());
    std::string before;
    (void)soundRoute(before);
    LunaReply reply;
    const auto write = [this, &reply](const std::string &output) {
        return core_.writeSystemSettings("control.sound-output", "sound",
                                         Json::object({{"soundOutput", Json::text(output)}}),
                                         reply);
    };
    const std::string alias = service::controlSoundOutputAlias(target);
    Result result;
    result.ok = write(target) || (!alias.empty() && write(alias));
    if (result.ok) {
        // The answer waits up to 4 s for the new route, so a read right after it
        // sees the change. A TV that never reports it still counts as done once the
        // setting is accepted.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        std::string now;
        bool changed = false;
        while (!(changed = soundRoute(now) && now != before) &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(milliseconds(400));
        result.unconfirmed = !changed;
    }
    return settle("sound output " + target, result);
}

// The Bluetooth device to connect again: an address or name of a paired audio
// device, or "off".
Json ControlActions::bluetoothChoice() {
    const std::string wanted = trim(scalarText(value_));
    if (wanted.empty()) return failure("missing Bluetooth device");
    Json choice;
    if (wanted != "off") {
        LunaReply reply;
        if (!callAndWait(luna(), "com.webos.service.bluetooth2/device/getStatus", Json::object(),
                         reply))
            return failure("the TV did not list its Bluetooth devices");
        for (const service::BluetoothAudioDevice &device :
             service::pairedBluetoothAudio(reply.response))
            if (device.address == wanted || device.name == wanted)
                choice = Json::object({{"address", Json::text(device.address)},
                                       {"name", Json::text(device.name)}});
        if (!choice.valid()) return failure("no paired Bluetooth audio device " + wanted);
    }
    std::string error;
    if (!core_.setBluetoothChoice(choice, error)) return failure(error);
    if (core_.logger_)
        core_.logger_->info("control: Bluetooth reconnect " +
                            (choice.valid() ? choice["name"].string() : std::string("off")));
    if (choice.valid()) core_.keepBluetoothConnected("chosen", milliseconds(0));
    return Json::object({{"ok", Json::flag(true)}});
}

bool ControlActions::reconnectBluetooth(const std::string &address) {
    LunaReply power;
    if (callAndWait(luna(), kPowerState, Json::object(), power) &&
        hasText(power.response["state"]) &&
        !names::powerState(power.response["state"])["systemOn"].boolean())
        return true;
    if (service::soundOutputUsesBluetooth(currentSoundOutput())) return true;
    {
        std::lock_guard<std::mutex> lock(core_.systemSettingsControlMutex_);
        if (!connectBluetoothSpeaker(address)) return false;
    }
    (void)soundOutput();
    return service::soundOutputUsesBluetooth(currentSoundOutput());
}

Json ControlActions::consent() {
    const Json key = value_["key"];
    const Json enabled = value_["enabled"];
    std::lock_guard<std::mutex> lock(core_.systemSettingsControlMutex_);
    return core_.applyConsentChange(
        key.isString() ? key.string() : std::string(),
        (enabled.isBoolean() && enabled.boolean()) ||
            (enabled.isString() && enabled.string() == "true"));
}

Json ControlActions::acr() {
    const bool enabled = (value_.isBoolean() && value_.boolean()) ||
        (value_.isString() &&
         (value_.string() == "on" || value_.string() == "ON" || value_.string() == "true"));
    std::lock_guard<std::mutex> lock(core_.systemSettingsControlMutex_);
    LunaReply live;
    const bool hasLivePlus = core_.readSystemSettings("option", {"livePlus"}, live) &&
                             live.response["settings"].has("livePlus");
    bool livePlusWritten = false;
    if (hasLivePlus) {
        CommandPolicySpec spec("control.acr-live-plus",
                               "com.webos.service.settings/setSystemSettings", "system-settings",
                               kCommandTimeout,
                               Json::object({
                                   {"category", Json::text("option")},
                                   {"settings", Json::object({{"livePlus", Json::text(onOff(enabled))}})},
                               }));
        LunaReply reply;
        livePlusWritten = core_.commandPolicy_->submitAndWait(spec, core_.controlPolicy(), reply) &&
                          isTrue(reply.response["returnValue"]);
    }
    const std::vector<std::string> consentKeys = service::acrConsentKeys(core_.systemRoot_);
    bool flagSucceeded = false;
    unsigned alsoChanged = 0;
    for (const std::string &key : consentKeys) {
        const Json result = core_.applyConsentChange(key, enabled);
        if (!result["ok"].boolean()) continue;
        flagSucceeded = true;
        if (result["alsoChanged"].isNumber())
            alsoChanged += static_cast<unsigned>(result["alsoChanged"].number());
    }
    const bool ok = hasLivePlus ? livePlusWritten : flagSucceeded;
    if (core_.logger_)
        core_.logger_->info("control: ACR " + onOff(enabled) +
                            (ok ? " applied" : " refused or unavailable"));
    return Json::object({{"ok", Json::flag(ok)}, {"alsoChanged", Json::numeric(alsoChanged)}});
}

// Every ad and promotion switch the TV reports, written together: the TV
// app's master switch for LG's ads. One write per LG category, since the switches sit
// in three of them.
Json ControlActions::lgAds() {
    const bool enabled = value_.isBoolean() ? value_.boolean() : value_["on"].boolean();
    const std::vector<std::string> sections = {"promotions"};
    unsigned written = 0;
    bool failed = false;
    {
        std::lock_guard<std::mutex> lock(core_.systemSettingsControlMutex_);
        for (const std::string &category : service::lgSettingsCategories(sections)) {
            const std::vector<std::string> keys = service::lgSettingsKeys(category, sections);
            LunaReply read;
            if (!core_.readSystemSettings(category, keys, read)) {
                failed = true;
                continue;
            }
            Json settings = Json::object();
            for (const std::string &key : keys)
                if (read.response["settings"].has(key))
                    settings.set(key, Json::text(onOff(enabled)));
            if (settings.keys().empty())
                continue; // this TV has none of this category's switches
            CommandPolicySpec spec("control.lg-ads", "com.webos.service.settings/setSystemSettings",
                                   "system-settings", kCommandTimeout,
                                   Json::object({{"category", Json::text(category)},
                                                 {"settings", settings}}));
            LunaReply reply;
            if (core_.commandPolicy_->submitAndWait(spec, core_.controlPolicy(), reply) &&
                isTrue(reply.response["returnValue"]))
                written += static_cast<unsigned>(settings.keys().size());
            else
                failed = true;
        }
    }
    core_.invalidateLgSettingsCache();
    // The TV's Privacy page reads /api/privacy, which keeps the settings rows for 20 s of its own.
    core_.invalidatePrivacyCache();
    if (core_.logger_)
        core_.logger_->info("control: LG ads " + onOff(enabled) + ", " +
                            std::to_string(written) + " settings written");
    return Json::object({{"ok", Json::flag(!failed && written > 0)},
                         {"written", Json::numeric(written)}});
}

Json ControlActions::limitAdTracking() {
    const bool enabled = (value_.isBoolean() && value_.boolean()) ||
        (value_.isString() && (value_.string() == "on" || value_.string() == "true"));
    const std::string description = "limit ad tracking " + onOff(enabled);
    std::unique_lock<std::mutex> lock(core_.systemSettingsControlMutex_);
    const auto readLimitTracking = [this](Json &settings) {
        LunaReply reply;
        if (!callAndWait(luna(), "com.webos.settingsservice/getSystemSettings",
                         Json::object({{"category", Json::text("general")},
                                       {"keys", strings({"lmt"})}}),
                         reply) ||
            !reply.response["settings"].isObject())
            return false;
        settings = reply.response["settings"];
        return true;
    };
    Json settings;
    if (!readLimitTracking(settings) || !settings["lmt"].valid())
        return failure("This TV has no Limit ad tracking setting.");

    LunaReply write;
    const bool wrote = command("control.limit-ad-tracking",
                               "com.webos.settingsservice/setSystemSettings",
                               Json::object({{"category", Json::text("general")},
                                             {"settings", Json::object({{"lmt", Json::text(onOff(enabled))}})}}),
                               "system-settings", write);
    if (!wrote) {
        lock.unlock();
        if (core_.logger_) core_.logger_->info("control: " + description + " refused or unavailable");
        return failure(firstNonEmpty({write.response["errorText"].string(),
                                      "the TV would not change it"}));
    }
    // Read back where the ad manager does not run, else from the ad manager,
    // which reading the setting would otherwise start.
    bool now = false;
    if (service::privacyServiceWouldStart(core_.systemRoot_, core_.procRoot_,
                                          "com.webos.service.admanager")) {
        Json verified;
        if (readLimitTracking(verified)) now = verified["lmt"].isString() && lower(verified["lmt"].string()) == "on";
    } else {
        LunaReply adManager;
        if (callAndWait(luna(), "com.webos.service.admanager/getAdid", Json::object(), adManager))
            now = adManager.response["LMT"].isString() &&
                  lower(adManager.response["LMT"].string()) == "on";
    }
    lock.unlock();
    core_.invalidatePrivacyCache();
    const bool applied = now == enabled;
    if (core_.logger_)
        core_.logger_->info("control: " + description +
                            (applied ? " applied" : " refused or unavailable"));
    if (!applied) return failure("the setting did not take");
    return Json::object({{"ok", Json::flag(true)}, {"limitTracking", Json::flag(now)}});
}

Json ControlActions::clearAdCookies() {
    if (adManagerStopped(core_.systemRoot_, core_.procRoot_)) return failure(adStoppedMessage());
    const CommandPolicySpec spec("control.clear-ad-cookies",
                                 "com.webos.service.admanager/inactivateCookies", "ad-manager",
                                 kCommandTimeout);
    LunaReply reply;
    const bool ok = core_.commandPolicy_->submitAndWait(spec, core_.controlPolicy(), reply) &&
                    notRefused(reply);
    core_.invalidatePrivacyCache();
    if (core_.logger_)
        core_.logger_->info(std::string("control: clear ad cookies ") +
                            (ok ? "applied" : "refused or unavailable"));
    return Json::object({{"ok", Json::flag(ok)}});
}

Json ControlActions::resetAdId() {
    if (adManagerStopped(core_.systemRoot_, core_.procRoot_)) return failure(adStoppedMessage());
    const auto readAdId = [this]() {
        LunaReply reply;
        if (!callAndWait(luna(), "com.webos.service.admanager/getAdid", Json::object(), reply))
            return std::string();
        const Json id = reply.response["IFA"];
        return id.isString() ? id.string() : std::string();
    };
    const std::string before = readAdId();
    const CommandPolicySpec spec("control.reset-ad-id", "com.webos.service.admanager/resetIFA",
                                 "ad-manager", kCommandTimeout);
    LunaReply reset;
    const bool ok = core_.commandPolicy_->submitAndWait(spec, core_.controlPolicy(), reset) &&
                    notRefused(reset);
    const std::string after = readAdId();
    core_.invalidatePrivacyCache();
    if (core_.logger_)
        core_.logger_->info(std::string("control: reset advertising ID ") +
                            (ok ? "applied" : "refused or unavailable"));
    return Json::object({
        {"ok", Json::flag(ok)},
        {"changed", Json::flag(!before.empty() && !after.empty() && before != after)},
    });
}

// The hosts table's answer: the operation's own on success or when it explains
// its failure, else the policy's or Luna's reason.
Json ControlActions::hostsTableAnswer(const CommandDecision &decision, const LunaReply &reply,
                                     const Json &result) const {
    if (decision.kind == CommandDecisionKind::Allowed && reply.response["returnValue"].boolean()) {
        core_.invalidatePrivacyCache();
        return result;
    }
    if (result.isObject() && !result["ok"].boolean()) return result;
    return failure(firstNonEmpty({reply.error, reply.response["errorText"].string(),
                                  decision.reason, "could not update the hosts table"}));
}

Json ControlActions::adBlock() {
    if (!core_.adBlockManager_) return failure("native ad-block service is unavailable");
    AdBlockManager &manager = *core_.adBlockManager_;
    std::string requested = value_.isString() ? lower(value_.string()) : std::string();
    const CommandPolicySpec spec("control.adblock", "native/hosts-table/apply", "hosts-table",
                                 milliseconds(3000));
    Json result;
    LunaReply reply;
    const CommandDecision decision = core_.commandPolicy_->executeLocal(
        spec, core_.controlPolicy(), false, [&]() {
            if (requested == "toggle") {
                requested = manager.store().mode() != "off" && manager.store().tableMounted()
                    ? "off" : "full";
            } else if (requested != "off" && requested != "ads" && requested != "full") {
                const bool enabled = (value_.isBoolean() && value_.boolean()) ||
                    requested == "on" || requested == "true" || requested == "1";
                requested = enabled ? "full" : "off";
            }
            result = manager.setMode(requested);
            return result["ok"].boolean();
        }, reply);
    return hostsTableAnswer(decision, reply, result);
}

bool TvCore::reconnectBluetoothOnce(const std::string &address) const {
    return ControlActions(*this, Json::text("bt_soundbar")).reconnectBluetooth(address);
}

Json TvCore::runControl(const Json &payload) const {
    const std::string action = payload.isObject() ? payload["action"].string() : std::string();
    if (action == "privacyAllOff") return privacyAllOff();
    if (action == "reboot") return rebootTv();
    return ControlActions(*this, payload["value"]).run(action);
}

CommandPolicyContext TvCore::controlPolicy() const {
    CommandPolicyContext context;
    const Json firmware = config_.document["device"]["sw_version"];
    if (firmware.isString()) context.firmwareVersion = firmware.string();
    return context;
}

bool TvCore::sendCommand(const CommandPolicySpec &command, LunaReply &reply) const {
    return commandPolicy_->submitAndWait(command, controlPolicy(), reply) &&
           reply.response["returnValue"].boolean();
}

bool TvCore::readSystemSettings(const std::string &category,
                                       const std::vector<std::string> &keys,
                                       LunaReply &reply) const {
    return callAndWait(luna_, "com.webos.service.settings/getSystemSettings",
                       Json::object({{"category", Json::text(category)}, {"keys", strings(keys)}}),
                       reply);
}

bool TvCore::writeSystemSettings(const std::string &action, const std::string &category,
                                        const Json &settings, LunaReply &reply) const {
    const CommandPolicySpec command(
        action, "com.webos.service.settings/setSystemSettings", "system-settings",
        kCommandTimeout,
        Json::object({{"category", Json::text(category)}, {"settings", settings}}));
    return sendCommand(command, reply);
}
} // namespace daemon
} // namespace cleantv
