#pragma once

#include "core/json.hpp"
#include <string>
#include <vector>

namespace cleantv {
namespace daemon {
struct ServerConfig {
    int port = 8080;
    Json document = Json::object();
};

struct ConfigLoadOptions {
    ConfigLoadOptions();

    std::string primaryPath;
    std::string fallbackPath;
    std::string overridePath;
};

struct ConfigLoadResult {
    ServerConfig config;
    // File used for reads and writes. Defaults to the primary path when no
    // valid file exists, matching the legacy server's first-save behavior.
    std::string path;
    bool loaded = false;
    std::vector<std::string> warnings;
};

class ConfigLoader {
  public:
    static ConfigLoadResult load(const ConfigLoadOptions &options = ConfigLoadOptions());
};

// Writes the TV app's settings into the config document atomically, keeping
// unknown keys, under a lock shared with other writers of the file.
class ConfigStore {
  public:
    explicit ConfigStore(std::string path);
    bool writeSettings(const Json &patch, std::string *error = nullptr) const;

  private:
    std::string path_;
};
} // namespace daemon
} // namespace cleantv
