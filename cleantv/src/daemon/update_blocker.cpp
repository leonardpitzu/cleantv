#include "daemon/update_blocker.hpp"
#include "core/text.hpp"
#include "core/files.hpp"

#include "daemon/json_file.hpp"
#include "service/adblock.hpp"
#include "service/adblock_store.hpp"

#include <fstream>
#include <iterator>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace cleantv {
namespace daemon {
namespace {

const char *const kChain = "CLEANTV_UPDATES";
// The updater reaches this one without a name ("networkupdate"), so the hosts
// table does not stop it.
const char *const kUpdateAddress = "156.147.69.32";
// Where LG Remote Support connects without a name.
const char *const kRemoteSupportAddresses[] = {"165.244.62.249", "165.244.99.174"};
const char *const kBlockedAddresses[] = {kUpdateAddress, kRemoteSupportAddresses[0],
                                         kRemoteSupportAddresses[1]};
const size_t kBlockedAddressCount = sizeof(kBlockedAddresses) / sizeof(kBlockedAddresses[0]);

const char *const kSettingsGet = "com.webos.settingsservice/getSystemSettings";
const char *const kSettingsSet = "com.webos.settingsservice/setSystemSettings";
const char *const kUpdateStatus = "com.webos.service.update/getStatus";
const char *const kUpdateCancel = "com.webos.service.update/cancelUpdate";
// Hidden: the check webOS makes on its own. The visible "Automatic software
// update" is automaticUpdate. Neither stops the one check the updater makes in
// the first half minute after a restart: FW Block found that a C2's updater
// takes the stored text "false" as on.
const char *const kCheckSetting = "softwareUpdateEnable";
const char *const kAutomaticSetting = "automaticUpdate";

// An update webOS found and keeps until it is installed.
const char *const kFoundUpdates[] = {"/mnt/lg/cmn_data/swupdate/Image_Update_Info.xml",
                                     "/mnt/lg/cmn_data/swupdate/Package_Update_Info.xml"};
// The updater's working files: a network update (also during a check), a USB
// update, and either one in progress.
const char *const kNetworkRunning = "/tmp/nsu-running";
const char *const kUsbRunning = "/tmp/usbupdate-running";
const char *const kInProgress = "/mnt/lg/cmn_data/.UpdateIsInprogress";
// Firmware the updater downloaded or copied from USB.
const char *const kDownloads[] = {"/mnt/lg/appstore/swupdatefile.epk",
                                  "/mnt/lg/cmn_data/swupdatefile.epk",
                                  "/mnt/lg/appstore/.update/usbupdatefile.epk",
                                  "/mnt/lg/cmn_data/usbupdatefile.epk"};
// LG's flag files that force an update or switch on its debug overrides.
const char *const kForceFlag = "/mnt/lg/cmn_data/.forceUpdateFlagFile";
const char *const kDebugFlags[] = {"/mnt/lg/cmn_data/debugVersionCheck",
                                   "/mnt/lg/cmn_data/debugDownload",
                                   "/mnt/lg/cmn_data/.UpdateDebug"};
// Flag files that send the updater to another server type.
const char *const kServerTypes[] = {"Network", "Test", "SDP", "Origin"};

// What the phone gateway lets paired phone apps call on the update service;
// the same path on every firmware FW Block checked, 2018 to 2025. It reads the
// file about 20 s after the boot hooks run, so a copy bound over it later
// holds from the next start, unless the boot hook binds it first.
const char *const kPhoneInterface =
    "/usr/palm/services/com.webos.service.secondscreen.gateway/interfaces/"
    "com.webos.service.update.interface";
const char *const kPhoneCopy = "update.interface";
// Left by the boot hook when it bound the copy before the gateway started.
const char *const kPhoneBootMark = "/tmp/cleantv-phone-boot";
const char *const kPhoneUpdateCall = "UPDATE_FROM_REMOTE_APP";

// Settings come back as "true" or true, "on" or "off".
std::string settingText(const Json &value) {
    if (value.isBoolean()) return value.boolean() ? "true" : "false";
    return value.isString() ? value.string() : std::string();
}

bool replied(const Json &reply) {
    return reply.isObject() && reply["returnValue"].boolean(false);
}

} // namespace

std::string updateBlockPhoneInterface(const std::string &original) {
    std::ostringstream output;
    output << "{\n\t\"service\": \"com.webos.service.update\",\n\t\"methods\": [\n";
    const char *separator = "";
    for (const char *method : {"getCurrentSWInformation", "getVersion"}) {
        if (!contains(original, std::string("\"/") + method + "\"")) continue;
        output << separator << "\t\t{\"path\": \"/" << method
               << "\", \"requiredPermissions\": [\"READ_UPDATE_INFO\"]}";
        separator = ",\n";
    }
    output << "\n\t]\n}\n";
    return output.str();
}

UpdateBlocker::UpdateBlocker(UpdateBlockerDeps deps) : deps_(std::move(deps)) {}

std::string UpdateBlocker::rooted(const std::string &path) const {
    return cleantv::rooted(deps_.systemRoot, path);
}

void UpdateBlocker::log(const std::string &message) const {
    if (deps_.log) deps_.log("updates: " + message);
}

Json UpdateBlocker::loadState() const {
    const JsonFileResult loaded = JsonFile(deps_.dataRoot + "/" + service::kUpdateBlockStateFile).load();
    Json state = loaded.value.isObject() ? loaded.value : Json::object();
    if (!state["blocked"].isBoolean()) state.set("blocked", Json::flag(true));
    if (!state["original"].isObject()) state.set("original", Json::object());
    return state;
}

void UpdateBlocker::saveState(const Json &state) const {
    std::string error;
    if (!JsonFile(deps_.dataRoot + "/" + service::kUpdateBlockStateFile).save(state, &error))
        log("could not save " + std::string(service::kUpdateBlockStateFile) + ": " + error);
}

bool UpdateBlocker::blocked() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return loadState()["blocked"].boolean(true);
}

