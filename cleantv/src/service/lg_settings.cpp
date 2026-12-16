#include "service/lg_settings.hpp"
#include "domain/names.hpp"
#include "domain/say.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace cleantv {
namespace service {
namespace {
enum class Kind { Switch, Choice, Number };

struct Choice {
    const char *value;
    const char *label;
};

// One LG setting the server reads and writes: where the TV keeps it, how it is
// shown, and the values it takes. The table's order is the order rows are
// listed in.
struct SettingRow {
    const char *id;
    const char *section;
    const char *category;
    const char *key;
    Kind kind;
    double minimum;
    double maximum;
    const char *title;
    const char *description;
    const Choice *choices;
    size_t choiceCount;
    // A switch LG stores as true or false rather than "on" or "off".
    bool storeAsBoolean;
    // LG's own start-up writes this one on again, so an off chosen here is put back.
    bool holdsOff;

    SettingRow(const char *idValue, const char *sectionValue, const char *categoryValue,
               const char *keyValue, Kind kindValue, double minimumValue, double maximumValue,
               const char *titleValue, const char *descriptionValue,
               const Choice *choicesValue = nullptr, size_t choiceCountValue = 0,
               bool storeAsBooleanValue = false, bool holdsOffValue = false)
        : id(idValue), section(sectionValue), category(categoryValue), key(keyValue),
          kind(kindValue), minimum(minimumValue), maximum(maximumValue),
          title(titleValue), description(descriptionValue),
          choices(choicesValue), choiceCount(choiceCountValue),
          storeAsBoolean(storeAsBooleanValue), holdsOff(holdsOffValue) {}
};

const Choice kGameGenreChoices[] = {
    {"Standard", "Standard"},
    {"FPS", "First-person shooter"},
    {"RPG", "Role-playing"},
    {"RTS", "Real-time strategy"},
    {"Sports", "Sports"},
    {"USER", "User"},
};
const Choice kInputOptimizationChoices[] = {
    {"auto", "Standard"},
    {"on", "Boost"},
};
const Choice kDarkModeChoices[] = {
    {"off", "Off"},
    {"level1", "Level 1"},
    {"level2", "Level 2"},
};
const Choice kSoundOutputChoices[] = {
    {"tv_speaker", "TV Speaker"},
    {"external_arc", "HDMI ARC"},
    {"external_optical", "Optical"},
    {"bt_soundbar", "Bluetooth"},
    {"headphone", "Headphone / AUX"},
    {"tv_speaker_external_arc", "TV Speaker + HDMI ARC"},
    {"tv_speaker_bluetooth", "TV Speaker + Bluetooth"},
    {"tv_speaker_headphone", "TV Speaker + Headphone"},
};
const Choice kSoundModeChoices[] = {
    {"aiSoundPlus", "AI Sound Pro"},
    {"aiSound", "AI Sound"},
    {"standard", "Standard"},
    {"news", "Clear Voice"},
    {"movie", "Cinema"},
    {"sports", "Sports"},
    {"music", "Music"},
    {"game", "Game Optimizer"},
};
const Choice kDigitalOutputChoices[] = {
    {"auto", "Auto"},
    {"pcm", "PCM"},
    {"passThrough", "Pass Through"},
};

const SettingRow kSettingRows[] = {
    {"screenSaverAd", "promotions", "general", "screenSaverAd", Kind::Switch, 0, 0,
     "Screen saver ads", "Adverts that some apps, such as LG Channels, show in the screen saver. LG calls this Screen Saver Promotion."},
    {"homePromotion", "promotions", "general", "homePromotion", Kind::Switch, 0, 0,
     "Sponsored tiles on Home", "Adverts marked Sponsored on the Home screen. LG calls this Home Promotion."},
    {"contentRecommendation", "promotions", "other", "contentRecommendation", Kind::Switch, 0, 0,
     "Recommendations on Home",
     "Rows of recommended programmes and films on the Home screen. LG calls this Content Recommendation."},
    {"livePromotion", "promotions", "option", "livePromotion", Kind::Switch, 0, 0,
     "Ads while watching", "Adverts and offers shown over what is on screen, while LG's Live Plus is on. LG calls this Live Promotion."},
    {"aiNudge", "promotions", "general", "aiNudge", Kind::Switch, 0, 0,
     "Smart tips", "Suggestions for TV features that pop up while watching or using an app. LG calls this Smart Tips."},
    {"aiSettingsNudge", "promotions", "general", "aiSettingsNudge", Kind::Switch, 0, 0,
     "Smart tips in Settings",
     "Suggested settings shown in LG's Settings menu. LG calls this Smart Tips in Settings."},

    // Game Optimizer.
    {"gameGenre", "game", "other", "gameGenre", Kind::Choice, 0, 0,
     "Game genre", "Tunes the picture for the kind of game. Each genre keeps its own stabilizer settings.",
     kGameGenreChoices, sizeof(kGameGenreChoices) / sizeof(kGameGenreChoices[0])},
    {"inputOptimization", "game", "other", "inputOptimization", Kind::Choice, 0, 0,
     "Prevent input delay",
     "Standard cuts input lag for the kind of content; Boost cuts it further by matching the console's frame rate.",
     kInputOptimizationChoices,
     sizeof(kInputOptimizationChoices) / sizeof(kInputOptimizationChoices[0])},
    {"gameOptimization", "game", "other", "gameOptimization", Kind::Switch, 0, 0,
     "VRR & G-Sync",
     "Lets the TV follow the frame rate a console or PC sends, so motion stays smooth without tearing.",
     nullptr, 0},
    {"freesync", "game", "other", "freesync", Kind::Switch, 0, 0,
     "AMD FreeSync Premium", "The same for AMD graphics cards and consoles that use FreeSync.", nullptr, 0},
    {"enableALLM", "game", "other", "enableALLM", Kind::Switch, 0, 0,
     "ALLM", "Switches the TV to its low-latency game mode by itself when a connected device starts a game.",
     nullptr, 0},
    {"darkMode", "game", "other", "darkMode", Kind::Choice, 0, 0,
     "Dark room mode", "Lowers the brightness for playing in a dark room.", kDarkModeChoices,
     sizeof(kDarkModeChoices) / sizeof(kDarkModeChoices[0])},
    {"blackStabilizer", "game", "other", "blackStabilizer", Kind::Number, 0, 20,
     "Black stabilizer",
     "Lifts dark areas so detail in shadows is easier to see.", nullptr, 0},
    {"whiteStabilizer", "game", "other", "whiteStabilizer", Kind::Number, 0, 20,
     "White stabilizer",
     "Tames bright areas so detail in highlights is easier to see.", nullptr, 0},
    {"aigamesound", "game", "sound", "aigamesound", Kind::Switch, 0, 0,
     "AI Game Sound", "Sets the sound for the game being played: effects, clear voices and surround.",
     nullptr, 0},

    // What the TV may upload to LG, stored as true or false. uploadd, the
    // diagnostics uploader, subscribes to both and refuses to send while either is
    // false; PmLogDaemon, prosense and remotediag read faultLogUpload. LG's own
    // menus have no switch for either. PmLogDaemon writes dbgLogUpload at each boot
    // from LG's server's answer, so an OLED77C5PUA on webOS 11.2.0 had it true again
    // after every start (measured by upstream Glasshouse, not by us), with LG's
    // defaultSettings.json saying false: an off chosen here is recorded and written
    // again (see lgHeldSetting).
    {"dbgLogUpload", "uploads", "option", "dbgLogUpload", Kind::Switch, 0, 0,
     "Debug log upload", "Lets the TV send its debug logs to LG. Some TVs switch it back on at each start; an off chosen here is kept. Not in LG's own menus.",
     nullptr, 0, true, true},
    {"faultLogUpload", "uploads", "option", "faultLogUpload", Kind::Switch, 0, 0,
     "Fault log upload", "Lets the TV send crash and fault reports to LG. Not in LG's own menus.",
     nullptr, 0, true, true},

    {"soundOutput", "sound", "sound", "soundOutput", Kind::Choice, 0, 0,
     "Sound output", "Where the TV plays its sound. Sound mode and balance apply only to the TV speakers.",
     kSoundOutputChoices, sizeof(kSoundOutputChoices) / sizeof(kSoundOutputChoices[0])},
    {"soundMode", "sound", "sound", "soundMode", Kind::Choice, 0, 0,
     "Sound mode", "How the TV tunes its sound, through its own speakers only. AI Sound Pro adjusts it to what is on by itself.",
     kSoundModeChoices, sizeof(kSoundModeChoices) / sizeof(kSoundModeChoices[0])},
    {"soundOutputDigital", "sound", "sound", "soundOutputDigital", Kind::Choice, 0, 0,
     "Digital sound output",
     "The audio sent to a soundbar or receiver over HDMI ARC or optical. Pass Through sends Dolby and DTS as they are; PCM turns them into plain stereo.",
     kDigitalOutputChoices,
     sizeof(kDigitalOutputChoices) / sizeof(kDigitalOutputChoices[0])},
    {"audioBalance", "sound", "sound", "audioBalance", Kind::Number, -50, 50,
     "Balance", "Between the left and right TV speakers, and only those. At 0 both play at the same level."},
    {"autoVolume", "sound", "sound", "autoVolume", Kind::Switch, 0, 0,
     "Automatic volume", "Keeps the volume level when switching channels. LG calls this Automatic Volume Adjustment."},
    {"btSpeakerMode", "sound", "general", "blueToothSpeakerMode", Kind::Switch, 0, 0,
     "Bluetooth speaker mode", "Lets phones in Bluetooth range connect and play music through the TV, even while it is switched off. LG calls this Bluetooth Speaker Mode."},
    {"eArcSupport", "sound", "sound", "eArcSupport", Kind::Switch, 0, 0,
     "eARC", "Sends lossless and Dolby Atmos audio to a soundbar or receiver on the HDMI (eARC) input, where both support it."},

    {"simplinkEnable", "devices", "other", "simplinkEnable", Kind::Switch, 0, 0,
     "SIMPLINK (HDMI-CEC)", "Lets the TV remote control devices connected over HDMI, such as a soundbar or console."},
    {"simplinkAutoPowerOn", "devices", "other", "simplinkAutoPowerOn", Kind::Switch, 0, 0,
     "Auto power sync",
     "Switching the TV off switches connected devices off, and switching a device on switches the TV on."},
    {"ipControl", "devices", "option", "enableIpControl", Kind::Switch, 0, 0,
     "IP control", "Lets home automation systems control the TV over the network with LG's own protocol. Off unless something needs it."},
};

bool sameValue(const Json &left, const Json &right) {
    if (left.isString() && right.isString())
        return left.string() == right.string();
    if (left.isNumber() && right.isNumber())
        return left.number() == right.number();
    if (left.isBoolean() && right.isBoolean())
        return left.boolean() == right.boolean();
    return !left.valid() && !right.valid();
}

// A whole-category reply lists the value the settings service stores for each key in `settings`
// and what the TV uses now in `dimension`. They differ for a key kept once per dimension: a B3
// playing through its speaker stores soundOutput "external_arc" (the last HDMI ARC pick) and its
// dimension says "tv_speaker", which is also what a request for that key alone returns.
// A copy, since the daemon's cache holds the originals.
Json settingsInEffect(const Json &settingsByCategory, const Json &dimensionsByCategory) {
    Json result = Json::object();
    for (const std::string &category : settingsByCategory.keys()) {
        const Json stored = settingsByCategory[category];
        const Json dimension = dimensionsByCategory[category];
        if (!stored.isObject() || !dimension.isObject()) {
            result.set(category, stored);
            continue;
        }
        Json settings = Json::object();
        for (const std::string &key : stored.keys())
            settings.set(key, dimension.has(key) ? dimension[key] : stored[key]);
        result.set(category, settings);
    }
    return result;
}

// The TV client sends a number as a decimal (11.0); every writer here has checked that it is
// whole, and it is kept as 11 so the TV's settings and each screen reading them show 11.
Json wholeNumber(const Json &value) {
    return Json::parse(std::to_string(static_cast<long long>(value.number())));
}

std::string jsString(const Json &value) {
    if (!value.valid())
        return "null";
    if (value.isString())
        return value.string();
    if (value.isBoolean())
        return value.boolean() ? "true" : "false";
    if (value.isNumber())
        return compactNumber(value.number(), 15);
    if (value.isArray()) {
        const std::vector<Json> items = value.items();
        std::string result;
        for (size_t index = 0; index < items.size(); ++index) {
            if (index)
                result += ',';
            if (items[index].valid())
                result += jsString(items[index]);
        }
        return result;
    }
    return "[object Object]";
}

Json jsNumber(const Json &value) {
    if (!value.valid())
        return Json::numeric(0);
    if (value.isNumber())
        return value;
    if (value.isBoolean())
        return Json::numeric(value.boolean() ? 1 : 0);
    if (!value.isString())
        return Json();
    const std::string raw = value.string();
    const char *start = raw.c_str();
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n' ||
           *start == '\f' || *start == '\v')
        ++start;
    if (!*start)
        return Json::numeric(0);
    char *end = nullptr;
    const double number = std::strtod(start, &end);
    while (end && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n' ||
                   *end == '\f' || *end == '\v'))
        ++end;
    return end != start && end && !*end && std::isfinite(number)
               ? Json::numeric(number) : Json();
}

