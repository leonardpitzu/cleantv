#include "daemon/ha_discovery.hpp"
#include "domain/names.hpp"
#include <algorithm>
#include <cctype>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace cleantv {
namespace daemon {
namespace {

Json replaceTopicPrefix(const Json &value, const std::string &topicPrefix) {
    if (value.isObject()) {
        Json out = Json::object();
        const std::vector<std::string> keys = value.keys();
        for (const std::string &key : keys)
            out.set(key, replaceTopicPrefix(value[key], topicPrefix));
        return out;
    }
    if (value.isArray()) {
        Json out = Json::array();
        for (const Json &item : value.items())
            out.add(replaceTopicPrefix(item, topicPrefix));
        return out;
    }
    if (!value.isString())
        return value;

    std::string text = value.string();
    const std::string from = "tv/";
    const std::string to = topicPrefix + "/";
    size_t at = 0;
    while ((at = text.find(from, at)) != std::string::npos) {
        text.replace(at, from.size(), to);
        at += to.size();
    }
    return Json::text(text);
}

Json deviceFor(const Json &templateDevice, const Json &overrideDevice,
               const std::string &deviceId) {
    const Json base = replaceTopicPrefix(templateDevice, "tv");
    Json device = Json::object();
    for (const std::string &key : base.keys())
        device.set(key, overrideDevice.isObject() && overrideDevice.has(key)
            ? overrideDevice[key] : base[key]);
    if (overrideDevice.isObject())
        for (const std::string &key : overrideDevice.keys())
            if (!base.has(key))
                device.set(key, overrideDevice[key]);
    Json identifiers = Json::array();
    identifiers.add(Json::text(deviceId));
    device.set("identifiers", identifiers);
    return device;
}

void applyNamedSelect(Json &conf, const std::vector<std::string> &ids,
                      const Json &names, const std::string &stateExpression) {
    Json byId = Json::object();
    Json byName = Json::object();
    Json options = Json::array();
    for (const std::string &id : ids) {
        if (id.empty())
            continue;
        std::string name = names[id].string();
        if (name.empty())
            name = id;
        byId.set(id, Json::text(name));
        if (!byName.has(name)) {
            byName.set(name, Json::text(id));
            options.add(Json::text(name));
        }
    }
    conf.set("options", options);
    conf.set("command_template", Json::text(
        "{{ " + byName.dump(false) + ".get(value, value) }}"));
    conf.set("value_template", Json::text(
        "{{ " + byId.dump(false) + ".get(" + stateExpression + ", \"None\") }}"));
}

void applyPictureModes(Json &conf, const Json &requested) {
    static const char *const defaults[] = {
        "expert1", "expert2", "cinema", "game", "standard", "eco", "sports"
    };
    std::vector<std::string> ids;
    if (requested.isArray()) {
        for (const Json &mode : requested.items())
            if (mode["value"].isString())
                ids.push_back(mode["value"].string());
    }
    if (ids.empty())
        for (const char *id : defaults)
            ids.push_back(id);

    Json labels = Json::object();
    for (const std::string &id : ids)
        labels.set(id, names::pictureMode(id)["display"]);
    applyNamedSelect(conf, ids, labels,
        "((value_json.get('picture') or {}).get('mode_raw') if value_json.get('picture') else \"standard\")");
}

void applySoundOutputs(Json &conf, const Json &requested) {
    std::vector<std::string> ids;
    if (requested.isArray())
        for (const Json &output : requested.items())
            if (output.isString() && !output.string().empty())
                ids.push_back(output.string());
    if (ids.empty())
        ids = names::soundOutputs().keys();

    Json labels = Json::object();
    for (const std::string &id : ids)
        labels.set(id, names::soundOutput(id)["display"]);
    applyNamedSelect(conf, ids, labels,
        "((value_json.get('sound') or {}).get('output_raw') if value_json.get('sound') else \"tv_speaker\")");
}

// Bluetooth Reconnect: Off, or one of the paired speakers and headphones.
void applyBluetoothDevices(Json &conf, const Json &devices) {
    std::vector<std::string> ids{"off"};
    Json labels = Json::object({{"off", Json::text("Off")}});
    for (const Json &device : devices.items())
        if (device["address"].isString() && device["name"].isString()) {
            ids.push_back(device["address"].string());
            labels.set(device["address"].string(), device["name"]);
        }
    applyNamedSelect(conf, ids, labels, "(value_json.get('bluetooth_reconnect') or 'off')");
}

// The Input select: what can be put on screen, in the order a remote's input
// picker shows it. The HDMI ports with something plugged in, by the name the TV
// gives them; Live TV where the TV has a tuner app; the apps a viewer opens to
// watch or listen (third-party apps, and LG's browser and media players); Home.
// LG's utility apps (Camera, Apps, Multi View, Settings and the like), cleanTV
// and the Homebrew Channel are left out. Each entry appears once: a later one
// whose name is taken gets its id in brackets.
void applyInputList(Json &conf, const HaDiscoveryOptions &options) {
    static const char *const watchableLgApps[] = {
        "com.webos.app.browser", "com.webos.app.mediadiscovery",
        "com.webos.app.photovideo", "com.webos.app.lgchannels"
    };
    static const char *const leftOut[] = {
        "io.github.leonardpitzu.cleantv", "org.webosbrew.hbchannel"
    };
    Json byId = Json::object();
    std::set<std::string> taken;
    const auto add = [&byId, &taken](const std::string &id, const std::string &title,
                                     const std::string &qualifier) {
        if (id.empty() || byId.has(id))
            return;
        std::string name = title.empty() ? id : title;
        if (taken.count(name))
            name += " (" + qualifier + ")";
        if (taken.count(name))
            return;
        taken.insert(name);
        byId.set(id, Json::text(name));
    };

    if (options.inputs.isArray() && options.inputs.size() > 0) {
        for (const Json &input : options.inputs.items())
            if (input["connected"].boolean())
                add(input["appId"].string(), input["label"].string(), input["appId"].string());
    } else {
        for (int port = 1; port <= 4; ++port)
            add("com.webos.app.hdmi" + std::to_string(port), "HDMI " + std::to_string(port), "");
    }

    bool liveTv = !options.installedApps.isArray() || options.installedApps.size() == 0;
    if (options.installedApps.isArray())
        for (const Json &app : options.installedApps.items())
            if (app["id"].string() == "com.webos.app.livetv")
                liveTv = true;
    if (liveTv)
        add("com.webos.app.livetv", "Live TV", "com.webos.app.livetv");

    if (options.installedApps.isArray())
        for (const Json &app : options.installedApps.items()) {
            const std::string id = app["id"].string();
            if (id == "com.webos.app.livetv" ||
                std::find(std::begin(leftOut), std::end(leftOut), id) != std::end(leftOut))
                continue;
            if (app["system"].boolean() && std::find(std::begin(watchableLgApps), std::end(watchableLgApps), id) ==
                              std::end(watchableLgApps))
                continue;
            add(id, app["title"].string(), id);
        }
    add("com.webos.app.home", "Home", "com.webos.app.home");

    Json toId = Json::object();
    Json optionNames = Json::array();
    for (const std::string &id : byId.keys()) {
        toId.set(byId[id].string(), Json::text(id));
        optionNames.add(byId[id]);
    }
    Json attrs = Json::object();
    attrs.set("app_ids", toId);
    conf.set("command_template", Json::text(
        "{{ " + toId.dump(false) + ".get(value, value) }}"));
    conf.set("value_template", Json::text(
        "{{ " + byId.dump(false) + ".get(value_json.get('app_id'), \"None\") }}"));
    conf.set("json_attributes_template", Json::text(
        "{{ " + attrs.dump(false) + " | tojson }}"));
    conf.set("options", optionNames);
}

std::string discoveryTopic(const HaDiscoveryOptions &options,
                           const std::string &type, const std::string &id) {
    return options.discoveryPrefix + "/" + type + "/" + options.deviceId + "/" +
           id + "/config";
}

const char *lgSettingRowForEntity(const std::string &id) {
    static const std::pair<const char *, const char *> rows[] = {
        {"sound_mode", "soundMode"}, {"bluetooth_speaker_mode", "btSpeakerMode"},
        {"simplink", "simplinkEnable"}, {"auto_power_sync", "simplinkAutoPowerOn"},
        {"game_genre", "gameGenre"}, {"prevent_input_delay", "inputOptimization"},
        {"allm_setting", "enableALLM"}, {"digital_sound_output", "soundOutputDigital"},
        {"balance", "audioBalance"}, {"automatic_volume", "autoVolume"},
        {"earc", "eArcSupport"}, {"ip_control", "ipControl"},
        {"vrr_gsync", "gameOptimization"}, {"freesync_premium", "freesync"},
        {"dark_room_mode", "darkMode"}, {"black_stabilizer", "blackStabilizer"},
        {"white_stabilizer", "whiteStabilizer"}, {"ai_game_sound", "aigamesound"},
        {"screen_saver_ads", "screenSaverAd"}, {"home_sponsored_tiles", "homePromotion"},
        {"home_recommendations", "contentRecommendation"},
        {"ads_while_watching", "livePromotion"}, {"smart_tips", "aiNudge"},
        {"smart_tips_in_settings", "aiSettingsNudge"}
    };
    for (const auto &row : rows)
        if (id == row.first)
            return row.second;
    return nullptr;
}

Json findLgSettingRow(const Json &rows, const std::string &id) {
    if (!rows.isArray())
        return Json();
    for (const Json &row : rows.items())
        if (row["id"].isString() && row["id"].string() == id)
            return row;
    return Json();
}

void applyLgSetting(Json &conf, const std::string &entityId, const Json &rows) {
    const char *rowName = lgSettingRowForEntity(entityId);
    if (!rowName)
        return;
    const Json row = findLgSettingRow(rows, rowName);
    if (!row.isObject())
        return;
    if (conf["min"].isNumber() && row["min"].isNumber())
        conf.set("min", row["min"]);
    if (conf["max"].isNumber() && row["max"].isNumber())
        conf.set("max", row["max"]);
    if (conf["options"].isArray()) {
        std::vector<std::string> ids;
        Json labels = Json::object();
        for (const Json &choice : row["choices"].items()) {
            if (!choice["value"].isString())
                continue;
            const std::string value = choice["value"].string();
            ids.push_back(value);
            if (choice["label"].isString())
                labels.set(value, choice["label"]);
        }
        applyNamedSelect(conf, ids, labels,
            "(value_json.get('lgs') or {}).get(\"" + std::string(rowName) + "\")");
    }
}

bool explicitlyFalse(const Json &value) {
    return value.isBoolean() && !value.boolean();
}

bool listed(const Json &array, const std::string &value) {
    if (!array.isArray())
        return false;
    for (const Json &item : array.items())
        if (item.isString() && item.string() == value)
            return true;
    return false;
}

// The hardware and firmware the TV lacks, and the categories and entities the
// owner switched off in mqtt.entities.
bool withheldByCapabilities(const Json &entity, const Json &capabilities) {
    // The OLED care controls. Display Health stays on an LCD, where it reads
    // "ok" and carries the backlight and dimming.
    static const std::set<std::string> oledOnly = {
        "oled_screen_shift", "oled_logo_dimming", "pixel_refresher_schedule"
    };
    const std::string id = entity["id"].string();
    const std::string type = entity["type"].string();
    if (explicitlyFalse(capabilities["hasLogoLight"]) && id == "logo_light")
        return true;
    if (explicitlyFalse(capabilities["hasOnTimer"]) && id == "on_timer")
        return true;
    if (explicitlyFalse(capabilities["hasOffTimer"]) && id == "off_timer")
        return true;
    const Json remoteButtons = capabilities["hasRemoteButtons"];
    if (!(remoteButtons.isBoolean() && remoteButtons.boolean()) && id == "remote_button")
        return true;
    if (explicitlyFalse(capabilities["isOled"]) && oledOnly.count(id))
        return true;
    const Json userEntities = capabilities["userEntities"];
    if (userEntities.isObject() && explicitlyFalse(userEntities[entity["cat"].string()]))
        return true;
    const Json disabled = userEntities["disabled"];
    return listed(disabled, id) || listed(disabled, type + "." + id);
}

bool included(const Json &entity, const HaDiscoveryOptions &options) {
    const std::string id = entity["id"].string();
    if (options.applyCapabilities && withheldByCapabilities(entity, options.capabilities))
        return false;
    const char *lgRow = lgSettingRowForEntity(id);
    if (lgRow && options.lgSettings.valid() &&
        !findLgSettingRow(options.lgSettings, lgRow).isObject())
        return false;
    return true;
}

} // namespace

std::string haDefaultEntityId(const std::string &type, const std::string &deviceId,
                              const std::string &entityId) {
    std::string slug;
    bool previousUnderscore = false;
    for (unsigned char ch : deviceId) {
        const char lower = static_cast<char>(std::tolower(ch));
        const bool valid = (lower >= 'a' && lower <= 'z') ||
                           (lower >= '0' && lower <= '9') || lower == '_';
        if (valid) {
            slug += lower;
            previousUnderscore = lower == '_';
        } else if (!slug.empty() && !previousUnderscore) {
            slug += '_';
            previousUnderscore = true;
        }
    }
    while (!slug.empty() && slug.back() == '_')
        slug.pop_back();
    return type + "." + (slug.empty() ? std::string() : slug + "_") + entityId;
}

HaDiscoveryBatch buildHaDiscoveryBatch(const HaDiscoveryOptions &requested) {
    HaDiscoveryOptions options = requested;
    if (options.topicPrefix.empty())
        options.topicPrefix = "tv";
    if (options.discoveryPrefix.empty())
        options.discoveryPrefix = "homeassistant";
    if (options.deviceId.empty())
        options.deviceId = "lg_tv";

    const Json templates = haDiscoveryTemplates();
    HaDiscoveryBatch batch;
    for (const Json &entity : templates.items()) {
        if (!included(entity, options))
            batch.clear.push_back(discoveryTopic(options, entity["type"].string(),
                                                 entity["id"].string()));
    }

    // Entities the last release dropped, cleared for a TV updated from the one before.
    static const char *const retired[][2] = {
        // PicCap support and the watch history dropped (1.5.0).
        {"switch", "piccap"}, {"sensor", "watch_time"}
    };
    for (const auto &entity : retired)
        batch.clear.push_back(discoveryTopic(options, entity[0], entity[1]));

    for (const Json &item : templates.items()) {
        const std::string type = item["type"].string();
        const std::string id = item["id"].string();
        if (!included(item, options))
            continue;

        Json conf = replaceTopicPrefix(item["conf"], options.topicPrefix);
        if (id == "input")
            applyInputList(conf, options);
        else if (type == "select" && id == "picture_mode" &&
                 options.pictureModes.valid())
            applyPictureModes(conf, options.pictureModes);
        else if (id == "sound_output" && options.soundOutputs.valid())
            applySoundOutputs(conf, options.soundOutputs);
        else if (id == "bluetooth_reconnect")
            applyBluetoothDevices(conf, options.bluetoothDevices);
        applyLgSetting(conf, id, options.lgSettings);
        conf.set("unique_id", Json::text(options.deviceId + "_" + id));
        conf.set("default_entity_id", Json::text(
            haDefaultEntityId(type, options.deviceId, id)));
        conf.set("device", deviceFor(item["conf"]["device"], options.device,
                                     options.deviceId));
        if (!options.serverVersion.empty()) {
            Json origin = Json::object();
            origin.set("name", Json::text("cleanTV"));
            origin.set("sw_version", Json::text(options.serverVersion));
            origin.set("support_url", Json::text("https://github.com/leonardpitzu/cleantv"));
            conf.set("origin", origin);
        }
        batch.publish.push_back({discoveryTopic(options, type, id), conf.dump(false)});
    }
    return batch;
}

} // namespace daemon
} // namespace cleantv
