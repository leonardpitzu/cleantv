#pragma once

#include "core/json.hpp"
#include <string>
#include <vector>

namespace cleantv {
namespace service {

struct LgSettingWrite {
    bool handled = false;
    bool valid = false;
    std::string id;
    std::string category;
    std::string key;
    Json storedValue;
    std::string error;
    // A switch: whether the write turns it on. With holdsOff, LG's own start-up
    // writes the row on again, so the caller records an off once the TV took it,
    // and drops the record for an on.
    bool switchedOn = false;
    bool holdsOff = false;
};

// A row whose off is put back after LG's start-up switches it on again, with
// what the TV stores for off.
struct LgHeldSetting {
    std::string id;
    std::string category;
    std::string key;
    Json off;
};

// The value the TV takes for the {id, on|value} a control request carries,
// validated against the setting's row.
LgSettingWrite lgSettingWrite(const Json &value);

// Whether an id is a row whose off is held, and where the TV keeps it.
bool lgHeldSetting(const std::string &id, LgHeldSetting &held);

std::vector<std::string> lgSettingsCategories(
    const std::vector<std::string> &sections);
std::vector<std::string> lgSettingsKeys(
    const std::string &category, const std::vector<std::string> &sections);

// The rows of the sections the TV reports a value for, each as the TV app and
// discovery show it.
Json lgSettingsRows(const std::vector<std::string> &sections,
                    const Json &settingsByCategory,
                    const Json &descriptionsByCategory,
                    const Json &dimensionsByCategory);

} // namespace service
} // namespace cleantv
