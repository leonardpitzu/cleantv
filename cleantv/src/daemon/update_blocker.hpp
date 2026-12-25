#pragma once

#include "core/json.hpp"

#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace cleantv {
namespace daemon {

struct UpdateBlockerDeps {
    std::string systemRoot = "/";
    std::string dataRoot;
    // A luna call that waits for its reply: the reply, or an invalid Json when it failed.
    std::function<Json(const std::string &uri, const Json &payload)> luna;
    // Runs a program to its end: its exit code, or -1 when it could not run.
    // What it printed goes to output, when that is given.
    std::function<int(const std::vector<std::string> &arguments, std::string *output)> run;
    // Puts the update and Remote Support servers in /etc/hosts, or takes them out.
    std::function<bool(bool blocked)> blockHosts;
    std::function<bool(const std::string &source, const std::string &target)> bindMount;
    std::function<bool(const std::string &target)> unmount;
    // Seconds since the epoch.
    std::function<int64_t()> now;
    std::function<void(const std::string &message)> log;
};

// FW Block's layers against LG firmware updates: webOS's update check and
// Automatic software update off, a found update deleted, the update and
// Remote Support servers in /etc/hosts, their addresses dropped by an
// iptables chain of its own (or by blackhole routes, on a kernel without packet
// filtering), phone apps kept from starting an update, and a download that
// starts anyway cancelled. The block is on unless switched off, whatever the
// Homebrew Channel's own "Block system updates" is set to.
class UpdateBlocker {
  public:
    explicit UpdateBlocker(UpdateBlockerDeps deps);

    bool blocked() const;
    // Applies every layer, or undoes them and puts back the settings saved
    // when the block first went on. Returns status().
    Json setBlocked(bool blocked);
    // The full check, at start and every 10 minutes: applies what is missing
    // while blocked, and reads what LG's updater has left. Returns status().
    Json check();
    // The quick look, every 30 seconds: cancels a download the updater started,
    // and applies the block again when the Homebrew Channel's switch lifted it.
    void guard();
    Json status() const;

  private:
    Json loadState() const;
    void saveState(const Json &state) const;
    std::string supportSetting(const std::string &key) const;
    bool setSupportSetting(const std::string &key, const std::string &value);
    std::string systemTool(const std::string &name) const;
    int iptables(const std::string &tool, const std::vector<std::string> &arguments) const;
    // Which of the update and Remote Support addresses traffic cannot reach.
    std::set<std::string> unreachableAddresses() const;
    std::set<std::string> blackholeRoutes() const;
    void blockAddresses(Json &state);
    void unblockAddresses(Json &state);
    std::string blockPhone();
    void unblockPhone();
    std::string phoneState() const;
    bool hostsBlocked(const std::vector<std::string> &hosts) const;
    Json setBlockedLocked(bool blocked);
    void apply(Json &state);
    void undo(Json &state);
    void read(Json &status) const;
    void log(const std::string &message) const;
    // For what a check would otherwise repeat every 10 minutes.
    void logOnce(const std::string &message);
    std::string rooted(const std::string &path) const;

    UpdateBlockerDeps deps_;
    mutable std::mutex mutex_;
    Json status_;
    bool phoneMountedNow_ = false;
    bool installSeen_ = false;
    bool homebrewFlagRetried_ = false;
    // Found when iptables is first run; it holds until the TV gets other firmware.
    mutable bool noPacketFilter_ = false;
    // Settings this TV's settings service refuses to change.
    std::set<std::string> lockedSettings_;
    std::set<std::string> logged_;
};

// The interface file the phone gateway reads, with only its read-only calls
// left: what is bound over the original while updates are blocked.
std::string updateBlockPhoneInterface(const std::string &original);

} // namespace daemon
} // namespace cleantv
