#include <algorithm>
#include "daemon/ha_discovery.hpp"
#include "daemon/ha_entity_catalogue.hpp"
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

using cleantv::Json;
using namespace cleantv::daemon;

namespace {
void check(bool condition, const std::string &message) {
    if (condition)
        return;
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
}

Json encodedBatch(const HaDiscoveryBatch &batch) {
    Json out = Json::array();
    for (const HaDiscoveryMessage &message : batch.publish) {
        Json item = Json::object();
        item.set("topic", Json::text(message.topic));
        item.set("payload", Json::text(message.payload));
        out.add(item);
    }
    return out;
}

Json fullCapabilities() {
    return Json::parse(
        "{\"hasRemoteInfo\":true,\"hasPnwash\":true,\"hasCell\":true,"
        "\"hasHdmiProc\":true,\"hasMediaState\":true,\"hasSoundFormat\":true,"
        "\"hasHdrStatus\":true,\"socArch\":\"aarch64\",\"hasLogoLight\":true,"
        "\"hasOnTimer\":true,\"hasOffTimer\":true,\"thermalPresent\":true,"
        "\"emmcWearPresent\":true,\"hasLightSensor\":true,\"hasRemoteButtons\":true,"
        "\"hdmiSeen\":{\"phy_mode\":true,\"chroma\":true,\"hdcp\":true,"
        "\"allm\":true,\"vrr\":true},\"hasGpuClock\":true,"
        "\"watchHistory\":true,\"isOled\":true}");
}
}