Json descriptionFor(const Json &descriptions, const std::string &key) {
    if (!descriptions.isArray())
        return Json();
    for (const Json &item : descriptions.items())
        if (item["key"].string() == key)
            return item;
    return Json();
}

Json choiceRows(const Choice *choices, size_t choiceCount, const Json &value,
                const Json &descriptionValues) {
    Json result = Json::array();
    const Json visibleChoices = descriptionValues["arrayExt"];
    for (size_t index = 0; index < choiceCount; ++index) {
        const Choice &choice = choices[index];
        bool visible = !visibleChoices.valid();
        if (visibleChoices.isArray()) {
            for (const Json &candidate : visibleChoices.items()) {
                if (sameValue(candidate["value"], Json::text(choice.value)) &&
                    !(candidate["visible"].isBoolean() &&
                      !candidate["visible"].boolean())) {
                    visible = true;
                    break;
                }
            }
        }
        if (!visible)
            continue;
        Json row = Json::object();
        row.set("value", Json::text(choice.value));
        row.set("label", Json::text(choice.label));
        result.add(row);
    }

    bool known = false;
    for (const Json &choice : result.items())
        if (sameValue(choice["value"], value)) {
            known = true;
            break;
        }
    if (!known) {
        Json row = Json::object();
        row.set("value", value);
        row.set("label", Json::text(jsString(value)));
        result.add(row);
    }
    return result;
}

