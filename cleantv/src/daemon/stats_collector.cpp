#include "daemon/stats_collector.hpp"
#include "core/text.hpp"
#include "core/files.hpp"
#include "domain/names.hpp"
#include "service/control_commands.hpp"
#include "core/js_values.hpp"
#include "service/stats_fields.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <sstream>

namespace cleantv {
namespace daemon {
namespace {
// Two reads this close together share one: only the /proc readings are made each time, and LG's
// own services are cached for 3 s or more below.
const long long kStatsReuseMs = 400;
// A TTL at or under the telemetry interval is a Luna call per publish: on a C6 (webOS 11.2)
// one read started about 14, and reading every 10 s cost 1.4% of a core. Every TV app or MQTT
// write drops the whole cache (HttpFrontDoor::handle, executeMqttControl), so the longer TTLs
// below only bound a change made on the TV itself.
//
// While a subscription group delivers, its change events drop the reads it covers
// (HttpFrontDoor::expireStats): the TTL only bounds a missed event.
const long long kLiveReadTtlMs = 60000;
const long long kLivePowerTtlMs = 30000;
// Picture settings and the mode list while the picture group delivers. Shorter than the other
// live reads: the modes follow the dynamic range of what plays (Netflix in Dolby Vision reads
// dynamicRange dolbyHdr), and whether the settings subscription speaks on that switch alone was
// not seen.
const long long kLivePictureTtlMs = 30000;
// What the owner sets in LG's menus (lights, Wake on LAN, LG logo, device detection, Always
// Ready). LG's Settings is an app, so leaving it drops these reads (expireStats, "application").
const long long kOwnerSettingsTtlMs = 300000;
// The Wi-Fi network, the inputs' names and the sound outputs offered change when something is
// plugged in, joined or renamed; minutes late misleads no control.
const long long kSlowTtlMs = 300000;
// Whether a Bluetooth audio device is connected; an audio event drops it as well, since
// switching to or from one moves the volume.
const long long kBluetoothTtlMs = 120000;
// The app list, the largest reply (over 100 kB with many apps). An install or removal through
// the server, and a change of foreground app (an app installed from LG's store is opened to be
// used), drop it.
const long long kAppsScanMs = 600000;

const char *const kSettings = "com.webos.service.settings/getSystemSettings";

bool returnedFalse(const Json &reply) {
    return reply.isObject() && reply["returnValue"].isBoolean() && !reply["returnValue"].boolean();
}

// A reply that exists and has not said it failed.
bool good(const Json &reply) { return reply.isObject() && !returnedFalse(reply); }

Json settingsRequest(const char *category, std::initializer_list<const char *> keys = {}) {
    Json request = Json::object();
    request.set("category", Json::text(category));
    if (keys.size()) {
        Json list = Json::array();
        for (const char *key : keys) list.add(Json::text(key));
        request.set("keys", list);
    }
    return request;
}

std::string socArchName(const std::string &raw) {
    size_t a = 0, b = raw.size();
    while (a < b && raw[a] == '_') ++a;
    while (b > a && raw[b - 1] == '_') --b;
    std::string key = raw.substr(a, b - a);
    if (key.empty()) return std::string();
    key = upper(key);
    static const struct { const char *key; const char *name; } kArch[] = {
        {"O22", "Alpha 9 Gen 5 (O22)"}, {"O20", "Alpha 9 Gen 3 (O20)"}, {"O18", "Alpha 9 Gen 1 (O18)"},
        {"M16P", "Alpha 7 (M16P)"}, {"M16PLUS", "Alpha 7 (M16P)"}};
    for (const auto &entry : kArch)
        if (key == entry.key) return entry.name;
    return key;
}

bool isScreenSaverState(const Json &powerState) {
    return powerState.isObject() && powerState["raw"].isString() &&
           names::powerState(powerState["raw"])["display"].string() ==
               names::powerState(Json::text("Screen Saver"))["display"].string();
}


int toInt(const Json &value, int fallback) {
    if (value.isNumber()) return static_cast<int>(value.number());
    if (value.isString()) {
        const std::string text = value.string();
        char *end = nullptr;
        const long parsed = std::strtol(text.c_str(), &end, 10);
        return end != text.c_str() ? static_cast<int>(parsed) : fallback;
    }
    return fallback;
}
} // namespace

StatsCollector::StatsCollector(StatsDeps deps) : deps_(std::move(deps)) {
    hardware_.set("webos", Json());
    hardware_.set("socArch", Json());
    hardware_.set("ram", Json());
    hardware_.set("refreshRate", Json());
    hardware_.set("eyeSensor", Json());
    hardware_.set("cell", Json());
    hardware_.set("tconFirmware", Json());
    hardware_.set("tconModule", Json());
}

bool StatsCollector::cached(const std::string &uri, const Json &payload, long long ttlMs,
                            Json &reply) {
    const std::string key = uri + "|" + (payload.valid() ? payload.dump() : "{}");
    const long long now = deps_.nowMs();
    const auto hit = cache_.find(key);
    if (hit != cache_.end()) {
        const long long age = now - hit->second.at;
        if (age >= 0 && age < ttlMs) {
            reply = hit->second.reply;
            return true;
        }
    }
    Json answer;
    if (!deps_.luna(uri, payload.valid() ? payload : Json::object(), answer)) {
        reply = Json();
        return false;
    }
    // Only a real answer is worth pinning; a failed read should be retried.
    if (answer.isObject()) cache_[key] = Cached{now, answer};
    reply = answer;
    return true;
}

// A live group's last answer is the reply the call would get, so while it delivers no luna-send
// is needed; otherwise the read is cached for ttlMs.
bool StatsCollector::liveOrCached(const std::string &uri, long long ttlMs, Json &reply) {
    const Json live = deps_.liveReply ? deps_.liveReply(uri) : Json();
    if (live.isObject()) {
        reply = live;
        return true;
    }
    return cached(uri, Json::object(), ttlMs, reply);
}

long long StatsCollector::liveTtl(const std::string &group, long long pollMs, long long liveMs) {
    return deps_.liveGroup && deps_.liveGroup(group) ? liveMs : pollMs;
}

// A collection holds mutex_ for its whole run, which can take seconds on a cold
// TV; the callers of these (a control write, a live event) must not wait on it.
// They note the invalidation and the next collection applies it, and one that
// ran meanwhile does not keep its result.
void StatsCollector::expire() {
    std::lock_guard<std::mutex> lock(pendingMutex_);
    pending_.expire = true;
}

void StatsCollector::clearCache() {
    std::lock_guard<std::mutex> lock(pendingMutex_);
    pending_.expire = true;
    pending_.clear = true;
}

void StatsCollector::forget(const std::vector<std::string> &substrings) {
    std::lock_guard<std::mutex> lock(pendingMutex_);
    pending_.expire = true;
    if (substrings.empty()) pending_.forgetAll = true;
    else pending_.forget.insert(pending_.forget.end(), substrings.begin(), substrings.end());
}

void StatsCollector::forgetInstalledApps() {
    std::lock_guard<std::mutex> lock(pendingMutex_);
    pending_.apps = true;
}

void StatsCollector::noteVolumeRefused() {
    std::lock_guard<std::mutex> lock(pendingMutex_);
    pending_.expire = true;
    pending_.volumeRefused = true;
}

void StatsCollector::applyPending() {
    Pending taken;
    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        std::swap(taken, pending_);
    }
    if (taken.expire) lastStats_ = Json();
    if (taken.clear) {
        lastAppsScan_ = 0;
        lastLightSensorProbe_ = 0;
    }
    if (taken.apps) lastAppsScan_ = 0;
    if (taken.volumeRefused) {
        haveVolumeRefusedRoute_ = !lastSoundRoute_.empty();
        volumeRefusedRoute_ = lastSoundRoute_;
    }
    if (taken.forgetAll) cache_.clear();
    for (auto it = cache_.begin(); it != cache_.end() && !taken.forget.empty();) {
        bool drop = false;
        for (const std::string &match : taken.forget)
            if (it->first.find(match) != std::string::npos) drop = true;
        it = drop ? cache_.erase(it) : std::next(it);
    }
}

Json StatsCollector::discoveryInputs() const {
    std::lock_guard<std::mutex> lock(deviceMutex_);
    return discoveryShared_.valid() ? Json::parse(discoveryShared_.dump()) : Json();
}

Json StatsCollector::deviceIdentity() {
    {
        std::unique_lock<std::mutex> collecting(mutex_, std::try_to_lock);
        if (collecting.owns_lock() && !deviceDetected_ && deps_.luna) detectDevice();
    }
    Json source;
    {
        std::lock_guard<std::mutex> lock(deviceMutex_);
        if (deviceShared_.valid()) source = Json::parse(deviceShared_.dump());
    }
    if (!source.valid() && deps_.config) source = deps_.config()["device"];
    Json out = Json::object();
    out.set("id", javascriptTruthy(source["id"]) ? source["id"] : Json::text("lg_tv"));
    out.set("name", javascriptTruthy(source["name"]) ? source["name"] : Json::text("LG webOS TV"));
    return out;
}

void StatsCollector::detectHardware() {
    const std::string environment = readTrimmed(rooted(deps_.systemRoot, "/var/luna/preferences/environmentCondition"));
    if (!environment.empty()) {
        const Json env = Json::parse(environment);
        if (env.isObject()) {
            std::string board = env["boardTypeStr"].string();
            if (board.empty()) board = env["socChip"].string();
            if (board.empty()) board = readTrimmed(rooted(deps_.systemRoot, "/proc/lg/base/chip_name"));
            if (!board.empty()) {
                const std::string arch = socArchName(board);
                if (!arch.empty()) hardware_.set("socArch", Json::text(arch));
            }
        }
    }
    if (!javascriptTruthy(hardware_["socArch"])) {
        const std::string chip = readTrimmed(rooted(deps_.systemRoot, "/proc/lg/base/chip_name"));
        if (!chip.empty()) hardware_.set("socArch", Json::text(socArchName(chip)));
    }
    Json cell;
    if (deps_.luna("com.webos.service.panelcontroller/getOledCellInfo", Json::object(), cell) &&
        cell["cellInfo"].valid() && javascriptTruthy(cell["cellInfo"]))
        hardware_.set("cell", cell["cellInfo"]);
    Json tcon;
    if (deps_.luna("com.webos.service.panelcontroller/getOledTconInfo", Json::object(), tcon) &&
        tcon["tconParamForInstart"].isObject()) {
        const Json info = tcon["tconParamForInstart"];
        hardware_.set("tconFirmware", javascriptTruthy(info["tconFpgaFirmwareVer"])
            ? info["tconFpgaFirmwareVer"] : Json());
    }
}

void StatsCollector::detectDevice() {
    if (deviceDetected_) return;
    Json request = Json::object();
    Json keys = Json::array();
    for (const char *key : {"modelName", "firmwareVersion"})
        keys.add(Json::text(key));
    request.set("keys", keys);
    Json reply;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (deps_.luna("com.webos.service.tv.systemproperty/getSystemProperties", request, reply) &&
            javascriptTruthy(reply["modelName"]))
            break;
    }
    const Json config = deps_.config()["device"];
    Json device = config.isObject() ? config : Json::object();
    // What the server filled in at start: the TV's own name for the model, unless
    // the owner gave one.
    if (javascriptTruthy(reply["modelName"])) {
        const std::string model = javascriptString(reply["modelName"]);
        const std::string configuredModel = javascriptTruthy(device["model"])
            ? javascriptString(device["model"]) : std::string();
        if (configuredModel.empty() || configuredModel == "OLED65B8SLC" || configuredModel == "webOS TV")
            device.set("model", Json::text(model));
        const std::string configuredName = javascriptTruthy(device["name"])
            ? javascriptString(device["name"]) : std::string();
        if (configuredName.empty() || configuredName == "LG webOS TV" || configuredName == "LG OLED B8 TV")
            device.set("name", Json::text("LG " + model));
        if (javascriptTruthy(reply["firmwareVersion"]))
            device.set("sw_version", reply["firmwareVersion"]);
    }
    if (!javascriptTruthy(device["name"])) device.set("name", Json::text("LG webOS TV"));
    if (!javascriptTruthy(device["model"])) device.set("model", Json::text("webOS TV"));
    device_ = device;
    {
        std::lock_guard<std::mutex> lock(deviceMutex_);
        deviceShared_ = Json::parse(device.dump());
    }
    detectHardware();
    deviceDetected_ = true;
}

