#include "service/background_services.hpp"
#include "core/files.hpp"
#include "domain/say.hpp"
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

namespace cleantv {
namespace service {
namespace {
struct CatalogItem {
    const char *id;
    const char *bin;
    const char *exe;
    const char *title;
    const char *unit;
    const char *upstart;
    const char *badge;
    const char *description;
    bool hidden;
};

const CatalogItem kCatalog[] = {
    {"mycar", "com.webos.service.mycar", nullptr,
     "Car-to-Home Telematics", "com.webos.service.mycar.service", nullptr,
     "2.1 MB RAM",
     "Hyundai/Kia Bluelink vehicle status listener in Home Dashboard. Unnecessary unless linking a connected vehicle.", false},
    {"camera", "com.webos.service.camera2", nullptr,
     "USB Camera Listener", "com.webos.service.camera.service", nullptr,
     "2.5 MB RAM",
     "Background USB webcam detection daemon. Unnecessary unless a USB webcam is physically attached.", false},
    {"uploadd", "uploadd", nullptr,
     "Telemetry & Diagnostics Uploader", "uploadd.service", "uploadd",
     "Telemetry",
     "Uploads crash logs, diagnostic traces, and usage telemetry to LG servers.", false},
    {"rdxd", "rdxd", nullptr,
     "Remote Diagnostics Daemon", "rdxd.service", "rdxd",
     "Flash writes",
     "Continuously logs diagnostic traces, core dumps, and event data to internal flash memory.", false},
    {"crashreportd", "crashreportd", nullptr,
     "Jira Crash Reporter", nullptr, "crashreportd",
     "Telemetry",
     "Background daemon on older webOS versions that generates automated crash reports.", false},
    {"contentminer", "contentminer", nullptr,
     "ACR Content Miner", "contentminer.service", nullptr,
     "4.2 MB RAM",
     "Scans and indexes on-screen audio/video content for advertising and viewing habit telemetry.", false},
    {"nudge", "nudge", nullptr,
     "LG Promotions & Tips Popups", "nudge.service", nullptr,
     "3.1 MB RAM",
     "Pushes marketing notifications, promotional popups, and feature tips to the TV interface.", false},
    {"remotelogger", "remotelogger", nullptr,
     "Remote Logging Daemon", "remotelogger.service", "remotelogger",
     "1.7 MB RAM",
     "Ships system log messages to remote servers.", false},
    {"pushclient", "com.webos.service.pushclient", nullptr,
     "LG Push Messages", "com.webos.service.pushclient.service", nullptr,
     "4.9 MB RAM",
     "Receives messages LG sends to the TV, such as promotions and sports alerts.", false},
    {"ocp", "ocpservice", nullptr,
     "LG Cloud Link", "ocp.service", nullptr,
     "6.4 MB RAM",
     "Keeps the TV linked to LG's ThinQ cloud. Unnecessary unless the TV is controlled from the LG ThinQ app.", false},
    {"livepick", "livepick-plus", "/usr/sbin/livepick-plus",
     "Live Plus", nullptr, nullptr,
     "4.5 MB RAM",
     "Works with screen recognition (ACR) to show interactive offers about what is on screen.", false},
    {"admanager", "admanager", "/usr/sbin/admanager",
     "LG Advertising Service", nullptr, nullptr,
     "4.3 MB RAM",
     "Fetches the ads shown on the TV and keeps its advertising ID.", false},
    {"sportsalarm", "sportsalarm", "/usr/sbin/sportsalarm",
     "Sports Alerts", nullptr, nullptr,
     "3.8 MB RAM",
     "Pops up scores for the teams followed on the TV.", false},
    {"iotclient", "iot-client", "/usr/palm/services/com.webos.service.iotclient/iot-client",
     "ThinQ Smart Home", nullptr, nullptr,
     "9.3 MB RAM",
     "Controls LG ThinQ appliances from the TV's Home Hub. Unnecessary without ThinQ appliances.", false},
    {"buddyconnector", "com.webos.service.buddyconnector", "/usr/palm/services/com.webos.service.buddyconnector/com.webos.service.buddyconnector",
     "ThinQ Device Pairing", nullptr, nullptr,
     "7.0 MB RAM",
     "Pairs the TV with other LG ThinQ devices.", false},
    {"thinqai", "lg.thinqai.adapter", "/usr/sbin/lg.thinqai.adapter",
     "ThinQ AI", nullptr, nullptr,
     "3.0 MB RAM",
     "Connects the TV to LG's ThinQ AI cloud service.", false},
    {"familycare", "com.webos.service.familycare", "/usr/palm/services/com.webos.service.familycare/index.js",
     "Family Care", nullptr, nullptr,
     "4.6 MB RAM",
     "Tracks screen time for LG's Family Care limits. Unnecessary unless Family Care is set up.", false},
    {"voiceconductor", "voiceconductor", nullptr,
     "LG Voice Assistant", "voiceconductor.service", nullptr,
     "",
     "LG's voice assistant: the AI button, voice search and the microphone.", true}
};

std::string dataPath(const std::string &dataRoot, const std::string &name) {
    return (dataRoot.empty() ? "/var/lib/cleantv" : dataRoot) + "/" + name;
}

bool systemctlAvailable(const std::string &root) {
    return exists(rooted(root, "/bin/systemctl")) ||
           exists(rooted(root, "/usr/bin/systemctl"));
}

std::string systemctlExecutable(const std::string &root) {
    const std::string bin = rooted(root, "/bin/systemctl");
    if (exists(bin)) return bin;
    const std::string usrBin = rooted(root, "/usr/bin/systemctl");
    return exists(usrBin) ? usrBin : std::string();
}

bool initctlAvailable(const std::string &root) {
    return exists(rooted(root, "/sbin/initctl")) ||
           exists(rooted(root, "/usr/sbin/initctl"));
}

std::string initctlExecutable(const std::string &root) {
    const std::string sbin = rooted(root, "/sbin/initctl");
    if (exists(sbin)) return sbin;
    const std::string usrSbin = rooted(root, "/usr/sbin/initctl");
    return exists(usrSbin) ? usrSbin : std::string();
}

bool unitExists(const std::string &root, const char *unit) {
    if (!unit) return false;
    const std::string name(unit);
    const std::string paths[] = {
        "/etc/systemd/system/" + name,
        "/lib/systemd/system/" + name,
        "/usr/lib/systemd/system/" + name
    };
    for (const std::string &path : paths)
        if (exists(rooted(root, path))) return true;
    return false;
}

bool serviceExists(const CatalogItem &item, const std::string &root,
                   bool hasSystemctl, bool hasInitctl) {
    if (item.exe) return exists(rooted(root, item.exe));
    if (hasSystemctl && unitExists(root, item.unit)) return true;
    return hasInitctl && item.upstart &&
        exists(rooted(root, std::string("/etc/init/") + item.upstart + ".conf"));
}

std::vector<std::string> itemPrograms(const CatalogItem &item,
                                      const std::string &root) {
    static const char *shared[] = {
        "/bin/sh", "/bin/bash", "/bin/busybox", "/bin/mkdir",
        "/bin/systemctl", "/usr/bin/luna-send", "/usr/bin/luna-send-pub",
        "/usr/bin/iotjs", "/usr/bin/node"
    };
    std::vector<std::string> result;
    const auto add = [&](const std::string &path) {
        if (path.empty() || !exists(rooted(root, path))) return;
        for (const char *reserved : shared)
            if (path == reserved) return;
        if (std::find(result.begin(), result.end(), path) == result.end())
            result.push_back(path);
    };
    if (item.unit) {
        const char *directories[] = {
            "/etc/systemd/system/", "/lib/systemd/system/",
            "/usr/lib/systemd/system/"
        };
        for (const char *directory : directories) {
            std::string contents;
            const std::string unitPath = rooted(root, std::string(directory) + item.unit);
            if (readFile(unitPath, contents) != ReadStatus::Ok) continue;
            std::istringstream lines(contents);
            std::string line;
            while (std::getline(lines, line)) {
                const std::string prefix = "ExecStart=";
                if (line.compare(0, prefix.size(), prefix) != 0) continue;
                size_t start = prefix.size();
                while (start < line.size() &&
                       std::string("-@+!:").find(line[start]) != std::string::npos)
                    ++start;
                const size_t end = line.find_first_of(" \t", start);
                if (start < line.size()) add(line.substr(start, end - start));
            }
            break;
        }
    }
    if (item.bin) add(std::string("/usr/sbin/") + item.bin);
    if (item.exe) add(item.exe);
    return result;
}

const CatalogItem *findItem(const std::string &id) {
    for (const CatalogItem &item : kCatalog)
        if (id == item.id) return &item;
    return nullptr;
}

bool numeric(const std::string &name) {
    return !name.empty() && std::all_of(name.begin(), name.end(),
        [](unsigned char c) { return std::isdigit(c) != 0; });
}

std::string readNullSeparated(const std::string &path, std::vector<std::string> &values) {
    std::ifstream input(path.c_str(), std::ios::in | std::ios::binary);
    if (!input) return std::string();
    std::string contents((std::istreambuf_iterator<char>(input)),
                         std::istreambuf_iterator<char>());
    size_t start = 0;
    while (start < contents.size()) {
        const size_t end = contents.find('\0', start);
        values.push_back(contents.substr(start,
            end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return contents;
}

std::map<std::string, bool> runningPrograms(const std::string &procRoot) {
    std::map<std::string, bool> running;
    DIR *directory = opendir(procRoot.c_str());
    if (!directory) return running;
    dirent *entry = nullptr;
    while ((entry = readdir(directory)) != nullptr) {
        const std::string pid(entry->d_name);
        if (!numeric(pid)) continue;
        char executable[4096];
        const std::string path = procRoot + "/" + pid + "/exe";
        const ssize_t length = readlink(path.c_str(), executable, sizeof(executable) - 1);
        if (length <= 0) continue;
        executable[length] = '\0';
        std::string name = fileNameOf(executable);
        if (name == "iotjs") {
            std::vector<std::string> arguments;
            readNullSeparated(procRoot + "/" + pid + "/cmdline", arguments);
            if (arguments.size() > 1) {
                const size_t slash = arguments[1].find_last_of('/');
                if (slash != std::string::npos)
                    name = fileNameOf(arguments[1].substr(0, slash));
            }
        }
        running[name] = true;
    }
    closedir(directory);
    return running;
}

} // namespace

bool backgroundServicesSupported(const std::string &systemRoot) {
    return systemctlAvailable(systemRoot) || initctlAvailable(systemRoot);
}

std::string backgroundSystemctlExecutable(const std::string &systemRoot) {
    return systemctlExecutable(systemRoot);
}

std::string backgroundInitctlExecutable(const std::string &systemRoot) {
    return initctlExecutable(systemRoot);
}

std::vector<BackgroundServiceProbe> backgroundServiceProbes(
    const std::string &systemRoot) {
    const bool hasSystemctl = systemctlAvailable(systemRoot);
    const bool hasInitctl = initctlAvailable(systemRoot);
    std::vector<BackgroundServiceProbe> result;
    if (!hasSystemctl && !hasInitctl) return result;
    for (const CatalogItem &item : kCatalog) {
        if (item.hidden || !serviceExists(item, systemRoot, hasSystemctl, hasInitctl))
            continue;
        BackgroundServiceProbe probe;
        probe.id = item.id;
        if (hasSystemctl && item.unit) probe.unit = item.unit;
        else if (hasInitctl && item.upstart) probe.upstart = item.upstart;
        result.push_back(probe);
    }
    return result;
}

bool backgroundServiceInfo(const std::string &id, const std::string &systemRoot,
                           BackgroundServiceInfo &info) {
    const CatalogItem *item = findItem(id);
    if (!item || item->hidden) return false;
    const bool hasSystemctl = systemctlAvailable(systemRoot);
    const bool hasInitctl = initctlAvailable(systemRoot);
    if (!serviceExists(*item, systemRoot, hasSystemctl, hasInitctl)) return false;
    info.id = item->id;
    if (item->bin) info.bin = item->bin;
    if (item->exe) info.exe = item->exe;
    if (item->unit) info.unit = item->unit;
    if (item->upstart) info.upstart = item->upstart;
    if (id == "thinqai") info.jail = "native_mvpd";
    return true;
}

bool backgroundHiddenServiceDefinition(const std::string &id,
                                       BackgroundServiceInfo &info) {
    const CatalogItem *item = findItem(id);
    if (!item || !item->hidden) return false;
    info.id = item->id;
    if (item->bin) info.bin = item->bin;
    if (item->exe) info.exe = item->exe;
    if (item->unit) info.unit = item->unit;
    if (item->upstart) info.upstart = item->upstart;
    return true;
}

std::vector<std::string> backgroundServicePrograms(
    const std::string &id, const std::string &systemRoot) {
    const CatalogItem *item = findItem(id);
    return item ? itemPrograms(*item, systemRoot) : std::vector<std::string>();
}

std::vector<int> backgroundServiceProcessIds(const std::string &id,
                                             const std::string &procRoot) {
    std::vector<int> result;
    const CatalogItem *item = findItem(id);
    if (!item || !item->bin) return result;
    DIR *directory = opendir(procRoot.c_str());
    if (!directory) return result;
    dirent *entry = nullptr;
    while ((entry = readdir(directory)) != nullptr) {
        const std::string pid(entry->d_name);
        if (!numeric(pid)) continue;
        char executable[4096];
        const std::string executablePath = procRoot + "/" + pid + "/exe";
        const ssize_t length = readlink(executablePath.c_str(), executable,
                                        sizeof(executable) - 1);
        if (length <= 0) continue;
        executable[length] = '\0';
        std::string name = fileNameOf(executable);
        if (name == "iotjs") {
            std::vector<std::string> arguments;
            (void)readNullSeparated(procRoot + "/" + pid + "/cmdline", arguments);
            if (arguments.size() > 1) {
                const size_t slash = arguments[1].find_last_of('/');
                if (slash != std::string::npos)
                    name = fileNameOf(arguments[1].substr(0, slash));
            }
        }
        if (name == item->bin) result.push_back(std::atoi(pid.c_str()));
    }
    closedir(directory);
    return result;
}

std::string backgroundServiceStubPath(const std::string &dataRoot, bool javascript) {
    return dataPath(dataRoot, javascript ? "service-off.js" : "service-off");
}

bool backgroundServiceStubbed(const std::string &procRoot, const std::string &path) {
    std::string mounts;
    return readFile(procRoot + "/mounts", mounts) == ReadStatus::Ok &&
           mounts.find(" " + path + " ") != std::string::npos;
}

bool readDisabledBackgroundServices(const std::string &dataRoot,
                                    std::vector<std::string> &disabled,
                                    std::string *error) {
    disabled.clear();
    const std::string path = dataPath(dataRoot, "disabled_services.json");
    if (access(path.c_str(), F_OK) != 0) {
        if (errno == ENOENT) return true;
        if (error) *error = "could not inspect " + path;
        return false;
    }
    std::string contents;
    if (readFile(path, contents) != ReadStatus::Ok) {
        if (error) *error = "could not read " + path;
        return false;
    }
    Json parsed;
    try {
        parsed = Json::parse(contents);
    } catch (...) {
        if (error) *error = "disabled services file is malformed";
        return false;
    }
    if (!parsed.isArray()) {
        if (error) *error = "disabled services file must contain an array";
        return false;
    }
    for (const Json &item : parsed.items())
        if (item.isString() &&
            std::find(disabled.begin(), disabled.end(), item.string()) == disabled.end())
            disabled.push_back(item.string());
    return true;
}

bool setBackgroundServiceDisabled(const std::string &dataRoot, const std::string &id,
                                  bool disabled,
                                  std::vector<std::string> &disabledServices,
                                  std::string *error) {
    if (!readDisabledBackgroundServices(dataRoot, disabledServices, error)) return false;
    const std::vector<std::string>::iterator found =
        std::find(disabledServices.begin(), disabledServices.end(), id);
    if (disabled && found == disabledServices.end()) disabledServices.push_back(id);
    if (!disabled && found != disabledServices.end()) disabledServices.erase(found);
    Json value = Json::array();
    for (const std::string &entry : disabledServices) value.add(Json::text(entry));
    return writeAtomic(dataPath(dataRoot, "disabled_services.json"), value.dump() + "\n", error,
                       WriteOptions(0644, 0755));
}

bool syncBackgroundServiceBootScript(const std::string &systemRoot,
                                    const std::string &dataRoot,
                                    const std::vector<std::string> &disabledServices,
                                    std::string *error) {
    const std::string path = rooted(systemRoot,
                                    "/var/lib/webosbrew/init.d/20-cleantv-services");
    if (disabledServices.empty()) {
        if (unlink(path.c_str()) != 0 && errno != ENOENT) {
            if (error) *error = "could not remove " + path;
            return false;
        }
        return true;
    }

    const std::string shellStub = backgroundServiceStubPath(dataRoot, false);
    const std::string jsStub = backgroundServiceStubPath(dataRoot, true);
    std::vector<std::string> lines = {
        "#!/bin/sh", "# cleantv managed disabled services",
        "mkdir -p /tmp/cleantv; BOOTLOG=/tmp/cleantv/boot.log",
        "bootlog() { echo \"$(date): [up $(cut -d\" \" -f1 /proc/uptime)s] $*\" >>\"$BOOTLOG\"; }",
        "mkdir /tmp/cleantv-services-ran 2>/dev/null || { bootlog \"services: already run this boot\"; exit 0; }",
        "bootlog \"services: start\"", "if which systemctl >/dev/null 2>&1; then",
        "  [ -x " + shellStub + " ] || { printf '#!/bin/sh\\nexit 0\\n' >" + shellStub + "; chmod 755 " + shellStub + "; }",
        "  [ -f " + jsStub + " ] || printf 'process.exit(0);\\n' >" + jsStub,
        "  off() { case \"$1\" in *.js) s=" + jsStub + " ;; *) s=" + shellStub + " ;; esac",
        "    grep -q \" $1 \" /proc/mounts || mount --bind \"$s\" \"$1\"; }",
        "  jail() { j=/var/palm/jail/$2; [ -e \"$3\" ] || return",
        "    grep -q \" $j/usr \" /proc/mounts || /usr/bin/jailer -t \"$1\" -i \"$2\" -p /usr /bin/true >/dev/null 2>&1",
        "    grep -q \" $j/usr \" /proc/mounts && off \"$j$3\"; }"
    };
    std::vector<std::string> units;
    std::vector<std::string> jobs;
    const auto switchedOff = [&disabledServices](const CatalogItem &item) {
        return std::find(disabledServices.begin(), disabledServices.end(), item.id) !=
               disabledServices.end();
    };
    // A jail first and beside the rest: jailer took about 7 s to set one up at
    // 22 s, and lg.thinqai.adapter is launched at about 32 s.
    for (const CatalogItem &item : kCatalog)
        if (switchedOff(item) && item.id == std::string("thinqai"))
            lines.push_back("  jail \"native_mvpd\" \"lg.thinqai.adapter\" \"/usr/sbin/lg.thinqai.adapter\" &");
    for (const CatalogItem &item : kCatalog) {
        if (!switchedOff(item)) continue;
        for (const std::string &program : itemPrograms(item, systemRoot))
            lines.push_back("  off \"" + program + "\"");
        if (item.unit) units.push_back(item.unit);
        if (item.upstart) jobs.push_back(item.upstart);
    }
    lines.push_back("  wait");
    lines.push_back("  bootlog \"services: stubs bound\"");
    if (!units.empty()) {
        // In the background: the stubs already hold the programs, and the stop
        // took 1.3 s, which held back the hooks after this one, the server's
        // among them.
        std::string stop = "  ( systemctl stop";
        for (const std::string &unit : units) stop += " \"" + unit + "\"";
        lines.push_back(stop + " 2>/dev/null; bootlog \"services: units stopped\" ) &");
    }
    if (!jobs.empty()) {
        lines.push_back("elif which initctl >/dev/null 2>&1; then");
        for (const std::string &job : jobs)
            lines.push_back("  initctl stop \"" + job + "\" 2>/dev/null");
    }
    lines.push_back("fi");
    lines.push_back("bootlog \"services: stopped\"");
    std::string script;
    for (const std::string &line : lines) script += line + "\n";
    std::string existing;
    if (readFile(path, existing) == ReadStatus::Ok && existing == script) return true;
    return writeAtomic(path, script, error, WriteOptions(0755, 0755));
}

Json backgroundServicesStatus(const std::string &systemRoot,
                              const std::string &procRoot,
                              const std::string &dataRoot,
                              const std::map<std::string, bool> &managerRunning) {
    const bool hasSystemctl = systemctlAvailable(systemRoot);
    const bool hasInitctl = initctlAvailable(systemRoot);
    if (!hasSystemctl && !hasInitctl) {
        Json unsupported = Json::object();
        unsupported.set("ok", Json::flag(true));
        unsupported.set("supported", Json::flag(false));
        unsupported.set("services", Json::array());
        return unsupported;
    }

    const std::map<std::string, bool> processes = runningPrograms(procRoot);
    std::vector<std::string> disabled;
    (void)readDisabledBackgroundServices(dataRoot, disabled);
    Json rows = Json::array();
    for (const CatalogItem &item : kCatalog) {
        if (item.hidden || !serviceExists(item, systemRoot, hasSystemctl, hasInitctl))
            continue;
        Json row = Json::object();
        row.set("id", Json::text(item.id));
        row.set("title", Json::text(item.title));
        row.set("badge", Json::text(item.badge));
        row.set("desc", Json::text(item.description));
        if (item.unit) row.set("unit", Json::text(item.unit));
        else if (item.upstart) row.set("unit", Json::text(item.upstart));
        else row.set("unit", Json());  // null, as the server lists a service with neither
        row.set("disabled", Json::flag(std::find(disabled.begin(), disabled.end(), item.id) !=
                                        disabled.end()));
        const bool processSeen = item.bin && processes.find(item.bin) != processes.end();
        const std::map<std::string, bool>::const_iterator manager =
            managerRunning.find(item.id);
        row.set("running", Json::flag(processSeen ||
            (manager != managerRunning.end() && manager->second)));
        rows.add(row);
    }
    Json response = Json::object();
    response.set("ok", Json::flag(true));
    response.set("supported", Json::flag(true));
    response.set("services", rows);
    return response;
}

namespace {
std::string findSystemExecutable(const std::string &root,
                                 const std::vector<std::string> &paths) {
    for (const std::string &path : paths) {
        const std::string candidate = rooted(root, path);
        if (access(candidate.c_str(), X_OK) == 0) return candidate;
    }
    return std::string();
}

// The stubs live in flash, so one that is already in place is left alone.
bool writeServiceStub(const std::string &path, bool javascript) {
    const std::string contents = javascript ? "process.exit(0);\n" : "#!/bin/sh\nexit 0\n";
    const mode_t mode = javascript ? 0644 : 0755;
    struct stat existing;
    if (lstat(path.c_str(), &existing) == 0 && S_ISREG(existing.st_mode) &&
        (existing.st_mode & 07777) == mode && readText(path) == contents)
        return true;
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, mode);
    if (fd < 0) return false;
    size_t offset = 0;
    bool ok = fchmod(fd, mode) == 0;
    while (ok && offset < contents.size()) {
        const ssize_t count = write(fd, contents.data() + offset, contents.size() - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) {
            ok = false;
            break;
        }
        offset += static_cast<size_t>(count);
    }
    if (close(fd) != 0) ok = false;
    return ok;
}

bool endsWithJs(const std::string &path) {
    return path.size() >= 3 && path.compare(path.size() - 3, 3, ".js") == 0;
}

// Binds stub over target, or removes the bind, unless it is already that way.
bool setStub(const std::string &stub, const std::string &target, bool stubbed,
             const BackgroundServiceRoots &roots, const BackgroundServiceRunner &run) {
    const bool mounted = backgroundServiceStubbed(roots.procRoot, target);
    if (stubbed == mounted) return true;
    const std::string program = stubbed
        ? findSystemExecutable(roots.systemRoot, {"/bin/mount", "/usr/bin/mount"})
        : findSystemExecutable(roots.systemRoot, {"/bin/umount", "/usr/bin/umount"});
    if (program.empty()) return false;
    return stubbed ? run(program, {"--bind", stub, target}, std::chrono::milliseconds(8000))
                   : run(program, {target}, std::chrono::milliseconds(8000));
}
} // namespace

bool setBackgroundServiceStubs(const BackgroundServiceInfo &info, bool stubbed,
                               const BackgroundServiceRoots &roots,
                               const BackgroundServiceRunner &run, std::string &error) {
    const std::vector<std::string> programs =
        backgroundServicePrograms(info.id, roots.systemRoot);
    const std::string shellStub = backgroundServiceStubPath(roots.dataRoot, false);
    const std::string jsStub = backgroundServiceStubPath(roots.dataRoot, true);
    if (stubbed && (!programs.empty() || (!info.jail.empty() && !info.exe.empty())) &&
        (!writeServiceStub(shellStub, false) || !writeServiceStub(jsStub, true))) {
        error = "could not prepare service stubs";
        return false;
    }
    for (const std::string &program : programs) {
        if (!setStub(endsWithJs(program) ? jsStub : shellStub,
                     rooted(roots.systemRoot, program), stubbed, roots, run)) {
            error = (stubbed ? "could not bind service stub over "
                             : "could not remove service stub from ") + program;
            return false;
        }
    }
    if (info.jail.empty() || info.exe.empty()) return true;

    const std::string jailRoot = rooted(roots.systemRoot, "/var/palm/jail/" + info.bin);
    if (stubbed && !backgroundServiceStubbed(roots.procRoot, jailRoot + "/usr")) {
        const std::string jailer = findSystemExecutable(roots.systemRoot, {"/usr/bin/jailer"});
        if (jailer.empty() ||
            !run(jailer, {"-t", info.jail, "-i", info.bin, "-p", "/usr", "/bin/true"},
                 std::chrono::milliseconds(30000))) {
            error = "could not prepare ThinQ AI service jail";
            return false;
        }
    }
    if (!setStub(shellStub, jailRoot + info.exe, stubbed, roots, run)) {
        error = stubbed ? "could not bind the ThinQ AI jail stub"
                        : "could not remove the ThinQ AI jail stub";
        return false;
    }
    return true;
}

bool applyBackgroundServiceState(const BackgroundServiceInfo &info, bool disabled,
                                 const BackgroundServiceRoots &roots,
                                 const BackgroundServiceRunner &run, Json &result,
                                 std::string &error) {
    std::vector<std::string> disabledServices;
    if (!readDisabledBackgroundServices(roots.dataRoot, disabledServices, &error) ||
        !setBackgroundServiceDisabled(roots.dataRoot, info.id, disabled, disabledServices,
                                      &error) ||
        !syncBackgroundServiceBootScript(roots.systemRoot, roots.dataRoot, disabledServices,
                                         &error) ||
        !setBackgroundServiceStubs(info, disabled, roots, run, error))
        return false;

    bool unitFile = false;
    if (!info.unit.empty()) {
        for (const char *directory :
             {"/etc/systemd/system/", "/lib/systemd/system/", "/usr/lib/systemd/system/"})
            if (exists(rooted(roots.systemRoot, directory + info.unit)))
                unitFile = true;
    }
    const std::string systemctl = backgroundSystemctlExecutable(roots.systemRoot);
    const std::string initctl = backgroundInitctlExecutable(roots.systemRoot);
    const std::chrono::milliseconds timeout(12000);
    if (!systemctl.empty() && unitFile) {
        (void)run(systemctl, {disabled ? "stop" : "start", info.unit}, timeout);
        result.set("running", Json::flag(!disabled));
    } else if (!initctl.empty() && !info.upstart.empty()) {
        (void)run(initctl, {disabled ? "stop" : "start", info.upstart}, timeout);
        result.set("running", Json::flag(!disabled));
    } else {
        if (disabled) {
            for (const int pid : backgroundServiceProcessIds(info.id, roots.procRoot))
                (void)kill(pid, SIGTERM);
        }
        result.set("running", Json::flag(false));
    }
    result.set("ok", Json::flag(true));
    result.set("id", Json::text(info.id));
    result.set("disabled", Json::flag(disabled));
    return true;
}

} // namespace service
} // namespace cleantv
