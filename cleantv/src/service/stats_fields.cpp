#include "service/stats_fields.hpp"
#include "core/text.hpp"
#include "core/js_values.hpp"
#include "domain/names.hpp"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>

namespace cleantv {
namespace service {
namespace {
// parseInt(value, 10) with a fallback for NaN.
long long toInt(const Json &value, long long fallback) {
    std::string text = value.isString() ? value.string()
        : value.isNumber() ? compactNumber(value.number(), 0) : std::string();
    size_t at = 0;
    while (at < text.size() && std::isspace(static_cast<unsigned char>(text[at]))) ++at;
    bool negative = false;
    if (at < text.size() && (text[at] == '-' || text[at] == '+')) negative = text[at++] == '-';
    if (at >= text.size() || !std::isdigit(static_cast<unsigned char>(text[at]))) return fallback;
    long long n = 0;
    while (at < text.size() && std::isdigit(static_cast<unsigned char>(text[at])) && n < (1LL << 50))
        n = n * 10 + (text[at++] - '0');
    return negative ? -n : n;
}

std::string pad2(long long v) {
    return (v < 10 ? "0" : "") + std::to_string(v);
}

bool isNumber(const Json &value) { return value.isNumber(); }

std::vector<std::string> strings(const Json &array) {
    std::vector<std::string> out;
    if (array.isArray())
        for (const Json &item : array.items())
            if (item.isString()) out.push_back(item.string());
    return out;
}

const char *const kSoundOutOrder[] = {
    "tv_speaker", "external_optical", "tv_external_speaker", "external_arc",
    "tv_speaker_external_arc", "bt_soundbar", "tv_speaker_bluetooth", "wow_cast",
    "tv_speaker_wow_cast", "lineout", "headphone", "usb_speaker", "tv_speaker_headphone",
    "mobile_phone", "wisa_speaker"};

bool soundOutputHidden(const std::string &id, const Json &cfg) {
    // Never on LG's menu, or offered only with a soundbar or WOWCAST connected
    // (which is not read here): listed only while in use.
    static const char *const kNever[] = {
        "tv_speaker_optical_arc", "tv_speakerbar", "builtin_soundbar", "tv_speakerbar_headphone",
        "bt_audio", "tv_speaker_external_arc", "tv_speaker_wow_cast"};
    for (const char *never : kNever)
        if (id == never) return true;
    const std::vector<std::string> bluetooth = strings(cfg["system.supportBluetoothFeatures"]);
    const bool haveBluetooth = cfg["system.supportBluetoothFeatures"].isArray();
    const std::vector<std::string> profile = strings(cfg["profile.list"]);
    const bool haveProfile = cfg["profile.list"].isArray();
    const auto says = [&cfg](const char *key, bool value) {
        return cfg.has(key) && cfg[key].isBoolean() && cfg[key].boolean() == value;
    };
    if (id == "bt_soundbar") return haveBluetooth && !contains(bluetooth, "btsound");
    if (id == "tv_speaker_bluetooth")
        return haveBluetooth && !contains(bluetooth, "bluetoothPlusTvSpeaker");
    if (id == "lineout")
        return says("tv.model.supportAudioLineOut", false) || says("tv.model.supportHeadPhone", false);
    if (id == "headphone" || id == "tv_speaker_headphone")
        return says("tv.model.supportHeadPhone", false);
    if (id == "external_optical" || id == "tv_external_speaker")
        return cfg.has("tv.model.supportOpticalJack") &&
               !(cfg["tv.model.supportOpticalJack"].isString() &&
                 cfg["tv.model.supportOpticalJack"].string() == "On");
    if (id == "wisa_speaker")
        return !(cfg["tv.model.supportWiSA"].isBoolean() && cfg["tv.model.supportWiSA"].boolean());
    if (id == "wow_cast")
        return !(cfg["com.webos.service.wowplay.supportWowCast"].isBoolean() &&
                 cfg["com.webos.service.wowplay.supportWowCast"].boolean());
    if (id == "usb_speaker")
        return !(haveProfile && contains(profile, "gaming") && contains(profile, "usbSoundOutput"));
    return false;
}

std::string formatSoundOutput(const std::string &output) {
    if (output.empty()) return "TV Speaker";
    return names::soundOutput(output).isObject() ? names::soundOutput(output)["display"].string()
                                                 : output;
}

long long daysMask(const Json &mask) { return toInt(mask, 0); }

Json timerFrom(const Json &s, const std::string &prefix) {
    if (!s.has(prefix + "Enable") || !s.has(prefix + "Hour")) return Json();
    const long long hour = toInt(s[prefix + "Hour"], 0) % 24;
    const long long minute = toInt(s[prefix + "Minute"], 0);
    Json days = Json::array();
    const long long mask = daysMask(s[prefix + "Weekday"]);
    for (int day = 0; day < 7; ++day)
        if (mask & (1LL << day)) days.add(Json::numeric(day));
    Json timer = Json::object();
    timer.set("enabled", Json::flag(s[prefix + "Enable"].isString() &&
                                    s[prefix + "Enable"].string() == "on"));
    timer.set("time", Json::text(pad2(hour) + ":" + pad2(minute)));
    timer.set("days", days);
    return timer;
}
} // namespace

std::string statsVolumeControl(const Json &vs, const Json &sound) {
    if (vs.isObject() && vs["adjustVolume"].isBoolean()) {
        if (vs["adjustVolume"].boolean() ||
            (vs["volumeSyncable"].isBoolean() ? vs["volumeSyncable"].boolean()
                                              : javascriptTruthy(vs["volumeSyncable"])))
            return "level";
        return javascriptTruthy(vs["externalDeviceControl"]) ? "steps" : "none";
    }
    if (sound.isObject() && isNumber(sound["volume"]) && sound["volume"].number() < 0) {
        const std::string scenario = javascriptTruthy(sound["scenario"])
            ? javascriptString(sound["scenario"]) : std::string();
        return scenario.find("arc") != std::string::npos ? "steps" : "none";
    }
    return "level";
}

std::string statsSoundRoute(const Json &vs, const Json &sound) {
    if (vs.isObject() && javascriptTruthy(vs["soundOutput"])) return javascriptString(vs["soundOutput"]);
    if (sound.isObject() && javascriptTruthy(sound["scenario"])) return javascriptString(sound["scenario"]);
    return std::string();
}

std::string statsAudioOutput(const Json &vs, const Json &sound) {
    if (vs.isObject() && javascriptTruthy(vs["soundOutput"]))
        return formatSoundOutput(javascriptString(vs["soundOutput"]));
    if (sound.isObject() && javascriptTruthy(sound["scenario"])) {
        std::string scenario = javascriptString(sound["scenario"]);
        if (scenario.compare(0, 13, "mastervolume_") == 0) scenario = scenario.substr(13);
        return formatSoundOutput(scenario);
    }
    return "Internal";
}

std::vector<std::string> statsOfferedSoundOutputs(const Json &values, const Json &cfgValue,
                                                  const std::string &current) {
    const Json cfg = cfgValue.isObject() ? cfgValue : Json::object();
    std::vector<std::string> offered;
    if (values.isArray())
        for (const Json &value : values.items()) {
            if (!value.isObject() || !value["value"].isString() ||
                !javascriptTruthy(value["visible"]) || !javascriptTruthy(value["active"]))
                continue;
            const std::string id = value["value"].string();
            if (contains(offered, id)) continue;
            if (id == current || !soundOutputHidden(id, cfg)) offered.push_back(id);
        }
    if (offered.empty()) return offered;
    if (!current.empty() && !contains(offered, current)) offered.push_back(current);
    const size_t orderSize = sizeof(kSoundOutOrder) / sizeof(kSoundOutOrder[0]);
    std::vector<std::pair<size_t, std::string>> keyed;
    for (size_t i = 0; i < offered.size(); ++i) {
        size_t at = orderSize + i;
        for (size_t k = 0; k < orderSize; ++k)
            if (offered[i] == kSoundOutOrder[k]) at = k;
        keyed.push_back({at, offered[i]});
    }
    std::stable_sort(keyed.begin(), keyed.end(),
                     [](const std::pair<size_t, std::string> &a,
                        const std::pair<size_t, std::string> &b) { return a.first < b.first; });
    std::vector<std::string> sorted;
    for (const auto &entry : keyed) sorted.push_back(entry.second);
    return sorted;
}

Json statsTimersFromSettings(const Json &settings) {
    if (!settings.isObject()) return Json();
    Json on = timerFrom(settings, "onTimer");
    const Json off = timerFrom(settings, "offTimer");
    Json out = Json::object();
    if (on.valid()) {
        // Switched on by the timer, LG switches the TV off again after two hours
        // without a button press, while this is on.
        if (settings.has("autoOff2HourOnTimer"))
            on.set("autoOff", Json::flag(settings["autoOff2HourOnTimer"].isString() &&
                                         settings["autoOff2HourOnTimer"].string() == "on"));
        out.set("on", on);
    }
    if (off.valid()) out.set("off", off);
    return on.valid() || off.valid() ? out : Json();
}

Json inputSourceApps(const Json &raw) {
    std::vector<std::pair<std::string, Json>> entries;
    std::map<std::string, bool> seen;
    if (raw.isArray())
        for (const Json &app : raw.items()) {
            const std::string id = app["id"].string();
            const bool hidden = app["visible"].isBoolean() && !app["visible"].boolean();
            if (id.empty() || (hidden && id != "com.webos.app.livetv") ||
                id.compare(0, 23, "com.webos.app.container") == 0 || seen[id])
                continue;
            seen[id] = true;
            const std::string title = app["title"].string().empty() ? id : app["title"].string();
            Json entry = Json::object();
            entry.set("id", Json::text(id));
            entry.set("title", Json::text(title));
            entry.set("system", Json::flag(app["systemApp"].boolean()));
            const std::string key = lower(title);
            entries.push_back({key, entry});
        }
    std::stable_sort(entries.begin(), entries.end(),
                     [](const std::pair<std::string, Json> &a, const std::pair<std::string, Json> &b) {
                         return a.first < b.first;
                     });
    Json list = Json::array();
    for (const auto &entry : entries) list.add(entry.second);
    return list;
}

Json inputSourcePorts(const Json &devices) {
    std::vector<std::pair<double, Json>> ports;
    if (devices.isArray())
        for (const Json &device : devices.items()) {
            const std::string appId = device["appId"].string();
            if (appId.empty()) continue;
            const double port = device["port"].number(static_cast<double>(ports.size() + 1));
            Json entry = Json::object();
            entry.set("appId", Json::text(appId));
            entry.set("label", Json::text(device["label"].string().empty()
                ? "HDMI " + compactNumber(port) : device["label"].string()));
            entry.set("connected", Json::flag(device["connected"].boolean()));
            ports.push_back({port, entry});
        }
    std::stable_sort(ports.begin(), ports.end(),
                     [](const std::pair<double, Json> &a, const std::pair<double, Json> &b) {
                         return a.first < b.first;
                     });
    Json list = Json::array();
    for (const auto &port : ports) list.add(port.second);
    return list;
}

} // namespace service
} // namespace cleantv