Json StatsCollector::remoteInfo(const Json &system) {
    Json file = system["remote"].isObject() ? system["remote"] : lastRemoteFacts_;
    if (!file.isObject()) return Json();
    lastRemoteFacts_ = file;
    return Json::object({{"battery", file["battery"]}});
}

void StatsCollector::refreshInputNames() {
    const long long now = deps_.nowMs();
    if (now - lastInputScan_ < kSlowTtlMs && inputNames_.keys().size() > 0) return;
    Json reply;
    if (!deps_.luna("com.webos.service.eim/getAllInputStatus", Json::object(), reply)) return;
    if (!reply["devices"].isArray() || reply["devices"].size() == 0) return;
    sourcePorts_ = service::inputSourcePorts(reply["devices"]);
    for (const Json &device : reply["devices"].items()) {
        const Json key = names::hdmiKeyForPortId(device["id"].string());
        if (!key.isString()) continue;
        inputNames_.set(key.string(), javascriptTruthy(device["label"])
            ? device["label"] : Json::text(names::input(key.string())["display"].string()));
        const std::string shortId = javascriptTruthy(device["appId"])
            ? names::shortAppId(device["appId"].string()) : key.string();
        if (shortId != key.string()) inputAliases_.set(shortId, key);
    }
    lastInputScan_ = now;
}

