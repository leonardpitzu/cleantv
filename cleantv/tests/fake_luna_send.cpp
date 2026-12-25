#include "core/json.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <sys/file.h>
#include <thread>
#include <utility>
#include <unistd.h>
#include <vector>

using namespace cleantv;

namespace {
std::string environment(const char *key) {
    const char *value = std::getenv(key);
    return value ? value : "";
}

bool startsWith(const std::string &value, const std::string &prefix) {
    return value.compare(0, prefix.size(), prefix) == 0;
}

Json readJsonFile(const std::string &path) {
    if (path.empty()) return Json();
    std::ifstream input(path.c_str(), std::ios::in | std::ios::binary);
    if (!input) return Json();
    std::string contents((std::istreambuf_iterator<char>(input)),
                         std::istreambuf_iterator<char>());
    return Json::parse(contents);
}

void writeJsonFile(const std::string &path, const Json &value) {
    if (path.empty()) return;
    std::ofstream output(path.c_str(), std::ios::out | std::ios::trunc | std::ios::binary);
    if (output) output << value.dump();
}

class JsonFileLock {
  public:
    explicit JsonFileLock(const std::string &path) {
        if (path.empty()) return;
        const std::string lockPath = path + ".lock";
        descriptor_ = open(lockPath.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        if (descriptor_ >= 0 && flock(descriptor_, LOCK_EX) != 0) {
            close(descriptor_);
            descriptor_ = -1;
        }
    }
    ~JsonFileLock() {
        if (descriptor_ >= 0) {
            (void)flock(descriptor_, LOCK_UN);
            close(descriptor_);
        }
    }
    JsonFileLock(const JsonFileLock &) = delete;
    JsonFileLock &operator=(const JsonFileLock &) = delete;

  private:
    int descriptor_ = -1;
};

// A subscription held open. A real luna-send dies at its next write once the
// daemon is gone; this one writes nothing more, so it leaves with its parent
// (a test that kills the daemon outright) instead of outliving the run.
int holdSubscription(pid_t parent) {
    while (getppid() == parent)
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    return 0;
}
} // namespace

int main(int argc, char **argv) {
    const pid_t parent = getppid();
    std::string uri;
    std::string applicationId;
    Json callPayload = Json::object();
    bool subscription = false;
    for (int i = 1; i < argc; ++i) {
        std::string argument = argv[i];
        if (argument == "-a" && i + 1 < argc) {
            applicationId = argv[++i];
            continue;
        }
        if (argument == "-i")
            subscription = true;
        if (startsWith(argument, "luna://"))
            uri = argument.substr(7);
        else if (!argument.empty() && (argument[0] == '{' || argument[0] == '['))
            callPayload = Json::parse(argument);
    }
    if (environment("CLEANTV_FAKE_LUNA_MODE") == "slow")
        std::this_thread::sleep_for(std::chrono::milliseconds(160));

    Json reply = Json::object();
    const std::string mode = environment("CLEANTV_FAKE_LUNA_MODE");
    const bool stateGroupsMode = mode == "state-groups";
    const std::string logPath = environment("CLEANTV_FAKE_LUNA_LOG");
    const std::string detailPath = environment("CLEANTV_FAKE_LUNA_DETAILS");
    size_t loggedCalls = 0;
    size_t loggedCallsToUri = 0; // the calls in the log to this call's uri, this one included
    size_t previousPictureReads = 0;
    bool previousSoundOutputWrite = false;
    std::string previousSpeakerConnect; // the address a2dp/connect last asked for
    size_t previousMuteKeys = 0;
    if (!logPath.empty()) {
        std::ofstream log(logPath.c_str(), std::ios::app);
        log << (subscription ? "subscribe " : "call ") << uri << '\n';
        log.close();
        std::ifstream previous(logPath.c_str());
        std::string line;
        while (std::getline(previous, line)) {
            ++loggedCalls;
            if (line.size() > uri.size() &&
                line.compare(line.size() - uri.size() - 1, std::string::npos, " " + uri) == 0)
                ++loggedCallsToUri;
        }
    }
    // updates: webOS's support settings and the update service, kept in the JSON
    // file CLEANTV_FAKE_LUNA_UPDATES ({"softwareUpdateEnable": "true",
    // "automaticUpdate": "on", "status": "idle"}); a cancel sets status idle.
    if (mode == "updates") {
        const std::string statePath = environment("CLEANTV_FAKE_LUNA_UPDATES");
        JsonFileLock lock(statePath);
        Json state = readJsonFile(statePath);
        if (!state.isObject()) state = Json::object();
        reply.set("returnValue", Json::flag(true));
        if (uri == "com.webos.settingsservice/setSystemSettings" && state["locked"].boolean(false) &&
            callPayload["settings"].has("softwareUpdateEnable")) {
            // Firmware on which the hidden setting cannot be written.
            reply.set("returnValue", Json::flag(false));
            reply.set("errorText", Json::text("No matched extended item"));
        } else if (uri == "com.webos.settingsservice/getSystemSettings" &&
            callPayload["category"].string() == "support") {
            Json settings = Json::object();
            const Json keys = callPayload["keys"];
            for (size_t i = 0; keys.isArray() && keys[i].isString(); ++i)
                if (state[keys[i].string()].isString())
                    settings.set(keys[i].string(), state[keys[i].string()]);
            reply.set("settings", settings);
        } else if (uri == "com.webos.settingsservice/setSystemSettings" &&
                   callPayload["category"].string() == "support" &&
                   environment("CLEANTV_FAKE_LUNA_SETTINGS_FAIL") != "1") {
            const Json settings = callPayload["settings"];
            for (const char *key : {"softwareUpdateEnable", "automaticUpdate"})
                if (settings[key].isString()) state.set(key, settings[key]);
        } else if (uri == "com.webos.service.update/getStatus") {
            reply.set("status", Json::text(state["status"].string("idle")));
        } else if (uri == "com.webos.service.update/cancelUpdate") {
            state.set("status", Json::text("idle"));
            state.set("cancels", Json::numeric(state["cancels"].number(0) + 1));
        } else {
            reply.set("returnValue", Json::flag(false));
            reply.set("errorText", Json::text("not in the updates stand-in: " + uri));
        }
        writeJsonFile(statePath, state);
        std::cout << reply.dump() << '\n';
        return 0;
    }
    if (!detailPath.empty()) {
        std::ifstream previous(detailPath.c_str());
        std::string line;
        while (std::getline(previous, line)) {
            const Json record = Json::parse(line);
            if (uri == "com.webos.service.settings/getSystemSettings" &&
                callPayload["category"].string() == "picture" &&
                record["uri"].string() ==
                    "com.webos.service.settings/getSystemSettings" &&
                record["payload"]["category"].string() == "picture")
                ++previousPictureReads;
            if (record["uri"].string() ==
                    "com.webos.service.settings/setSystemSettings" &&
                record["payload"]["category"].string() == "sound" &&
                record["payload"]["settings"]["soundOutput"].isString())
                previousSoundOutputWrite = true;
            if (record["uri"].string() == "com.webos.service.bluetooth2/a2dp/connect")
                previousSpeakerConnect = record["payload"]["address"].string();
            if (record["uri"].string() ==
                    "com.webos.service.networkinput/test/sendKeyCode" &&
                record["payload"]["keyCode"].number() == 113)
                ++previousMuteKeys;
        }
        Json record = Json::object();
        record.set("uri", Json::text(uri));
        record.set("applicationId", Json::text(applicationId));
        record.set("payload", callPayload);
        std::ofstream detail(detailPath.c_str(), std::ios::app);
        detail << record.dump() << '\n';
    }
    const std::string hdmiMap = environment("CLEANTV_FAKE_HDMI_MAP");
    const bool asksInputMap = uri == "com.webos.service.config/getConfigs" &&
        callPayload["configNames"][0].string().compare(0, 9, "inputMap.") == 0;
    if (!hdmiMap.empty() && asksInputMap) {
        // configd's input map: no answer at all (a timed-out luna-send), a refusal, or a C4's.
        if (hdmiMap == "silent") return 0;
        if (hdmiMap == "refused") {
            reply.set("returnValue", Json::flag(false));
            reply.set("errorText", Json::text("Unknown method"));
        } else {
            reply = Json::parse(
                "{\"returnValue\":true,\"configs\":{\"inputMap.videoInputMapIndexInfo0\":["
                "{\"assignment\":{\"hdmi1\":\"3\",\"hdmi2\":\"2\",\"hdmi3\":\"1\",\"hdmi4\":\"0\"}}]}}");
        }
    } else if ((uri == "com.webos.applicationManager/getAppInfo" ||
                uri == "com.webos.applicationManager/launch") &&
               callPayload["id"].string() == "io.github.leonardpitzu.cleantv.dashboard" &&
               !environment("CLEANTV_FAKE_LUNA_UNREGISTERED").empty() &&
               ::access(environment("CLEANTV_FAKE_LUNA_UNREGISTERED").c_str(), F_OK) == 0) {
        // The cleanTV tile taken off the home screen: sam does not know the app, nor open it.
        reply.set("returnValue", Json::flag(false));
        reply.set("errorText", Json::text("Invalid appId"));
    } else if (uri == "com.webos.service.tvReservationAgent/timer/sleep/add" &&
               !environment("CLEANTV_FAKE_NO_SLEEP_AGENT").empty() &&
               ::access(environment("CLEANTV_FAKE_NO_SLEEP_AGENT").c_str(), F_OK) == 0) {
        // A TV whose reservation agent has no sleep timer method.
        reply.set("returnValue", Json::flag(false));
        reply.set("errorText", Json::text(
            "Unknown method \"add\" for category \"/timer/sleep\""));
    } else if (((mode == "legacy-settings" && startsWith(uri, "com.webos.service.settings/")) ||
         (mode == "legacy-systemservice" &&
          startsWith(uri, "com.webos.service.systemservice/")))) {
        reply.set("returnValue", Json::flag(false));
        reply.set("errorText", Json::text("Service does not exist"));
    } else if (mode == "bluetooth-mute" &&
               uri == "com.webos.service.audio/master/getVolume") {
        // A Bluetooth speaker: the remote's mute key toggles the TV's mute, so the
        // state is the parity of the keys sent.
        Json status = Json::object();
        status.set("volume", Json::numeric(22));
        status.set("muteStatus", Json::flag(previousMuteKeys % 2 == 1));
        status.set("soundOutput", Json::text("bt_soundbar"));
        reply.set("returnValue", Json::flag(true));
        reply.set("volumeStatus", status);
    } else if (mode == "audio-unknown-method" &&
               uri == "com.webos.service.audio/master/getVolume") {
        reply.set("returnValue", Json::flag(false));
        reply.set("errorText", Json::text("Unknown method getVolume"));
    } else if (mode == "media-acb-absent" &&
               uri == "com.webos.service.acb/getForegroundAppInfo") {
        reply.set("returnValue", Json::flag(false));
        reply.set("errorText", Json::text("Service does not exist: com.webos.service.acb"));
    } else if (mode == "remote-battery" &&
               uri == "com.webos.service.mrcu/getConnectionStatus") {
        reply.set("returnValue", Json::flag(true));
        reply.set("connected", Json::flag(true));
        reply.set("isBleRemocon", Json::flag(subscription));
    } else if (mode == "remote-battery" &&
               uri == "com.webos.service.mrcu/getDeviceInfo") {
        reply.set("returnValue", Json::flag(true));
        const std::string batteryLevel = environment("CLEANTV_FAKE_LUNA_BATTERY_LEVEL");
        reply.set("batteryLevel", batteryLevel.empty()
                                       ? Json()
                                       : Json::numeric(std::atoi(batteryLevel.c_str())));
        reply.set("bdAddress", Json::text("00:00:5e:00:53:02"));
        reply.set("lowStrength", Json::flag(false));
        reply.set("fwVer", Json::text("23.63.04.1"));
    } else if (mode == "remote-battery" &&
               uri == "com.webos.service.bluetooth2/device/getStatus") {
        Json devices = Json::array();
        Json remote = Json::object();
        remote.set("paired", Json::flag(true));
        remote.set("typeOfDevice", Json::text("ble"));
        remote.set("name", Json::text("LGE MR24"));
        remote.set("address", Json::text("00:00:5e:00:53:02"));
        devices.add(remote);
        reply.set("devices", devices);
    } else if (mode == "bluetooth-speaker" &&
               uri == "com.webos.service.bluetooth2/device/getStatus") {
        // A speaker and headphones paired and asleep, each connected once
        // a2dp/connect has been asked for it.
        Json devices = Json::array();
        const std::pair<const char *, const char *> paired[] = {
            {"Speaker", "00:00:5e:00:53:10"}, {"Headset", "00:00:5e:00:53:11"}};
        for (const auto &entry : paired) {
            Json device = Json::parse(R"({"paired":true,"typeOfDevice":"bredr","classOfDevice":2360340,
                "serviceClasses":[{"mnemonic":"A2DP-sink","category":"/a2dp"}]})");
            device.set("name", Json::text(entry.first));
            device.set("address", Json::text(entry.second));
            device.set("connectedProfiles", previousSpeakerConnect == entry.second
                                                ? Json::array({Json::text("a2dp")})
                                                : Json::array());
            devices.add(device);
        }
        reply.set("devices", devices);
    } else if (mode == "bluetooth-speaker" &&
               uri == "com.webos.service.audio/master/getVolume") {
        Json status = Json::object();
        status.set("volume", Json::numeric(22));
        status.set("muteStatus", Json::flag(false));
        status.set("soundOutput", Json::text(previousSoundOutputWrite ? "bt_soundbar" : "tv_speaker"));
        reply.set("returnValue", Json::flag(true));
        reply.set("volumeStatus", status);
    } else if (mode == "remote-battery" &&
               uri == "com.webos.service.bluetooth2/gatt/connect") {
        reply.set("returnValue", Json::flag(true));
        reply.set("clientId", Json::text("battery-client"));
    } else if (mode == "remote-battery" &&
               uri == "com.webos.service.bluetooth2/gatt/discoverServices") {
        const bool failDiscovery = environment("CLEANTV_FAKE_LUNA_DISCOVER_FAIL") == "1";
        reply.set("returnValue", Json::flag(!failDiscovery));
    } else if (mode == "remote-battery" &&
               uri == "com.webos.service.bluetooth2/gatt/readCharacteristicValue") {
        reply.set("returnValue", Json::flag(true));
        Json bytes = Json::array();
        bytes.add(Json::numeric(77));
        Json value = Json::object();
        value.set("bytes", bytes);
        Json wrapped = Json::object();
        wrapped.set("value", value);
        reply.set("value", wrapped);
    } else if (mode == "oled-panelcontroller" &&
               uri == "com.webos.service.tv.systemproperty/getSystemProperties") {
        // A B3 on webOS 10.3.2: the model is known, the usage keys are refused.
        if (callPayload["keys"][0].string() == "modelName") {
            reply.set("returnValue", Json::flag(true));
            reply.set("modelName", Json::text("OLED65B3PUA"));
        } else {
            reply.set("returnValue", Json::flag(false));
            reply.set("errorCode", Json::text("ERROR_06"));
            reply.set("errorText", Json::text("Invalid argument"));
        }
    } else if (mode == "oled-panelcontroller" &&
               uri == "com.webos.service.panelcontroller/getPanelUsageTime") {
        if (!callPayload.has("subscribe")) {
            reply.set("returnValue", Json::flag(false));
            reply.set("errorCode", Json::numeric(3));
            reply.set("errorMessage",
                      Json::text("Failed to validate against schema: Missing mandatory field: 'subscribe'"));
        } else {
            reply.set("returnValue", Json::flag(true));
            reply.set("panelUsageTime", Json::numeric(34421));
        }
    } else if (mode == "oled-care" &&
               uri == "com.webos.service.tv.systemproperty/getSystemProperties") {
        reply.set("returnValue", Json::flag(true));
        if (callPayload["keys"][0].string() == "modelName") {
            reply.set("modelName", Json::text("OLED65C2PUA"));
        } else {
            reply.set("panelUsageTime", Json::text("6000"));
            reply.set("lastCompensationTimestamp", Json::text("5994"));
        }
    } else if (mode == "oled-care" &&
               uri == "com.webos.service.tv.display/getClearPanelNoiseStatus") {
        reply.set("returnValue", Json::flag(true));
        reply.set("status", Json::text("processing"));
    } else if (mode == "oled-care" &&
               uri == "com.webos.service.oledepl/getGlobalStressReduction") {
        reply.set("returnValue", Json::flag(true));
        // A TV that is busy answers without the value.
        if (environment("CLEANTV_FAKE_LUNA_BLANK_PROTECTIONS").empty()) {
            // A TV whose service says "off" once, as LG's does for a moment when an app starts: the
            // file counts the questions, and the second is the one answered off.
            bool enable = true;
            const std::string blip = environment("CLEANTV_FAKE_LUNA_GSR_BLIP");
            if (!blip.empty()) {
                int asked = 0;
                std::ifstream counted(blip.c_str());
                counted >> asked;
                std::ofstream counting(blip.c_str());
                counting << ++asked;
                enable = asked != 2;
            }
            reply.set("enable", Json::flag(enable));
            reply.set("stressCount", Json::numeric(17));
        }
    } else if (mode == "oled-care" &&
               uri == "com.webos.service.oledepl/getTemporalPeakControl") {
        reply.set("returnValue", Json::flag(true));
        reply.set("enable", Json::flag(false));
    } else if (mode == "oled-care" &&
               uri == "com.webos.service.settings/getSystemSettings" &&
               callPayload["category"].string() == "picture") {
        reply.set("returnValue", Json::flag(true));
        Json settings = Json::object();
        settings.set("screenShift", Json::text("on"));
        settings.set("logoLuminanceAdjust", Json::text("strong"));
        reply.set("settings", settings);
    } else if (mode == "privacy-acr" &&
               uri == "com.webos.service.settings/getSystemSettings" &&
               callPayload["category"].string() == "option") {
        std::string livePlus = "on";
        std::ifstream priorCalls(detailPath.c_str());
        std::string line;
        while (std::getline(priorCalls, line)) {
            const Json call = Json::parse(line);
            if (call["uri"].string() ==
                    "com.webos.service.settings/setSystemSettings" &&
                call["payload"]["category"].string() == "option") {
                const std::string value =
                    call["payload"]["settings"]["livePlus"].string();
                if (!value.empty()) livePlus = value;
            }
        }
        Json settings = Json::object();
        settings.set("livePlus", Json::text(livePlus));
        reply.set("returnValue", Json::flag(true));
        reply.set("settings", settings);
    } else if (mode == "privacy-lmt" &&
               uri == "com.webos.settingsservice/getSystemSettings") {
        std::string lmt = "off";
        std::ifstream priorCalls(detailPath.c_str());
        std::string line;
        while (std::getline(priorCalls, line)) {
            const Json call = Json::parse(line);
            if (call["uri"].string() ==
                    "com.webos.settingsservice/setSystemSettings" &&
                call["payload"]["category"].string() == "general") {
                const std::string value =
                    call["payload"]["settings"]["lmt"].string();
                if (!value.empty()) lmt = value;
            }
        }
        Json settings = Json::object();
        settings.set("lmt", Json::text(lmt));
        reply.set("returnValue", Json::flag(true));
        reply.set("settings", settings);
    } else if (mode == "privacy-lmt" &&
               uri == "com.webos.service.admanager/getAdid") {
        std::string lmt = "off";
        std::ifstream priorCalls(detailPath.c_str());
        std::string line;
        while (std::getline(priorCalls, line)) {
            const Json call = Json::parse(line);
            if (call["uri"].string() ==
                    "com.webos.settingsservice/setSystemSettings" &&
                call["payload"]["category"].string() == "general") {
                const std::string value =
                    call["payload"]["settings"]["lmt"].string();
                if (!value.empty()) lmt = value;
            }
        }
        reply.set("returnValue", Json::flag(true));
        reply.set("IFA", Json::text("fixture-ad-id"));
        reply.set("LMT", Json::text(lmt));
    } else if (mode == "privacy-reset-adid" &&
               uri == "com.webos.service.admanager/resetIFA") {
        reply.set("returnValue", Json::flag(true));
    } else if (mode == "privacy-reset-adid" &&
               uri == "com.webos.service.admanager/getAdid") {
        bool reset = false;
        std::ifstream priorCalls(detailPath.c_str());
        std::string line;
        while (std::getline(priorCalls, line)) {
            const Json call = Json::parse(line);
            if (call["uri"].string() ==
                "com.webos.service.admanager/resetIFA")
                reset = true;
        }
        reply.set("returnValue", Json::flag(true));
        reply.set("IFA", Json::text(reset ? "fixture-ad-id-after"
                                            : "fixture-ad-id-before"));
    } else if (mode == "log-uploads" &&
               uri == "com.webos.service.settings/getSystemSettings") {
        // The `option` category as the test's file says, so a test can have LG switch a
        // setting on again; the other categories have nothing.
        const Json option = readJsonFile(environment("CLEANTV_FAKE_OPTION_SETTINGS_FILE"));
        reply.set("returnValue", Json::flag(true));
        reply.set("settings", callPayload["category"].string() == "option" && option.isObject()
                                  ? option : Json::object());
    } else if (mode == "privacy-read" &&
               uri == "com.webos.settingsservice/getSystemSettings") {
        Json settings = Json::object();
        const Json keys = callPayload["keys"];
        for (const Json &requested : keys.items()) {
            const std::string key = requested.string();
            if (key == "smartServiceCountryCode2")
                settings.set(key, Json::text("US"));
            else if (key == "livePlus")
                settings.set(key, Json::text("off"));
            else if (key == "lmt")
                settings.set(key, Json::text("on"));
            else if (key == "eulaInfoNetwork")
                settings.set(key, Json::parse(
                    R"({"region":"GB","eulaList":[{"id":"acr-doc","title":"Screen recognition agreement","accepted":true},{"id":"terms-doc","title":"Terms","accepted":true}]})"));
        }
        reply.set("returnValue", Json::flag(true));
        reply.set("settings", settings);
    } else if (mode == "privacy-read" &&
               uri == "com.webos.service.config/getConfigs") {
        Json configs = Json::object();
        configs.set("tv.model.supportFarFieldVoice", Json::text("on with switch"));
        reply.set("returnValue", Json::flag(true));
        reply.set("configs", configs);
    } else if (mode == "privacy-read" &&
               uri == "com.webos.service.acr/getACRSolutionStatus") {
        reply.set("returnValue", Json::flag(true));
        reply.set("ACRSolutionStatus", Json::flag(true));
    } else if (mode == "privacy-read" &&
               uri == "com.webos.service.acr/getVideoCaptureStatus") {
        reply.set("returnValue", Json::flag(true));
        reply.set("status", Json::text("capturing"));
    } else if (mode == "privacy-read" &&
               uri == "com.webos.service.admanager/getAdid") {
        reply.set("returnValue", Json::flag(true));
        reply.set("IFA", Json::text("fixture-ad-id"));
        reply.set("LMT", Json::text("off"));
    } else if ((mode == "privacy-consent" || mode == "privacy-acr") &&
               uri == "com.webos.settingsservice/getSystemSettings") {
        Json flags = mode == "privacy-acr"
            ? Json::parse(R"({"acrAllowed":false,"acrOnAllowed":false,"acrAdAllowed":true,"generalTermsAllowed":false})")
            : Json::parse(R"({"acrAllowed":true,"acrOnAllowed":false,"acrAdAllowed":true,"generalTermsAllowed":false})");
        Json documents = Json::parse(
            R"({"region":"GB","eulaList":[{"id":"acr-doc","accepted":true},{"id":"other-doc","accepted":true}]})");
        std::ifstream priorCalls(detailPath.c_str());
        std::string line;
        while (std::getline(priorCalls, line)) {
            const Json call = Json::parse(line);
            if (call["uri"].string() !=
                "com.webos.settingsservice/setSystemSettings")
                continue;
            const Json update = call["payload"]["settings"];
            if (update["eulaStatus"].isObject())
                flags = update["eulaStatus"];
            if (update["eulaInfoNetwork"].isObject())
                documents = update["eulaInfoNetwork"];
        }
        Json settings = Json::object();
        for (const Json &requested : callPayload["keys"].items()) {
            if (requested.string() == "eulaStatus")
                settings.set("eulaStatus", flags);
            else if (requested.string() == "eulaInfoNetwork")
                settings.set("eulaInfoNetwork", documents);
        }
        reply.set("returnValue", Json::flag(true));
        reply.set("settings", settings);
    } else if (mode == "media-controls" &&
               uri == "com.webos.service.acb/getForegroundAppInfo") {
        Json player = Json::object();
        const std::string state = environment("CLEANTV_FAKE_LUNA_PLAY_STATE");
        const std::string type = environment("CLEANTV_FAKE_LUNA_PLAYER_TYPE");
        player.set("playStateNow", Json::text(state.empty() ? "playing" : state));
        player.set("playerType", Json::text(type.empty() ? "MSE" : type));
        player.set("isFullScreen", Json::flag(true));
        Json acbs = Json::array();
        acbs.add(player);
        reply.set("acbs", acbs);
    } else if (mode == "media-idle" &&
               uri == "com.webos.service.acb/getForegroundAppInfo") {
        reply.set("acbs", Json::array());
    } else if (mode == "home-unavailable" &&
               uri == "com.webos.applicationManager/launch" &&
               callPayload["id"].string() == "com.webos.app.home") {
        reply.set("returnValue", Json::flag(false));
        reply.set("errorText", Json::text("App does not exist"));
    } else if (mode == "quick-access" &&
               uri == "com.webos.audio/setVolume" &&
               callPayload["volume"].number() == 0) {
        reply.set("returnValue", Json::flag(false));
        reply.set("errorText", Json::text("Current Scenario doesn't support volume"));
    } else if (mode == "quick-access" &&
               uri == "com.webos.service.networkinput/test/sendKeyCode" &&
               callPayload["keyCode"].number() == 115) {
        reply.set("returnValue", Json::flag(false));
    } else if (mode == "quick-access" &&
               uri == "com.webos.service.settings/setSystemSettings" &&
               callPayload["category"].string() == "sound" &&
               callPayload["settings"]["soundOutput"].string() == "optical") {
        reply.set("returnValue", Json::flag(false));
    } else if (mode == "quick-access" &&
               uri == "com.webos.service.tvpower/power/powerOff" &&
               callPayload["reason"].string() == "remoteKey") {
        reply.set("returnValue", Json::flag(false));
        reply.set("errorText", Json::text("initial power transition pending"));
    } else if (mode == "quick-access" &&
               uri == "com.webos.service.tvpower/power/powerOff" &&
               callPayload["reason"].string() == "localKey") {
        reply.set("returnValue", Json::flag(false));
        reply.set("errorText", Json::text("com.webos.service.tvpower/power is busy"));
    } else if (mode == "quick-access" &&
               uri == "com.webos.service.tvpower/power/powerOn") {
        reply.set("returnValue", Json::flag(false));
        reply.set("errorText", Json::text("power-on request refused"));
    } else if (mode == "quick-access" &&
               uri == "com.webos.service.systemservice/time/getSystemTime") {
        // A valid clock, so the ad blocker's wait for the clock servers (the ads tier has one
        // host that waits) ends at its first look and does not poll through the test.
        reply.set("returnValue", Json::flag(true));
        reply.set("timeValid", Json::flag(true));
        reply.set("systemTimeSource", Json::text("sdp"));
    } else if (access(environment("CLEANTV_FAKE_NO_HOME_APP").c_str(), F_OK) == 0 &&
               uri == "com.webos.applicationManager/getAppInfo" &&
               callPayload["id"].string() == "com.webos.app.home") {
        // webOS 3-5 has no Home app.
        reply.set("returnValue", Json::flag(false));
    } else {
        reply.set("returnValue", Json::flag(true));
        reply.set("uri", Json::text(uri));
        if (startsWith(uri, "com.webos.settingsservice/") ||
            startsWith(uri, "com.palm.systemservice/"))
            reply.set("legacy", Json::flag(true));
    }
    if (mode == "adblock" &&
        uri == "com.webos.settingsservice/getSystemSettings" &&
        callPayload["category"].string() == "option") {
        Json settings = Json::object();
        settings.set("smartServiceCountryCode2", Json::text("US"));
        reply.set("returnValue", Json::flag(true));
        reply.set("settings", settings);
    }
    if (reply["returnValue"].boolean() &&
        (stateGroupsMode || mode == "remote-battery" ||
         mode == "mqtt-discovery")) {
        if (uri == "com.webos.service.settings/getSystemSettings") {
            Json settings = Json::object();
            settings.set("backlight", Json::text("75"));
            if (mode == "mqtt-discovery") {
                settings.set("soundOutput", Json::text("tv_speaker"));
                settings.set("soundMode", Json::text("standard"));
            }
            reply.set("settings", settings);
        } else if (uri == "com.webos.service.tvpower/power/getPowerState") {
            reply.set("state", Json::text("Active"));
        } else if (uri == "com.webos.applicationManager/getForegroundAppInfo") {
            const Json foreground = readJsonFile(
                environment("CLEANTV_FAKE_LUNA_FOREGROUND_FILE"));
            reply.set("appId", Json::text(foreground["appId"].string(
                "com.webos.app.netflix")));
        } else if (uri == "com.webos.service.audio/master/getVolume") {
            Json status = Json::object();
            status.set("volume", Json::numeric(22));
            status.set("muteStatus", Json::flag(false));
            status.set("soundOutput", Json::text("tv_speaker"));
            reply.set("volumeStatus", status);
        } else if (uri == "com.webos.service.acb/getForegroundAppInfo") {
            Json players = Json::array();
            Json player = Json::object();
            player.set("playStateNow", Json::text("playing"));
            player.set("playerType", Json::text("MSE"));
            player.set("isFullScreen", Json::flag(true));
            players.add(player);
            reply.set("acbs", players);
        } else if (mode == "mqtt-discovery" &&
                   uri == "com.webos.applicationManager/listApps") {
            Json apps = Json::array();
            Json youtube = Json::object();
            youtube.set("id", Json::text("youtube.leanback.v4"));
            youtube.set("title", Json::text("YouTube"));
            youtube.set("visible", Json::flag(true));
            apps.add(youtube);
            Json netflix = Json::object();
            netflix.set("id", Json::text("netflix"));
            netflix.set("title", Json::text("Netflix"));
            netflix.set("visible", Json::flag(true));
            netflix.set("iconColor", Json::text("#AbC"));
            apps.add(netflix);
            reply.set("apps", apps);
        } else if (mode == "mqtt-discovery" &&
                   uri == "com.webos.service.settings/getSystemSettingValues" &&
                   callPayload["category"].string() == "sound") {
            Json values = Json::object();
            Json arrayExt = Json::array();
            for (const char *id : {"tv_speaker", "tv_speakerbar", "external_optical",
                                   "external_arc", "bt_soundbar", "mobile_phone",
                                   "lineout", "headphone", "tv_speaker_headphone",
                                   "tv_speaker_bluetooth", "tv_speaker_external_arc"}) {
                Json output = Json::object();
                output.set("value", Json::text(id));
                output.set("visible", Json::flag(true));
                output.set("active", Json::flag(true));
                arrayExt.add(output);
            }
            values.set("arrayExt", arrayExt);
            reply.set("values", values);
        } else if (mode == "mqtt-discovery" &&
                   uri == "com.webos.service.settings/getSystemSettingDesc") {
            Json results = Json::array();
            for (const Json &key : callPayload["keys"].items()) {
                if (key.string() != "soundMode")
                    continue;
                Json description = Json::object();
                description.set("key", Json::text("soundMode"));
                Json values = Json::object();
                Json arrayExt = Json::array();
                for (size_t index = 0; index < 3; ++index) {
                    const char *ids[] = {"standard", "movie", "news"};
                    Json item = Json::object();
                    item.set("value", Json::text(ids[index]));
                    if (index == 2)
                        item.set("visible", Json::flag(false));
                    arrayExt.add(item);
                }
                values.set("arrayExt", arrayExt);
                description.set("values", values);
                results.add(description);
            }
            reply.set("results", results);
        } else if (mode == "mqtt-discovery" &&
                   uri == "com.webos.service.settings/getSystemSettingValues") {
            Json values = Json::object();
            Json arrayExt = Json::array();
            Json hdrGame = Json::object();
            hdrGame.set("value", Json::text("hdrGame"));
            hdrGame.set("visible", Json::flag(true));
            hdrGame.set("active", Json::flag(true));
            arrayExt.add(hdrGame);
            Json cinema = Json::object();
            cinema.set("value", Json::text("cinema"));
            cinema.set("visible", Json::flag(true));
            cinema.set("active", Json::flag(false));
            arrayExt.add(cinema);
            Json hiddenMode = Json::object();
            hiddenMode.set("value", Json::text("vivid"));
            hiddenMode.set("visible", Json::flag(false));
            hiddenMode.set("active", Json::flag(true));
            arrayExt.add(hiddenMode);
            values.set("arrayExt", arrayExt);
            reply.set("values", values);
        }
    } else if (reply["returnValue"].boolean() && mode == "quick-access") {
        if (uri == "com.webos.service.oledepl/getGlobalStressReduction" ||
            uri == "com.webos.service.oledepl/getTemporalPeakControl") {
            const bool isGsr = uri ==
                "com.webos.service.oledepl/getGlobalStressReduction";
            const std::string settingUri = isGsr
                ? "com.webos.service.oledepl/setGlobalStressReduction"
                : "com.webos.service.oledepl/setTemporalPeakControl";
            bool enabled = false;
            std::ifstream priorCalls(detailPath.c_str());
            std::string line;
            while (std::getline(priorCalls, line)) {
                const Json call = Json::parse(line);
                const Json candidate = call["payload"]["enable"];
                if (call["uri"].string() == settingUri &&
                    candidate.isBoolean())
                    enabled = candidate.boolean();
            }
            reply.set("enable", Json::flag(enabled));
            if (isGsr)
                reply.set("stressCount", Json::numeric(17));
        } else if (uri == "com.webos.settingsservice/getSystemSettings") {
            bool hasServiceMenuFlag = false;
            bool serviceMenuFlag = false;
            std::ifstream priorCalls(detailPath.c_str());
            std::string line;
            while (std::getline(priorCalls, line)) {
                const Json call = Json::parse(line);
                const Json candidate =
                    call["payload"]["settings"]["svcMenuFlag"];
                if (call["uri"].string() ==
                        "com.webos.settingsservice/setSystemSettings" &&
                    candidate.isBoolean()) {
                    hasServiceMenuFlag = true;
                    serviceMenuFlag = candidate.boolean();
                }
            }
            Json settings = Json::object();
            if (hasServiceMenuFlag)
                settings.set("svcMenuFlag", Json::flag(serviceMenuFlag));
            reply.set("settings", settings);
        } else if (uri == "com.webos.service.config/getConfigs") {
            Json preload = Json::array();
            Json home = Json::object();
            home.set("id", Json::text("com.webos.app.home"));
            home.set("isEnabled", Json::flag(true));
            preload.add(home);
            Json input = Json::object();
            input.set("id", Json::text("com.webos.app.hdmi1"));
            input.set("isEnabled", Json::flag(true));
            preload.add(input);
            Json netflix = Json::object();
            netflix.set("id", Json::text("netflix"));
            netflix.set("isEnabled", Json::flag(true));
            netflix.set("requiredMemory", Json::numeric(100));
            preload.add(netflix);
            Json airplay = Json::object();
            airplay.set("id", Json::text("airplay"));
            airplay.set("isEnabled", Json::flag(false));
            preload.add(airplay);
            Json configs = Json::object();
            configs.set("com.webos.service.preloadmanager.supportAppList", preload);
            reply.set("configs", configs);
        } else if (uri == "com.webos.service.settings/getSystemSettings") {
            Json settings = Json::object();
            for (unsigned key = 1; key <= 9; ++key) {
                Json value = Json::object();
                value.set("id", Json::text(key == 4 ? "youtube" : ""));
                value.set("params", Json::object());
                settings.set("magicNum" + std::to_string(key), value);
            }
            if (callPayload["category"].string() == "time") {
                // A test names the stored timer settings in a file it rewrites between calls.
                const Json stored = readJsonFile(
                    environment("CLEANTV_FAKE_TIME_SETTINGS_FILE"));
                if (stored.isObject()) {
                    for (const std::string &key : stored.keys())
                        settings.set(key, stored[key]);
                } else {
                    settings.set("onTimerEnable", Json::text("on"));
                    settings.set("onTimerAppId",
                                 Json::text("com.webos.app.livetv"));
                    settings.set("onTimerChannel", Json::text("noChannel"));
                }
            }
            // The ad and promotion switches, on. Live Promotion is one this TV does not report.
            for (const Json &key : callPayload["keys"].items())
                if (key.string() == "screenSaverAd" || key.string() == "homePromotion" ||
                    key.string() == "contentRecommendation" || key.string() == "aiNudge" ||
                    key.string() == "aiSettingsNudge")
                    settings.set(key.string(), Json::text("on"));
            reply.set("settings", settings);
            if (callPayload["category"].string() == "picture") {
                Json dimension = Json::object();
                dimension.set("input", Json::text(previousPictureReads == 0 ? "hdmi2" : "gallery"));
                reply.set("dimension", dimension);
            }
        } else if (uri == "com.webos.service.audio/master/getVolume") {
            Json status = Json::object();
            // A B8 on HDMI ARC with nothing answering never reports the new route.
            const bool soundMoved = previousSoundOutputWrite &&
                                    environment("CLEANTV_FAKE_LUNA_SOUND_STUCK") != "1";
            status.set("soundOutput", Json::text(soundMoved ? "external_optical" : "tv_speaker"));
            status.set("adjustVolume", Json::flag(!soundMoved));
            status.set("externalDeviceControl", Json::flag(soundMoved));
            reply.set("volumeStatus", status);
        } else if (uri == "com.webos.service.tvpower/power/getPowerState") {
            reply.set("state", Json::text("Active"));
        } else if (uri == "com.webos.applicationManager/listApps") {
            Json apps = Json::array();
            Json youtube = Json::object();
            youtube.set("id", Json::text("youtube"));
            youtube.set("title", Json::text("YouTube"));
            youtube.set("visible", Json::flag(true));
            apps.add(youtube);
            Json netflix = Json::object();
            netflix.set("id", Json::text("netflix"));
            netflix.set("title", Json::text("Netflix"));
            netflix.set("visible", Json::flag(true));
            apps.add(netflix);
            Json hidden = Json::object();
            hidden.set("id", Json::text("com.webos.app.self-diagnosis"));
            hidden.set("visible", Json::flag(false));
            apps.add(hidden);
            reply.set("apps", apps);
        } else if (uri == "com.webos.service.eim/getAllInputStatus") {
            Json devices = Json::array();
            Json device = Json::object();
            device.set("id", Json::text("HDMI_2"));
            device.set("label", Json::text("Apple TV"));
            devices.add(device);
            reply.set("devices", devices);
        }
    } else if (reply["returnValue"].boolean() && mode == "state-reconnect" &&
               uri == "com.webos.applicationManager/getForegroundAppInfo") {
        reply.set("appId", Json::text(loggedCallsToUri > 1 ? "com.webos.app.youtube"
                                                       : "com.webos.app.netflix"));
    } else if (reply["returnValue"].boolean() && mode == "audio-unknown-method" &&
               uri == "com.webos.audio/getVolume") {
        reply.set("volume", Json::numeric(17));
        reply.set("muted", Json::flag(true));
        reply.set("scenario", Json::text("mastervolume_tv_speaker"));
    } else if (reply["returnValue"].boolean() && mode == "media-acb-absent" &&
               uri == "com.webos.media/getForegroundAppInfo") {
        Json windows = Json::array();
        Json player = Json::object();
        player.set("playState", Json::text("paused"));
        player.set("type", Json::text("media"));
        windows.add(player);
        reply.set("foregroundAppInfo", windows);
    }
    // The stats read's device detection (it asks for the firmware too).
    if (reply["returnValue"].boolean() && mode == "mqtt-discovery" &&
        uri == "com.webos.service.tv.systemproperty/getSystemProperties" &&
        callPayload["keys"][1].string() == "firmwareVersion") {
        reply.set("modelName", Json::text("OLED65B3PUA"));
        reply.set("firmwareVersion", Json::text("33.31.75"));
        reply.set("sdkVersion", Json::text("10.3.2"));
    }
    if (reply["returnValue"].boolean() && mode == "mqtt-discovery" &&
        uri == "com.webos.service.config/getConfigs") {
        Json configs = Json::object();
        Json bluetooth = Json::array();
        bluetooth.add(Json::text("btsound"));
        bluetooth.add(Json::text("bluetoothPlusTvSpeaker"));
        configs.set("system.supportBluetoothFeatures", bluetooth);
        configs.set("tv.model.supportHeadPhone", Json::flag(true));
        configs.set("tv.model.supportOpticalJack", Json::text("On"));
        configs.set("tv.model.supportAudioLineOut", Json::flag(true));
        configs.set("tv.model.supportWiSA", Json::flag(false));
        configs.set("com.webos.service.wowplay.supportWowCast", Json::flag(true));
        reply.set("configs", configs);
    }
    if (subscription) {
        if (stateGroupsMode &&
            uri == "com.webos.applicationManager/getForegroundAppInfo") {
            const std::string foregroundPath =
                environment("CLEANTV_FAKE_LUNA_FOREGROUND_FILE");
            std::string previous = reply["appId"].string();
            std::cout << reply.dump() << '\n' << std::flush;
            while (getppid() == parent) {
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                const Json foreground = readJsonFile(foregroundPath);
                const std::string current = foreground["appId"].string(
                    "com.webos.app.netflix");
                if (current == previous) continue;
                previous = current;
                reply.set("appId", Json::text(current));
                std::cout << reply.dump() << '\n' << std::flush;
            }
            return 0;
        }
        if (mode == "state-reconnect") {
            std::cout << reply.dump() << '\n' << std::flush;
            return 0;
        }
        if (mode == "subscription" && reply["returnValue"].boolean()) {
            reply.set("count", Json::numeric(1));
            std::cout << reply.dump() << '\n' << std::flush;
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            reply.set("count", Json::numeric(2));
            std::cout << reply.dump() << '\n' << std::flush;
            return holdSubscription(parent);
        }
        if (mode == "subscription-pretty") {
            // SurfaceManager prints indented JSON even without -f; a brace sits
            // inside a string and the first write ends inside the object.
            const std::string pretty =
                "{\n    \"foregroundAppInfo\": [\n        {\n            \"appId\": \"test}\\\"app\",\n"
                "            \"displayId\": 0\n        }\n    ],\n    \"returnValue\": true\n}";
            std::cout << pretty.substr(0, 31) << std::flush;
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            std::cout << pretty.substr(31) << "\n{\"returnValue\":true,\"count\":2}\n" << std::flush;
            return holdSubscription(parent);
        }
        if (mode == "subscription-drop") {
            reply.set("count", Json::numeric(1));
            std::cout << reply.dump() << '\n';
            return 0;
        }
        std::cout << reply.dump() << '\n' << std::flush;
        return holdSubscription(parent);
    }
    std::cout << reply.dump() << '\n';
    return 0;
}