std::string UpdateBlocker::supportSetting(const std::string &key) const {
    if (!deps_.luna) return std::string();
    Json payload = Json::object();
    payload.set("category", Json::text("support"));
    Json keys = Json::array();
    keys.add(Json::text(key));
    payload.set("keys", keys);
    const Json reply = deps_.luna(kSettingsGet, payload);
    const std::string value = settingText(reply["settings"][key]);
    return value == "true" || value == "false" || value == "on" || value == "off" ? value
                                                                                   : std::string();
}

void UpdateBlocker::logOnce(const std::string &message) {
    if (logged_.insert(message).second) log(message);
}

bool UpdateBlocker::setSupportSetting(const std::string &key, const std::string &value) {
    if (!deps_.luna) return false;
    Json settings = Json::object();
    settings.set(key, Json::text(value));
    Json payload = Json::object();
    payload.set("category", Json::text("support"));
    payload.set("settings", settings);
    const Json reply = deps_.luna(kSettingsSet, payload);
    if (replied(reply)) return true;
    // Some firmware has no softwareUpdateEnable that can be written.
    if (contains(reply["errorText"].string(), "No matched extended item")) lockedSettings_.insert(key);
    return false;
}

std::string UpdateBlocker::systemTool(const std::string &name) const {
    for (const char *directory : {"/usr/sbin/", "/sbin/", "/usr/bin/", "/bin/"}) {
        const std::string path = rooted(directory + name);
        if (::access(path.c_str(), X_OK) == 0) return path;
    }
    return std::string();
}

// With -w the call waits for the xtables lock instead of failing while
// anything else uses iptables, which reads a rule that is there as missing.
// iptables before 1.4.20 has no -w and exits 2 on it.
int UpdateBlocker::iptables(const std::string &tool, const std::vector<std::string> &arguments) const {
    if (!deps_.run || tool.empty() || noPacketFilter_) return -1;
    std::vector<std::string> command = {tool, "-w", "5"};
    command.insert(command.end(), arguments.begin(), arguments.end());
    int code = deps_.run(command, nullptr);
    if (code == 2) {
        command.erase(command.begin() + 1, command.begin() + 3);
        code = deps_.run(command, nullptr);
    }
    // "can't initialize iptables table": the kernel has no packet filtering.
    if (code == 3) noPacketFilter_ = true;
    return code;
}