// The installed apps: their titles name the app in front, and the visible ones
// are the Input select's apps.
void StatsCollector::readInstalledApps() {
    const long long now = deps_.nowMs();
    if (sourceApps_.size() > 0 && now >= lastAppsScan_ && now - lastAppsScan_ < kAppsScanMs) return;
    const auto listed = [](const Json &reply) {
        return reply["launchPoints"].isArray() ? reply["launchPoints"]
            : reply["apps"].isArray() ? reply["apps"] : Json();
    };
    Json reply;
    Json raw;
    if (deps_.luna("com.webos.applicationManager/listApps", Json::object(), reply)) raw = listed(reply);
    if (!raw.isArray() || raw.size() == 0) {
        Json points;
        if (!deps_.luna("com.webos.applicationManager/listLaunchPoints", Json::object(), points)) return;
        raw = listed(points);
        if (!raw.isArray()) return;
    }
    for (const Json &app : raw.items())
        if (app.isObject() && javascriptTruthy(app["id"]) && javascriptTruthy(app["title"]))
            appTitles_.set(javascriptString(app["id"]), Json::text(javascriptString(app["title"])));
    sourceApps_ = service::inputSourceApps(raw);
    lastAppsScan_ = deps_.nowMs();
}

void StatsCollector::readPictureModes() {
    Json request = Json::object();
    request.set("category", Json::text("picture"));
    request.set("key", Json::text("pictureMode"));
    Json reply;
    (void)cached("com.webos.service.settings/getSystemSettingValues", request,
                 liveTtl("picture", 10000, kLivePictureTtlMs), reply);
    Json modes = Json::array();
    const Json values = reply["values"]["arrayExt"];
    if (values.isArray())
        for (const Json &value : values.items())
            if (value["visible"].isBoolean() && value["visible"].boolean() &&
                !(value["active"].isBoolean() && !value["active"].boolean())) {
                modes.add(Json::object({{"value", value["value"]}}));
            }
    if (modes.size() > 0) lastPictureModes_ = modes;
}

