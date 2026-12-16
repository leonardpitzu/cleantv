#pragma once

#include "core/json.hpp"
#include "service/oled_care.hpp"

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>

namespace cleantv {
namespace daemon {

class LunaClient;
class Logger;

// The OLED panel's figures for the stats: whether the panel is OLED, its hours,
// compensation and protections. LG's services answer slowly, so the reading is
// held, kept on disk for a start while the TV is off, and read again when due.
class OledReader {
  public:
    // `writes` counts the server's setting writes: one makes the next read fresh.
    OledReader(LunaClient &luna, std::string systemRoot, std::string savePath, Json config,
               const std::atomic<unsigned long long> &writes, Logger *logger);

    bool isOled();
    Json stats(const Json &pictureSettings, const Json &powerState);

  private:
    Json readProtections(bool &answered, bool &refused);
    Json confirmedProtections(Json protections);
    Json protectionsFromProperties();

    LunaClient &luna_;
    const std::string systemRoot_;
    const std::string savePath_;
    const Json config_;
    const std::atomic<unsigned long long> &writes_;
    Logger *logger_;

    std::mutex mutex_;
    int panel_ = -1; // -1 undecided, 0 not OLED, 1 OLED
    service::OledCareSources cached_;
    std::chrono::steady_clock::time_point cachedAt_;
    unsigned long long writesSeen_ = 0;
    bool loaded_ = false;   // the saved reading read
    bool restored_ = false; // a saved reading stands in
    bool wasOn_ = true;
};

} // namespace daemon
} // namespace cleantv
