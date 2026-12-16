#include "service/control_commands.hpp"
#include "core/text.hpp"
#include "core/json.hpp"
#include "domain/names.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

namespace cleantv {
namespace service {
namespace {
// A number, or text that is only one: MQTT payloads are text ("40", "40.0").
bool numberFrom(const Json &value, double &number) {
    if (value.isNumber()) {
        number = value.number();
        return std::isfinite(number);
    }
    if (!value.isString())
        return false;
    const std::string text = trim(value.string());
    if (text.empty() || text.find_first_not_of("0123456789+-.eE") != std::string::npos)
        return false;
    char *end = nullptr;
    number = std::strtod(text.c_str(), &end);
    return *end == '\0' && std::isfinite(number);
}

long clampedInteger(const Json &value, long fallback, long minimum, long maximum) {
    double number = 0;
    if (!numberFrom(value, number))
        return fallback;
    return static_cast<long>(std::max<double>(minimum, std::min<double>(maximum, std::trunc(number))));
}
} // namespace

int controlVolumeTarget(const Json &value) {
    return static_cast<int>(clampedInteger(value, 10, 0, 100));
}

int controlVolumeStep(const Json &value) {
    return static_cast<int>(clampedInteger(value, 1, -100, 100));
}

bool controlMuteTarget(const Json &value) {
    if (value.isBoolean())
        return value.boolean();
    if (value.isNumber())
        return value.number() == 1;
    if (!value.isString())
        return false;
    return value.string() == "true" || value.string() == "ON" || value.string() == "1";
}

MuteRoute controlMuteRoute(const Json &volumeStatus, bool target) {
    const Json output = volumeStatus["soundOutput"];
    const Json muted = volumeStatus["muteStatus"];
    if (!output.isString() || !muted.isBoolean())
        return MuteRoute::SetMuted;
    const std::string &id = output.string();
    if (id != "bt_soundbar" && id != "tv_speaker_bluetooth" &&
        id != "tv_speaker_bt_surround")
        return MuteRoute::SetMuted;
    return muted.boolean() == target ? MuteRoute::AlreadySet : MuteRoute::RemoteKey;
}

std::string controlToastMessage(const Json &value) {
    const std::string text = scalarText(value);
    return firstCharacters(text.empty() ? std::string("hello") : text, 120);
}

int controlRemoteKeyCode(const Json &value) {
    const std::string key = lower(trim(scalarText(value)));
    if (key == "up") return 103;
    if (key == "down") return 108;
    if (key == "left") return 105;
    if (key == "right") return 106;
    if (key == "ok") return 28;
    if (key == "back") return 412;
    if (key == "settings") return 139;
    return 0;
}

bool controlRemoteHome(const Json &value) {
    return lower(trim(scalarText(value))) == "home";
}

int controlMediaKeyCode(const Json &value, const std::string &playState,
                        const std::string &playerType) {
    if (!value.isString())
        return 0;
    const std::string &key = value.string();
    if (key == "play") return 207;
    if (key == "pause") return 119;
    if (key == "stop") return 128;
    if (key == "fastForward" || key == "fastforward") return 208;
    if (key == "rewind") return 168;
    if (key == "playPause" || key == "playpause")
        return playState == "playing" && playerType != "external input" ? 119 : 207;
    return 0;
}

std::string controlPictureModeTarget(const Json &value) {
    return trim(scalarText(value));
}

bool controlEnergySavingTarget(const Json &value, std::string &target) {
    target = lower(trim(scalarText(value)));
    return target == "auto" || target == "off" || target == "min" || target == "med" ||
           target == "max" || target == "screen_off";
}

bool controlBacklightTarget(const Json &value, int &target) {
    double number = 0;
    if (!numberFrom(value, number))
        return false;
    const double rounded = std::floor(number + 0.5);
    if (rounded < 0 || rounded > 100)
        return false;
    target = static_cast<int>(rounded);
    return true;
}

bool controlIndicatorLightTarget(const Json &value) {
    if (value.isBoolean())
        return value.boolean();
    if (!value.isString())
        return false;
    return value.string() == "on" || value.string() == "ON" ||
           value.string() == "true";
}

bool controlLogoDimmingTarget(const Json &value, std::string &target) {
    target = lower(trim(scalarText(value)));
    return names::logoDimming().has(target);
}

bool controlSleepTimerTarget(const Json &value, std::string &target) {
    target = value.valid() ? trim(scalarText(value)) : "off";
    return target == "off" || target == "10" || target == "30" ||
           target == "60" || target == "90" || target == "120";
}

std::string sleepTimerStepFromRemaining(const Json &reply) {
    // A running timer answers {"sleepTimeMinute":9,"sleepTimeSecond":58}, an
    // idle one {"sleepTimeSecond":0} (webOS 11.2): the seconds are the part
    // left over from the minutes, not the whole.
    if (!reply["returnValue"].boolean() || !reply["sleepTimeSecond"].isNumber())
        return std::string();
    const double minutes = reply["sleepTimeMinute"].isNumber()
        ? reply["sleepTimeMinute"].number() : 0;
    const double total = minutes * 60 + reply["sleepTimeSecond"].number();
    if (total <= 0)
        return "off";
    // LG's own menu offers longer timers than Home Assistant's list; those show as 120.
    for (const int step : {10, 30, 60, 90})
        if (total <= step * 60)
            return std::to_string(step);
    return "120";
}

bool controlPowerTimerChange(const Json &value, PowerTimerChange &change,
                             std::string &error) {
    change = PowerTimerChange();
    change.settings = Json::object();
    error.clear();
    const Json timerValue = value["timer"];
    if (!value.isObject() || !timerValue.isString() ||
        (timerValue.string() != "on" && timerValue.string() != "off")) {
        error = "timer must be on or off";
        return false;
    }

    change.timer = timerValue.string();
    const std::string prefix = change.timer + "Timer";
    change.enableKey = prefix + "Enable";
    if (value.has("time")) {
        const Json timeValue = value["time"];
        const std::string text = scalarText(timeValue);
        const size_t colon = text.find(':');
        const size_t hourLength = colon;
        bool shape = colon != std::string::npos && hourLength >= 1 && hourLength <= 2 &&
                     text.size() == colon + 3;
        for (size_t i = 0; shape && i < text.size(); ++i) {
            if (i == colon)
                continue;
            if (text[i] < '0' || text[i] > '9')
                shape = false;
        }
        const int hour = shape ? std::atoi(text.substr(0, colon).c_str()) : -1;
        const int minute = shape ? std::atoi(text.substr(colon + 1, 2).c_str()) : -1;
        if (!shape || hour < 0 || hour > 23 || minute < 0 || minute > 59) {
            error = "the time must be HH:MM, from 00:00 to 23:59";
            return false;
        }
        change.settings.set(prefix + "Hour", Json::text(std::to_string(hour)));
        change.settings.set(prefix + "Minute", Json::text(std::to_string(minute)));
    }
    if (value.has("days")) {
        const Json days = value["days"];
        if (!days.isArray()) {
            error = "days must be a list of 0 (Sunday) to 6 (Saturday)";
            return false;
        }
        int mask = 0;
        for (const Json &day : days.items()) {
            if (!day.isNumber() || day.number() < 0 || day.number() > 6 ||
                std::floor(day.number()) != day.number()) {
                error = "days must be a list of 0 (Sunday) to 6 (Saturday)";
                return false;
            }
            mask |= 1 << static_cast<int>(day.number());
        }
        change.settings.set(prefix + "Weekday", Json::text(std::to_string(mask)));
    }

    change.enabledProvided = value.has("enabled");
    const Json enabled = value["enabled"];
    change.enable = enabled.isBoolean() && enabled.boolean();
    change.disable = enabled.isBoolean() && !enabled.boolean();
    if (change.settings.keys().empty() && !change.enabledProvided) {
        error = "nothing to change";
        return false;
    }
    return true;
}

std::string controlAppId(const Json &value) {
    return trim(scalarText(value));
}

std::string controlSoundOutputTarget(const Json &value) {
    return trim(scalarText(value));
}

std::string controlSoundOutputAlias(const std::string &target) {
    if (target == "optical") return "external_optical";
    if (target == "external_optical") return "optical";
    if (target == "tv_speaker") return "internal";
    if (target == "internal") return "tv_speaker";
    return std::string();
}

bool soundOutputUsesBluetooth(const std::string &target) {
    return target == "bt_soundbar" || target == "tv_speaker_bluetooth" ||
           target == "tv_speaker_bt_surround";
}

namespace {
bool a2dpConnected(const Json &device) {
    for (const Json &profile : device["connectedProfiles"].items())
        if (profile.string() == "a2dp") return true;
    return false;
}
} // namespace

std::vector<BluetoothAudioDevice> pairedBluetoothAudio(const Json &deviceStatus) {
    std::vector<BluetoothAudioDevice> devices;
    for (const Json &device : deviceStatus["devices"].items()) {
        bool sink = false;
        for (const Json &serviceClass : device["serviceClasses"].items())
            if (serviceClass["mnemonic"].string() == "A2DP-sink") sink = true;
        if (!sink || !device["paired"].isBoolean() || !device["paired"].boolean() ||
            !hasText(device["address"]))
            continue;
        BluetoothAudioDevice entry;
        entry.address = device["address"].string();
        entry.name = hasText(device["name"]) ? device["name"].string() : entry.address;
        entry.connected = a2dpConnected(device);
        devices.push_back(entry);
    }
    return devices;
}

BluetoothSpeaker bluetoothSpeaker(const Json &deviceStatus, const std::string &preferred) {
    BluetoothSpeaker speaker;
    for (const Json &device : deviceStatus["devices"].items())
        if (a2dpConnected(device)) {
            speaker.connected = true;
            return speaker;
        }
    for (const BluetoothAudioDevice &device : pairedBluetoothAudio(deviceStatus))
        if (speaker.address.empty() || device.address == preferred)
            speaker.address = device.address;
    return speaker;
}

bool volumeScenarioUnsupported(const Json &reply) {
    const std::string error = lower(reply["errorText"].string());
    return error.find("current scenario doesn't support") != std::string::npos;
}

} // namespace service
} // namespace cleantv