void StatsCollector::readSoundOutputs(const std::string &current) {
    Json valuesRequest = Json::object();
    valuesRequest.set("category", Json::text("sound"));
    valuesRequest.set("key", Json::text("soundOutput"));
    Json values;
    (void)cached("com.webos.service.settings/getSystemSettingValues", valuesRequest,
                 liveTtl("audio", 60000, kSlowTtlMs), values);
    Json configRequest = Json::object();
    Json configNames = Json::array();
    for (const char *name : {"tv.model.supportHeadPhone", "tv.model.supportOpticalJack",
                             "tv.model.supportAudioLineOut", "tv.model.supportWiSA",
                             "system.supportBluetoothFeatures",
                             "com.webos.service.wowplay.supportWowCast", "profile.list"})
        configNames.add(Json::text(name));
    configRequest.set("configNames", configNames);
    Json configs;
    (void)cached("com.webos.service.config/getConfigs", configRequest, 300000, configs);
    const std::vector<std::string> ids = service::statsOfferedSoundOutputs(
        values["values"]["arrayExt"], configs["configs"], current);
    if (ids.empty()) return;
    Json list = Json::array();
    for (const std::string &id : ids) list.add(Json::text(id));
    lastSoundOutputs_ = list;
}

bool StatsCollector::media(Json &out) {
    const Json live = deps_.liveMedia ? deps_.liveMedia() : Json();
    if (live.isObject()) {
        out = live;
        return true;
    }
    Json idle = Json::object();
    idle.set("state", Json::text("idle"));
    const auto fromMediaService = [&]() {
        Json reply;
        if (!cached("com.webos.media/getForegroundAppInfo", Json::object(), 4000, reply) ||
            !good(reply) || !reply["foregroundAppInfo"].isArray())
            return false;
        for (const Json &app : reply["foregroundAppInfo"].items()) {
            if (!javascriptTruthy(app["playState"])) continue;
            out = Json::object();
            out.set("state", Json::text(javascriptString(app["playState"])));
            return true;
        }
        out = idle;
        return true;
    };
    Json acb;
    const bool answered = cached("com.webos.service.acb/getForegroundAppInfo", Json::object(), 4000, acb);
    const Json pipe = answered && acb["acbs"].isArray() ? acb["acbs"][0] : Json();
    if (pipe.isObject() && javascriptTruthy(pipe["playStateNow"])) {
        out = Json::object();
        out.set("state", Json::text(javascriptString(pipe["playStateNow"])));
        return true;
    }
    if (answered && good(acb) && acb["acbs"].isArray()) {
        out = idle;
        return true;
    }
    return fromMediaService();
}

bool StatsCollector::probeLightSensor(Json &out) {
    const long long now = deps_.nowMs();
    if (!hasLightSensor_ && lightSensorFailures_ >= 3 && now - lastLightSensorProbe_ < 600000) {
        out.set("lightSensor", Json());
        return true;
    }
    lastLightSensorProbe_ = now;
    Json reply;
    (void)cached("com.webos.service.tv.display/getLightSensorData", Json::object(), 30000, reply);
    if (!reply.isObject() || returnedFalse(reply)) ++lightSensorFailures_;
    else lightSensorFailures_ = 0;
    Json lux;
    for (const Json &datum : reply["sensorData"].items()) {
        const std::string property = datum["property"].string();
        if (property == "visibleLuminance" || property == "luminance")
            if (datum["value"].isNumber() && datum["value"].number() != 65535) lux = datum["value"];
    }
    if (lux.valid()) {
        Json sensor = Json::object();
        sensor.set("lux", lux);
        out.set("lightSensor", sensor);
        hasLightSensor_ = true;
    } else {
        out.set("lightSensor", Json());
    }
    return true;
}

namespace {
Json hdmiFact(const Json &facts, int receiver) {
    return facts.isArray() && receiver >= 0 && receiver < 4 ? facts[static_cast<size_t>(receiver)] : Json();
}

} // namespace

Json StatsCollector::readPowerState() {
    // In LG's Always Ready display the TV is switched off to the user, but
    // power/getPowerState still reads "Active"; only power2 has a sub state for it.
    bool alwaysReadyShowing = false;
    if (alwaysReadyScreenOn_) {
        Json power2;
        alwaysReadyShowing = deps_.luna("com.webos.service.tvpower/power2/getPowerState", Json::object(), power2) &&
                             power2["sub state"].isString() &&
                             power2["sub state"].string() == "always on display";
    }
    Json power;
    {
        const std::string uri = "com.webos.service.tvpower/power/getPowerState";
        if (deps_.liveGroup && deps_.liveGroup("power")) (void)liveOrCached(uri, kLivePowerTtlMs, power);
        else (void)deps_.luna(uri, Json::object(), power);
    }
    std::string rawPower = power.isObject()
        ? (javascriptTruthy(power["state"]) ? javascriptString(power["state"])
           : javascriptTruthy(power["processing"]) ? javascriptString(power["processing"])
                                                            : std::string())
        : std::string();
    if (alwaysReadyShowing && rawPower == "Active") rawPower = "Always Ready";
    // No answer is not "off": left out, the live state keeps what it last knew.
    Json powerState;
    if (!rawPower.empty()) {
        const Json mapped = names::powerState(Json::text(rawPower));
        powerState = Json::object();
        powerState.set("raw", Json::text(rawPower));
        powerState.set("systemOn", mapped["systemOn"]);
        powerState.set("screenOn", mapped["screenOn"]);
    }
    return powerState;
}