std::set<std::string> UpdateBlocker::blackholeRoutes() const {
    std::set<std::string> found;
    const std::string tool = systemTool("ip");
    std::string output;
    if (!deps_.run || tool.empty() || deps_.run({tool, "route", "show"}, &output) != 0) return found;
    std::istringstream lines(output);
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream fields(line);
        std::string type, address;
        if (!(fields >> type >> address) || type != "blackhole") continue;
        const size_t prefix = address.find("/32");
        found.insert(prefix == std::string::npos ? address : address.substr(0, prefix));
    }
    return found;
}

std::set<std::string> UpdateBlocker::unreachableAddresses() const {
    std::set<std::string> found;
    const std::string tool = systemTool("iptables");
    if (iptables(tool, {"-C", "OUTPUT", "-j", kChain}) == 0)
        for (const char *address : kBlockedAddresses)
            if (iptables(tool, {"-C", kChain, "-d", address, "-j", "DROP"}) == 0) found.insert(address);
    const std::set<std::string> routes =
        found.size() == kBlockedAddressCount ? std::set<std::string>() : blackholeRoutes();
    for (const char *address : kBlockedAddresses)
        if (routes.count(address)) found.insert(address);
    return found;
}

void UpdateBlocker::blockAddresses(Json &state) {
    std::set<std::string> blocked = unreachableAddresses();
    if (blocked.size() == kBlockedAddressCount) return;
    const std::string tool = systemTool("iptables");
    if (!tool.empty() && !noPacketFilter_) {
        (void)iptables(tool, {"-N", kChain});
        for (const char *address : kBlockedAddresses)
            if (iptables(tool, {"-C", kChain, "-d", address, "-j", "DROP"}) != 0)
                (void)iptables(tool, {"-A", kChain, "-d", address, "-j", "DROP"});
        if (iptables(tool, {"-C", "OUTPUT", "-j", kChain}) != 0)
            (void)iptables(tool, {"-I", "OUTPUT", "1", "-j", kChain});
        blocked = unreachableAddresses();
    }
    const std::string ip = systemTool("ip");
    Json routes = state["routes"].isArray() ? state["routes"] : Json::array();
    for (const char *address : kBlockedAddresses) {
        if (blocked.count(address)) continue;
        if (!deps_.run || ip.empty() ||
            deps_.run({ip, "route", "add", "blackhole", address}, nullptr) != 0) {
            logOnce(std::string("could not block ") + address);
            continue;
        }
        logOnce(std::string("blocked ") + address + " by a blackhole route");
        // Kept, so that switching the block off removes only cleanTV's routes.
        bool known = false;
        for (const Json &route : routes.items()) known = known || route.string() == address;
        if (!known) routes.add(Json::text(address));
    }
    if (routes.size() > 0) state.set("routes", routes);
}

void UpdateBlocker::unblockAddresses(Json &state) {
    const std::string tool = systemTool("iptables");
    for (int i = 0; i < 10 && iptables(tool, {"-C", "OUTPUT", "-j", kChain}) == 0; ++i)
        (void)iptables(tool, {"-D", "OUTPUT", "-j", kChain});
    (void)iptables(tool, {"-F", kChain});
    (void)iptables(tool, {"-X", kChain});

    if (state["routes"].size() == 0) return;
    const std::string ip = systemTool("ip");
    const std::set<std::string> present = blackholeRoutes();
    Json kept = Json::array();
    for (const Json &route : state["routes"].items()) {
        const std::string address = route.string();
        if (!present.count(address)) continue;
        if (deps_.run({ip, "route", "del", "blackhole", address}, nullptr) != 0) {
            log("could not remove the blackhole route to " + address);
            kept.add(route);
        }
    }
    state.set("routes", kept);
}