const SettingRow *rowFor(const std::string &id) {
    for (const SettingRow &row : kSettingRows)
        if (id == row.id)
            return &row;
    return nullptr;
}

const char *typeName(Kind kind) {
    return kind == Kind::Switch ? "switch" : kind == Kind::Choice ? "choice" : "number";
}

Json rowJson(const SettingRow &definition, const Json &settings, const Json &descriptions) {
    Json row = Json::object();
    row.set("id", Json::text(definition.id));
    row.set("section", Json::text(definition.section));
    row.set("type", Json::text(typeName(definition.kind)));
    row.set("title", Json::text(definition.title));
    row.set("desc", Json::text(definition.description));

    const Json value = settings[definition.key];
    const Json description = descriptionFor(descriptions, definition.key);
    if (definition.kind == Kind::Switch) {
        row.set("on", Json::flag(definition.storeAsBoolean
            ? value.isBoolean() && value.boolean()
            : value.isString() && value.string() == "on"));
    } else if (std::string(definition.id) == "audioBalance") {
        // Its factory value reads back as text ("0"), though LG writes a number.
        row.set("value", jsNumber(value));
    } else {
        row.set("value", value);
    }

    const Json descriptionValues = description["values"];
    if (definition.kind == Kind::Choice) {
        row.set("choices", choiceRows(definition.choices, definition.choiceCount,
                                       value, descriptionValues));
    } else if (definition.kind == Kind::Number) {
        const Json minimum = descriptionValues["min"];
        const Json maximum = descriptionValues["max"];
        row.set("min", minimum.isNumber() ? minimum : Json::numeric(definition.minimum));
        row.set("max", maximum.isNumber() ? maximum : Json::numeric(definition.maximum));
    }
    return row;
}