// A Bluetooth audio device connected: choosing it without one opens the TV's
// pairing prompt.
void StatsCollector::readBluetoothAudio() {
    Json bluetooth;
    if (cached("com.webos.service.bluetooth2/device/getStatus", Json::object(),
               liveTtl("audio", 60000, kBluetoothTtlMs), bluetooth) &&
        good(bluetooth) && bluetooth["devices"].isArray()) {
        bool any = false;
        for (const Json &device : bluetooth["devices"].items()) {
            const Json profiles = device["connectedProfiles"];
            if (!profiles.isArray() || profiles.size() == 0) continue;
            const long long deviceClass = static_cast<long long>(
                device["classOfDevice"].isNumber() ? device["classOfDevice"].number()
                : device["classOfDevice"].isString() ? std::strtod(device["classOfDevice"].string().c_str(), nullptr)
                                                     : 0);
            if (((deviceClass >> 8) & 0x1f) == 4) any = true;
        }
        btAudio_ = any;
        btAudioKnown_ = true;
    }
}

Json StatsCollector::systemFacts(const Json &system) {
    const Json cpuInfo = system["cpu"].isObject() ? system["cpu"] : Json::object();
    Json coreLoads = cpuInfo["coreLoads"].isArray() ? cpuInfo["coreLoads"] : Json::array();
    const Json window = cpuInfo["statsWindow"].isObject() ? cpuInfo["statsWindow"] : Json::parse("{\"cores\":{},\"overall\":null}");
    {
        std::vector<std::pair<int, std::string>> measured;
        for (const std::string &core : window["cores"].keys())
            measured.push_back({std::atoi(core.c_str()), core});
        std::sort(measured.begin(), measured.end());
        if (!measured.empty()) {
            coreLoads = Json::array();
            for (const auto &core : measured) coreLoads.add(window["cores"][core.second]);
        }
    }
    const Json net = system["net"];
    const Json rate = net.isObject() && net.has("rate") ? net["rate"] : Json();
    const Json engine = system["pictureEngine"];
    Json engineInfo;
    if (engine.isObject()) {
        engineInfo = Json::object();
        engineInfo.set("colorimetry", engine["colorimetry"]);
        engineInfo.set("hdr_mode", engine["hdr_mode"]);
    }
    const double uptime = system["uptime"].number(0);

    Json out = Json::object();
    out.set("ok", Json::flag(true));
    if (javascriptTruthy(hardware_["cell"])) {
        Json silicon = Json::object();
        silicon.set("cell", hardware_["cell"]);
        silicon.set("tcon_firmware", hardware_["tconFirmware"]);
        out.set("panel_silicon", silicon);
    } else {
        out.set("panel_silicon", Json());
    }
    out.set("remote", remoteInfo(system));
    out.set("temp", system["temp"]);
    if (window["overall"].isNumber()) {
        out.set("load", window["overall"]);
    } else if (coreLoads.size() > 0) {
        double sum = 0;
        for (const Json &load : coreLoads.items()) sum += load.number();
        out.set("load", Json::numeric(std::floor(sum / static_cast<double>(coreLoads.size()) + 0.5)));
    } else {
        out.set("load", cpuInfo["currentLoad"]);
    }
    out.set("mem", system["mem"]);
    out.set("swap", system["swap"]);
    {
        const long long computed = deps_.nowMs() - static_cast<long long>(uptime * 1000);
        if (std::llabs(computed - bootEpoch_) > 30000) bootEpoch_ = computed;
        out.set("bootTime", Json::text(deps_.isoTime(bootEpoch_)));
    }
    out.set("wifi", system["wifi"]);
    out.set("net", rate);
    out.set("emmc", system["emmc"]);
    out.set("gpuMhz", system["gpuMhz"]);
    out.set("appStorage", system["appStorage"]);
    out.set("signal", Json());
    out.set("hdmi_diag", Json());
    out.set("picture_engine", engineInfo);
    return out;
}

// The whole category, for the sleep timer and LG's On and Off Timers.
void StatsCollector::addTimers(Json &out) {
    Json time;
    (void)cached(kSettings, settingsRequest("time"), 30000, time);
    // The countdown lives in tvReservationAgent; the sleepTimer setting
    // stays "off" while a timer runs (webOS 11.2), so it is only the answer
    // where the agent has no such method.
    Json remaining;
    (void)cached("com.webos.service.tvReservationAgent/timer/sleep/getRemainTime",
                 Json::object(), 30000, remaining);
    std::string sleepStep = service::sleepTimerStepFromRemaining(remaining);
    if (sleepStep.empty())
        sleepStep = javascriptTruthy(time["settings"]["sleepTimer"])
            ? javascriptString(time["settings"]["sleepTimer"]) : "off";
    out.set("sleepTimer", Json::text(sleepStep));
    const Json timers = service::statsTimersFromSettings(
        time.isObject() && !returnedFalse(time) ? time["settings"] : Json());
    if (timers.valid()) out.set("powerTimers", timers);
    if (time.isObject() && !returnedFalse(time)) powerTimersSeen_ = timers.valid() ? timers : Json::object();
}