std::string UpdateBlocker::phoneState() const {
    const std::string target = rooted(kPhoneInterface);
    if (!exists(target)) return "absent";
    if (contains(readText(target), kPhoneUpdateCall)) return "open";
    if (exists(rooted(kPhoneBootMark))) return "blocked";
    // Bound by this start: the gateway read the original before it.
    if (phoneMountedNow_ || exists(deps_.dataRoot + "/" + kPhoneCopy)) return "next-start";
    // Kept closed by something else.
    return "blocked";
}

std::string UpdateBlocker::blockPhone() {
    const std::string target = rooted(kPhoneInterface);
    const std::string original = readText(target);
    if (original.empty() || !contains(original, kPhoneUpdateCall)) return phoneState();
    const std::string copy = deps_.dataRoot + "/" + kPhoneCopy;
    // Bind-mounted over the system's file, so it stays readable to the services that load it.
    if (!writeAtomic(copy, updateBlockPhoneInterface(original), nullptr, WriteOptions(0644))) {
        log("could not write " + copy);
        return "open";
    }
    if (!deps_.bindMount || !deps_.bindMount(copy, target)) {
        log("could not keep phone apps from starting an update");
        return "open";
    }
    phoneMountedNow_ = true;
    log("phone apps can no longer start an update, from the next TV start");
    return phoneState();
}

void UpdateBlocker::unblockPhone() {
    const std::string target = rooted(kPhoneInterface);
    const std::string copy = deps_.dataRoot + "/" + kPhoneCopy;
    if (!exists(copy)) return;
    for (int i = 0; i < 3 && !contains(readText(target), kPhoneUpdateCall); ++i)
        if (!deps_.unmount || !deps_.unmount(target)) break;
    if (contains(readText(target), kPhoneUpdateCall)) {
        (void)::unlink(copy.c_str());
        (void)::unlink(rooted(kPhoneBootMark).c_str());
        phoneMountedNow_ = false;
        log("phone apps can start an update again from the next TV start");
    } else {
        log("could not undo the phone app block");
    }
}

bool UpdateBlocker::hostsBlocked(const std::vector<std::string> &hosts) const {
    const std::string table = readText(rooted("/etc/hosts"));
    std::istringstream lines(table);
    std::vector<std::string> sunk;
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream fields(line);
        std::string address, name;
        if (!(fields >> address) || (address != "0.0.0.0" && address != "127.0.0.1")) continue;
        while (fields >> name && name[0] != '#') sunk.push_back(name);
    }
    for (const std::string &host : hosts) {
        bool found = false;
        for (const std::string &name : sunk) found = found || name == host;
        if (!found) return false;
    }
    return true;
}

void UpdateBlocker::apply(Json &state) {
    // The phone block first: the gateway reads its files soon after a start,
    // and the settings calls below can be slow.
    (void)blockPhone();

    // The Homebrew Channel's block, when it was on first, had already switched
    // the check off, so what is read now is not LG's own value.
    const std::string homebrewFlag = rooted(service::kHomebrewUpdateFlag);
    const bool homebrewBlocked = exists(homebrewFlag);
    Json original = Json::object();
    for (const char *key : {kCheckSetting, kAutomaticSetting}) {
        const bool isCheck = std::string(key) == kCheckSetting;
        const std::string off = isCheck ? "false" : "off";
        const std::string value = supportSetting(key);
        // Saved once, so switching the block off puts back what LG had.
        Json saved = state["original"][key];
        if (!saved.isString() && !value.empty())
            saved = Json::text(isCheck && homebrewBlocked ? "true" : value);
        if (value.empty()) {
            logOnce(std::string("could not read ") + key);
        } else if (value != off && !lockedSettings_.count(key)) {
            if (setSupportSetting(key, off))
                log(std::string("turned ") + key + " off");
            else if (lockedSettings_.count(key))
                log(std::string(key) + " can't be changed on this TV; the other layers cover it");
            else
                logOnce(std::string("could not turn ") + key + " off");
        }
        if (saved.isString() && !lockedSettings_.count(key)) original.set(key, saved);
    }
    state.set("original", original);
    // Kept on, so that the Homebrew Channel's startup script, which runs before
    // cleanTV's boot hook, blocks the update servers it knows until then.
    if (!homebrewBlocked) (void)writeAtomic(homebrewFlag, std::string(), nullptr, WriteOptions(0644));

    for (const char *found : kFoundUpdates) {
        const std::string path = rooted(found);
        if (exists(path) && ::unlink(path.c_str()) == 0) log("deleted an update webOS had found: " + path);
    }

    std::vector<std::string> hosts = service::adBlockUpdateHosts();
    for (const std::string &host : service::adBlockRemoteSupportHosts()) hosts.push_back(host);
    if (!hostsBlocked(hosts) && (!deps_.blockHosts || !deps_.blockHosts(true)))
        logOnce("could not put the update servers in /etc/hosts");

    blockAddresses(state);
}

