#pragma once

#include "core/json.hpp"
#include <string>

namespace cleantv {
namespace daemon {

struct MqttPublishOptions {
    Json lgRows;       // LG's settings rows, as lgSettingsRows makes them
    bool tvOff = false;
    std::string lastApp;
    std::string lastAppId;
};

// What goes to the telemetry topic from one stats read: the stats with LG's
// settings by row id and the switched-off flag added, the last app and input standing
// in while the TV is off, and without the installed apps, the temperature history and
// the CPU times. The headline entities
// (display_health, system_health, video_signal, audio, play_state) are
// computed here as {state, attributes}, so Home Assistant's templates stay simple.
// The stats are copied, as the collector hands out its cached object.
Json mqttPublishPayload(const Json &stats, const MqttPublishOptions &options);

} // namespace daemon
} // namespace cleantv