void StatsCollector::addOwnerSettings(Json &out) {
    {
        Json options;
        (void)cached(kSettings, settingsRequest("option", {"standByLight", "logoLight"}),
                     liveTtl("application", 60000, kOwnerSettingsTtlMs), options);
        const Json settings = options["settings"].isObject() ? options["settings"] : Json::object();
        Json lights = Json::object();
        lights.set("standby", Json::flag(settings["standByLight"].isString() && settings["standByLight"].string() == "on"));
        lights.set("logo", Json::flag(settings["logoLight"].isString() && settings["logoLight"].string() == "on"));
        out.set("lights", lights);
    }
    {
        // Read for readPowerState(): only with Always Ready's screen on does it ask power2.
        Json life;
        (void)cached(kSettings, settingsRequest("general", {"lifeOnScreenMode"}),
                     liveTtl("application", 60000, kOwnerSettingsTtlMs), life);
        const Json mode = good(life) ? life["settings"]["lifeOnScreenMode"] : Json();
        if (javascriptTruthy(mode)) alwaysReadyScreenOn_ = javascriptString(mode) != "off";
    }
    // Local dimming is an LCD backlight's: an OLED panel has none to report.
    if (!(deps_.isOled && deps_.isOled())) {
        Json dimming;
        (void)cached("com.webos.service.tv.display/getDimmingStatus", Json::object(), 15000, dimming);
        out.set("dimming", javascriptTruthy(dimming["status"]) ? dimming["status"] : Json());
    } else {
        out.set("dimming", Json());
    }
    probeLightSensor(out);
}

void StatsCollector::addSound(Json &out) {
    Json sound;
    (void)cached("com.webos.audio/getSoundOut", Json::object(), liveTtl("audio", 10000, kLiveReadTtlMs), sound);
    if (sound.isObject()) {
        // A reply without a level leaves the key out, as it does in JS.
        if (sound["volume"].valid()) out.set("volume", sound["volume"]);
        out.set("muted", Json::flag(javascriptTruthy(sound["muted"])));
    }
    Json vs;
    if (masterVolumeSupported_ != 0) {
        Json reply;
        const std::string uri = "com.webos.service.audio/master/getVolume";
        if (deps_.liveGroup && deps_.liveGroup("audio")) (void)liveOrCached(uri, kLiveReadTtlMs, reply);
        else (void)cached(uri, Json::object(), 10000, reply);
        const std::string errorText = lower(reply["errorText"].string());
        if (errorText.find("unknown method") != std::string::npos ||
            errorText.find("unknown service") != std::string::npos)
            masterVolumeSupported_ = 0;
        if (good(reply) && reply["volumeStatus"].isObject()) {
            vs = reply["volumeStatus"];
            masterVolumeSupported_ = 1;
        }
    }
    // With an eARC soundbar controlling the volume, getSoundOut reports 0 and the
    // newer service has the soundbar's level.
    if (vs.isObject()) {
        if (vs["volume"].isNumber()) out.set("volume", vs["volume"]);
        if (vs["muteStatus"].isBoolean()) out.set("muted", vs["muteStatus"]);
    }
    if (sound.isObject() || vs.isObject())
        out.set("audio_output", Json::text(service::statsAudioOutput(vs, sound)));
    {
        const std::string route = service::statsSoundRoute(vs, sound);
        lastSoundRoute_ = route;
        if (haveVolumeRefusedRoute_ && volumeRefusedRoute_ != route) haveVolumeRefusedRoute_ = false;
        const std::string control = haveVolumeRefusedRoute_ ? "none" : service::statsVolumeControl(vs, sound);
        out.set("volume_control", Json::text(control));
        if (control != "level") out.set("volume", Json());
    }
    {
        Json soundSettings;
        (void)cached(kSettings, settingsRequest("sound", {"soundOutput", "soundMode"}),
                     liveTtl("audio", 15000, kLiveReadTtlMs), soundSettings);
        std::string rawSound = "tv_speaker";
        if (javascriptTruthy(soundSettings["settings"]["soundOutput"]))
            rawSound = javascriptString(soundSettings["settings"]["soundOutput"]);
        else if (sound.isObject() && javascriptTruthy(sound["scenario"]))
            rawSound = javascriptString(sound["scenario"]);
        Json soundOut = Json::object();
        soundOut.set("output", Json::text(names::soundOutput(rawSound)["display"].string()));
        soundOut.set("output_raw", Json::text(rawSound));
        soundOut.set("bt_audio", btAudioKnown_ ? Json::flag(btAudio_) : Json());
        soundOut.set("mode", javascriptTruthy(soundSettings["settings"]["soundMode"])
            ? soundSettings["settings"]["soundMode"] : Json::text("standard"));
        // The format of what is playing: the last answer goes out and the next is
        // asked for behind it.
        if (lastSoundInput_.valid()) soundOut.set("input", lastSoundInput_);
        {
            Json property;
            (void)cached("com.webos.service.audio/tv/getAudioInputProperty", Json::object(), 3000, property);
            if (property.isObject() && returnedFalse(property) &&
                lower(property["errorText"].string()).find("unknown method") != std::string::npos)
                soundFormatSupported_ = 0;
            if (good(property)) {
                soundFormatSupported_ = 1;
                const Json prop = property["audioInputProperty"].isArray() ? property["audioInputProperty"][0] : Json();
                const Json codec = prop.isObject() && javascriptTruthy(prop["codec"])
                    ? names::audioCodec(prop["codec"]) : Json();
                if (!codec.isObject()) {
                    lastSoundInput_ = Json();
                } else {
                    Json input = Json::object();
                    input.set("codec", codec["display"]);
                    input.set("codec_raw", Json::text(javascriptString(prop["codec"])));
                    const Json immersive = names::audioImmersive(prop["immersive"]);
                    if (immersive.isObject()) {
                        input.set("immersive", immersive["display"]);
                        input.set("immersive_raw", Json::text(javascriptString(prop["immersive"])));
                    }
                    lastSoundInput_ = input;
                }
            }
        }
        readSoundOutputs(rawSound);
        out.set("sound", soundOut);
    }
}

