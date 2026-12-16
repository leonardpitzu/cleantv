#include "daemon/mqtt_publish_payload.hpp"
#include "service/js_values.hpp"
#include <cmath>
#include <cstdlib>
#include <string>

namespace cleantv {
namespace daemon {
namespace {

bool present(const Json &value) {
    return value.valid() && value.dump() != "null" &&
           !(value.isString() && value.string().empty());
}

// Sets the attribute only when the TV reported it, so an entity's attributes
// list what this TV has rather than a column of nulls.
void put(Json &attributes, const std::string &key, const Json &value) {
    if (present(value))
        attributes.set(key, value);
}

double rounded(double value, int places) {
    const double scale = std::pow(10.0, places);
    return std::floor(value * scale + 0.5) / scale;
}

// The lower bound of LG's eMMC wear band ("0-10%", "90-100%"); -1 when
// there is none.
double wearFloor(const Json &band) {
    if (!band.isString())
        return -1;
    const std::string text = band.string();
    const char *start = text.c_str();
    char *end = nullptr;
    const double value = std::strtod(start, &end);
    return end == start ? -1 : value;
}

Json headline(const std::string &state, const Json &attributes, const Json &reasons) {
    Json out = Json::object();
    out.set("state", Json::text(state));
    Json attrs = Json::parse(attributes.dump());
    if (reasons.isArray() && reasons.size() > 0)
        attrs.set("reasons", reasons);
    out.set("attributes", attrs);
    return out;
}

// Health of the panel. "attention" when the panel reported a compensation
// failure, "maintenance due" when a compensation or refresher cycle is
// overdue (the TV runs them in standby, so watching through one shows it as
// due until the next power-off). An LCD has no cycles and reads "ok".
Json displayHealth(const Json &stats) {
    Json attributes = Json::object();
    Json reasons = Json::array();
    std::string state = "ok";
    const Json oled = stats["oled"];
    if (oled.isObject()) {
        put(attributes, "panel_hours", oled["panel_hours"]);
        put(attributes, "hours_since_compensation", oled["hours_since_comp"]);
        put(attributes, "hours_until_compensation", oled["hours_until_comp"]);
        put(attributes, "compensation_interval_hours", oled["comp_interval_hours"]);
        put(attributes, "compensation_status", oled["comp_status"]);
        put(attributes, "compensation_cycles", oled["comp_cycles"]);
        put(attributes, "hours_since_refresher", oled["hours_since_refresher"]);
        put(attributes, "hours_until_refresher", oled["hours_until_refresher"]);
        put(attributes, "refresher_interval_hours", oled["refresher_interval_hours"]);
        put(attributes, "refresher_status", oled["refresher_status"]);
        put(attributes, "refresher_cycles", oled["refresher_cycles"]);
        put(attributes, "gsr_stress_count", oled["gsr_stress_count"]);
        put(attributes, "compensation_failures", oled["failure_alerts"]);
        put(attributes, "asbl_protection", oled["asbl_protection"]);
        put(attributes, "gsr_protection", oled["gsr_protection"]);

        const double failures = oled["failure_alerts"].number(0);
        const double sinceComp = oled["hours_since_comp"].number(-1);
        const double compInterval = oled["comp_interval_hours"].number(0);
        const double sinceRefresher = oled["hours_since_refresher"].number(-1);
        const double refresherInterval = oled["refresher_interval_hours"].number(0);
        if (compInterval > 0 && sinceComp > compInterval)
            reasons.add(Json::text("compensation overdue"));
        if (refresherInterval > 0 && sinceRefresher > refresherInterval)
            reasons.add(Json::text("pixel refresher overdue"));
        if (reasons.size() > 0)
            state = "maintenance due";
        if (failures > 0) {
            reasons.add(Json::text("compensation failed"));
            state = "attention";
        }
    }
    put(attributes, oled.isObject() ? "oled_light" : "backlight", stats["picture"]["backlight"]);
    put(attributes, "panel_dimming", stats["dimming"]);
    put(attributes, "ambient_light_lux", stats["lightSensor"]["lux"]);
    put(attributes, "cell_type", stats["panel_silicon"]["cell"]);
    put(attributes, "tcon_firmware", stats["panel_silicon"]["tcon_firmware"]);
    return headline(state, attributes, reasons);
}

// "warning" when the SoC runs above 80 °C, app storage is under 10 % free,
// the eMMC reports wear past 90 % or a pre-end-of-life state, or the remote's
// battery is under 15 %.
Json systemHealth(const Json &stats) {
    Json attributes = Json::object();
    Json reasons = Json::array();
    const Json temp = stats["temp"];
    put(attributes, "soc_temperature", temp);
    if (temp.isNumber() && temp.number() > 80)
        reasons.add(Json::text("SoC above 80 °C"));
    put(attributes, "cpu_load", stats["load"]);
    put(attributes, "gpu_clock_mhz", stats["gpuMhz"]);

    const Json mem = stats["mem"];
    if (mem["total"].number(0) > 0)
        attributes.set("memory_used_pct", Json::numeric(rounded(
            (mem["total"].number() - mem["avail"].number()) / mem["total"].number() * 100, 1)));
    const Json swap = stats["swap"];
    if (swap["total"].number(0) > 0)
        attributes.set("swap_used_pct", Json::numeric(rounded(
            (swap["total"].number() - swap["free"].number()) / swap["total"].number() * 100, 1)));

    const Json storage = stats["appStorage"];
    if (storage["totalMb"].number(0) > 0) {
        const double freeMb = storage["freeMb"].number();
        attributes.set("storage_free_gb", Json::numeric(rounded(freeMb / 1024, 1)));
        const double freePct = freeMb / storage["totalMb"].number() * 100;
        attributes.set("storage_free_pct", Json::numeric(rounded(freePct, 1)));
        if (freePct < 10)
            reasons.add(Json::text("app storage under 10 % free"));
    }

    const Json emmc = stats["emmc"];
    put(attributes, "flash_health", emmc["eol"]);
    put(attributes, "flash_wear", emmc["wear"]);
    put(attributes, "flash_life_used", emmc["life"]);
    if (wearFloor(emmc["wear"]) >= 90 || wearFloor(emmc["life"]) >= 90)
        reasons.add(Json::text("flash wear past 90 %"));
    if (emmc["eol"].isString() && !emmc["eol"].string().empty() &&
        emmc["eol"].string() != "Normal")
        reasons.add(Json::text("flash end of life " + emmc["eol"].string()));

    put(attributes, "boot_time", stats["bootTime"]);
    const Json battery = stats["remote"]["battery"];
    put(attributes, "remote_battery", battery);
    if (battery.isNumber() && battery.number() < 15)
        reasons.add(Json::text("remote battery under 15 %"));
    put(attributes, "wifi_signal_dbm", stats["wifi"]["level"]);
    if (stats["net"].isObject()) {
        attributes.set("download_kbps", Json::numeric(rounded(stats["net"]["rx"].number() / 1024, 1)));
        attributes.set("upload_kbps", Json::numeric(rounded(stats["net"]["tx"].number() / 1024, 1)));
    }
    return headline(reasons.size() > 0 ? "warning" : "ok", attributes, reasons);
}

Json videoSignal(const Json &stats, bool tvOff) {
    Json attributes = Json::object();
    if (!tvOff) {
        const Json hdmi = stats["hdmi_diag"];
        put(attributes, "input", stats["display_title"]);
        put(attributes, "link_mode", hdmi["phy_mode"]);
        put(attributes, "chroma", hdmi["chroma"]);
        put(attributes, "hdcp", hdmi["hdcp"]);
        put(attributes, "allm", hdmi["allm"]);
        put(attributes, "vrr", hdmi["vrr"]);
        put(attributes, "color_space", stats["picture_engine"]["colorimetry"]);
        put(attributes, "hdr_format", stats["picture_engine"]["hdr_mode"]);
        put(attributes, "dynamic_range", stats["picture"]["dynamicRange"]);
        put(attributes, "picture_mode", stats["picture"]["mode"]);
    }
    Json out = Json::object();
    out.set("attributes", attributes);
    return out;
}

Json audio(const Json &stats) {
    Json attributes = Json::object();
    const Json sound = stats["sound"];
    const Json input = sound["input"];
    std::string format = "None";
    if (input.isObject() && present(input)) {
        format = input["codec"].string();
        if (!input["immersive"].string().empty())
            format += " · " + input["immersive"].string();
    }
    attributes.set("sound_format", Json::text(format));
    put(attributes, "codec", input["codec_raw"]);
    put(attributes, "immersive", input["immersive_raw"]);
    put(attributes, "sound_mode", sound["mode"]);
    put(attributes, "output", sound["output"]);
    put(attributes, "bluetooth_audio", sound["bt_audio"]);
    const std::string output = stats["audio_output"].string();
    return headline(output.empty() ? "Internal" : output, attributes, Json());
}

Json playState(const Json &copy) {
    Json attributes = Json::object();
    Json app = copy["display_title"];
    if (!service::javascriptTruthy(app)) app = copy["app_name"];
    if (!service::javascriptTruthy(app)) app = copy["app"];
    put(attributes, "app", app);
    put(attributes, "app_id", copy["app_id"]);
    Json out = Json::object();
    out.set("attributes", attributes);
    return out;
}

Json watchTime(const Json &watch) {
    if (!watch.isObject())
        return Json();
    Json attributes = Json::object();
    put(attributes, "week_minutes", watch["week_min"]);
    put(attributes, "top_app_today", watch["top_today"]);
    put(attributes, "apps_today", watch["apps_today"]);
    Json out = Json::object();
    out.set("state", watch["today_min"]);
    out.set("attributes", attributes);
    return out;
}

} // namespace

Json mqttPublishPayload(const Json &stats, const MqttPublishOptions &options) {
    Json copy = Json::parse(stats.dump());
    Json lgs = Json::object();
    for (const Json &row : options.lgRows.items()) {
        const Json value = row["type"].string() == "switch" ? row["on"] : row["value"];
        if (value.valid()) lgs.set(row["id"].string(), value);
    }
    copy.set("lgs", lgs);
    copy.set("tvOff", Json::flag(options.tvOff));
    copy.set("watch", options.watch.valid() ? options.watch : Json());
    if (options.piccapState.isObject()) {
        Json piccap = Json::object();
        piccap.set("power", options.piccapState["isRunning"]);
        copy.set("piccap", piccap);
    }
    if (options.tvOff) {
        if (!service::javascriptTruthy(copy["app"]) && !options.lastApp.empty())
            copy.set("app", Json::text(options.lastApp));
        if (!service::javascriptTruthy(copy["app_id"]) && !options.lastAppId.empty())
            copy.set("app_id", Json::text(options.lastAppId));
    }
    // The headline entities: a state each, with the details as attributes.
    copy.set("display_health", displayHealth(copy));
    copy.set("system_health", systemHealth(copy));
    copy.set("video_signal", videoSignal(copy, options.tvOff));
    copy.set("audio", audio(copy));
    copy.set("play_state", playState(copy));
    copy.set("watch_time", watchTime(options.watch));
    Json published = Json::object();
    for (const std::string &key : copy.keys())
        if (key != "apps" && key != "temps" && key != "cpuTimes")
            published.set(key, copy[key]);
    return published;
}

} // namespace daemon
} // namespace cleantv
