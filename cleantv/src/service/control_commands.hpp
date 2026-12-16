#pragma once

#include "core/json.hpp"
#include <string>

namespace cleantv {
namespace service {

struct PowerTimerChange {
    std::string timer;
    std::string enableKey;
    Json settings;
    bool enabledProvided = false;
    bool enable = false;
    bool disable = false;
};

// A number or numeric text, cut to a whole number and clamped; anything else is
// volume 10 or a step of 1.
int controlVolumeTarget(const Json &value);
int controlVolumeStep(const Json &value);
bool controlMuteTarget(const Json &value);
// How a mute change is sent, from `com.webos.service.audio/master/getVolume`'s
// volumeStatus. setMuted leaves a Bluetooth speaker playing (webOS 11.2, a G3);
// the remote's mute key (113) silences it, but toggles, so it is pressed only when
// the reported state differs from the target.
enum class MuteRoute { SetMuted, AlreadySet, RemoteKey };
MuteRoute controlMuteRoute(const Json &volumeStatus, bool target);
// The text, or "hello" when there is none, cut to 120 characters.
std::string controlToastMessage(const Json &value);
// Returns the network-input key code for a recognized RCU navigation key, or
// zero for an unknown one.
int controlRemoteKeyCode(const Json &value);
// True only for the Home action, which launches the Home app
// and falls back to the webOS 3–5 Home ribbon key when the app is unavailable.
bool controlRemoteHome(const Json &value);
// Returns a media key code, resolving play/pause from the current media
// state. Unknown names return zero. Matching is intentionally case-sensitive.
int controlMediaKeyCode(const Json &value, const std::string &playState = std::string(),
                        const std::string &playerType = std::string());
std::string controlPictureModeTarget(const Json &value);
bool controlEnergySavingTarget(const Json &value, std::string &target);
bool controlBacklightTarget(const Json &value, int &target);
bool controlIndicatorLightTarget(const Json &value);
bool controlLogoDimmingTarget(const Json &value, std::string &target);
bool controlSleepTimerTarget(const Json &value, std::string &target);
// tvReservationAgent's timer/sleep/getRemainTime answer as the step Home
// Assistant offers: the smallest that covers the time left, "off" when none is
// running, and an empty string when the reply carries no countdown.
std::string sleepTimerStepFromRemaining(const Json &reply);
bool controlPowerTimerChange(const Json &value, PowerTimerChange &change,
                             std::string &error);
std::string controlAppId(const Json &value);
std::string controlSoundOutputTarget(const Json &value);
std::string controlSoundOutputAlias(const std::string &target);
// Whether the output plays through a Bluetooth speaker the TV connects itself.
bool soundOutputUsesBluetooth(const std::string &target);
// From `com.webos.service.bluetooth2/device/getStatus`: `connected` when an audio
// device has A2DP connected, else `address` names a paired device that takes A2DP
// (empty when there is none).
struct BluetoothSpeaker {
    bool connected = false;
    std::string address;
};
BluetoothSpeaker bluetoothSpeaker(const Json &deviceStatus);
bool volumeScenarioUnsupported(const Json &reply);

} // namespace service
} // namespace cleantv
