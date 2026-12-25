#include "daemon/child_process.hpp"
#include "daemon/event_loop.hpp"
#include "daemon/luna.hpp"
#include "daemon/update_blocker.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace cleantv;
using namespace cleantv::daemon;

namespace {

const char *const kPhone =
    "/usr/palm/services/com.webos.service.secondscreen.gateway/interfaces/"
    "com.webos.service.update.interface";
const char *const kPhoneOriginal =
    "{\n\t\"service\": \"com.webos.service.update\",\n\t\"methods\": [\n"
    "\t\t{\"path\": \"/getCurrentSWInformation\", \"requiredPermissions\": [\"READ_UPDATE_INFO\"]},\n"
    "\t\t{\"path\": \"/startUpdate\", \"requiredPermissions\": [\"UPDATE_FROM_REMOTE_APP\"]},\n"
    "\t\t{\"path\": \"/getVersion\", \"requiredPermissions\": [\"READ_UPDATE_INFO\"]}\n"
    "\t]\n}\n";

void check(bool condition, const std::string &message) {
    if (!condition) throw std::runtime_error(message);
}

std::string readFile(const std::string &path) {
    std::ifstream input(path.c_str());
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

void writeFile(const std::string &path, const std::string &contents) {
    for (size_t slash = path.find('/', 1); slash != std::string::npos; slash = path.find('/', slash + 1))
        (void)mkdir(path.substr(0, slash).c_str(), 0755);
    std::ofstream output(path.c_str(), std::ios::trunc);
    output << contents;
}

bool exists(const std::string &path) {
    return access(path.c_str(), F_OK) == 0;
}

size_t count(const std::string &text, const std::string &part) {
    size_t found = 0;
    for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) ++found;
    return found;
}

// iptables as far as the blocker uses it: one chain of DROP rules and the
// jump to it from OUTPUT. An old one has no -w and exits 2 on it.
struct FakeIptables {
    std::set<std::string> chains;
    std::map<std::string, std::vector<std::string>> drops;
    bool jump = false;
    bool old = false;
    // A kernel without packet filtering: every call exits 3.
    bool noFilter = false;
    size_t calls = 0;
    // Other tools' routes as well as the blocker's.
    std::set<std::string> routes;

    int run(std::vector<std::string> arguments, std::string *output) {
        if (arguments[0].size() > 3 && arguments[0].compare(arguments[0].size() - 3, 3, "/ip") == 0)
            return route(arguments, output);
        ++calls;
        if (noFilter) return 3;
        arguments.erase(arguments.begin());
        if (arguments.size() >= 2 && arguments[0] == "-w") {
            if (old) return 2;
            arguments.erase(arguments.begin(), arguments.begin() + 2);
        }
        const std::string operation = arguments[0];
        const std::string chain = arguments.size() > 1 ? arguments[1] : "";
        if (chain == "OUTPUT") {
            if (operation == "-C") return jump ? 0 : 1;
            if (operation == "-I") return (jump = true), 0;
            if (operation == "-D") return jump ? ((jump = false), 0) : 1;
            return 1;
        }
        if (operation == "-N") return chains.insert(chain).second ? 0 : 1;
        if (operation == "-F") return drops.erase(chain), 0;
        if (operation == "-X") return chains.erase(chain) ? 0 : 1;
        if (!chains.count(chain)) return 1;
        std::vector<std::string> &rules = drops[chain];
        const std::string address = arguments.size() > 3 ? arguments[3] : "";
        const bool has = std::find(rules.begin(), rules.end(), address) != rules.end();
        if (operation == "-C") return has ? 0 : 1;
        if (operation == "-A") return rules.push_back(address), 0;
        return 1;
    }

