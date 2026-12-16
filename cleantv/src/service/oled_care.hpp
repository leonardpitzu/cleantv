#pragma once

#include "core/json.hpp"
#include <string>

namespace cleantv {
namespace service {

struct OledCareSources {
    std::string systemRoot = "/";
    bool isOled = false;
    Json systemProperties;
    Json panelController;
    Json displayStatus;
    Json liveProtections;
    Json pictureSettings;
};

bool oledModel(const std::string &model);
bool hasOledPanelTypeMarker(const std::string &systemRoot);
bool hasOledPanelRecords(const std::string &systemRoot);
// The panel's wear figures as the telemetry carries them under `oled`: hours, compensation and refresher cycles, protection
// states, the picture settings that decide how hard the panel is worked.
Json oledStatsObject(const OledCareSources &sources);

} // namespace service
} // namespace cleantv
