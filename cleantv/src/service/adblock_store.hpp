#pragma once

#include "core/json.hpp"
#include "service/adblock.hpp"
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace cleantv {
namespace service {

struct AdBlockMountOperations {
    std::function<bool(const std::string &, const std::string &)> bind;
    std::function<bool(const std::string &)> unmount;
};

class AdBlockStore {
  public:
    AdBlockStore(std::string dataRoot, std::string systemRoot,
                 AdBlockMountOperations mountOperations = AdBlockMountOperations());

    std::string mode() const;
    bool tvUpdatesBlocked() const;
    bool tableMounted() const;
    bool waitsForSdp() const;
    Json privacyState(bool sdpGraceActive) const;
    // The names blocked at a tier ("ads" or "full"; anything else is the current level,
    // or "ads" while off) as a list for another blocker (see adBlockExport); empty for a
    // format it does not know.
    std::string exportList(const std::string &format, const std::string &tier) const;
    bool updateCountry(const std::string &country, bool sdpGraceActive,
                       std::string *error = nullptr) const;
    bool restoreAtBoot(bool sdpGraceActive, std::string *error = nullptr) const;
    bool refreshMountedTable(bool sdpGraceActive, std::string *error = nullptr) const;
    Json setMode(const std::string &mode, bool sdpGraceActive) const;
    Json setTvUpdatesBlocked(bool blocked, bool sdpGraceActive) const;
    Json setCustomHosts(const Json &options, bool sdpGraceActive) const;
    // Keeps AirPlay pairing working while the table blocks the TV's country's time
    // server, and ends that when it does not. Returns what changed, to be logged,
    // or an empty string.
    std::string syncAirplayKeyCheck(bool sdpGraceActive, std::string *error = nullptr) const;

    const std::string &dataRoot() const;
    const std::string &systemRoot() const;

  private:
    std::string rootedSystemPath(const std::string &absolutePath) const;
    std::string dataPath(const std::string &filename) const;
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
    std::string systemRoot_;
    AdBlockMountOperations mountOperations_;
    mutable std::mutex mutex_;
};

} // namespace service
} // namespace cleantv
