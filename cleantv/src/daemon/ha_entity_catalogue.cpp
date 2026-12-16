#include "daemon/ha_entity_catalogue.hpp"
#include "domain/say.hpp"
#include <algorithm>
#include <cstddef>
#include <set>
#include <string>

namespace cleantv { namespace daemon {
namespace {
const Json &catalogueData() {
    static const Json value = Json::parse(R"GHJSON([
  {
    "id": "display_panel",
    "type": "switch",
    "name": "Display Panel",
    "cat": "controls"
  },
  {
    "id": "mute",
    "type": "switch",
    "name": "Mute",
    "cat": "controls"
  },
  {
    "id": "volume",
    "type": "number",
    "name": "Volume",
    "cat": "controls"
  },
  {
    "id": "input_source",
    "type": "select",
    "name": "Input Source",
    "cat": "controls"
  },
  {
    "id": "piccap",
    "type": "switch",
    "name": "PicCap Capture",
    "cat": "controls"
  },
  {
    "id": "screen_notification",
    "type": "text",
    "name": "Screen Notification",
    "cat": "controls"
  },
  {
    "id": "picture_mode",
    "type": "select",
    "name": "Picture Mode (Select)",
    "cat": "controls"
  },
  {
    "id": "energy_saving",
    "type": "select",
    "name": "Energy Saving Step",
    "cat": "controls"
  },
  {
    "id": "sound_output",
    "type": "select",
    "name": "Sound Output",
    "cat": "controls"
  },
  {
    "id": "app",
    "type": "select",
    "name": "Application",
    "cat": "controls"
  },
  {
    "id": "play_state",
    "type": "sensor",
    "name": "Player State",
    "cat": "controls"
  },
  {
    "id": "volume_up",
    "type": "button",
    "name": "Volume Up",
    "cat": "controls"
  },
  {
    "id": "volume_down",
    "type": "button",
    "name": "Volume Down",
    "cat": "controls"
  },
  {
    "id": "remote_up",
    "type": "button",
    "name": "Remote Up",
    "cat": "controls"
  },
  {
    "id": "remote_down",
    "type": "button",
    "name": "Remote Down",
    "cat": "controls"
  },
  {
    "id": "remote_left",
    "type": "button",
    "name": "Remote Left",
    "cat": "controls"
  },
  {
    "id": "remote_right",
    "type": "button",
    "name": "Remote Right",
    "cat": "controls"
  },
  {
    "id": "remote_ok",
    "type": "button",
    "name": "Remote OK",
    "cat": "controls"
  },
  {
    "id": "remote_back",
    "type": "button",
    "name": "Remote Back",
    "cat": "controls"
  },
  {
    "id": "remote_home",
    "type": "button",
    "name": "Remote Home",
    "cat": "controls"
  },
  {
    "id": "remote_button",
    "type": "event",
    "name": "Remote Button",
    "cat": "controls"
  },
  {
    "id": "play",
    "type": "button",
    "name": "Play",
    "cat": "controls"
  },
  {
    "id": "pause",
    "type": "button",
    "name": "Pause",
    "cat": "controls"
  },
  {
    "id": "play_pause",
    "type": "button",
    "name": "Play / Pause",
    "cat": "controls"
  },
  {
    "id": "stop",
    "type": "button",
    "name": "Stop",
    "cat": "controls"
  },
  {
    "id": "rewind",
    "type": "button",
    "name": "Rewind",
    "cat": "controls"
  },
  {
    "id": "fast_forward",
    "type": "button",
    "name": "Fast Forward",
    "cat": "controls"
  },
  {
    "id": "screensaver",
    "type": "button",
    "name": "Screen Saver",
    "cat": "controls"
  },
  {
    "id": "screen_saver_active",
    "type": "binary_sensor",
    "name": "Screen Saver Active",
    "cat": "controls"
  },
  {
    "id": "restart",
    "type": "button",
    "name": "Restart",
    "cat": "controls"
  },
  {
    "id": "power_switch",
    "type": "switch",
    "name": "Power Switch",
    "cat": "controls"
  },
  {
    "id": "power",
    "type": "binary_sensor",
    "name": "Power",
    "cat": "controls"
  },
  {
    "id": "display_health",
    "type": "sensor",
    "name": "Display Health",
    "cat": "oled"
  },
  {
    "id": "oled_screen_shift",
    "type": "switch",
    "name": "Screen Shift",
    "cat": "oled"
  },
  {
    "id": "oled_logo_dimming",
    "type": "select",
    "name": "Logo Luminance Adjustment",
    "cat": "oled"
  },
  {
    "id": "pixel_refresher_schedule",
    "type": "switch",
    "name": "Pixel Refresher on Next Standby",
    "cat": "oled"
  },
  {
    "id": "oled_light",
    "type": "number",
    "name": "OLED Light",
    "cat": "video"
  },
  {
    "id": "video_signal",
    "type": "sensor",
    "name": "Video Signal",
    "cat": "video"
  },
  {
    "id": "system_health",
    "type": "sensor",
    "name": "System Health",
    "cat": "system"
  },
  {
    "id": "watch_time",
    "type": "sensor",
    "name": "Watch Time Today",
    "cat": "system"
  },
  {
    "id": "audio",
    "type": "sensor",
    "name": "Audio",
    "cat": "controls"
  },
  {
    "id": "sleep_timer",
    "type": "select",
    "name": "Sleep Timer",
    "cat": "diagnostics"
  },
  {
    "id": "on_timer",
    "type": "switch",
    "name": "On Timer",
    "cat": "diagnostics"
  },
  {
    "id": "off_timer",
    "type": "switch",
    "name": "Off Timer",
    "cat": "diagnostics"
  },
  {
    "id": "standby_light",
    "type": "switch",
    "name": "Standby Light",
    "cat": "diagnostics"
  },
  {
    "id": "logo_light",
    "type": "switch",
    "name": "Logo Light",
    "cat": "diagnostics"
  },
  {
    "id": "ad_blocker",
    "type": "switch",
    "name": "Ad Blocker",
    "cat": "diagnostics"
  },
  {
    "id": "sound_mode",
    "type": "select",
    "name": "Sound Mode",
    "cat": "controls"
  },
  {
    "id": "bluetooth_speaker_mode",
    "type": "switch",
    "name": "Bluetooth Speaker Mode",
    "cat": "controls"
  },
  {
    "id": "simplink",
    "type": "switch",
    "name": "SIMPLINK (HDMI-CEC)",
    "cat": "controls"
  },
  {
    "id": "auto_power_sync",
    "type": "switch",
    "name": "Auto Power Sync",
    "cat": "controls"
  },
  {
    "id": "game_genre",
    "type": "select",
    "name": "Game Genre",
    "cat": "video"
  },
  {
    "id": "prevent_input_delay",
    "type": "select",
    "name": "Prevent Input Delay",
    "cat": "video"
  },
  {
    "id": "allm_setting",
    "type": "switch",
    "name": "ALLM",
    "cat": "video"
  },
  {
    "id": "digital_sound_output",
    "type": "select",
    "name": "Digital Sound Output",
    "cat": "controls"
  },
  {
    "id": "balance",
    "type": "number",
    "name": "Balance",
    "cat": "controls"
  },
  {
    "id": "automatic_volume",
    "type": "switch",
    "name": "Automatic Volume",
    "cat": "controls"
  },
  {
    "id": "earc",
    "type": "switch",
    "name": "eARC",
    "cat": "controls"
  },
  {
    "id": "ip_control",
    "type": "switch",
    "name": "IP Control",
    "cat": "controls"
  },
  {
    "id": "vrr_gsync",
    "type": "switch",
    "name": "VRR & G-Sync",
    "cat": "video"
  },
  {
    "id": "freesync_premium",
    "type": "switch",
    "name": "AMD FreeSync Premium",
    "cat": "video"
  },
  {
    "id": "dark_room_mode",
    "type": "select",
    "name": "Dark Room Mode",
    "cat": "video"
  },
  {
    "id": "black_stabilizer",
    "type": "number",
    "name": "Black Stabilizer",
    "cat": "video"
  },
  {
    "id": "white_stabilizer",
    "type": "number",
    "name": "White Stabilizer",
    "cat": "video"
  },
  {
    "id": "ai_game_sound",
    "type": "switch",
    "name": "AI Game Sound",
    "cat": "video"
  },
  {
    "id": "screen_saver_ads",
    "type": "switch",
    "name": "Screen Saver Ads",
    "cat": "diagnostics"
  },
  {
    "id": "home_sponsored_tiles",
    "type": "switch",
    "name": "Sponsored Tiles on Home",
    "cat": "diagnostics"
  },
  {
    "id": "home_recommendations",
    "type": "switch",
    "name": "Recommendations on Home",
    "cat": "diagnostics"
  },
  {
    "id": "ads_while_watching",
    "type": "switch",
    "name": "Ads While Watching",
    "cat": "diagnostics"
  },
  {
    "id": "smart_tips",
    "type": "switch",
    "name": "Smart Tips",
    "cat": "diagnostics"
  },
  {
    "id": "smart_tips_in_settings",
    "type": "switch",
    "name": "Smart Tips in Settings",
    "cat": "diagnostics"
  }
])GHJSON");
    return value;
}
}

Json haEntityCatalogue() { return catalogueData(); }

Json haEntityCategories() {
    Json out = Json::array();
    // Each key beside its English, so scripts/check-strings.py can read the pair.
    struct Category {
        const char *id, *nameKey, *name, *descriptionKey, *description;
    };
    static const Category categories[] = {
        {"controls", "srv.ha.cat.controls", "Controls & Media", "srv.ha.cat.controls.desc",
         "Power, volume, mute, audio, playback buttons, apps, and input sources."},
        {"oled", "srv.ha.cat.oled", "Display", "srv.ha.cat.oled.desc",
         "Display health, with panel hours, care cycles and burn-in protections, and the OLED care controls."},
        {"video", "srv.ha.cat.video", "Video & Picture", "srv.ha.cat.video.desc",
         "Video signal, with HDMI link, HDR and colour details, and the picture and game settings."},
        {"system", "srv.ha.cat.system", "System", "srv.ha.cat.system.desc",
         "System health, with CPU, memory, SoC temperature, storage, network and remote battery, and watch time."},
        {"diagnostics", "srv.ha.cat.diagnostics", "Diagnostics & Settings",
         "srv.ha.cat.diagnostics.desc",
         "Standby LED, sleep and power timers, ad blocker, and LG's promotions."}};
    for (const Category &category : categories) {
        Json item = Json::object();
        item.set("id", Json::text(category.id));
        item.set("name", Json::text(say::msg(category.nameKey, category.name)));
        item.set("desc", Json::text(say::msg(category.descriptionKey, category.description)));
        out.add(item);
    }
    return out;
}

namespace {
bool truthy(const Json &value) {
    if (!value.valid() || value.dump() == "null")
        return false;
    if (value.isBoolean())
        return value.boolean();
    if (value.isNumber())
        return value.number() != 0;
    if (value.isString())
        return !value.string().empty();
    return true;
}

bool explicitlyFalse(const Json &value) {
    return value.isBoolean() && !value.boolean();
}

bool inSet(const std::set<std::string> &values, const std::string &value) {
    return values.find(value) != values.end();
}

bool listed(const Json &array, const std::string &value) {
    if (!array.isArray())
        return false;
    for (const Json &item : array.items())
        if (item.isString() && item.string() == value)
            return true;
    return false;
}
}

HaEntityFilterResult filterHaEntityCatalogue(const Json &catalogue,
                                             const Json &capabilities) {
    // The OLED care controls. Display Health stays on an LCD, where it reads
    // "ok" and carries the backlight and dimming.
    static const std::set<std::string> oledOnly = {
        "oled_screen_shift", "oled_logo_dimming", "pixel_refresher_schedule"
    };

    const Json userEntities = capabilities["userEntities"];
    const Json disabled = userEntities["disabled"];
    HaEntityFilterResult result{Json::array(), Json::array()};

    for (const Json &entity : catalogue.items()) {
        const std::string id = entity["id"].string();
        const std::string type = entity["type"].string();
        const std::string category = entity["cat"].string();
        bool omit = false;

        if (explicitlyFalse(capabilities["hasLogoLight"]) && id == "logo_light")
            omit = true;
        if (explicitlyFalse(capabilities["hasOnTimer"]) && id == "on_timer")
            omit = true;
        if (explicitlyFalse(capabilities["hasOffTimer"]) && id == "off_timer")
            omit = true;
        if (!truthy(capabilities["hasRemoteButtons"]) && id == "remote_button")
            omit = true;
        if (!truthy(capabilities["watchHistory"]) && id == "watch_time")
            omit = true;
        const Json isOled = capabilities["isOled"];
        if (isOled.isBoolean() && !isOled.boolean() && inSet(oledOnly, id))
            omit = true;

        if (userEntities.isObject() && explicitlyFalse(userEntities[category]))
            omit = true;
        if (listed(disabled, id) || listed(disabled, type + "." + id))
            omit = true;

        (omit ? result.withheld : result.published).add(entity);
    }
    return result;
}

} } // namespace cleantv::daemon