int main(int argc, char **argv) {
    HaDiscoveryOptions defaults;
    const HaDiscoveryBatch baseline = buildHaDiscoveryBatch(defaults);
    if (argc == 2 && std::string(argv[1]) == "--dump") {
        std::cout << encodedBatch(baseline).dump() << '\n';
        return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--dump-dynamic") {
        std::ifstream input(argv[2]);
        if (!input) {
            std::cerr << "could not read dynamic discovery fixture\n";
            return 2;
        }
        const std::string contents((std::istreambuf_iterator<char>(input)),
                                   std::istreambuf_iterator<char>());
        const Json fixture = Json::parse(contents);
        HaDiscoveryOptions dynamic;
        dynamic.installedApps = fixture["installedApps"];
        dynamic.inputs = fixture["inputs"];
        dynamic.pictureModes = fixture["pictureModes"];
        dynamic.soundOutputs = fixture["soundOutputs"];
        dynamic.lgSettings = fixture["lgRows"];
        std::cout << encodedBatch(buildHaDiscoveryBatch(dynamic)).dump() << '\n';
        return 0;
    }

    check(haDiscoveryTemplates().size() == 70,
          "discovery templates do not cover all current entities");
    check(baseline.publish.size() == 70,
          "baseline discovery batch changed the published entity count");
    check(baseline.clear.size() == 57,
          "baseline discovery batch did not clear every retired entity");
    check(baseline.clear[6] == "homeassistant/button/lg_tv/power_on/config" &&
              baseline.clear[7] == "homeassistant/button/lg_tv/power_off/config",
          "the Power On and Power Off buttons the power switch replaced were not cleared");
    check(baseline.clear[8] == "homeassistant/select/lg_tv/screensaver_mode/config",
          "the Screen Saver Mode select cleanTV dropped was not cleared");
    check(std::find(baseline.clear.begin(), baseline.clear.end(),
                    "homeassistant/sensor/lg_tv/oled_panel_hours/config") != baseline.clear.end() &&
              std::find(baseline.clear.begin(), baseline.clear.end(),
                        "homeassistant/binary_sensor/lg_tv/hdmi_allm/config") != baseline.clear.end(),
          "the sensors folded into the headline entities were not cleared");
    check(baseline.publish.front().topic ==
              "homeassistant/sensor/lg_tv/system_health/config",
          "baseline discovery topic changed");
    check(baseline.publish.front().payload.find(
              "\"default_entity_id\":\"sensor.lg_tv_system_health\"") !=
              std::string::npos,
          "default entity id is missing from the native discovery payload");
    struct Published { std::string topic; std::string payload; bool retained; };
    std::vector<Published> messages;
    check(publishHaDiscoveryBatch(baseline,
              [&messages](const std::string &topic, const std::string &payload,
                          bool retained) {
                  messages.push_back({topic, payload, retained});
                  return true;
              }),
          "valid discovery batch was rejected");
    check(messages.size() == baseline.clear.size() + baseline.publish.size(),
          "discovery publisher dropped a clear or config message");
    check(messages.front().payload.empty() && messages.front().retained,
          "retired discovery topics must be cleared with retained empty payloads");
    check(messages[baseline.clear.size()].payload == baseline.publish.front().payload &&
              messages[baseline.clear.size()].retained,
          "discovery configs must publish retained after cleanup messages");

    HaDiscoveryOptions custom;
    custom.topicPrefix = "livingroom";
    custom.discoveryPrefix = "ha";
    custom.deviceId = "living_room";
    custom.allowPower = false;
    custom.piccap = false;
    custom.applyCapabilities = true;
    custom.capabilities = fullCapabilities();
    custom.device = Json::parse(
        "{\"name\":\"Living Room\",\"model\":\"OLED C2\","
        "\"manufacturer\":\"LG\",\"sw_version\":\"webOS 9\"}");
    const HaDiscoveryBatch filtered = buildHaDiscoveryBatch(custom);
    check(filtered.publish.size() == 67,
          "capability and user configuration filters changed the entity set");
    check(filtered.publish.front().topic == "ha/sensor/living_room/system_health/config",
          "custom discovery prefix or device id was not applied");
    check(filtered.publish.front().payload.find("livingroom/telemetry") !=
              std::string::npos,
          "custom state topic prefix was not applied");
    check(filtered.publish.front().payload.find("OLED C2") != std::string::npos,
          "custom device metadata was not applied");
    check(filtered.clear.size() == 60,
          "withheld and retired discovery topics were not scheduled for cleanup");
    // The Input select: connected inputs by the TV's names, Live TV, the apps
    // to watch with (no LG utilities, cleanTV or Homebrew Channel), Home; each once.
    HaDiscoveryOptions sources;
    sources.inputs = Json::parse(
        "[{\"appId\":\"com.webos.app.hdmi1\",\"label\":\"HDMI 1\",\"connected\":true},"
        "{\"appId\":\"com.webos.app.hdmi2\",\"label\":\"Apple TV\",\"connected\":true},"
        "{\"appId\":\"com.webos.app.hdmi3\",\"label\":\"HDMI 3\",\"connected\":false}]");
    sources.installedApps = Json::parse(
        "[{\"id\":\"com.apple.appletv\",\"title\":\"Apple TV\",\"system\":false},"
        "{\"id\":\"com.webos.app.camera\",\"title\":\"Camera\",\"system\":true},"
        "{\"id\":\"io.github.leonardpitzu.cleantv\",\"title\":\"cleanTV\",\"system\":false},"
        "{\"id\":\"org.webosbrew.hbchannel\",\"title\":\"Homebrew Channel\",\"system\":false},"
        "{\"id\":\"com.webos.app.livetv\",\"title\":\"Live TV\",\"system\":true},"
        "{\"id\":\"netflix\",\"title\":\"Netflix\",\"system\":false},"
        "{\"id\":\"com.webos.app.browser\",\"title\":\"Web Browser\",\"system\":true}]");
    Json inputSelect;
    for (const HaDiscoveryMessage &message : buildHaDiscoveryBatch(sources).publish)
        if (message.topic == "homeassistant/select/lg_tv/input/config")
            inputSelect = Json::parse(message.payload);
    check(inputSelect["options"].dump() ==
              "[\"HDMI 1\",\"Apple TV\",\"Live TV\",\"Apple TV (com.apple.appletv)\","
              "\"Netflix\",\"Web Browser\",\"Home\"]",
          "the Input select's options changed: " + inputSelect["options"].dump());
    check(inputSelect["command_topic"].string().find("/command/launch_app") != std::string::npos,
          "the Input select does not launch through launch_app");
    check(std::find(baseline.clear.begin(), baseline.clear.end(),
                    "homeassistant/select/lg_tv/app/config") != baseline.clear.end() &&
              std::find(baseline.clear.begin(), baseline.clear.end(),
                        "homeassistant/select/lg_tv/input_source/config") != baseline.clear.end(),
          "the App and Input Source selects the Input select replaced were not cleared");
    check(haDefaultEntityId("sensor", " Living Room!TV ", "cpu_load") ==
              "sensor.living_room_tv_cpu_load",
          "default entity id slugging changed");
    std::cout << "native Home Assistant discovery: " << baseline.publish.size()
              << " baseline configs, " << filtered.publish.size()
              << " filtered configs\n";
    return 0;
}
