#include <algorithm>
#include "daemon/ha_discovery.hpp"
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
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
        "\"isOled\":true}");
}
}

int main(int argc, char **argv) {
    HaDiscoveryOptions defaults;
    const HaDiscoveryBatch baseline = buildHaDiscoveryBatch(defaults);
    if (argc == 2 && std::string(argv[1]) == "--dump") {
        std::cout << encodedBatch(baseline).dump() << '\n';
        return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--filter") {
        // The entities published for these capabilities, as sorted type.id names.
        HaDiscoveryOptions options;
        options.applyCapabilities = true;
        options.capabilities = Json::parse(argv[2]);
        if (!options.capabilities.isObject())
            return 2;
        std::vector<std::string> names;
        for (const HaDiscoveryMessage &message : buildHaDiscoveryBatch(options).publish) {
            // homeassistant/<type>/lg_tv/<id>/config
            const size_t typeStart = message.topic.find('/') + 1;
            const size_t typeEnd = message.topic.find('/', typeStart);
            const size_t idStart = message.topic.find('/', typeEnd + 1) + 1;
            const size_t idEnd = message.topic.find('/', idStart);
            names.push_back(message.topic.substr(typeStart, typeEnd - typeStart) + "." +
                            message.topic.substr(idStart, idEnd - idStart));
        }
        std::sort(names.begin(), names.end());
        Json out = Json::array();
        for (const std::string &name : names)
            out.add(Json::text(name));
        std::cout << out.dump() << '\n';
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
        dynamic.bluetoothDevices = fixture["bluetoothDevices"];
        dynamic.lgSettings = fixture["lgRows"];
        std::cout << encodedBatch(buildHaDiscoveryBatch(dynamic)).dump() << '\n';
        return 0;
    }

    const Json templates = haDiscoveryTemplates();
    check(templates.size() == 69, "discovery templates do not cover all current entities");
    // The categories mqtt.entities can switch off.
    const std::set<std::string> categories = {"controls", "oled", "video", "system",
                                              "diagnostics"};
    std::set<std::string> seen;
    for (const Json &entity : templates.items()) {
        const std::string name = entity["type"].string() + "." + entity["id"].string();
        check(categories.count(entity["cat"].string()) != 0,
              "entity has no known category: " + name);
        check(seen.insert(name).second, "entity listed twice: " + name);
    }
    check(baseline.publish.size() == 69,
          "baseline discovery batch changed the published entity count");
    check(baseline.clear == std::vector<std::string>({
              "homeassistant/switch/lg_tv/piccap/config",
              "homeassistant/sensor/lg_tv/watch_time/config"}),
          "the entities the last release dropped were not cleared");
    check(baseline.publish.front().topic ==
              "homeassistant/sensor/lg_tv/system_health/config",
          "baseline discovery topic changed");
    check(baseline.publish.front().payload.find(
              "\"default_entity_id\":\"sensor.lg_tv_system_health\"") !=
              std::string::npos,
          "default entity id is missing from the native discovery payload");

    HaDiscoveryOptions custom;
    custom.topicPrefix = "livingroom";
    custom.discoveryPrefix = "ha";
    custom.deviceId = "living_room";
    custom.applyCapabilities = true;
    custom.capabilities = fullCapabilities();
    custom.device = Json::parse(
        "{\"name\":\"Living Room\",\"model\":\"OLED C2\","
        "\"manufacturer\":\"LG\",\"sw_version\":\"webOS 9\"}");
    const HaDiscoveryBatch filtered = buildHaDiscoveryBatch(custom);
    check(filtered.publish.size() == 69,
          "capability and user configuration filters changed the entity set");
    check(filtered.publish.front().topic == "ha/sensor/living_room/system_health/config",
          "custom discovery prefix or device id was not applied");
    check(filtered.publish.front().payload.find("livingroom/telemetry") !=
              std::string::npos,
          "custom state topic prefix was not applied");
    check(filtered.publish.front().payload.find("OLED C2") != std::string::npos,
          "custom device metadata was not applied");
    check(filtered.clear.size() == 2,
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
    check(haDefaultEntityId("sensor", " Living Room!TV ", "cpu_load") ==
              "sensor.living_room_tv_cpu_load",
          "default entity id slugging changed");
    std::cout << "native Home Assistant discovery: " << baseline.publish.size()
              << " baseline configs, " << filtered.publish.size()
              << " filtered configs\n";
    return 0;
}
