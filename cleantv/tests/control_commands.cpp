#include "service/control_commands.hpp"
#include "service/lg_settings.hpp"
#include <iostream>
#include <string>

using namespace cleantv;

namespace {
int failures = 0;

void check(bool condition, const std::string &message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}
} // namespace

int main() {
    const Json explicitNull = Json::parse("{\"time\":null}");
    check(explicitNull.has("time") && !explicitNull["time"].valid() &&
              !explicitNull.has("missing"),
          "JSON object membership distinguishes explicit null from a missing key");

    check(service::controlVolumeTarget(Json::numeric(72)) == 72,
          "numeric volume is preserved");
    check(service::controlVolumeTarget(Json::numeric(1e30)) == 100 &&
              service::controlVolumeTarget(Json::numeric(38.9)) == 38,
          "numeric volume is cut to a whole number and clamped");
    check(service::controlVolumeStep(Json::text(" -140")) == -100 &&
              service::controlVolumeStep(Json::text("140")) == 100,
          "volume steps clamp to minus and plus one hundred");
    check(service::controlVolumeStep(Json::text("invalid")) == 1,
          "invalid volume steps use the default");
    check(service::controlVolumeTarget(Json::text("  38 ")) == 38 &&
              service::controlVolumeTarget(Json::text("38percent")) == 10,
          "string volume is a number or the default");
    check(service::controlVolumeTarget(Json::text("-4")) == 0,
          "volume is clamped at zero");
    check(service::controlVolumeTarget(Json::text("118")) == 100,
          "volume is clamped at one hundred");
    check(service::controlVolumeTarget(Json::text("not a number")) == 10,
          "invalid volume uses the default");
    check(service::controlVolumeTarget(Json::flag(true)) == 10,
          "boolean volume uses the default");
    check(service::controlVolumeTarget(Json::parse("[47]")) == 10 &&
              service::controlVolumeTarget(Json::parse("{}")) == 10,
          "array and object volume use the default");
    check(service::controlMuteTarget(Json::flag(true)) &&
              service::controlMuteTarget(Json::numeric(1)) &&
              service::controlMuteTarget(Json::text("ON")) &&
              service::controlMuteTarget(Json::text("1")),
          "mute accepts the legacy true values");
    check(!service::controlMuteTarget(Json::text("on")) &&
              !service::controlMuteTarget(Json::numeric(0)) &&
              !service::controlMuteTarget(Json::parse("null")),
          "mute preserves exact string matching and false defaults");
    {
        // getStatus with a speaker paired and asleep, beside the remote
        // and the speaker's own BLE advert (fixtures shortened, addresses invented).
        const char *asleep = R"({"returnValue":true,"devices":[
            {"name":"WOBURN III [LE]","typeOfDevice":"ble","paired":false,"connectedProfiles":[],
             "address":"aa:00:00:00:00:01","serviceClasses":[]},
            {"name":"WOBURN III","typeOfDevice":"bredr","paired":true,"connectedProfiles":[],
             "address":"aa:00:00:00:00:02","classOfDevice":2360340,
             "serviceClasses":[{"mnemonic":"A2DP-sink","category":"/a2dp"},
                               {"mnemonic":"AVRCP-remote","category":"/avrcp"}]},
            {"name":"LGE MR23","typeOfDevice":"ble","paired":true,"connectedProfiles":[],
             "address":"aa:00:00:00:00:03","serviceClasses":[]}]})";
        const service::BluetoothSpeaker sleeping = service::bluetoothSpeaker(Json::parse(asleep));
        check(!sleeping.connected && sleeping.address == "aa:00:00:00:00:02",
              "the paired A2DP speaker is the one connected for Bluetooth output");
        const std::string awake = std::string(asleep).replace(
            std::string(asleep).find("\"connectedProfiles\":[],\n             \"address\":\"aa:00:00:00:00:02\""),
            std::string("\"connectedProfiles\":[]").size(),
            "\"connectedProfiles\":[\"a2dp\",\"avrcp\"]");
        const service::BluetoothSpeaker playing = service::bluetoothSpeaker(Json::parse(awake));
        check(playing.connected && playing.address.empty(),
              "a speaker already connected is left alone");
        check(service::bluetoothSpeaker(Json()).address.empty() &&
                  !service::bluetoothSpeaker(Json::parse(R"({"devices":[{"paired":false,
                       "address":"aa:00:00:00:00:04","serviceClasses":[{"mnemonic":"A2DP-sink"}]}]})"))
                       .address.size(),
              "an unpaired speaker or no answer connects nothing");
        const std::string twoPaired = std::string(asleep).replace(
            std::string(asleep).find("{\"name\":\"LGE MR23\""), 0,
            R"({"name":"Headset","paired":true,"connectedProfiles":[],"address":"aa:00:00:00:00:05",
                "serviceClasses":[{"mnemonic":"A2DP-sink"}]},)");
        const std::vector<service::BluetoothAudioDevice> paired =
            service::pairedBluetoothAudio(Json::parse(twoPaired));
        check(paired.size() == 2 && paired[0].name == "WOBURN III" && paired[1].name == "Headset" &&
                  !paired[0].connected,
              "the paired audio devices are listed, the remote and the BLE twin left out");
        check(service::bluetoothSpeaker(Json::parse(twoPaired), "aa:00:00:00:00:05").address ==
                      "aa:00:00:00:00:05" &&
                  service::bluetoothSpeaker(Json::parse(twoPaired), "aa:00:00:00:00:09").address ==
                      "aa:00:00:00:00:02",
              "the chosen device is connected, else the first paired one");
        check(service::soundOutputUsesBluetooth("bt_soundbar") &&
                  service::soundOutputUsesBluetooth("tv_speaker_bluetooth") &&
                  !service::soundOutputUsesBluetooth("external_arc"),
              "only the Bluetooth outputs connect a speaker");
    }
    {
        const auto status = [](const char *output, bool muted) {
            Json value = Json::object();
            value.set("soundOutput", Json::text(output));
            value.set("muteStatus", Json::flag(muted));
            return value;
        };
        using service::MuteRoute;
        check(service::controlMuteRoute(status("bt_soundbar", false), true) ==
                      MuteRoute::RemoteKey &&
                  service::controlMuteRoute(status("tv_speaker_bluetooth", true), false) ==
                      MuteRoute::RemoteKey &&
                  service::controlMuteRoute(status("tv_speaker_bt_surround", false), true) ==
                      MuteRoute::RemoteKey,
              "a Bluetooth output is muted with the remote's key");
        check(service::controlMuteRoute(status("bt_soundbar", true), true) ==
                      MuteRoute::AlreadySet &&
                  service::controlMuteRoute(status("bt_soundbar", false), false) ==
                      MuteRoute::AlreadySet,
              "the toggling key is not pressed when the state already matches");
        Json unknownState = Json::object();
        unknownState.set("soundOutput", Json::text("bt_soundbar"));
        check(service::controlMuteRoute(status("tv_speaker", false), true) ==
                      MuteRoute::SetMuted &&
                  service::controlMuteRoute(status("external_arc", false), true) ==
                      MuteRoute::SetMuted &&
                  service::controlMuteRoute(unknownState, true) == MuteRoute::SetMuted &&
                  service::controlMuteRoute(Json(), true) == MuteRoute::SetMuted,
              "other outputs, or no mute state to compare, keep setMuted");
    }
    check(service::controlToastMessage(Json::text("")) == "hello" &&
              service::controlToastMessage(Json::flag(false)) == "hello" &&
              service::controlToastMessage(Json::numeric(7)) == "7" &&
              service::controlToastMessage(Json::text("hello")) == "hello",
          "a toast without text says hello");
    check(service::controlToastMessage(Json::text(std::string(130, 'x'))) ==
              std::string(120, 'x'),
          "toast text is capped at 120 characters");
    const std::string unicodeToast = std::string(119, 'x') + u8"🎮" + "tail";
    check(service::controlToastMessage(Json::text(unicodeToast)) ==
              std::string(119, 'x') + u8"🎮",
          "the toast cap counts characters, not bytes, and cuts none");
    check(service::controlRemoteKeyCode(Json::text(" RIGHT ")) == 106 &&
              service::controlRemoteKeyCode(Json::text("ok")) == 28 &&
              service::controlRemoteKeyCode(Json::text("BACK")) == 412 &&
              service::controlRemoteKeyCode(Json::text("settings")) == 139,
          "RCU navigation names are trimmed and case-folded to LG key codes");
    check(service::controlRemoteKeyCode(Json::text("home")) == 0 &&
              service::controlRemoteKeyCode(Json::text("eject_disc")) == 0 &&
              service::controlRemoteKeyCode(Json::numeric(2)) == 0,
          "Home is kept separate from the network-input navigation keys");
    // Every navigation name and its LG code, as controls.js RCU_KEYS (back is
    // LG's own 412 rather than evdev's 158, which acts as a dismissal).
    {
        const struct { const char *name; int code; } table[] = {
            {"up", 103}, {"down", 108}, {"left", 105}, {"right", 106},
            {"ok", 28}, {"back", 412}, {"settings", 139}};
        for (const auto &entry : table)
            check(service::controlRemoteKeyCode(Json::text(entry.name)) == entry.code,
                  std::string("RCU key ") + entry.name + " keeps its LG code");
    }
    check(service::controlMediaKeyCode(Json::text("play")) == 207 &&
              service::controlMediaKeyCode(Json::text("pause")) == 119 &&
              service::controlMediaKeyCode(Json::text("stop")) == 128 &&
              service::controlMediaKeyCode(Json::text("fastForward")) == 208 &&
              service::controlMediaKeyCode(Json::text("fastforward")) == 208 &&
              service::controlMediaKeyCode(Json::text("rewind")) == 168,
          "media keys keep the RCU_KEY_CODES table");
    check(service::controlMediaKeyCode(Json::text("Play")) == 0 &&
              service::controlMediaKeyCode(Json::text("eject_disc")) == 0 &&
              service::controlMediaKeyCode(Json::numeric(207)) == 0,
          "media key names match exactly and unknown ones have no code");
    check(service::controlRemoteHome(Json::text(" Home ")) &&
              service::controlRemoteHome(Json::array()) == false &&
              !service::controlRemoteHome(Json::text("eject_disc")),
          "Home action matches the legacy string coercion and normalization");
    check(service::controlPictureModeTarget(Json::text("  cinema  ")) == "cinema" &&
              service::controlPictureModeTarget(Json::numeric(3)) == "3" &&
              service::controlPictureModeTarget(Json::flag(false)).empty(),
          "picture mode preserves legacy coercion, trimming and empty values");
    std::string energySaving;
    check(service::controlEnergySavingTarget(Json::text(" MAX "), energySaving) &&
              energySaving == "max" &&
              service::controlEnergySavingTarget(Json::text("screen_off"), energySaving) &&
              !service::controlEnergySavingTarget(Json::text("maximum"), energySaving),
          "energy saving accepts and normalizes only the legacy setting values");
    int backlight = -1;
    check(service::controlBacklightTarget(Json::text(" 40.6 "), backlight) &&
              backlight == 41 &&
              service::controlBacklightTarget(Json::numeric(-0.5), backlight) &&
              backlight == 0 &&
              !service::controlBacklightTarget(Json::text("40.6percent"), backlight) &&
              !service::controlBacklightTarget(Json::text("0x10"), backlight) &&
              !service::controlBacklightTarget(Json::text("100.5"), backlight) &&
              !service::controlBacklightTarget(Json::text("off"), backlight),
          "backlight is a number from 0 to 100, rounded");
    check(service::controlIndicatorLightTarget(Json::flag(true)) &&
              service::controlIndicatorLightTarget(Json::text("on")) &&
              service::controlIndicatorLightTarget(Json::text("ON")) &&
              service::controlIndicatorLightTarget(Json::text("true")) &&
              !service::controlIndicatorLightTarget(Json::text("1")) &&
              !service::controlIndicatorLightTarget(Json::text("True")) &&
              !service::controlIndicatorLightTarget(Json::numeric(1)),
          "indicator lights preserve the legacy exact truth-value set");
    std::string logoDimming;
    check(service::controlLogoDimmingTarget(Json::text(" STRONG "), logoDimming) &&
              logoDimming == "strong" &&
              service::controlLogoDimmingTarget(Json::text("Light"), logoDimming) &&
              logoDimming == "light" &&
              service::controlLogoDimmingTarget(Json::text("off"), logoDimming) &&
              !service::controlLogoDimmingTarget(Json::text("High"), logoDimming) &&
              !service::controlLogoDimmingTarget(Json::parse("null"), logoDimming),
          "logo dimming preserves legacy string coercion and supported setting keys");
    const service::LgSettingWrite genre = service::lgSettingWrite(Json::parse(
        "{\"id\":\"gameGenre\",\"value\":\"FPS\"}"));
    check(genre.handled && genre.valid && genre.category == "other" &&
              genre.key == "gameGenre" && genre.storedValue.string() == "FPS",
          "Game Optimizer choices map to LG's category and exact stored value");
    const service::LgSettingWrite badGenre = service::lgSettingWrite(Json::parse(
        "{\"id\":\"gameGenre\",\"value\":\"Racing\"}"));
    check(badGenre.handled && !badGenre.valid &&
              badGenre.error == "That value is not one this setting takes",
          "unsupported Game Optimizer choices are rejected before Luna");
    const service::LgSettingWrite stabilizer = service::lgSettingWrite(Json::parse(
        "{\"id\":\"blackStabilizer\",\"value\":20}"));
    const service::LgSettingWrite invalidStabilizer = service::lgSettingWrite(
        Json::parse("{\"id\":\"blackStabilizer\",\"value\":20.5}"));
    check(stabilizer.handled && stabilizer.valid && stabilizer.storedValue.number() == 20 &&
              invalidStabilizer.handled && !invalidStabilizer.valid,
          "Game Optimizer numeric settings require whole values within LG's range");
    const service::LgSettingWrite enabledSwitch = service::lgSettingWrite(Json::parse(
        "{\"id\":\"freesync\",\"value\":true}"));
    const service::LgSettingWrite stringSwitch = service::lgSettingWrite(Json::parse(
        "{\"id\":\"freesync\",\"value\":\"true\"}"));
    check(enabledSwitch.valid && enabledSwitch.storedValue.string() == "on" &&
              stringSwitch.valid && stringSwitch.storedValue.string() == "off",
          "LG setting switches treat only Boolean true as enabled");
    const service::LgSettingWrite onPropertyOverridesValue =
        service::lgSettingWrite(Json::parse(
            "{\"id\":\"gameGenre\",\"on\":true,\"value\":\"FPS\"}"));
    check(onPropertyOverridesValue.handled && !onPropertyOverridesValue.valid,
          "an explicit on property takes precedence over a choice value like Node");
    const service::LgSettingWrite soundSetting = service::lgSettingWrite(Json::parse(
        "{\"id\":\"aigamesound\",\"on\":true}"));
    check(soundSetting.handled && soundSetting.valid && soundSetting.category == "sound" &&
              soundSetting.key == "aigamesound" &&
              soundSetting.storedValue.string() == "on",
          "AI Game Sound writes the sound category and switch value");
    const service::LgSettingWrite unknown = service::lgSettingWrite(Json::parse(
        "{\"id\":\"systemPin\",\"value\":false}"));
    check(!unknown.handled, "LG settings outside the table are not written");
    std::string sleepTimer;
    check(service::controlSleepTimerTarget(Json(), sleepTimer) && sleepTimer == "off" &&
              service::controlSleepTimerTarget(Json::numeric(30), sleepTimer) &&
              sleepTimer == "30" &&
              service::controlSleepTimerTarget(Json::text(" 120 "), sleepTimer) &&
              sleepTimer == "120" &&
              !service::controlSleepTimerTarget(Json::numeric(15), sleepTimer) &&
              !service::controlSleepTimerTarget(Json::text("Off"), sleepTimer),
          "sleep timer preserves null default, trimming and LG's accepted values");
    check(service::sleepTimerStepFromRemaining(Json::parse(
              "{\"returnValue\":true,\"sleepTimeSecond\":0}")) == "off" &&
              service::sleepTimerStepFromRemaining(Json::parse(
                  "{\"returnValue\":true,\"sleepTimeMinute\":9,\"sleepTimeSecond\":58}")) == "10" &&
              service::sleepTimerStepFromRemaining(Json::parse(
                  "{\"returnValue\":true,\"sleepTimeMinute\":10,\"sleepTimeSecond\":1}")) == "30" &&
              service::sleepTimerStepFromRemaining(Json::parse(
                  "{\"returnValue\":true,\"sleepTimeMinute\":239,\"sleepTimeSecond\":0}")) == "120",
          "a running sleep timer shows as the smallest step covering the time left");
    check(service::sleepTimerStepFromRemaining(Json()).empty() &&
              service::sleepTimerStepFromRemaining(Json::parse(
                  "{\"returnValue\":false,\"errorText\":\"Unknown method\"}")).empty() &&
              service::sleepTimerStepFromRemaining(Json::parse(
                  "{\"returnValue\":true}")).empty(),
          "a TV without the countdown leaves the sleep timer to its setting");
    service::PowerTimerChange timerChange;
    std::string timerError;
    const Json validTimer = Json::parse(
        "{\"timer\":\"off\",\"time\":\"23:30\",\"days\":[0,6]}");
    check(service::controlPowerTimerChange(validTimer, timerChange, timerError) &&
              timerChange.timer == "off" && timerChange.enableKey == "offTimerEnable" &&
              timerChange.settings["offTimerHour"].string() == "23" &&
              timerChange.settings["offTimerMinute"].string() == "30" &&
              timerChange.settings["offTimerWeekday"].string() == "65",
          "timer updates normalize time and build LG's Sunday-first day bitmask");
    check(!service::controlPowerTimerChange(
              Json::parse("{\"timer\":\"on\",\"days\":null}"),
              timerChange, timerError) &&
              timerError == "days must be a list of 0 (Sunday) to 6 (Saturday)",
          "an explicit null day list is rejected instead of treated as omitted");
    check(!service::controlPowerTimerChange(
              Json::parse("{\"timer\":\"on\",\"time\":null}"),
              timerChange, timerError) &&
              timerError == "the time must be HH:MM, from 00:00 to 23:59",
          "an explicit null time is validated as a supplied value");
    check(!service::controlPowerTimerChange(Json::parse("{\"timer\":\"on\"}"),
                                            timerChange, timerError) &&
              timerError == "nothing to change",
          "a timer without changes or an enable request is rejected");
    check(service::controlAppId(Json::text("  com.webos.app.netflix  ")) ==
              "com.webos.app.netflix" &&
              service::controlAppId(Json::flag(true)).empty(),
          "app ids are trimmed text");
    check(service::controlSoundOutputTarget(Json::text("  optical  ")) == "optical" &&
              service::controlSoundOutputTarget(Json()).empty() &&
              service::controlSoundOutputAlias("optical") == "external_optical" &&
              service::controlSoundOutputAlias("external_optical") == "optical" &&
              service::controlSoundOutputAlias("tv_speaker") == "internal" &&
              service::controlSoundOutputAlias("internal") == "tv_speaker" &&
              service::controlSoundOutputAlias("external_arc").empty(),
          "sound output accepts trimmed legacy values and only known firmware aliases");
    check(service::volumeScenarioUnsupported(Json::parse(
              "{\"errorText\":\"Current Scenario doesn't support volume\"}")),
          "unsupported output scenario is detected without case sensitivity");
    check(!service::volumeScenarioUnsupported(Json::parse(
              "{\"errorText\":\"permission denied\"}")),
          "other Luna refusals are not classified as unsupported scenarios");
    if (failures)
        return 1;
    std::cout << "native control command checks passed\n";
    return 0;
}