    int route(const std::vector<std::string> &arguments, std::string *output) {
        if (arguments[2] == "show") {
            *output = "default via 192.168.1.1 dev eth0\n";
            for (const std::string &address : routes) *output += "blackhole " + address + " \n";
            return 0;
        }
        if (arguments[2] == "add") return routes.insert(arguments[4]).second ? 0 : 2;
        return routes.erase(arguments[4]) ? 0 : 2;
    }
};

Json waitFor(LunaClient &luna, const std::string &uri, const Json &payload) {
    std::mutex mutex;
    std::condition_variable done;
    bool complete = false;
    Json response;
    if (!luna.call(uri, payload, [&](const LunaReply &reply) {
            std::lock_guard<std::mutex> lock(mutex);
            response = reply.response;
            complete = true;
            done.notify_one();
        }))
        return Json();
    std::unique_lock<std::mutex> lock(mutex);
    done.wait_for(lock, std::chrono::seconds(5), [&] { return complete; });
    return response;
}

void run() {
    char pattern[] = "/tmp/cleantv-update-blocker-XXXXXX";
    check(mkdtemp(pattern) != nullptr, "could not create the test directory");
    const std::string root = pattern;
    const std::string system = root + "/system";
    const std::string data = root + "/data";
    const std::string lunaState = root + "/updates.json";
    const std::string lunaLog = root + "/luna.log";
    check(mkdir(system.c_str(), 0755) == 0 && mkdir(data.c_str(), 0755) == 0, "could not create roots");
    writeFile(lunaState, "{\"softwareUpdateEnable\":\"true\",\"automaticUpdate\":\"on\",\"status\":\"idle\"}");
    writeFile(system + "/etc/hosts", "127.0.0.1\tlocalhost\n");
    writeFile(system + "/usr/sbin/iptables", "");
    check(chmod((system + "/usr/sbin/iptables").c_str(), 0755) == 0, "could not mark iptables executable");
    writeFile(system + "/sbin/ip", "");
    check(chmod((system + "/sbin/ip").c_str(), 0755) == 0, "could not mark ip executable");
    const std::string homebrewFlag = system + "/var/luna/preferences/webosbrew_block_updates";
    writeFile(system + "/var/luna/preferences/other", "");
    writeFile(system + kPhone, kPhoneOriginal);
    writeFile(system + "/mnt/lg/cmn_data/swupdate/Image_Update_Info.xml", "<found/>");
    writeFile(system + "/mnt/lg/cmn_data/.forceUpdateFlagFile", "");
    writeFile(system + "/mnt/lg/cmn_data/update/.nsuServerTypeNetwork", "");

    ChildRunnerOptions childOptions;
    childOptions.startupGap = std::chrono::milliseconds(0);
    childOptions.regularGap = std::chrono::milliseconds(0);
    childOptions.startupWindow = std::chrono::milliseconds(0);
    ChildProcessRunner children(childOptions);
    EventLoop loop(4, 16, 64);
    LunaClientOptions lunaOptions;
    lunaOptions.executable = CLEANTV_FAKE_LUNA_SEND;
    lunaOptions.environment.push_back("CLEANTV_FAKE_LUNA_MODE=updates");
    lunaOptions.environment.push_back("CLEANTV_FAKE_LUNA_UPDATES=" + lunaState);
    lunaOptions.environment.push_back("CLEANTV_FAKE_LUNA_LOG=" + lunaLog);
    LunaClient luna(loop, children, nullptr, lunaOptions);
    std::thread loopThread([&loop]() { loop.run(); });

    FakeIptables iptables;
    std::map<std::string, std::string> covered;
    std::vector<bool> hostsCalls;
    std::vector<std::string> logged;
    UpdateBlockerDeps deps;
    deps.systemRoot = system;
    deps.dataRoot = data;
    deps.luna = [&luna](const std::string &uri, const Json &payload) { return waitFor(luna, uri, payload); };
    deps.run = [&iptables](const std::vector<std::string> &arguments, std::string *output) {
        return iptables.run(arguments, output);
    };
    deps.blockHosts = [&](bool blocked) {
        hostsCalls.push_back(blocked);
        if (Json::parse(readFile(data + "/update-block.json"))["blocked"].boolean(!blocked) != blocked)
            return false;
        std::string table = "127.0.0.1\tlocalhost\n";
        if (blocked)
            for (const char *host : {"snu.lge.com", "nsu.lge.com", "snu-dev.lge.com", "su-dev.lge.com",
                                     "su.lge.com", "su-ssl.lge.com", "rone-aic.lge.com",
                                     "rone-eic.lge.com", "rone-kic.lge.com", "rone-saic.lge.com",
                                     "rone-tv-aic.lge.com", "rone-tv-cic.lge.com", "rone-tv-eic.lge.com",
                                     "rone-tv-kic.lge.com", "rone-tv-saic.lge.com"})
                table += std::string("0.0.0.0 ") + host + "\n";
        writeFile(system + "/etc/hosts", table);
        return true;
    };
    // A bind mount, as the files it changes look: the target reads as the source.
    deps.bindMount = [&covered](const std::string &source, const std::string &target) {
        covered[target] = readFile(target);
        writeFile(target, readFile(source));
        return true;
    };
    deps.unmount = [&covered](const std::string &target) {
        if (!covered.count(target)) return false;
        writeFile(target, covered[target]);
        covered.erase(target);
        return true;
    };
    deps.now = []() { return int64_t(1000); };
    deps.log = [&logged](const std::string &message) { logged.push_back(message); };
    UpdateBlocker blocker(deps);

    // The first check puts every layer on and saves what LG had.
    check(blocker.blocked(), "the block is not on by default");
    Json status = blocker.check();
    const Json luna1 = Json::parse(readFile(lunaState));
    check(luna1["softwareUpdateEnable"].string() == "false", "webOS's update check is still on");
    check(luna1["automaticUpdate"].string() == "off", "Automatic software update is still on");
    const Json saved = Json::parse(readFile(data + "/update-block.json"));
    check(saved["original"]["softwareUpdateEnable"].string() == "true" &&
              saved["original"]["automaticUpdate"].string() == "on",
          "the original settings were not saved: " + saved.dump());
    check(!exists(system + "/mnt/lg/cmn_data/swupdate/Image_Update_Info.xml"), "the found update was kept");
    check(hostsCalls.size() == 1 && hostsCalls[0], "the update servers were not put in /etc/hosts");
    check(iptables.jump && iptables.drops["CLEANTV_UPDATES"].size() == 3, "the firewall chain is incomplete");
    const std::string phone = readFile(system + kPhone);
    check(phone.find("UPDATE_FROM_REMOTE_APP") == std::string::npos &&
              phone.find("/getVersion") != std::string::npos &&
              phone.find("/getCurrentSWInformation") != std::string::npos,
          "the phone interface was not reduced: " + phone);
    const Json layers = status["layers"];
    check(layers["check"].string() == "off" && layers["automatic"].string() == "off" &&
              layers["hosts"].string() == "blocked" && layers["firewall"].string() == "blocked" &&
              layers["remoteSupport"].string() == "blocked" && layers["phone"].string() == "next-start",
          "unexpected layers: " + layers.dump());
    check(status["flags"][0].string() == "force" && status["server"].string() == "Network",
          "LG's flag files were not reported: " + status.dump());
    check(!status["found"].boolean(true), "a deleted update is still reported");

    // A second check changes nothing that is already in place.
    const size_t setsBefore = count(readFile(lunaLog), "setSystemSettings");
    (void)blocker.check();
    check(count(readFile(lunaLog), "setSystemSettings") == setsBefore, "a second check wrote settings again");
    check(hostsCalls.size() == 1, "a second check rewrote /etc/hosts");
    check(iptables.drops["CLEANTV_UPDATES"].size() == 3, "a second check added rules twice");

    // The Homebrew Channel's switch, turned off, is undone by the next guard.
    check(exists(homebrewFlag), "the Homebrew Channel's block was not kept on");
    unlink(homebrewFlag.c_str());
    writeFile(lunaState, "{\"softwareUpdateEnable\":\"true\",\"automaticUpdate\":\"off\",\"status\":\"idle\"}");
    blocker.guard();
    check(exists(homebrewFlag) &&
              Json::parse(readFile(lunaState))["softwareUpdateEnable"].string() == "false",
          "the Homebrew Channel's switch lifted the block");
    // Where its flag cannot be written, that is tried once and the block holds.
    const std::string preferences = system + "/var/luna/preferences";
    check(rename(preferences.c_str(), (preferences + ".away").c_str()) == 0, "could not move preferences");
    writeFile(preferences, "");
    blocker.guard();
    const size_t readsBefore = count(readFile(lunaLog), "getSystemSettings");
    blocker.guard();
    check(count(readFile(lunaLog), "getSystemSettings") == readsBefore,
          "the guard keeps trying a flag it cannot write");
    check(blocker.blocked() && blocker.status()["layers"]["hosts"].string() == "blocked",
          "the block depends on the Homebrew Channel's flag");
    unlink(preferences.c_str());
    check(rename((preferences + ".away").c_str(), preferences.c_str()) == 0, "could not put preferences back");

    // The guard: nothing is asked while the updater is idle.
    const size_t statusBefore = count(readFile(lunaLog), "getStatus");
    blocker.guard();
    check(count(readFile(lunaLog), "getStatus") == statusBefore, "the guard woke an idle updater");
    // A download is cancelled and what it found deleted.
    writeFile(system + "/tmp/nsu-running", "");
    writeFile(system + "/mnt/lg/cmn_data/swupdate/Package_Update_Info.xml", "<found/>");
    writeFile(lunaState, "{\"softwareUpdateEnable\":\"false\",\"automaticUpdate\":\"off\",\"status\":\"downloading\"}");
    blocker.guard();
    check(Json::parse(readFile(lunaState))["cancels"].number() == 1, "the download was not cancelled");
    check(!exists(system + "/mnt/lg/cmn_data/swupdate/Package_Update_Info.xml"), "the found update was kept");
    check(blocker.status()["cancelled"].number() == 1 && blocker.status()["lastCancel"].number() == 1000,
          "the cancel was not counted: " + blocker.status().dump());
    // An install is only reported.
    writeFile(lunaState, "{\"softwareUpdateEnable\":\"false\",\"automaticUpdate\":\"off\",\"status\":\"installing\"}");
    blocker.guard();
    check(!Json::parse(readFile(lunaState))["cancels"].isNumber(), "an install was cancelled");
    check(blocker.status()["installing"].boolean(), "the install was not reported");
    // A USB update is left alone.
    writeFile(system + "/tmp/usbupdate-running", "");
    writeFile(lunaState, "{\"status\":\"downloading\"}");
    blocker.guard();
    check(!Json::parse(readFile(lunaState))["cancels"].isNumber(), "a USB update was cancelled");
    unlink((system + "/tmp/usbupdate-running").c_str());
    unlink((system + "/tmp/nsu-running").c_str());
    writeFile(lunaState, "{\"softwareUpdateEnable\":\"false\",\"automaticUpdate\":\"off\",\"status\":\"idle\"}");

    // Switched off, everything is undone and LG's settings put back.
    status = blocker.setBlocked(false);
    const Json luna2 = Json::parse(readFile(lunaState));
    check(luna2["softwareUpdateEnable"].string() == "true" && luna2["automaticUpdate"].string() == "on",
          "the original settings were not put back: " + luna2.dump());
    check(hostsCalls.size() == 2 && !hostsCalls[1], "the update servers were left in /etc/hosts");
    check(!iptables.jump && !iptables.chains.count("CLEANTV_UPDATES"), "the firewall chain was left");
    check(!exists(homebrewFlag), "the Homebrew Channel's block was left on");
    check(readFile(system + kPhone) == kPhoneOriginal, "the phone interface was not put back");
    check(!exists(data + "/update.interface"), "the phone interface copy was left");
    check(!blocker.blocked() && !status["blocked"].boolean(true), "the block still reads as on");
    check(status["layers"]["phone"].string() == "open", "the phone layer reads " + status["layers"]["phone"].string());

    // While off, the periodic check only reads, and the guard does nothing.
    const size_t setsOff = count(readFile(lunaLog), "setSystemSettings");
    (void)blocker.check();
    writeFile(system + "/tmp/nsu-running", "");
    blocker.guard();
    check(count(readFile(lunaLog), "setSystemSettings") == setsOff && hostsCalls.size() == 2,
          "the check changed something while the block is off");
    unlink((system + "/tmp/nsu-running").c_str());

    // An iptables without -w gets the plain call.
    FakeIptables old;
    old.old = true;
    deps.run = [&old](const std::vector<std::string> &arguments, std::string *output) {
        return old.run(arguments, output);
    };
    UpdateBlocker oldBlocker(deps);
    (void)oldBlocker.setBlocked(true);
    check(old.jump && old.drops["CLEANTV_UPDATES"].size() == 3, "the chain was not added without -w");
    (void)oldBlocker.setBlocked(false);

    // No packet filtering in the kernel: blackhole routes, found once.
    FakeIptables bare;
    bare.noFilter = true;
    bare.routes.insert("165.244.62.249");
    deps.run = [&bare](const std::vector<std::string> &arguments, std::string *output) {
        return bare.run(arguments, output);
    };
    // And a hidden setting that cannot be written.
    writeFile(lunaState, "{\"softwareUpdateEnable\":\"true\",\"automaticUpdate\":\"on\",\"status\":\"idle\",\"locked\":true}");
    UpdateBlocker bareBlocker(deps);
    status = bareBlocker.check();
    check(bareBlocker.blocked() == false, "a block switched off came back");
    status = bareBlocker.setBlocked(true);
    check(status["layers"]["firewall"].string() == "blocked" &&
              status["layers"]["remoteSupport"].string() == "blocked" && bare.routes.size() == 3,
          "no blackhole routes without a packet filter: " + status["layers"].dump());
    check(status["layers"]["check"].string() == "locked" && status["layers"]["automatic"].string() == "off",
          "a setting that cannot be written reads " + status["layers"].dump());
    check(!Json::parse(readFile(data + "/update-block.json"))["original"].has("softwareUpdateEnable"),
          "a setting that was never changed is saved to be put back");
    const size_t bareCalls = bare.calls, bareLines = logged.size();
    const size_t bareSets = count(readFile(lunaLog), "setSystemSettings");
    (void)bareBlocker.check();
    check(bare.calls == bareCalls && logged.size() == bareLines &&
              count(readFile(lunaLog), "setSystemSettings") == bareSets,
          "a second check repeats what this TV cannot do");
    (void)bareBlocker.setBlocked(false);
    check(bare.routes == std::set<std::string>{"165.244.62.249"},
          "switching off did not remove exactly the blocker's own routes");

    // The Homebrew Channel's block was on first: the check it had switched off
    // is LG's to have back.
    writeFile(homebrewFlag, "");
    writeFile(lunaState, "{\"softwareUpdateEnable\":\"false\",\"automaticUpdate\":\"on\",\"status\":\"idle\"}");
    UpdateBlocker second(deps);
    (void)second.setBlocked(true);
    (void)second.setBlocked(false);
    check(Json::parse(readFile(lunaState))["softwareUpdateEnable"].string() == "true",
          "the update check stays off after both blocks are lifted");

    check(loop.post([&loop]() { loop.stop(); }), "could not stop the loop");
    loopThread.join();
    if (std::system(("rm -rf '" + root + "'").c_str()) != 0) std::cerr << "could not remove " << root << '\n';
}

} // namespace

int main() {
    try {
        run();
    } catch (const std::exception &error) {
        std::cerr << "update blocker: " << error.what() << '\n';
        return 1;
    }
    std::cout << "update blocker: ok\n";
    return 0;
}