void UpdateBlocker::undo(Json &state) {
    unblockPhone();
    Json original = state["original"];
    Json kept = Json::object();
    const struct {
        const char *key;
        const char *on;
    } settings[] = {{kCheckSetting, "true"}, {kAutomaticSetting, "on"}};
    for (const auto &setting : settings) {
        const std::string value = original[setting.key].string();
        if (value != setting.on) continue;
        if (setSupportSetting(setting.key, value)) {
            log(std::string("turned ") + setting.key + " back on");
        } else {
            log(std::string("could not turn ") + setting.key + " back on");
            kept.set(setting.key, Json::text(value));
        }
    }
    // A setting that could not be put back stays saved, to try again.
    state.set("original", kept);
    // Left on, it would keep the update servers blocked from the next start.
    (void)::unlink(rooted(service::kHomebrewUpdateFlag).c_str());
    if (deps_.blockHosts && !deps_.blockHosts(false))
        log("could not take the update servers out of /etc/hosts");
    unblockAddresses(state);
}

void UpdateBlocker::read(Json &status) const {
    Json layers = Json::object();
    const auto onOff = [](const std::string &value) {
        if (value == "true" || value == "on") return Json::text("on");
        if (value == "false" || value == "off") return Json::text("off");
        return Json::text("unknown");
    };
    const Json check = onOff(supportSetting(kCheckSetting));
    layers.set("check", check.string() != "off" && lockedSettings_.count(kCheckSetting)
                            ? Json::text("locked") : check);
    layers.set("automatic", onOff(supportSetting(kAutomaticSetting)));
    layers.set("hosts", Json::text(hostsBlocked(service::adBlockUpdateHosts()) ? "blocked" : "open"));

    const std::set<std::string> unreachable = unreachableAddresses();
    const bool canBlockAddresses =
        !systemTool("ip").empty() || (!systemTool("iptables").empty() && !noPacketFilter_);
    layers.set("firewall", Json::text(unreachable.count(kUpdateAddress) ? "blocked"
                                      : canBlockAddresses ? "open" : "unsupported"));
    bool remoteSupport = hostsBlocked(service::adBlockRemoteSupportHosts());
    if (canBlockAddresses)
        for (const char *address : kRemoteSupportAddresses)
            remoteSupport = remoteSupport && unreachable.count(address) > 0;
    layers.set("remoteSupport", Json::text(remoteSupport ? "blocked" : "open"));
    layers.set("phone", Json::text(phoneState()));
    status.set("layers", layers);

    bool found = false;
    for (const char *path : kFoundUpdates) found = found || exists(rooted(path));
    status.set("found", Json::flag(found));

    Json downloads = Json::array();
    for (const char *download : kDownloads) {
        struct stat info;
        const std::string path = rooted(download);
        if (::stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) continue;
        Json entry = Json::object();
        entry.set("path", Json::text(download));
        entry.set("bytes", Json::numeric(static_cast<double>(info.st_size)));
        entry.set("usb", Json::flag(contains(download, "usbupdatefile")));
        downloads.add(entry);
    }
    status.set("downloads", downloads);

    Json flags = Json::array();
    if (exists(rooted(kForceFlag))) flags.add(Json::text("force"));
    bool debug = false;
    for (const char *flag : kDebugFlags) debug = debug || exists(rooted(flag));
    if (debug) flags.add(Json::text("debug"));
    status.set("flags", flags);
    std::string server;
    for (const char *type : kServerTypes)
        if (server.empty() && exists(rooted(std::string("/mnt/lg/cmn_data/update/.nsuServerType") + type)))
            server = type;
    status.set("server", Json::text(server));
}