bool sectionSelected(const std::vector<std::string> &sections, const char *section) {
    return std::find(sections.begin(), sections.end(), section) != sections.end();
}
} // namespace

LgSettingWrite lgSettingWrite(const Json &value) {
    if (!value.isObject() || !value["id"].isString())
        return LgSettingWrite();
    const SettingRow *row = rowFor(value["id"].string());
    if (!row)
        return LgSettingWrite();

    LgSettingWrite write;
    write.handled = true;
    write.id = row->id;
    write.category = row->category;
    write.key = row->key;
    write.error = "That value is not one this setting takes";
    // A switch takes `on`; any other row takes `value`.
    const Json selected = value.has("on") ? Json::flag(value["on"].isBoolean() && value["on"].boolean())
                                          : value["value"];
    if (row->kind == Kind::Switch) {
        write.switchedOn = selected.isBoolean() && selected.boolean();
        write.storedValue = row->storeAsBoolean ? Json::flag(write.switchedOn)
                                                : Json::text(write.switchedOn ? "on" : "off");
        write.holdsOff = row->holdsOff;
    } else if (row->kind == Kind::Choice) {
        bool known = false;
        if (selected.isString())
            for (size_t index = 0; index < row->choiceCount; ++index)
                known = known || selected.string() == row->choices[index].value;
        if (!known)
            return write;
        write.storedValue = selected;
    } else {
        if (!selected.isNumber() || !std::isfinite(selected.number()) ||
            std::floor(selected.number()) != selected.number() ||
            selected.number() < row->minimum || selected.number() > row->maximum)
            return write;
        // A number, not text: webOS 9.2's audiooutputd reads audioBalance with
        // asNumber<int>() and applies 0 for a string (upstream Glasshouse #1961, C2).
        write.storedValue = wholeNumber(selected);
    }
    write.valid = true;
    write.error.clear();
    return write;
}

