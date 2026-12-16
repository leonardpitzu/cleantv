#pragma once

#include "core/json.hpp"
#include <string>
#include <vector>

namespace cleantv {
namespace service {

// The pure pieces of the /api/stats response (legacy lib/telemetry.js): what a
// Luna answer says, and nothing else. The collector that asks the TV and keeps
// the caches is separate, so each of these runs against a fixed answer.

// How the volume can be changed with the sound going where it is now: "level",
// "steps" or "none". vs is the newer audio service's volumeStatus, sound the
// older getSoundOut answer; either may be null.
std::string statsVolumeControl(const Json &vs, const Json &sound);
// Where the sound goes, as the audio service names it, or "" for neither.
std::string statsSoundRoute(const Json &vs, const Json &sound);
// The output the sound is going to, as Home Assistant shows it.
std::string statsAudioOutput(const Json &vs, const Json &sound);

// The sound outputs the TV offers, in LG's order: values is the settings
// service's arrayExt for soundOutput, cfg configd's answer for the model's
// features, current the output in use (always kept). Empty where none listed.
std::vector<std::string> statsOfferedSoundOutputs(const Json &values, const Json &cfg,
                                                  const std::string &current);

// LG's On Timer and Off Timer from the 'time' settings, as Home Assistant
// shows them: {on?, off?}, or null where neither exists.
Json statsTimersFromSettings(const Json &settings);

// What Home Assistant's Input select is built from. inputSourceApps: listApps'
// (or listLaunchPoints') entries as {id, title, system}, visible ones and Live
// TV (which LG lists as hidden), once each, by title. inputSourcePorts:
// eim/getAllInputStatus' devices as {appId, label, connected}, in port order.
Json inputSourceApps(const Json &raw);
Json inputSourcePorts(const Json &devices);

} // namespace service
} // namespace cleantv
