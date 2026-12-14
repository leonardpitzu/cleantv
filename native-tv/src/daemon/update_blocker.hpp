#pragma once

#include "core/json.hpp"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace nativetv {
namespace daemon {

struct UpdateBlockerDeps {
    std::string systemRoot = "/";
    std::string dataRoot;
    // A luna call that waits for its reply: the reply, or an invalid Json when it failed.
    std::function<Json(const std::string &uri, const Json &payload)> luna;
    // Runs a program to its end: its exit code, or -1 when it could not run.
    std::function<int(const std::vector<std::string> &arguments)> run;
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
// iptables chain of its own, phone apps kept from starting an update, and a
// download that starts anyway cancelled. The block is on unless switched off.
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
    // The quick look, every 30 seconds: cancels a download the updater started.
    void guard();
    Json status() const;

  private:
    Json loadState() const;
    void saveState(const Json &state) const;
    std::string supportSetting(const std::string &key) const;
    bool setSupportSetting(const std::string &key, const std::string &value) const;
    std::string iptablesTool() const;
    int iptables(const std::string &tool, const std::vector<std::string> &arguments) const;
    bool firewallDrops(const std::string &tool, const std::string &address) const;
    bool addFirewall(const std::string &tool) const;
    void removeFirewall(const std::string &tool) const;
    std::string blockPhone();
    void unblockPhone();
    std::string phoneState() const;
    bool hostsBlocked(const std::vector<std::string> &hosts) const;
    void apply(Json &state);
    void undo(Json &state);
    void read(Json &status) const;
    void log(const std::string &message) const;
    std::string rooted(const std::string &path) const;

    UpdateBlockerDeps deps_;
    mutable std::mutex mutex_;
    Json status_;
    bool phoneMountedNow_ = false;
    bool installSeen_ = false;
};

// The interface file the phone gateway reads, with only its read-only calls
// left: what is bound over the original while updates are blocked.
std::string updateBlockPhoneInterface(const std::string &original);

} // namespace daemon
} // namespace nativetv