// The player's state.
void StatsCollector::addMedia(Json &out) {
    Json player;
    if (media(player)) {
        if (player["state"].string() != "idle") {
            out.set("media", player);
            if (!(deps_.liveMedia && deps_.liveMedia().isObject()) && deps_.noteMediaSeen) deps_.noteMediaSeen();
        } else if (deps_.hasMediaState && deps_.hasMediaState()) {
            out.set("media", player);
        }
    }
}

// What is in front, and the signal on its HDMI input.
Json StatsCollector::addForeground(Json &out, const Json &powerState, bool screenSaver,
                                   const Json &receiverMap, const Json &facts) {
    Json app;
    {
        const std::string uri = "com.webos.applicationManager/getForegroundAppInfo";
        if (deps_.liveGroup && deps_.liveGroup("application")) (void)liveOrCached(uri, kLiveReadTtlMs, app);
        else (void)cached(uri, Json::object(), 4000, app);
    }
    const bool screenOff = screenSaver || (powerState.isObject() &&
        ((powerState["screenOn"].isBoolean() && !powerState["screenOn"].boolean()) ||
         lower(powerState["raw"].string()) == "off"));
    if (app.isObject() && javascriptTruthy(app["appId"])) {
        const std::string appId = javascriptString(app["appId"]);
        const std::string shortApp = names::shortAppId(appId, inputAliases_);
        out.set("app", Json::text(shortApp));
        out.set("app_id", Json::text(appId));
        const Json mapped = inputNames_[shortApp];
        const bool isInput = javascriptTruthy(mapped) && javascriptString(mapped) != shortApp;
        std::string title = javascriptTruthy(mapped) ? javascriptString(mapped)
            : javascriptTruthy(appTitles_[appId]) ? javascriptString(appTitles_[appId]) : shortApp;
        out.set("app_name", Json::text(title));
        out.set("display_title", Json::text(isInput ? names::inputTitle(shortApp, mapped) : title));
        const Json port = names::hdmiPort(shortApp);
        if (port.isNumber() && !screenOff) {
            const int number = static_cast<int>(port.number());
            const Json receiverValue = receiverMap[std::to_string(number)];
            Json signal, diag;
            if (receiverValue.isNumber()) {
                const int receiver = static_cast<int>(receiverValue.number());
                const Json fact = hdmiFact(facts, receiver);
                const Json t = fact.isObject() ? fact["timing"] : Json();
                if (t.isObject() && t["connected"].boolean()) {
                    if (t["width"].isNumber()) {
                        std::string text = compactNumber(t["width"].number()) + "x" + compactNumber(t["height"].number());
                        if (t["refreshHz"].isNumber()) text += " @ " + compactNumber(t["refreshHz"].number()) + "Hz";
                        signal = Json::text(text);
                    } else {
                        signal = Json::text("Connected");
                    }
                    if (fact["diagnosticConnected"].boolean()) {
                        const Json link = fact["link"].isObject() ? fact["link"] : Json::object();
                        diag = Json::object();
                        diag.set("phy_mode", javascriptTruthy(link["phy_mode"])
                            ? names::hdmiPhyMode(link["phy_mode"].string(), link["tmds_clock_khz"])["display"] : Json());
                        diag.set("chroma", javascriptTruthy(link["chroma"])
                            ? names::hdmiChroma(link["chroma"].string())["display"] : Json());
                        diag.set("hdcp", javascriptTruthy(link["hdcp"])
                            ? names::hdmiHdcp(link["hdcp"].string())["display"] : Json());
                        diag.set("allm", fact["allm"]);
                        diag.set("vrr", fact["vrr"]);
                    }
                }
            }
            out.set("signal", signal);
            out.set("hdmi_diag", diag);
        }
    }
    if (screenOff) {
        out.set("signal", Json());
        out.set("hdmi_diag", Json());
    }
    return app;
}

