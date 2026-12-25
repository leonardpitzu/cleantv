#pragma once

#include "core/json.hpp"
#include "service/adblock.hpp"
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace cleantv {
namespace service {

// The update block's own state, in the data root: written by the daemon's
// UpdateBlocker, and read here so that the boot hook can restore the table
// before the daemon runs.
const char *const kUpdateBlockStateFile = "update-block.json";
// The Homebrew Channel's "Block system updates": its startup script blocks some
// of the update servers itself while this file exists.
const char *const kHomebrewUpdateFlag = "/var/luna/preferences/webosbrew_block_updates";

struct AdBlockMountOperations {
    std::function<bool(const std::string &, const std::string &)> bind;
    std::function<bool(const std::string &)> unmount;
};

class AdBlockStore {
  public:
    // The settings are kept in dataRoot (flash). The table bound over /etc/hosts
    // is rebuilt from them at every start, so it is kept in tableDirectory (RAM).
    AdBlockStore(std::string dataRoot, std::string tableDirectory, std::string systemRoot,
                 AdBlockMountOperations mountOperations = AdBlockMountOperations());

    std::string mode() const;
    // True when cleanTV's update block is on, or the Homebrew Channel's is.
    bool tvUpdatesBlocked() const;
    bool tableMounted() const;
    bool waitsForSdp() const;
    Json privacyState(bool sdpGraceActive) const;
    bool updateCountry(const std::string &country, bool sdpGraceActive,
                       std::string *error = nullptr) const;
    bool restoreAtBoot(bool sdpGraceActive, std::string *error = nullptr) const;
    bool refreshMountedTable(bool sdpGraceActive, std::string *error = nullptr) const;
    Json setMode(const std::string &mode, bool sdpGraceActive) const;
    // Brings the table in line with the update block, whose state is saved first;
    // fails when that state is not the one asked for.
    Json setTvUpdatesBlocked(bool blocked, bool sdpGraceActive) const;
    Json setCustomHosts(const Json &options, bool sdpGraceActive) const;
    // Keeps AirPlay pairing working while the table blocks the TV's country's time
    // server, and ends that when it does not. Returns what changed, to be logged,
    // or an empty string.
    std::string syncAirplayKeyCheck(bool sdpGraceActive, std::string *error = nullptr) const;


  private:
    std::string rootedSystemPath(const std::string &absolutePath) const;
    std::string dataPath(const std::string &filename) const;
    std::string tablePath() const;
    std::string country() const;
    std::string serverHost() const;
    AdBlockCustomList customHosts() const;
    Json customSummary(const AdBlockCustomList *custom,
                       bool sdpGraceActive) const;
    bool writeHostsTable(const std::string &mode, bool sdpGraceActive,
                         const std::vector<std::string> &foreign,
                         std::string *error) const;
    bool applyHostsTable(bool sdpGraceActive, std::string *error) const;
    bool applyCustomHosts(bool sdpGraceActive, std::string *error) const;
    std::vector<std::string> currentForeignHostsLines() const;

    std::string dataRoot_;
    std::string tableDirectory_;
    std::string systemRoot_;
    AdBlockMountOperations mountOperations_;
    mutable std::mutex mutex_;
};

} // namespace service
} // namespace cleantv