bool lgHeldSetting(const std::string &id, LgHeldSetting &held) {
    const SettingRow *row = rowFor(id);
    if (!row || !row->holdsOff)
        return false;
    held.id = row->id;
    held.category = row->category;
    held.key = row->key;
    held.off = row->storeAsBoolean ? Json::flag(false) : Json::text("off");
    return true;
}

std::vector<std::string> lgSettingsCategories(
    const std::vector<std::string> &sections) {
    std::vector<std::string> categories;
    for (const SettingRow &row : kSettingRows)
        if (sectionSelected(sections, row.section) &&
            std::find(categories.begin(), categories.end(), row.category) == categories.end())
            categories.push_back(row.category);
    return categories;
}

std::vector<std::string> lgSettingsKeys(
    const std::string &category, const std::vector<std::string> &sections) {
    std::vector<std::string> keys;
    for (const SettingRow &row : kSettingRows)
        if (sectionSelected(sections, row.section) && category == row.category)
            keys.push_back(row.key);
    return keys;
}

Json lgSettingsRows(const std::vector<std::string> &sections,
                    const Json &settingsByCategory,
                    const Json &descriptionsByCategory,
                    const Json &dimensionsByCategory) {
    const Json settingsNow = settingsInEffect(settingsByCategory, dimensionsByCategory);
    Json rows = Json::array();
    for (const SettingRow &definition : kSettingRows) {
        if (!sectionSelected(sections, definition.section))
            continue;
        const Json settings = settingsNow[definition.category];
        if (settings.has(definition.key))
            rows.add(rowJson(definition, settings, descriptionsByCategory[definition.category]));
    }
    return rows;
}

} // namespace service
} // namespace cleantv