Json StatsCollector::addPicture(Json &out, const Json &app, const Json &powerState) {
    Json picture;
    (void)cached(kSettings,
                 settingsRequest("picture", {"backlight", "pictureMode", "screenShift", "logoLuminanceAdjust"}),
                 liveTtl("picture", 10000, kLivePictureTtlMs), picture);
    const std::string foregroundId = app.isObject() ? app["appId"].string() : std::string();
    const bool isGallery = (picture.isObject() && picture["dimension"]["input"].isString() &&
                            picture["dimension"]["input"].string() == "gallery") ||
        foregroundId.find("com.webos.app.gallery") == 0 || foregroundId.find("com.webos.app.igallery") == 0 ||
        foregroundId.find("com.webos.app.galleryplus") == 0;
    if (picture.isObject() && picture["settings"].isObject()) {
        const Json settings = picture["settings"];
        const Json rawRange = picture["dimension"]["dynamicRange"];
        const std::string rawMode = isGallery ? "gallery"
            : javascriptTruthy(settings["pictureMode"]) ? javascriptString(settings["pictureMode"]) : "standard";
        Json shape = Json::object();
        shape.set("dynamicRange", names::dynamicRange(javascriptTruthy(rawRange)
            ? javascriptString(rawRange) : std::string("sdr"))["display"]);
        shape.set("mode", names::pictureMode(rawMode)["display"]);
        shape.set("mode_raw", Json::text(rawMode));
        shape.set("backlight", Json::numeric(toInt(settings["backlight"], 50)));
        out.set("picture", shape);
    }
    {
        if (!isGallery) readPictureModes();
        readInstalledApps();
        Json privacy = Json::object();
        privacy.set("adblock", deps_.adBlock ? deps_.adBlock() : Json::object({{"enabled", Json::flag(false)}}));
        out.set("privacy", privacy);
        Json capabilities = Json::object();
        const bool oled = deps_.isOled && deps_.oledStats && deps_.isOled();
        capabilities.set("oled", Json::flag(oled));
        out.set("capabilities", capabilities);
        out.set("oled", oled ? deps_.oledStats(picture.isObject() ? picture["settings"] : Json(), powerState) : Json());
    }
    return picture;
}

void StatsCollector::shareDiscoveryInputs() {
    Json inputs = Json::object();
    Json device = Json::object();
    for (const char *key : {"name", "model", "sw_version"})
        if (javascriptTruthy(device_[key])) device.set(key, device_[key]);
    if (javascriptTruthy(hardware_["socArch"]))
        device.set("hw_version", hardware_["socArch"]);
    inputs.set("device", device);
    inputs.set("pictureModes", lastPictureModes_);
    inputs.set("soundOutputs", lastSoundOutputs_);
    inputs.set("apps", sourceApps_);
    inputs.set("inputs", sourcePorts_);
    std::lock_guard<std::mutex> lock(deviceMutex_);
    discoveryShared_ = Json::parse(inputs.dump());
}

Json StatsCollector::collect(const Json &system) {
    std::lock_guard<std::mutex> lock(mutex_);
    applyPending();
    const long long started = deps_.nowMs();
    if (lastStats_.valid() && started >= lastStatsAt_ && started - lastStatsAt_ < kStatsReuseMs)
        return lastStats_;
    if (!system["ok"].boolean()) return system;

    detectDevice();

    const Json powerState = readPowerState();
    // Off, the TV answers little and nothing it shows changes: the reading taken while it
    // was last on stands in for every Luna read but power, and the OLED counters are
    // read once more as it goes off (deps_.oledStats).
    const bool asleep = powerState.isObject() && powerState["systemOn"].isBoolean() &&
                        !powerState["systemOn"].boolean() && lastAwake_.isObject();

    if (!asleep) {
        readBluetoothAudio();
        refreshInputNames();
    }

    Json out = systemFacts(system);

    // The receiver behind each HDMI input.
    const Json receiverMap = deps_.hdmiReceiverMap ? deps_.hdmiReceiverMap() : Json::object();
    const Json facts = system["hdmiPortFacts"];

    const bool screenSaver = isScreenSaverState(powerState);
    out.set("screenSaver", Json::flag(screenSaver));
    if (asleep) {
        for (const std::string &key : lastAwake_.keys())
            if (!out.has(key)) out.set(key, lastAwake_[key]);
        // Nothing plays and no signal is shown while the TV is off.
        for (const char *key : {"media", "signal", "hdmi_diag"})
            out.set(key, Json());
        if (lastAwake_["capabilities"]["oled"].boolean())
            out.set("oled", deps_.oledStats(lastAwakePicture_, powerState));
        lastStats_ = out;
        lastStatsAt_ = deps_.nowMs();
        return out;
    }

    addTimers(out);
    addOwnerSettings(out);
    addSound(out);
    addMedia(out);
    const Json app = addForeground(out, powerState, screenSaver, receiverMap, facts);
    const Json picture = addPicture(out, app, powerState);

    bool invalidated;
    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        invalidated = pending_.expire;
    }
    shareDiscoveryInputs();
    if (!(powerState.isObject() && powerState["systemOn"].isBoolean() &&
          !powerState["systemOn"].boolean())) {
        lastAwake_ = out;
        lastAwakePicture_ = picture.isObject() ? picture["settings"] : Json();
    }
    // Something changed while this was read: it answers this request, not the next.
    if (!invalidated) {
        lastStats_ = out;
        lastStatsAt_ = deps_.nowMs();
    }
    return out;
}

} // namespace daemon
} // namespace cleantv