Json UpdateBlocker::setBlocked(bool blocked) {
    std::lock_guard<std::mutex> lock(mutex_);
    return setBlockedLocked(blocked);
}

Json UpdateBlocker::setBlockedLocked(bool blocked) {
    Json state = loadState();
    const bool was = state["blocked"].boolean(true);
    state.set("blocked", Json::flag(blocked));
    // First, because the hosts table is built from the saved state.
    saveState(state);
    if (blocked) {
        apply(state);
        if (!was) log("block switched on");
    } else {
        undo(state);
        if (was) log("block switched off");
    }
    saveState(state);
    Json status = Json::object();
    status.set("blocked", Json::flag(blocked));
    status.set("checkedAt", Json::numeric(static_cast<double>(deps_.now ? deps_.now() : 0)));
    status.set("cancelled", Json::numeric(state["cancelled"].number(0)));
    status.set("lastCancel", Json::numeric(state["lastCancel"].number(0)));
    status.set("installing", Json::flag(installSeen_));
    read(status);
    status_ = status;
    return status_;
}

Json UpdateBlocker::check() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const Json state = loadState();
        if (!state["blocked"].boolean(true)) {
            // Switched off: only read, so nothing is undone again every time.
            Json status = Json::object();
            status.set("blocked", Json::flag(false));
            status.set("checkedAt", Json::numeric(static_cast<double>(deps_.now ? deps_.now() : 0)));
            status.set("cancelled", Json::numeric(state["cancelled"].number(0)));
            status.set("lastCancel", Json::numeric(state["lastCancel"].number(0)));
            status.set("installing", Json::flag(installSeen_));
            read(status);
            status_ = status;
            return status_;
        }
    }
    return setBlocked(true);
}

void UpdateBlocker::guard() {
    std::lock_guard<std::mutex> lock(mutex_);
    Json state = loadState();
    if (!state["blocked"].boolean(true)) return;
    // The Homebrew Channel's switch, turned off, removes its flag and turns
    // LG's update check back on. Tried once, for a TV the flag can't be written on.
    if (exists(rooted(service::kHomebrewUpdateFlag))) {
        homebrewFlagRetried_ = false;
    } else if (!homebrewFlagRetried_) {
        homebrewFlagRetried_ = true;
        (void)setBlockedLocked(true);
        state = loadState();
    }
    const bool usb = exists(rooted(kUsbRunning));
    if (!exists(rooted(kNetworkRunning)) && !exists(rooted(kInProgress)) && !usb) {
        installSeen_ = false;
        return;
    }
    // A USB update was started on purpose by someone at the TV.
    if (usb || !deps_.luna) return;
    // Asked only while a working file says the updater is busy, so it is not
    // woken for nothing.
    const std::string updater = deps_.luna(kUpdateStatus, Json::object())["status"].string();
    if (contains(updater, "download")) {
        (void)deps_.luna(kUpdateCancel, Json::object());
        for (const char *found : kFoundUpdates) (void)::unlink(rooted(found).c_str());
        const int64_t now = deps_.now ? deps_.now() : 0;
        state.set("cancelled", Json::numeric(state["cancelled"].number(0) + 1));
        state.set("lastCancel", Json::numeric(static_cast<double>(now)));
        saveState(state);
        if (status_.isObject()) {
            status_.set("cancelled", state["cancelled"]);
            status_.set("lastCancel", state["lastCancel"]);
        }
        log("stopped a firmware download (" + updater + ")");
    } else if (updater.compare(0, 7, "install") == 0 && !installSeen_) {
        // Stopping an install could leave the TV unable to start.
        installSeen_ = true;
        if (status_.isObject()) status_.set("installing", Json::flag(true));
        log("a firmware update is installing; left alone, since stopping it could break the TV");
    }
}

Json UpdateBlocker::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_.isObject() ? status_ : Json::object();
}

} // namespace daemon
} // namespace cleantv
