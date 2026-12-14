#include "daemon/update_blocker.hpp"

#include "daemon/json_file.hpp"
#include "service/adblock.hpp"

#include <fstream>
#include <iterator>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace nativetv {
namespace daemon {
namespace {

const char *const kStateFile = "update-block.json";
const char *const kChain = "CLEANTV_UPDATES";
// The updater reaches this one without a name ("networkupdate"), so only the
// firewall stops it.
const char *const kUpdateAddress = "156.147.69.32";
// Where LG Remote Support connects without a name.
const char *const kRemoteSupportAddresses[] = {"165.244.62.249", "165.244.99.174"};

const char *const kSettingsGet = "com.webos.settingsservice/getSystemSettings";
const char *const kSettingsSet = "com.webos.settingsservice/setSystemSettings";
const char *const kUpdateStatus = "com.webos.service.update/getStatus";
const char *const kUpdateCancel = "com.webos.service.update/cancelUpdate";
// Hidden: the check webOS makes on its own. The visible "Automatic software
// update" is automaticUpdate; the automatic check reads both.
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

bool exists(const std::string &path) {
    return ::access(path.c_str(), F_OK) == 0;
}

std::string readFile(const std::string &path) {
    std::ifstream input(path.c_str(), std::ios::in | std::ios::binary);
    if (!input) return std::string();
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

bool writeFile(const std::string &path, const std::string &contents) {
    const std::string temporary = path + ".tmp";
    {
        std::ofstream output(temporary.c_str(), std::ios::out | std::ios::trunc | std::ios::binary);
        if (!output) return false;
        output << contents;
        if (!output.flush()) return false;
    }
    (void)::chmod(temporary.c_str(), 0644);
    if (::rename(temporary.c_str(), path.c_str()) == 0) return true;
    (void)::unlink(temporary.c_str());
    return false;
}

// Settings come back as "true" or true, "on" or "off".
std::string settingText(const Json &value) {
    if (value.isBoolean()) return value.boolean() ? "true" : "false";
    return value.isString() ? value.string() : std::string();
}

bool replied(const Json &reply) {
    return reply.isObject() && reply["returnValue"].boolean(false);
}

bool contains(const std::string &text, const std::string &part) {
    return text.find(part) != std::string::npos;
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
    const std::string &root = deps_.systemRoot;
    if (root.empty() || root == "/") return path;
    size_t end = root.size();
    while (end > 1 && root[end - 1] == '/') --end;
    return root.substr(0, end) + path;
}

void UpdateBlocker::log(const std::string &message) const {
    if (deps_.log) deps_.log("updates: " + message);
}

Json UpdateBlocker::loadState() const {
    const JsonFileResult loaded = JsonFile(deps_.dataRoot + "/" + kStateFile).load();
    Json state = loaded.value.isObject() ? loaded.value : Json::object();
    if (!state["blocked"].isBoolean()) state.set("blocked", Json::flag(true));
    if (!state["original"].isObject()) state.set("original", Json::object());
    return state;
}

void UpdateBlocker::saveState(const Json &state) const {
    std::string error;
    if (!JsonFile(deps_.dataRoot + "/" + kStateFile).save(state, &error))
        log("could not save " + std::string(kStateFile) + ": " + error);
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

bool UpdateBlocker::setSupportSetting(const std::string &key, const std::string &value) const {
    if (!deps_.luna) return false;
    Json settings = Json::object();
    settings.set(key, Json::text(value));
    Json payload = Json::object();
    payload.set("category", Json::text("support"));
    payload.set("settings", settings);
    return replied(deps_.luna(kSettingsSet, payload));
}

std::string UpdateBlocker::iptablesTool() const {
    for (const char *candidate : {"/usr/sbin/iptables", "/sbin/iptables"}) {
        const std::string path = rooted(candidate);
        if (::access(path.c_str(), X_OK) == 0) return path;
    }
    return std::string();
}

// With -w the call waits for the xtables lock instead of failing while
// anything else uses iptables, which reads a rule that is there as missing.
// iptables before 1.4.20 has no -w and exits 2 on it.
int UpdateBlocker::iptables(const std::string &tool, const std::vector<std::string> &arguments) const {
    if (!deps_.run || tool.empty()) return -1;
    std::vector<std::string> waiting = {tool, "-w", "5"};
    waiting.insert(waiting.end(), arguments.begin(), arguments.end());
    const int code = deps_.run(waiting);
    if (code != 2) return code;
    std::vector<std::string> plain = {tool};
    plain.insert(plain.end(), arguments.begin(), arguments.end());
    return deps_.run(plain);
}

bool UpdateBlocker::firewallDrops(const std::string &tool, const std::string &address) const {
    return iptables(tool, {"-C", kChain, "-d", address, "-j", "DROP"}) == 0 &&
           iptables(tool, {"-C", "OUTPUT", "-j", kChain}) == 0;
}

bool UpdateBlocker::addFirewall(const std::string &tool) const {
    (void)iptables(tool, {"-N", kChain});
    std::vector<std::string> addresses = {kUpdateAddress};
    for (const char *address : kRemoteSupportAddresses) addresses.push_back(address);
    for (const std::string &address : addresses)
        if (iptables(tool, {"-C", kChain, "-d", address, "-j", "DROP"}) != 0)
            (void)iptables(tool, {"-A", kChain, "-d", address, "-j", "DROP"});
    if (iptables(tool, {"-C", "OUTPUT", "-j", kChain}) != 0)
        (void)iptables(tool, {"-I", "OUTPUT", "1", "-j", kChain});
    bool all = true;
    for (const std::string &address : addresses)
        if (!firewallDrops(tool, address)) {
            log("could not drop " + address);
            all = false;
        }
    return all;
}

void UpdateBlocker::removeFirewall(const std::string &tool) const {
    for (int i = 0; i < 10 && iptables(tool, {"-C", "OUTPUT", "-j", kChain}) == 0; ++i)
        (void)iptables(tool, {"-D", "OUTPUT", "-j", kChain});
    (void)iptables(tool, {"-F", kChain});
    (void)iptables(tool, {"-X", kChain});
}

std::string UpdateBlocker::phoneState() const {
    const std::string target = rooted(kPhoneInterface);
    if (!exists(target)) return "absent";
    if (contains(readFile(target), kPhoneUpdateCall)) return "open";
    if (exists(rooted(kPhoneBootMark))) return "blocked";
    // Bound by this start: the gateway read the original before it.
    if (phoneMountedNow_ || exists(deps_.dataRoot + "/" + kPhoneCopy)) return "next-start";
    // Kept closed by something else.
    return "blocked";
}

std::string UpdateBlocker::blockPhone() {
    const std::string target = rooted(kPhoneInterface);
    const std::string original = readFile(target);
    if (original.empty() || !contains(original, kPhoneUpdateCall)) return phoneState();
    const std::string copy = deps_.dataRoot + "/" + kPhoneCopy;
    if (!writeFile(copy, updateBlockPhoneInterface(original))) {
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
    for (int i = 0; i < 3 && !contains(readFile(target), kPhoneUpdateCall); ++i)
        if (!deps_.unmount || !deps_.unmount(target)) break;
    if (contains(readFile(target), kPhoneUpdateCall)) {
        (void)::unlink(copy.c_str());
        (void)::unlink(rooted(kPhoneBootMark).c_str());
        phoneMountedNow_ = false;
        log("phone apps can start an update again from the next TV start");
    } else {
        log("could not undo the phone app block");
    }
}

bool UpdateBlocker::hostsBlocked(const std::vector<std::string> &hosts) const {
    const std::string table = readFile(rooted("/etc/hosts"));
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

    Json original = state["original"];
    bool originalChanged = false;
    for (const char *key : {kCheckSetting, kAutomaticSetting}) {
        const std::string value = supportSetting(key);
        if (value.empty()) {
            log(std::string("could not read ") + key);
            continue;
        }
        // Saved once, so switching the block off puts back what LG had.
        if (!original[key].isString()) {
            original.set(key, Json::text(value));
            originalChanged = true;
        }
        const std::string off = std::string(key) == kCheckSetting ? "false" : "off";
        if (value == off) continue;
        if (setSupportSetting(key, off))
            log(std::string("turned ") + key + " off");
        else
            log(std::string("could not turn ") + key + " off");
    }
    if (originalChanged) state.set("original", original);

    for (const char *found : kFoundUpdates) {
        const std::string path = rooted(found);
        if (exists(path) && ::unlink(path.c_str()) == 0) log("deleted an update webOS had found: " + path);
    }

    std::vector<std::string> hosts = service::adBlockUpdateHosts();
    for (const std::string &host : service::adBlockRemoteSupportHosts()) hosts.push_back(host);
    if (!hostsBlocked(hosts) && (!deps_.blockHosts || !deps_.blockHosts(true)))
        log("could not put the update servers in /etc/hosts");

    const std::string tool = iptablesTool();
    if (!tool.empty()) (void)addFirewall(tool);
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
    if (deps_.blockHosts && !deps_.blockHosts(false))
        log("could not take the update servers out of /etc/hosts");
    const std::string tool = iptablesTool();
    if (!tool.empty()) removeFirewall(tool);
}

void UpdateBlocker::read(Json &status) const {
    Json layers = Json::object();
    const auto onOff = [](const std::string &value) {
        if (value == "true" || value == "on") return Json::text("on");
        if (value == "false" || value == "off") return Json::text("off");
        return Json::text("unknown");
    };
    layers.set("check", onOff(supportSetting(kCheckSetting)));
    layers.set("automatic", onOff(supportSetting(kAutomaticSetting)));
    layers.set("hosts", Json::text(hostsBlocked(service::adBlockUpdateHosts()) ? "blocked" : "open"));

    const std::string tool = iptablesTool();
    const bool remoteHosts = hostsBlocked(service::adBlockRemoteSupportHosts());
    if (tool.empty()) {
        layers.set("firewall", Json::text("unsupported"));
        layers.set("remoteSupport", Json::text(remoteHosts ? "blocked" : "open"));
    } else {
        layers.set("firewall", Json::text(firewallDrops(tool, kUpdateAddress) ? "blocked" : "open"));
        bool addresses = true;
        for (const char *address : kRemoteSupportAddresses)
            addresses = addresses && firewallDrops(tool, address);
        layers.set("remoteSupport", Json::text(remoteHosts && addresses ? "blocked" : "open"));
    }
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
    Json state = loadState();
    const bool was = state["blocked"].boolean(true);
    state.set("blocked", Json::flag(blocked));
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
} // namespace nativetv
