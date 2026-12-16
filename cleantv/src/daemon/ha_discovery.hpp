#pragma once

#include "core/json.hpp"
#include <string>
#include <vector>

namespace cleantv {
namespace daemon {

struct HaDiscoveryOptions {
    std::string topicPrefix = "tv";
    std::string discoveryPrefix = "homeassistant";
    std::string deviceId = "lg_tv";
    Json device;
    Json capabilities;
    Json installedApps;
    Json inputs;
    Json pictureModes;
    Json soundOutputs;
    // The paired Bluetooth audio devices: [{address, name}].
    Json bluetoothDevices;
    Json lgSettings;
    // cleanTV's version, published as each config's origin; none when empty.
    std::string serverVersion;
    bool applyCapabilities = false;
};

struct HaDiscoveryMessage {
    std::string topic;
    std::string payload;
};

struct HaDiscoveryBatch {
    std::vector<HaDiscoveryMessage> publish;
    std::vector<std::string> clear;
};

Json haDiscoveryTemplates();
HaDiscoveryBatch buildHaDiscoveryBatch(const HaDiscoveryOptions &options);
std::string haDefaultEntityId(const std::string &type, const std::string &deviceId,
                              const std::string &entityId);

} // namespace daemon
} // namespace cleantv
