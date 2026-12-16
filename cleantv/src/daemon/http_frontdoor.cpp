#include "daemon/http_frontdoor.hpp"
#include "core/files.hpp"
#include "core/text.hpp"
#include "daemon/http_auth.hpp"
#include "core/clock.hpp"
#include "daemon/update_blocker.hpp"
#include "daemon/adblock_manager.hpp"
#include "core/json.hpp"
#include "daemon/child_process.hpp"
#include "daemon/event_loop.hpp"
#include "daemon/stats_collector.hpp"
#include "daemon/mqtt_publish_payload.hpp"
#include "daemon/ha_entity_catalogue.hpp"
#include "daemon/http_caps.hpp"
#include "daemon/http_csrf.hpp"
#include "daemon/last_app.hpp"
#include "daemon/json_file.hpp"
#include "daemon/luna.hpp"
#include "daemon/logger.hpp"
#include "daemon/oled_reader.hpp"
#include "daemon/paths.hpp"
#include "daemon/state_subscriptions.hpp"
#include "domain/names.hpp"
#include "domain/say.hpp"
#include "service/hdmi_inputs.hpp"
#include "service/kernel_files.hpp"
#include "service/lg_settings.hpp"
#include "core/js_values.hpp"
#include "service/control_commands.hpp"
#include "service/config_settings.hpp"
#include "service/oled_care.hpp"
#include "service/privacy_consent.hpp"
#include "service/privacy_service.hpp"
#include "service/background_services.hpp"
#include "service/system_metrics.hpp"
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <algorithm>
#include <arpa/inet.h>
#include <netdb.h>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <regex>
#include <signal.h>
#include <set>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <vector>

namespace cleantv {
namespace daemon {
namespace {
void sendJsonError(HttpExchange &exchange, int status, const std::string &message,
                    bool closeConnection = false) {
    std::vector<HttpHeader> headers = {{"Content-Type", "application/json; charset=utf-8"},
                                       {"Cache-Control", "no-store"},
                                       {"X-Content-Type-Options", "nosniff"}};
    if (closeConnection)
        headers.push_back({"Connection", "close"});
    (void)exchange.respond(
        status, headers,
        Json::object({{"ok", Json::flag(false)}, {"error", Json::text(message)}}).dump());
}

bool setupJsonContentType(const HttpRequest &request) {
    std::string contentType = lower(request.header("content-type"));
    return contentType.compare(0, 16, "application/json") == 0;
}

std::string dataFilePath(const std::string &dataRoot, const std::string &name) {
    const std::string root = dataRoot.empty() ? "/var/lib/cleantv" : dataRoot;
    return root[root.size() - 1] == '/' ? root + name : root + "/" + name;
}

bool exceedsUtf16CodeUnitLimit(const std::string &body, size_t maximumCodeUnits) {
    size_t codeUnits = 0;
    for (size_t index = 0; index < body.size();) {
        const unsigned char lead = static_cast<unsigned char>(body[index]);
        size_t byteCount = 1;
        unsigned long codePoint = lead;
        if (lead >= 0xc2 && lead <= 0xdf && index + 1 < body.size()) {
            const unsigned char second = static_cast<unsigned char>(body[index + 1]);
            if ((second & 0xc0) == 0x80) {
                byteCount = 2;
                codePoint = ((lead & 0x1f) << 6) | (second & 0x3f);
            }
        } else if (lead >= 0xe0 && lead <= 0xef && index + 2 < body.size()) {
            const unsigned char second = static_cast<unsigned char>(body[index + 1]);
            const unsigned char third = static_cast<unsigned char>(body[index + 2]);
            if ((second & 0xc0) == 0x80 && (third & 0xc0) == 0x80 &&
                !(lead == 0xe0 && second < 0xa0) &&
                !(lead == 0xed && second >= 0xa0)) {
                byteCount = 3;
                codePoint = ((lead & 0x0f) << 12) | ((second & 0x3f) << 6) |
                            (third & 0x3f);
            }
        } else if (lead >= 0xf0 && lead <= 0xf4 && index + 3 < body.size()) {
            const unsigned char second = static_cast<unsigned char>(body[index + 1]);
            const unsigned char third = static_cast<unsigned char>(body[index + 2]);
            const unsigned char fourth = static_cast<unsigned char>(body[index + 3]);
            if ((second & 0xc0) == 0x80 && (third & 0xc0) == 0x80 &&
                (fourth & 0xc0) == 0x80 &&
                !(lead == 0xf0 && second < 0x90) &&
                !(lead == 0xf4 && second >= 0x90)) {
                byteCount = 4;
                codePoint = ((lead & 0x07) << 18) | ((second & 0x3f) << 12) |
                            ((third & 0x3f) << 6) | (fourth & 0x3f);
            }
        }
        codeUnits += codePoint > 0xffff ? 2 : 1;
        if (codeUnits > maximumCodeUnits)
            return true;
        index += byteCount;
    }
    return false;
}

// The request body, read whole. False, with the error answered, when it is over
// byteLimit bytes or utf16Limit UTF-16 code units (the browser's measure), or unreadable.
bool readRequestBody(HttpExchange &exchange, size_t byteLimit, size_t utf16Limit,
                     std::string &body) {
    if (!exchange.setBodyLimit(byteLimit)) {
        sendJsonError(exchange, 413, "request body too large", true);
        return false;
    }
    char buffer[4096];
    for (;;) {
        const int count = exchange.readBody(buffer, sizeof(buffer));
        if (count == 0) break;
        if (count < 0) {
            const bool tooLarge = exchange.bodyLimitExceeded();
            sendJsonError(exchange, tooLarge ? 413 : 400,
                           tooLarge ? "request body too large" : "invalid request body", true);
            return false;
        }
        body.append(buffer, static_cast<size_t>(count));
    }
    if (exceedsUtf16CodeUnitLimit(body, utf16Limit)) {
        sendJsonError(exchange, 413, "request body too large", true);
        return false;
    }
    return true;
}

bool queryParameter(const std::string &query, const std::string &wanted,
                    std::string &value) {
    bool found = false;
    size_t start = 0;
    while (start <= query.size()) {
        const size_t end = query.find('&', start);
        const size_t pairEnd = end == std::string::npos ? query.size() : end;
        const size_t equals = query.find('=', start);
        const size_t keyEnd = equals == std::string::npos || equals > pairEnd ? pairEnd : equals;
        const size_t valueStart = keyEnd < pairEnd ? keyEnd + 1 : pairEnd;
        std::string key;
        std::string decoded;
        if (decodeQueryComponent(query.substr(start, keyEnd - start), key) && key == wanted &&
            decodeQueryComponent(query.substr(valueStart, pairEnd - valueStart), decoded)) {
            value = decoded;
            found = true;
        }
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return found;
}

void sendJson(HttpExchange &exchange, int status, const std::string &body) {
    (void)exchange.respond(status,
                           {{"Content-Type", "application/json; charset=utf-8"},
                            {"Cache-Control", "no-store"},
                            {"X-Content-Type-Options", "nosniff"}},
                           body);
}

void sendJson(HttpExchange &exchange, int status, const Json &body) {
    sendJson(exchange, status, body.dump());
}

std::string findSystemExecutable(const std::string &root,
                                 const std::vector<std::string> &paths) {
    for (const std::string &path : paths) {
        const std::string candidate = rooted(root, path);
        if (access(candidate.c_str(), X_OK) == 0) return candidate;
    }
    return std::string();
}

bool writeServiceStub(const std::string &path, bool javascript) {
    const std::string contents = javascript ? "process.exit(0);\n" : "#!/bin/sh\nexit 0\n";
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW,
                        javascript ? 0644 : 0755);
    if (fd < 0) return false;
    size_t offset = 0;
    bool ok = fchmod(fd, javascript ? 0644 : 0755) == 0;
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

bool containsJavascriptSuffix(const std::string &path) {
    return path.size() >= 3 && path.compare(path.size() - 3, 3, ".js") == 0;
}

} // namespace

HttpFrontDoor::HttpFrontDoor(ServerConfig config, std::string version, std::string dataRoot,
                             std::string configPath, LunaClient &luna,
                             ChildProcessRunner &children, std::string assetsRoot,
                             std::string procRoot, std::string systemRoot, Logger *logger,
                             CommandPolicyExecutor *commandPolicy,
                             StateSubscriptions *stateSubscriptions,
                             AdBlockManager *adBlockManager, EventLoop *eventLoop)
    : config_(std::move(config)), version_(std::move(version)), dataRoot_(std::move(dataRoot)),
      configPath_(std::move(configPath)),
      lastAppPath_(dataFilePath(dataRoot_, "last_app.json")),
      luna_(luna), children_(children), logger_(logger),
      commandPolicy_(commandPolicy),
      stateSubscriptions_(stateSubscriptions), adBlockManager_(adBlockManager),
      eventLoop_(eventLoop), assetsRoot_(assetsRoot),
      staticAssets_(assetsRoot), procRoot_(std::move(procRoot)),
      systemRoot_(std::move(systemRoot)) {
    lgSettingsCacheSettings_ = Json::object();
    lgSettingsCacheDescriptions_ = Json::object();
    lgSettingsCacheDescriptionCoverage_ = Json::object();
    lgSettingsCacheDimensions_ = Json::object();
}

HttpFrontDoor::~HttpFrontDoor() {
}

Json HttpFrontDoor::withStatsWindows(const Json &system) const {
    const Json cpu = system["cpu"];
    const Json times = cpu["times"];
    const Json cpuTimes = times["cpus"];
    std::vector<service::CpuCoreTicks> ticks;
    for (const std::string &id : cpuTimes.keys()) {
        const Json modes = cpuTimes[id];
        uint64_t total = 0;
        uint64_t idle = 0;
        bool any = false;
        for (const std::string &mode : modes.keys()) {
            const Json value = modes[mode];
            const double raw = value.number(-1);
            if (!value.isNumber() || !std::isfinite(raw) || raw < 0 ||
                raw >= static_cast<double>(std::numeric_limits<uint64_t>::max()))
                continue;
            const uint64_t count = static_cast<uint64_t>(raw);
            if (count > std::numeric_limits<uint64_t>::max() - total ||
                ((mode == "idle" || mode == "iowait") &&
                 count > std::numeric_limits<uint64_t>::max() - idle))
                continue;
            total += count;
            if (mode == "idle" || mode == "iowait")
                idle += count;
            any = true;
        }
        if (any)
            ticks.push_back({id, total, idle});
    }

    const unsigned totalCores = static_cast<unsigned>(
        std::max(0.0, cpu["coresTotal"].number()));
    const Json window = statsCpuWindows_.sample(totalCores, ticks);
    Json result = Json::parse(system.dump());
    Json resultCpu = result["cpu"];
    resultCpu.set("statsWindow", window);
    result.set("cpu", resultCpu);
    const Json net = result["net"];
    const double rx = net["rx"].number(-1);
    const double tx = net["tx"].number(-1);
    if (net.isObject() && net["iface"].isString() && !net["iface"].string().empty() &&
        net["rx"].isNumber() && net["tx"].isNumber() && std::isfinite(rx) &&
        std::isfinite(tx) && rx >= 0 && tx >= 0 &&
        rx < static_cast<double>(std::numeric_limits<uint64_t>::max()) &&
        tx < static_cast<double>(std::numeric_limits<uint64_t>::max())) {
        const service::NetworkCounters counters{
            net["iface"].string(), static_cast<uint64_t>(rx), static_cast<uint64_t>(tx)};
        Json resultNet = result["net"];
        resultNet.set("rate", statsNetworkRates_.sample(monotonicMilliseconds(), counters));
        result.set("net", resultNet);
    }
    return result;
}

Json HttpFrontDoor::hdmiReceiverMap() const {
    {
        std::unique_lock<std::mutex> lock(hdmiReceiverMutex_);
        if (hdmiReceiverLoaded_)
            return hdmiReceiverMap_;
        if (hdmiReceiverLoading_) {
            hdmiReceiverCondition_.wait_for(lock, std::chrono::seconds(6), [this] {
                return !hdmiReceiverLoading_;
            });
            return hdmiReceiverLoaded_ ? hdmiReceiverMap_ : service::hdmiBaseInputMap();
        }
        hdmiReceiverLoading_ = true;
    }

    Json payload = Json::object();
    Json configNames = Json::array();
    configNames.add(Json::text("inputMap.videoInputMapIndexInfo0"));
    payload.set("configNames", configNames);
    LunaReply reply;
    const bool answered = callAndWait(luna_, "com.webos.service.config/getConfigs",
                                      payload, reply);
    const bool cache = answered && reply.response.isObject();
    Json result = cache ? service::hdmiInputMapFromConfig(reply.response)
                        : service::hdmiBaseInputMap();
    {
        std::lock_guard<std::mutex> lock(hdmiReceiverMutex_);
        if (cache) {
            hdmiReceiverMap_ = result;
            hdmiReceiverLoaded_ = true;
        }
        hdmiReceiverLoading_ = false;
    }
    hdmiReceiverCondition_.notify_all();
    return result;
}

Json HttpFrontDoor::currentConfigDocument() const {
    struct stat info;
    std::string stamp;
    if (stat(configPath_.c_str(), &info) == 0)
        stamp = std::to_string(static_cast<long long>(info.st_mtime)) + ":" +
                std::to_string(static_cast<long long>(info.st_size)) + ":" +
                std::to_string(static_cast<long long>(info.st_ino));
    std::lock_guard<std::mutex> lock(liveConfigMutex_);
    if (!stamp.empty() && stamp == liveConfigStamp_ && liveConfig_.isObject())
        return liveConfig_;
    JsonFile store(configPath_);
    const JsonFileResult loaded = store.load();
    if (loaded.error.empty() && loaded.found && loaded.value.isObject()) {
        liveConfig_ = loaded.value;
        liveConfigStamp_ = stamp;
        return liveConfig_;
    }
    return config_.document;
}

namespace {
// A request the front door makes of itself, as from the TV.
HttpRequest selfRequest(const std::string &method, const std::string &uri,
                            const std::string &body = std::string()) {
    HttpRequest request;
    request.method = method;
    request.uri = uri;
    request.version = "1.1";
    request.remoteAddress = "127.0.0.1";
    request.headers.push_back({"Host", "127.0.0.1"});
    if (!body.empty()) {
        request.contentLength = static_cast<long long>(body.size());
        request.headers.push_back({"Content-Type", "application/json"});
    }
    return request;
}
} // namespace

// The Privacy tab's "switch everything off": each item the projection lists,
// the ad block first as it is the slow one and others may depend on it.
Json HttpFrontDoor::privacyAllOff() const {
    invalidatePrivacyCache();
    HttpExchange readExchange(selfRequest("GET", "/api/privacy"), std::string());
    sendPrivacyProjection(readExchange);
    const Json projection = Json::parse(readExchange.responseBody());
    std::vector<Json> todo;
    for (const Json &area : projection["simple"]["areas"].items())
        for (const Json &item : area["items"].items()) todo.push_back(item);
    std::stable_sort(todo.begin(), todo.end(), [](const Json &a, const Json &b) {
        return (a["action"].string() == "setAdBlock" ? 1 : 0) >
               (b["action"].string() == "setAdBlock" ? 1 : 0);
    });
    Json failed = Json::array();
    std::string failedText;
    for (const Json &item : todo) {
        Json step;
        if (item["service"].isString()) {
            // Background services are switched off through their own route.
            const std::string body = Json::object(
                {{"id", item["service"]}, {"disabled", Json::flag(true)}}).dump();
            HttpExchange toggle(selfRequest("POST", "/api/services/toggle", body), body);
            setBackgroundService(toggle);
            step = Json::parse(toggle.responseBody());
        } else {
            step = executeMqttControl(
                Json::object({{"action", item["action"]}, {"value", item["value"]}}));
        }
        if (!step.isObject() || !step["ok"].boolean()) {
            failed.add(item["label"]);
            failedText += (failedText.empty() ? "" : ", ") + item["label"].string();
        }
    }
    invalidatePrivacyCache();
    Json response = Json::object();
    response.set("ok", Json::flag(failed.size() == 0));
    response.set("done", Json::numeric(static_cast<double>(todo.size() - failed.size())));
    response.set("failed", failed);
    if (failed.size() != 0)
        response.set("error", Json::text("could not switch off: " + failedText));
    return response;
}

Json HttpFrontDoor::rebootTv() const {
    // Answer first; the shell then syncs and reboots.
    ChildProcessRunner *const children = &children_;
    std::thread([children]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        ChildOptions options;
        options.arguments = {"/bin/sh", "-c", "sync; /sbin/reboot"};
        options.timeout = std::chrono::milliseconds(30000);
        (void)children->run(options);
    }).detach();
    return Json::object({{"ok", Json::flag(true)}, {"note", Json::text("rebooting")}});
}

bool HttpFrontDoor::restartServer(unsigned delayMs, std::string &error) const {
    const std::string control = dataFilePath(dataRoot_, "cleantvctl");
    if (access(control.c_str(), F_OK) != 0) {
        error = "no cleantvctl found - restart manually to apply";
        return false;
    }
    ChildProcessRunner *const children = &children_;
    std::thread([children, control, delayMs]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
        ChildOptions options;
        // Its output goes nowhere: it outlives this process, whose pipes would
        // close under it, and a write to a closed pipe kills a shell.
        options.arguments = {"/bin/sh", "-c", "exec /bin/sh \"$0\" restart >/dev/null 2>&1 </dev/null", control};
        options.timeout = std::chrono::milliseconds(60000);
        (void)children->run(options);
    }).detach();
    return true;
}

StatsCollector *HttpFrontDoor::statsCollector() const {
    std::call_once(statsCollectorOnce_, [this]() {
        StatsDeps deps;
        deps.luna = [this](const std::string &uri, const Json &payload, Json &reply) {
            LunaReply answer;
            const bool answered = callAndWait(luna_, uri, payload, answer);
            reply = answered ? answer.response : Json();
            return answered;
        };
        deps.liveGroup = [this](const std::string &group) {
            return stateSubscriptions_ && stateSubscriptions_->isLive(group);
        };
        deps.liveReply = [this](const std::string &uri) {
            return stateSubscriptions_ ? stateSubscriptions_->liveReply(uri) : Json();
        };
        deps.config = [this]() { return currentConfigDocument(); };
        deps.systemRoot = systemRoot_;
        deps.hdmiReceiverMap = [this]() { return hdmiReceiverMap(); };
        deps.liveMedia = [this]() -> Json {
            if (!stateSubscriptions_ || !stateSubscriptions_->isLive("media")) return Json();
            const Json encoded = stateSubscriptions_->snapshot()["media"]["snapshot"];
            return encoded.isString() ? Json::parse(encoded.string()) : Json();
        };
        deps.adBlock = [this]() {
            service::AdBlockStore fallbackStore(dataRoot_, systemRoot_);
            const service::AdBlockStore &store = adBlockManager_ ? adBlockManager_->store() : fallbackStore;
            return Json::object({{"enabled",
                                  Json::flag(store.mode() != "off" && store.tableMounted())}});
        };
        const std::shared_ptr<OledReader> oled = std::make_shared<OledReader>(
            luna_, systemRoot_, dataFilePath(dataRoot_, "oled.json"), config_.document,
            statsWrites_, logger_);
        deps.isOled = [oled]() { return oled->isOled(); };
        deps.oledStats = [oled](const Json &pictureSettings, const Json &powerState) {
            return oled->stats(pictureSettings, powerState);
        };
        deps.hasMediaState = [this]() {
            return access(dataFilePath(dataRoot_, "media_seen").c_str(), F_OK) == 0;
        };
        deps.nowMs = wallMilliseconds;
        deps.isoTime = [](long long ms) { return isoTimestamp(static_cast<double>(ms)); };
        statsCollector_.reset(new StatsCollector(std::move(deps)));
    });
    return statsCollector_.get();
}

Json HttpFrontDoor::mqttDiscoveryInputs() const { return statsCollector()->discoveryInputs(); }

Json HttpFrontDoor::composeMqttTelemetry(const Json &system, const Json &extra) const {
    const Json stats = statsCollector()->collect(withStatsWindows(system));
    if (!stats["ok"].boolean()) return Json();
    MqttPublishOptions options;
    options.lgRows = extra["rows"].isArray() ? extra["rows"] : Json::array();
    const Json systemOn = stateSubscriptions_ ? stateSubscriptions_->snapshot()["power"]["systemOn"] : Json();
    options.tvOff = systemOn.isBoolean() && !systemOn.boolean();

    // Kept on disk too, so a server started while the TV is off still knows
    // what was last on screen.
    const std::string app = stats["app"].isString() ? stats["app"].string() : std::string();
    const std::string appId = stats["app_id"].isString() ? stats["app_id"].string() : std::string();
    {
        std::lock_guard<std::mutex> lock(lastAppMutex_);
        if (!mqttLastAppLoaded_) {
            mqttLastAppLoaded_ = true;
            const Json saved = JsonFile(lastAppPath_, 4096).load().value;
            mqttLastApp_ = saved["app"].isString() ? saved["app"].string() : std::string();
            mqttLastAppId_ = saved["app_id"].isString() ? saved["app_id"].string() : std::string();
        }
        if (!options.tvOff && ((!app.empty() && app != mqttLastApp_) ||
                               (!appId.empty() && appId != mqttLastAppId_))) {
            if (!app.empty()) mqttLastApp_ = app;
            if (!appId.empty()) mqttLastAppId_ = appId;
            Json snapshot = Json::object();
            snapshot.set("app", mqttLastApp_.empty() ? Json() : Json::text(mqttLastApp_));
            snapshot.set("app_id", mqttLastAppId_.empty() ? Json() : Json::text(mqttLastAppId_));
            std::string error;
            if (!recordLastApp(lastAppPath_, snapshot, &error) && logger_)
                logger_->warning("last_app: " + error);
        }
        options.lastApp = mqttLastApp_;
        options.lastAppId = mqttLastAppId_;
    }
    return mqttPublishPayload(stats, options);
}

void HttpFrontDoor::rememberHeldSetting(const service::LgSettingWrite &write) const {
    if (!write.holdsOff)
        return;
    std::lock_guard<std::mutex> lock(heldSettingsMutex_);
    JsonFile stateFile(dataFilePath(dataRoot_, "lgsettings-held.json"));
    const JsonFileResult loaded = stateFile.load();
    Json held = loaded.found && loaded.value.isObject() ? loaded.value : Json::object();
    Json next = Json::object();
    for (const std::string &id : held.keys())
        if (id != write.id)
            next.set(id, held[id]);
    // An on hands the setting back to LG.
    if (!write.switchedOn)
        next.set(write.id, Json::flag(false));
    std::string error;
    if (!stateFile.save(next, &error) && logger_)
        logger_->warning("lgsettings: could not record " + write.id + ": " + error);
}

void HttpFrontDoor::reapplyHeldSettings() const {
    std::lock_guard<std::mutex> lock(heldSettingsMutex_);
    JsonFile stateFile(dataFilePath(dataRoot_, "lgsettings-held.json"));
    const JsonFileResult loaded = stateFile.load();
    if (!loaded.found || !loaded.value.isObject())
        return;
    for (const std::string &id : loaded.value.keys()) {
        service::LgHeldSetting held;
        if (!service::lgHeldSetting(id, held))
            continue;
        LunaReply current;
        if (!readSystemSettings(held.category, {held.key}, current))
            continue;
        const Json now = current.response["settings"][held.key];
        if (!now.valid() || now.dump() == held.off.dump())
            continue;
        LunaReply written;
        const bool ok = writeSystemSettings("control.lg-setting", held.category,
                                            Json::object({{held.key, held.off}}), written);
        invalidateLgSettingsCache();
        invalidatePrivacyCache();
        if (logger_)
            logger_->info("lgsettings: " + id + (ok ? " put back off" : " could not be put back off"));
    }
}

void HttpFrontDoor::scheduleHeldSettings() const {
    if (!eventLoop_)
        return;
    const auto reapply = [this]() {
        (void)eventLoop_->submitBlocking([this]() { reapplyHeldSettings(); });
    };
    // Late, so LG's own write at start-up is over: it comes some time after boot.
    (void)eventLoop_->scheduleAfter(
        std::chrono::milliseconds(environmentNumber("CLEANTV_HELD_SETTINGS_DELAY_MS", 60000)),
        reapply);
    (void)eventLoop_->scheduleEvery(std::chrono::hours(1), reapply);
}

void HttpFrontDoor::runStartupTasks() const {
    scheduleHeldSettings();
}

std::string HttpFrontDoor::displayVersion() const {
    std::ifstream file(dataFilePath(dataRoot_, "build.json"));
    std::string contents((std::istreambuf_iterator<char>(file)),
                         std::istreambuf_iterator<char>());
    const Json build = Json::parse(contents);
    const std::string commit = build["commit"].string();
    bool hex = commit.size() >= 4 && commit.size() <= 40;
    for (char c : commit)
        hex = hex && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
    if (!build.isObject() || !hex || build["version"].string() != version_) return version_;
    return version_ + "+" + commit + (build["dirty"].boolean() ? ".dirty" : "");
}

Json HttpFrontDoor::mqttStatusReport() const {
    const Json mqtt = currentConfigDocument()["mqtt"];
    // With no MQTT client running, the bridge stands as disabled.
    Json standing;
    if (mqttStatus_) {
        standing = mqttStatus_();
    } else {
        standing = Json::object();
        standing.set("state", Json::text("disabled"));
        standing.set("detail", Json::text(
            mqtt["enabled"].isBoolean() && mqtt["enabled"].boolean() &&
            mqtt["host"].string().empty() ? "no broker address set" : ""));
    }
    const bool tls = mqtt["tls"].isBoolean() && mqtt["tls"].boolean();
    const int port = mqtt["port"].isNumber() ? static_cast<int>(mqtt["port"].number())
                                             : (tls ? 8883 : 1883);
    Json status = Json::object();
    status.set("state", standing["state"]);
    status.set("broker", Json::text(mqtt["host"].string().empty() ? std::string()
        : mqtt["host"].string() + ":" + std::to_string(port)));
    status.set("tls", Json::flag(tls));
    status.set("detail", standing["detail"]);
    return status;
}

void HttpFrontDoor::invalidatePrivacyCache() const {
    std::lock_guard<std::mutex> lock(privacyCacheMutex_);
    privacyCacheValid_ = false;
    privacyCache_ = Json();
    ++privacyGeneration_;
}

namespace {
using LunaRead = std::function<Json(const std::string &uri, const Json &payload)>;

const char kSettingsService[] = "com.webos.settingsservice/getSystemSettings";

// One setting from LG's settings service; no category reads the global ones.
Json readLgSetting(const LunaRead &read, const std::string &category, const std::string &key) {
    Json request = Json::object({{"keys", Json::array({Json::text(key)})}});
    if (!category.empty())
        request.set("category", Json::text(category));
    return read(kSettingsService, request)["settings"][key];
}

bool settingOn(const Json &value) {
    return lower(javascriptString(value)) == "on";
}

// LG's telemetry and ad daemons: running, stoppable, and held down by the server.
Json privacyDaemonRows(const std::string &systemRoot, const std::string &procRoot,
                       const std::string &dataRoot) {
    const auto systemPath = [&systemRoot](const std::string &path) {
        return rooted(systemRoot, path);
    };
    std::set<std::string> commands;
    for (const std::string &command : service::privacyProcessFirstArguments(procRoot))
        commands.insert(command);
    const Json disabled = Json::parse(readText(
        (dataRoot.empty() ? std::string("/var/lib/cleantv") : dataRoot) +
        "/disabled_services.json"));
    const bool hasSystemctl = exists(systemPath("/bin/systemctl")) ||
                              exists(systemPath("/usr/bin/systemctl"));
    const bool hasInitctl = exists(systemPath("/sbin/initctl")) ||
                            exists(systemPath("/usr/sbin/initctl"));
    const auto serviceAvailable = [&](const std::string &name) {
        if (name == "admanager")
            return exists(systemPath("/usr/sbin/admanager"));
        if (name != "uploadd" && name != "rdxd")
            return false;
        if (hasSystemctl)
            for (const char *directory : {"/etc/systemd/system/", "/lib/systemd/system/",
                                          "/usr/lib/systemd/system/"})
                if (exists(systemPath(directory + name + ".service")))
                    return true;
        return hasInitctl && exists(systemPath("/etc/init/" + name + ".conf"));
    };
    struct PrivacyDaemon {
        const char *name;
        const char *label;
        const char *detail;
        bool onDemand;
    };
    const PrivacyDaemon privacyDaemons[] = {
        {"acr2", "Content recognition service",
         "Identifies what is on screen", true},
        {"admanager", "Advertising service",
         "Fetches and displays ads on the TV", true},
        {"uploadd", "Diagnostics uploader",
         "Sends diagnostic data to LG", false},
        {"rdxd", "Diagnostics collector",
         "Gathers crash and diagnostic reports", false}
    };
    Json rows = Json::array();
    for (const PrivacyDaemon &definition : privacyDaemons) {
        const std::string name = definition.name;
        bool heldDown = false;
        if (disabled.isArray())
            for (const Json &item : disabled.items())
                heldDown = heldDown || (item.isString() && item.string() == name);
        rows.add(Json::object({
            {"name", Json::text(name)},
            {"label", Json::text(definition.label)},
            {"detail", Json::text(definition.detail)},
            {"running", Json::flag(commands.count(name) || commands.count("/usr/sbin/" + name))},
            {"onDemand", Json::flag(definition.onDemand)},
            // A service the bus starts on demand is not offered a stop: asked
            // about again, it would be started again.
            {"stoppable", Json::flag(!definition.onDemand && serviceAvailable(name))},
            {"heldDown", Json::flag(heldDown)},
        }));
    }
    return rows;
}

// LG's content recognition: whether it runs, captures, and whether a consent allows it.
// `idle` is a service the bus would start if asked, so it is not asked.
Json acrProjection(const LunaRead &read, bool idle, bool running, const Json &consentProjection,
                   const std::string &systemRoot) {
    const auto askIfRunning = [&read, idle](const char *uri) {
        return idle ? Json() : read(uri, Json::object());
    };
    const Json status = askIfRunning("com.webos.service.acr/getACRSolutionStatus");
    const Json captureState = askIfRunning("com.webos.service.acr/getVideoCaptureStatus")["status"];
    Json acr = Json::object();
    acr.set("active", Json::flag(javascriptTruthy(status["ACRSolutionStatus"])));
    acr.set("running", Json::flag(running));
    acr.set("capturing", Json::flag(javascriptTruthy(captureState) &&
                                    captureState.string() != "stopped"));

    // The whole binary, for the consent keys it names.
    const std::string binary = readText(rooted(systemRoot, "/usr/sbin/acr2"), 64 * 1024 * 1024);
    std::vector<std::string> keys;
    for (const char *key : {"acrAllowed", "acrOnAllowed"})
        if (binary.find(key) != std::string::npos)
            keys.push_back(key);
    if (keys.empty())
        keys.push_back("acrAllowed");
    bool consentOn = false;
    for (const std::string &key : keys)
        for (const char *group : {"known", "other"})
            for (const Json &flag : consentProjection[group].items())
                consentOn = consentOn || (flag["key"].string() == key && flag["enabled"].boolean());
    const Json livePlus = readLgSetting(read, "option", "livePlus");
    acr.set("livePlus", livePlus.valid() ? Json::flag(settingOn(livePlus)) : Json());
    acr.set("consentOn", Json::flag(consentOn || (livePlus.valid() && settingOn(livePlus))));
    return acr;
}

Json advertisingIdProjection(const LunaRead &read, bool idle) {
    const Json status = idle ? Json() : read("com.webos.service.admanager/getAdid", Json::object());
    const bool available = !(status["returnValue"].isBoolean() &&
                             !status["returnValue"].boolean()) && status.has("IFA");
    Json advertisingId = Json::object();
    advertisingId.set("available", Json::flag(available));
    advertisingId.set("present", Json::flag(javascriptTruthy(status["IFA"])));
    advertisingId.set("limitTracking", Json::flag(settingOn(status["LMT"])));
    advertisingId.set("lmtKnown", Json::flag(available));
    advertisingId.set("limitTrackingLabel", Json::text("Limit ad tracking"));
    advertisingId.set("limitTrackingDetail", Json::text("When on, apps are asked not to use this ID to profile you."));
    if (idle) {
        // With the ad manager stopped, the setting is the one place the choice shows.
        advertisingId.set("stopped", Json::flag(true));
        const Json setting = readLgSetting(read, "general", "lmt");
        if (setting.valid()) {
            advertisingId.set("limitTracking", Json::flag(settingOn(setting)));
            advertisingId.set("lmtKnown", Json::flag(true));
        }
    }
    return advertisingId;
}

// The microphone switch on the TV itself, on models that have one; invalid otherwise.
Json microphoneProjection(const LunaRead &read, const std::string &systemRoot,
                          const std::string &procRoot) {
    const Json configs = read("com.webos.service.config/getConfigs",
        Json::object({{"configNames", Json::array({Json::text("tv.model.supportFarFieldVoice")})}}));
    if (configs["configs"]["tv.model.supportFarFieldVoice"].string() != "on with switch" ||
        service::privacyServiceWouldStart(systemRoot, procRoot,
                                          "com.webos.service.voiceinput.sound"))
        return Json();
    const std::string status = read("com.webos.service.voiceinput.sound/getMicSwitchStatus",
                                    Json::object())["micSwitchStatus"].string();
    if (status != "high" && status != "low")
        return Json();
    return Json::object({
        {"label", Json::text("Microphone switch")},
        {"detail", Json::text("The switch on the TV itself. With it off, the TV’s hands-free voice stops listening.")},
        {"on", Json::flag(status == "high")},
    });
}
} // namespace

void HttpFrontDoor::sendPrivacyProjection(HttpExchange &exchange) const {
    const auto now = std::chrono::steady_clock::now();
    unsigned long long generation = 0;
    {
        std::lock_guard<std::mutex> lock(privacyCacheMutex_);
        if (privacyCacheValid_ && now - privacyCachedAt_ < std::chrono::seconds(20)) {
            sendJson(exchange, 200, privacyCache_.dump());
            return;
        }
        generation = privacyGeneration_;
    }
    const LunaRead read = [this](const std::string &uri, const Json &payload) {
        LunaReply reply;
        return callAndWait(luna_, uri, payload, reply) ? reply.response : Json();
    };

    const Json daemonRows = privacyDaemonRows(systemRoot_, procRoot_, dataRoot_);
    Json flags = Json::parse(readText(rooted(systemRoot_, "/var/luna/preferences/eula")));
    // The "xxxAllowed" flags can sit anywhere in the file; on a TV
    // (a B3 on webOS 10.3.2) they are under eulaStatus, beside the agreement list.
    if (flags.isObject() && flags["eulaStatus"].isObject())
        flags = flags["eulaStatus"];
    const Json consentProjection = service::privacyConsentReadProjection(
        flags.isObject() ? flags : Json::object(),
        Json::parse(readText(rooted(systemRoot_, "/var/palm/license/eulaInfoNetwork.json"))),
        readLgSetting(read, "", "eulaInfoNetwork"));

    Json response = Json::object();
    response.set("ok", Json::flag(true));
    response.set("consent", flags.isObject()
        ? Json::object({{"known", consentProjection["known"]},
                        {"other", consentProjection["other"]}})
        : Json());
    response.set("consentGroups", consentProjection["groups"]);

    service::AdBlockStore fallbackStore(dataRoot_, systemRoot_);
    const service::AdBlockStore &adBlockStore = adBlockManager_
        ? adBlockManager_->store() : fallbackStore;
    response.set("adblock", adBlockStore.privacyState(
        adBlockManager_ ? adBlockManager_->sdpGraceActive() : true));
    response.set("daemons", daemonRows);

    bool acrRunning = false;
    for (const Json &daemon : daemonRows.items())
        if (daemon["name"].string() == "acr2")
            acrRunning = daemon["running"].boolean();
    response.set("acr", acrProjection(
        read, service::privacyServiceWouldStart(systemRoot_, procRoot_, "com.webos.service.acr"),
        acrRunning, consentProjection, systemRoot_));
    response.set("advertisingId", advertisingIdProjection(
        read, service::privacyServiceWouldStart(systemRoot_, procRoot_,
                                                "com.webos.service.admanager")));
    const Json microphone = microphoneProjection(read, systemRoot_, procRoot_);
    if (microphone.valid())
        response.set("microphone", microphone);

    const std::vector<std::string> lgSections = {"promotions", "uploads"};
    const Json settingsData = collectLgSettingsData(lgSections);
    response.set("lgSettings", service::lgSettingsRows(
        lgSections, settingsData["settings"], settingsData["descriptions"],
        settingsData["dimensions"]));
    response.set("simple", service::privacySimpleSummary(response));
    {
        std::lock_guard<std::mutex> lock(privacyCacheMutex_);
        if (generation == privacyGeneration_) {
            privacyCache_ = response;
            privacyCacheValid_ = true;
            privacyCachedAt_ = std::chrono::steady_clock::now();
        }
    }
    sendJson(exchange, 200, response.dump());
}

void HttpFrontDoor::sendBackgroundServices(HttpExchange &exchange) const {
    std::map<std::string, bool> managerRunning;
    const std::vector<service::BackgroundServiceProbe> probes =
        service::backgroundServiceProbes(systemRoot_);
    for (const service::BackgroundServiceProbe &probe : probes) {
        ChildOptions options;
        options.timeout = std::chrono::milliseconds(3500);
        options.maximumOutputBytes = 16 * 1024;
        if (!probe.unit.empty()) {
            options.arguments = {service::backgroundSystemctlExecutable(systemRoot_),
                                 "is-active", probe.unit};
        } else if (!probe.upstart.empty()) {
            options.arguments = {service::backgroundInitctlExecutable(systemRoot_),
                                 "status", probe.upstart};
        } else {
            continue;
        }
        const ChildResult result = children_.run(options);
        const std::string output = result.standardOutput;
        const size_t first = output.find_first_not_of(" \t\r\n");
        const size_t last = output.find_last_not_of(" \t\r\n");
        const std::string state = first == std::string::npos
            ? std::string() : output.substr(first, last - first + 1);
        managerRunning[probe.id] = result.succeeded() &&
            (state == "active" || state.find("start/running") != std::string::npos);
    }
    const Json response = service::backgroundServicesStatus(
        systemRoot_, procRoot_, dataRoot_, managerRunning);
    sendJson(exchange, 200, response.dump());
}

void HttpFrontDoor::sendUpdateBlock(HttpExchange &exchange) const {
    if (!updateBlocker_) {
        sendJson(exchange, 200, "{\"available\":false}");
        return;
    }
    Json status = updateBlocker_->status();
    // Empty until the check at start has run.
    if (!status.has("blocked"))
        status.set("blocked", Json::flag(updateBlocker_->blocked()));
    status.set("available", Json::flag(true));
    sendJson(exchange, 200, status.dump());
}

// {"blocked": true|false} switches the block; {"check": true} runs the full
// check now rather than at the next 10 minute mark.
void HttpFrontDoor::setUpdateBlock(HttpExchange &exchange) const {
    if (rejectCrossSitePost(exchange))
        return;
    if (!updateBlocker_) {
        sendJsonError(exchange, 503, "the update block is not running");
        return;
    }
    std::string body;
    if (!readRequestBody(exchange, 1024, 1024, body)) return;
    const Json payload = Json::parse(body);
    Json status;
    if (payload["blocked"].isBoolean()) {
        status = updateBlocker_->setBlocked(payload["blocked"].boolean());
    } else if (payload["check"].isBoolean() && payload["check"].boolean()) {
        status = updateBlocker_->check();
    } else {
        sendJsonError(exchange, 400, "blocked or check expected");
        return;
    }
    if (!status.isObject())
        status = Json::object();
    status.set("ok", Json::flag(true));
    status.set("available", Json::flag(true));
    sendJson(exchange, 200, status.dump());
}

bool HttpFrontDoor::setServiceStubs(const service::BackgroundServiceInfo &info,
                                    const std::string &id, bool disabled,
                                    std::string &operationError) const {
    const std::vector<std::string> programs =
        service::backgroundServicePrograms(id, systemRoot_);
    const std::string shellStub =
        service::backgroundServiceStubPath(dataRoot_, false);
    const std::string jsStub =
        service::backgroundServiceStubPath(dataRoot_, true);
    if (disabled && !programs.empty() &&
        (!writeServiceStub(shellStub, false) || !writeServiceStub(jsStub, true))) {
        operationError = "could not prepare service stubs";
        return false;
    }

    const auto run = [this](const std::string &executable,
                            const std::vector<std::string> &arguments,
                            std::chrono::milliseconds timeout) {
        if (executable.empty()) return false;
        ChildOptions options;
        options.arguments.push_back(executable);
        options.arguments.insert(options.arguments.end(), arguments.begin(),
                                 arguments.end());
        options.timeout = timeout;
        options.maximumOutputBytes = 16 * 1024;
        return children_.run(options).succeeded();
    };
    const std::string mount = findSystemExecutable(
        systemRoot_, {"/bin/mount", "/usr/bin/mount"});
    const std::string umount = findSystemExecutable(
        systemRoot_, {"/bin/umount", "/usr/bin/umount"});
    for (const std::string &program : programs) {
        const std::string target = rooted(systemRoot_, program);
        const bool mounted = service::backgroundServiceStubbed(procRoot_, target);
        if (disabled && !mounted) {
            const std::string stub = containsJavascriptSuffix(program)
                ? jsStub : shellStub;
            if (!run(mount, {"--bind", stub, target},
                     std::chrono::milliseconds(8000))) {
                operationError = "could not bind service stub over " + program;
                return false;
            }
        } else if (!disabled && mounted &&
                   !run(umount, {target}, std::chrono::milliseconds(8000))) {
            operationError = "could not remove service stub from " + program;
            return false;
        }
    }

    if (!info.jail.empty() && !info.exe.empty()) {
        const std::string jailRoot = rooted(
            systemRoot_, "/var/palm/jail/" + info.bin);
        const std::string jailUsr = jailRoot + "/usr";
        if (disabled && !service::backgroundServiceStubbed(procRoot_, jailUsr)) {
            const std::string jailer = findSystemExecutable(
                systemRoot_, {"/usr/bin/jailer"});
            if (!run(jailer, {"-t", info.jail, "-i", info.bin,
                              "-p", "/usr", "/bin/true"},
                     std::chrono::milliseconds(30000))) {
                operationError = "could not prepare ThinQ AI service jail";
                return false;
            }
        }
        const std::string jailedProgram = jailRoot + info.exe;
        const bool mounted = service::backgroundServiceStubbed(
            procRoot_, jailedProgram);
        if (disabled && !mounted) {
            if (!writeServiceStub(shellStub, false) ||
                !run(findSystemExecutable(systemRoot_, {"/bin/mount", "/usr/bin/mount"}),
                     {"--bind", shellStub, jailedProgram},
                     std::chrono::milliseconds(8000))) {
                operationError = "could not bind the ThinQ AI jail stub";
                return false;
            }
        } else if (!disabled && mounted &&
                   !run(findSystemExecutable(systemRoot_, {"/bin/umount", "/usr/bin/umount"}),
                        {jailedProgram}, std::chrono::milliseconds(8000))) {
            operationError = "could not remove the ThinQ AI jail stub";
            return false;
        }
    }
    return true;
}

bool HttpFrontDoor::applyBackgroundServiceState(
    const service::BackgroundServiceInfo &info, const std::string &id,
    bool disabled, Json &result, std::string &operationError) const {
    std::vector<std::string> disabledServices;
    if (!service::readDisabledBackgroundServices(dataRoot_, disabledServices,
                                                  &operationError))
        return false;
    if (!service::setBackgroundServiceDisabled(dataRoot_, id, disabled,
                                                disabledServices,
                                                &operationError))
        return false;
    if (!service::syncBackgroundServiceBootScript(systemRoot_, dataRoot_,
                                                   disabledServices,
                                                   &operationError))
        return false;

    if (!setServiceStubs(info, id, disabled, operationError)) return false;
    const auto run = [this](const std::string &executable,
                            const std::vector<std::string> &arguments,
                            std::chrono::milliseconds timeout) {
        if (executable.empty()) return false;
        ChildOptions options;
        options.arguments.push_back(executable);
        options.arguments.insert(options.arguments.end(), arguments.begin(),
                                 arguments.end());
        options.timeout = timeout;
        options.maximumOutputBytes = 16 * 1024;
        return children_.run(options).succeeded();
    };

    bool unitFile = false;
    if (!info.unit.empty()) {
        const std::string unitPaths[] = {
            "/etc/systemd/system/" + info.unit,
            "/lib/systemd/system/" + info.unit,
            "/usr/lib/systemd/system/" + info.unit
        };
        for (const std::string &path : unitPaths)
            if (access(rooted(systemRoot_, path).c_str(), F_OK) == 0)
                unitFile = true;
    }
    const std::string systemctl =
        service::backgroundSystemctlExecutable(systemRoot_);
    const std::string initctl =
        service::backgroundInitctlExecutable(systemRoot_);
    if (!systemctl.empty() && unitFile) {
        if (!disabled) {
            const std::string mask = rooted(
                systemRoot_, "/run/systemd/transient/" + info.unit);
            const bool masked = unlink(mask.c_str()) == 0;
            if (masked)
                (void)run(systemctl, {"daemon-reload"},
                          std::chrono::milliseconds(12000));
        }
        (void)run(systemctl, {disabled ? "stop" : "start", info.unit},
                  std::chrono::milliseconds(12000));
        result.set("running", Json::flag(!disabled));
    } else if (!initctl.empty() && !info.upstart.empty()) {
        (void)run(initctl, {disabled ? "stop" : "start", info.upstart},
                  std::chrono::milliseconds(12000));
        result.set("running", Json::flag(!disabled));
    } else {
        if (disabled) {
            for (const int pid : service::backgroundServiceProcessIds(id, procRoot_))
                (void)kill(pid, SIGTERM);
        }
        result.set("running", Json::flag(false));
    }

    result.set("ok", Json::flag(true));
    result.set("id", Json::text(id));
    result.set("disabled", Json::flag(disabled));
    return true;
}

void HttpFrontDoor::setBackgroundService(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    if (!setupJsonContentType(request)) {
        sendJsonError(exchange, 415, "Content-Type must be application/json");
        return;
    }
    if (rejectCrossSitePost(exchange)) return;
    std::string body;
    if (!readRequestBody(exchange, 8192, 8192, body)) return;
    const Json payload = Json::parse(body);
    if (!payload.isObject() || !payload["id"].isString() ||
        !payload["disabled"].isBoolean()) {
        sendJsonError(exchange, 400, "service id and disabled flag expected");
        return;
    }
    const std::string id = payload["id"].string();
    const bool disabled = payload["disabled"].boolean();
    service::BackgroundServiceInfo info;
    if (!service::backgroundServiceInfo(id, systemRoot_, info)) {
        Json failure = Json::object();
        failure.set("ok", Json::flag(false));
        failure.set("error", Json::text("Unknown service ID: " + id));
        sendJson(exchange, 400, failure);
        return;
    }
    if (!service::backgroundServicesSupported(systemRoot_)) {
        sendJsonError(exchange, 400,
                       "Service management is not supported on this platform");
        return;
    }
    if (!commandPolicy_) {
        sendJsonError(exchange, 503, "service policy is unavailable");
        return;
    }

    CommandPolicySpec localCommand;
    localCommand.action = "background-service-toggle";
    localCommand.uri = "native/services/toggle";
    localCommand.payload = Json::object();
    localCommand.payload.set("id", Json::text(id));
    localCommand.payload.set("disabled", Json::flag(disabled));
    localCommand.timeout = std::chrono::milliseconds(60000);
    localCommand.resource = "background-services";
    const CommandPolicyContext context = controlPolicy();
    Json result = Json::object();
    std::string operationError;
    LunaReply localReply;
    const CommandDecision decision = commandPolicy_->executeLocal(
        localCommand, context, false,
        [this, &info, &id, disabled, &result, &operationError]() {
            return applyBackgroundServiceState(info, id, disabled, result,
                                               operationError);
        }, localReply);
    const bool succeeded = decision.kind == CommandDecisionKind::Allowed &&
        localReply.response["returnValue"].isBoolean() &&
        localReply.response["returnValue"].boolean();
    if (!succeeded) {
        if (!result.isObject()) result = Json::object();
        result.set("ok", Json::flag(false));
        const std::string error = !operationError.empty() ? operationError
            : !localReply.error.empty() ? localReply.error
            : !decision.reason.empty() ? decision.reason
            : "could not change the background service";
        result.set("error", Json::text(error));
    }
    const int status = succeeded ? 200
        : decision.kind == CommandDecisionKind::Allowed ? 400 : 503;
    sendJson(exchange, status, result);
}

Json HttpFrontDoor::collectLgSettingsData(
    const std::vector<std::string> &sections) const {
    Json settingsByCategory = Json::object();
    Json descriptionsByCategory = Json::object();
    Json dimensionsByCategory = Json::object();
    const std::vector<std::string> categories = service::lgSettingsCategories(sections);
    if (categories.empty()) {
        Json result = Json::object();
        result.set("settings", settingsByCategory);
        result.set("descriptions", descriptionsByCategory);
        result.set("dimensions", dimensionsByCategory);
        return result;
    }

    std::lock_guard<std::mutex> cacheLock(lgSettingsCacheMutex_);
    std::lock_guard<std::mutex> settingsCommandLock(systemSettingsControlMutex_);
    for (const std::string &category : categories) {
        const auto cachedAt = lgSettingsCategoryCachedAt_.find(category);
        const bool fresh = cachedAt != lgSettingsCategoryCachedAt_.end() &&
            std::chrono::steady_clock::now() - cachedAt->second <
                std::chrono::milliseconds(120000);
        if (!fresh) {
            Json request = Json::object();
            request.set("category", Json::text(category));
            LunaReply reply;
            const bool answered = callAndWait(
                luna_, "com.webos.service.settings/getSystemSettings", request, reply);
            const Json returnValue = reply.response["returnValue"];
            Json settings = Json::object();
            if (answered && !(returnValue.isBoolean() && !returnValue.boolean()) &&
                reply.response["settings"].isObject())
                settings = reply.response["settings"];

            const Json dimension = reply.response["dimension"];
            const bool dimensionTruthy = dimension.isObject() || dimension.isArray() ||
                (dimension.isString() && !dimension.string().empty()) ||
                (dimension.isNumber() && dimension.number() != 0) ||
                (dimension.isBoolean() && dimension.boolean());
            lgSettingsCacheSettings_.set(category, settings);
            lgSettingsCacheDescriptions_.set(category, Json::array());
            lgSettingsCacheDescriptionCoverage_.set(category, Json::object());
            lgSettingsCacheDimensions_.set(
                category, answered && dimensionTruthy ? dimension : Json());
            if (answered)
                lgSettingsCategoryCachedAt_[category] =
                    std::chrono::steady_clock::now();
            else
                lgSettingsCategoryCachedAt_.erase(category);
        }

        const Json currentSettings = lgSettingsCacheSettings_[category];
        Json coveredKeys = lgSettingsCacheDescriptionCoverage_[category];
        if (!coveredKeys.isObject())
            coveredKeys = Json::object();
        Json missingKeys = Json::array();
        for (const std::string &key : service::lgSettingsKeys(category, sections))
            if (currentSettings.has(key) && !coveredKeys.has(key))
                missingKeys.add(Json::text(key));
        if (missingKeys.size()) {
            Json descriptionRequest = Json::object();
            descriptionRequest.set("category", Json::text(category));
            descriptionRequest.set("keys", missingKeys);
            LunaReply descriptionReply;
            if (callAndWait(luna_, "com.webos.service.settings/getSystemSettingDesc",
                            descriptionRequest, descriptionReply)) {
                const Json oldRows = lgSettingsCacheDescriptions_[category];
                Json mergedRows = Json::array();
                if (oldRows.isArray()) {
                    for (const Json &item : oldRows.items()) {
                        bool replaced = false;
                        for (const Json &key : missingKeys.items())
                            if (item["key"].string() == key.string()) {
                                replaced = true;
                                break;
                            }
                        if (!replaced)
                            mergedRows.add(item);
                    }
                }
                if (descriptionReply.response["results"].isArray())
                    for (const Json &item : descriptionReply.response["results"].items())
                        mergedRows.add(item);
                lgSettingsCacheDescriptions_.set(category, mergedRows);

                Json updatedCoverage = Json::object();
                for (const std::string &key : coveredKeys.keys())
                    updatedCoverage.set(key, Json::flag(true));
                for (const Json &key : missingKeys.items())
                    updatedCoverage.set(key.string(), Json::flag(true));
                lgSettingsCacheDescriptionCoverage_.set(category, updatedCoverage);
            }
        }

        settingsByCategory.set(category, lgSettingsCacheSettings_[category]);
        descriptionsByCategory.set(category, lgSettingsCacheDescriptions_[category]);
        const Json dimension = lgSettingsCacheDimensions_[category];
        const bool dimensionTruthy = dimension.isObject() || dimension.isArray() ||
            (dimension.isString() && !dimension.string().empty()) ||
            (dimension.isNumber() && dimension.number() != 0) ||
            (dimension.isBoolean() && dimension.boolean());
        if (dimensionTruthy)
            dimensionsByCategory.set(category, dimension);
    }

    Json result = Json::object();
    result.set("settings", settingsByCategory);
    result.set("descriptions", descriptionsByCategory);
    result.set("dimensions", dimensionsByCategory);
    return result;
}

Json HttpFrontDoor::collectMqttLgSettings() const {
    const std::vector<std::string> sections = {
        "sound", "devices", "game", "promotions"
    };
    const Json data = collectLgSettingsData(sections);
    Json result = Json::object();
    result.set("rows", service::lgSettingsRows(sections, data["settings"],
                                               data["descriptions"], data["dimensions"]));
    return result;
}

Json HttpFrontDoor::executeMqttControl(const Json &payload) const {
    const auto failure = [](const std::string &message) {
        Json result = Json::object();
        result.set("ok", Json::flag(false));
        result.set("error", Json::text(message));
        return result;
    };
    if (!payload.isObject() || !payload["action"].isString() ||
        payload["action"].string().empty())
        return failure("control action is invalid");
    if (exceedsUtf16CodeUnitLimit(payload.dump(), 4096)) return failure("request body too large");
    const Json result = runControl(payload);
    // As handle() does for the TV app's writes: this one does not pass through it.
    invalidateStatsAfterWrite();
    return result;
}

void HttpFrontDoor::invalidateLgSettingsCache() const {
    std::lock_guard<std::mutex> lock(lgSettingsCacheMutex_);
    lgSettingsCategoryCachedAt_.clear();
}

void HttpFrontDoor::sendSettings(HttpExchange &exchange) const {
    const Json mqtt = config_.document["mqtt"];
    const Json entities = mqtt["entities"];
    // These fields follow the JavaScript `||` defaults of the earlier server, so an
    // explicit 0/false/empty value falls back to the default.
    const auto jsOr = [](const Json &value, const Json &fallback) {
        return javascriptTruthy(value) ? value : fallback;
    };
    const auto entityEnabled = [&entities](const char *key) {
        if (!entities.isObject())
            return true;
        const Json value = entities[key];
        return !(value.isBoolean() && !value.boolean());
    };

    const Json rejectUnauthorized = mqtt["tlsRejectUnauthorized"];
    Json disabled = Json::array();
    if (entities.isObject() && entities["disabled"].isArray())
        disabled = entities["disabled"];

    Json settings = Json::object();
    settings.set("enabled", Json::flag(javascriptTruthy(mqtt["enabled"])));
    settings.set("host", jsOr(mqtt["host"], Json::text("")));
    settings.set("port", mqtt.isObject() && mqtt.has("port") ? mqtt["port"] : Json());
    settings.set("tls", Json::flag(javascriptTruthy(mqtt["tls"])));
    settings.set("tlsRejectUnauthorized",
                 Json::flag(!(rejectUnauthorized.isBoolean() &&
                              !rejectUnauthorized.boolean())));
    settings.set("username", jsOr(mqtt["username"], Json::text("")));
    // Only whether a password is set is exposed.
    settings.set("passwordSet", Json::flag(javascriptTruthy(mqtt["password"])));
    settings.set("topicPrefix", jsOr(mqtt["topicPrefix"], Json::text("lgtv")));
    settings.set("discoveryPrefix",
                 jsOr(mqtt["discoveryPrefix"], Json::text("homeassistant")));
    settings.set("telemetryIntervalMs",
                 jsOr(mqtt["telemetryIntervalMs"], Json::numeric(30000)));
    Json entitySettings = Json::object();
    entitySettings.set("controls", Json::flag(entityEnabled("controls")));
    entitySettings.set("oled", Json::flag(entityEnabled("oled")));
    entitySettings.set("video", Json::flag(entityEnabled("video")));
    entitySettings.set("system", Json::flag(entityEnabled("system")));
    entitySettings.set("diagnostics", Json::flag(entityEnabled("diagnostics")));
    entitySettings.set("disabled", disabled);
    settings.set("entities", entitySettings);

    // What the server calls the TV: the detected model once known, else config.json.
    const Json device = statsCollector()->deviceIdentity();

    Json payload = Json::object();
    payload.set("ok", Json::flag(true));
    payload.set("mqtt", settings);
    payload.set("device", device);
    payload.set("status", mqttStatusReport());
    (void)exchange.respond(200,
                           {{"Content-Type", "application/json"},
                            {"Cache-Control", "no-store"},
                            {"X-Content-Type-Options", "nosniff"},
                            {"Referrer-Policy", "no-referrer"}},
                           payload.dump());
}

void HttpFrontDoor::saveSettings(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    if (request.method != "POST") {
        sendJsonError(exchange, 405, "method not allowed");
        return;
    }
    // The body type is checked before the origin; the shared guard keeps that
    // order and the manifest's declared CSRF rule in one place.
    if (rejectCrossSitePost(exchange))
        return;
    // JSON containing 8,192 UTF-16 code units can use up to 32 KiB in UTF-8.
    std::string body;
    if (!readRequestBody(exchange, 32768, 8192, body)) return;
    const Json input = Json::parse(body);
    if (!input.valid()) {
        sendJsonError(exchange, 400, "malformed JSON");
        return;
    }
    Json patch;
    std::vector<std::string> errors;
    if (!service::validateSettings(input, patch, errors)) {
        std::string combined;
        for (const std::string &error : errors) {
            if (!combined.empty()) combined += "; ";
            combined += error;
        }
        sendJsonError(exchange, 400, combined);
        return;
    }

    std::string saveError;
    if (!ConfigStore(configPath_).writeSettings(patch, &saveError)) {
        sendJsonError(exchange, 500, "could not write " + configPath_ + ": " + saveError);
        return;
    }
    if (logger_)
        logger_->info("config: settings saved to " + configPath_ +
                      "; restarting to apply");

    std::string restartError;
    if (!restartServer(250, restartError)) {
        sendJsonError(exchange, 502, "settings saved but server restart failed" +
             (restartError.empty() ? std::string() : ": " + restartError));
        return;
    }
    sendJson(exchange, 200, Json::object({{"ok", Json::flag(true)}, {"restarting", Json::flag(true)}}));
}

void HttpFrontDoor::setControl(HttpExchange &exchange) const {
    std::string body;
    if (!readRequestBody(exchange, 16384, 4096, body)) return;

    const Json payload = Json::parse(body);
    if (!payload.isObject() && !payload.isArray()) {
        sendJsonError(exchange, 400, "malformed JSON");
        return;
    }
    sendJson(exchange, 200, runControl(payload));
}

void HttpFrontDoor::setAdBlockCustom(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    if (request.method != "POST") {
        sendJsonError(exchange, 405, "method not allowed");
        return;
    }
    if (!setupJsonContentType(request)) {
        sendJsonError(exchange, 415, "Content-Type must be application/json");
        return;
    }
    if (!adBlockManager_ || !commandPolicy_) {
        sendJsonError(exchange, 502, "native ad-block service is unavailable");
        return;
    }
    std::string body;
    if (!readRequestBody(exchange, 4 * 1024 * 1024, 1048576, body)) return;
    const Json payload = Json::parse(body);
    if (!payload.isObject()) {
        sendJsonError(exchange, 400, "malformed JSON");
        return;
    }

    CommandPolicySpec localCommand;
    localCommand.action = "privacy.adblock-custom";
    localCommand.uri = "native/hosts-table/custom";
    localCommand.timeout = std::chrono::milliseconds(3000);
    localCommand.resource = "hosts-table";
    const CommandPolicyContext context = controlPolicy();
    Json operationResult;
    LunaReply localReply;
    const CommandDecision decision = commandPolicy_->executeLocal(
        localCommand, context, false,
        [this, &payload, &operationResult]() {
            operationResult = adBlockManager_->setCustomHosts(payload);
            return operationResult["ok"].isBoolean() &&
                   operationResult["ok"].boolean();
        }, localReply);
    const bool succeeded = decision.kind == CommandDecisionKind::Allowed &&
        localReply.response["returnValue"].isBoolean() &&
        localReply.response["returnValue"].boolean();
    if (succeeded) {
        invalidatePrivacyCache();
    } else if (!operationResult.isObject() || operationResult["ok"].boolean()) {
        operationResult = Json::object();
        operationResult.set("ok", Json::flag(false));
        const std::string error = !localReply.error.empty() ? localReply.error
            : !decision.reason.empty() ? decision.reason
            : "could not update the custom hosts list";
        operationResult.set("error", Json::text(error));
    }
    const int status = succeeded ? 200
        : decision.kind == CommandDecisionKind::Allowed ? 400 : 200;
    sendJson(exchange, status, operationResult);
}

Json HttpFrontDoor::applyConsentChange(const std::string &key, bool enabled) const {
    const auto failure = [](const std::string &error) {
        return Json::object({{"ok", Json::flag(false)}, {"error", Json::text(error)}});
    };
    if (key.empty()) return failure("no consent flag named");
    const Json groups = service::privacyConsentGroups(Json::parse(
        readText(rooted(systemRoot_, "/var/palm/license/eulaInfoNetwork.json"))));
    if (!service::privacyConsentSettable(key, groups))
        return failure(key + " is not changeable from here");

    const auto readSetting = [this](const char *name, LunaReply &reply) {
        return callAndWait(luna_, "com.webos.settingsservice/getSystemSettings",
                           Json::object({{"keys", Json::array({Json::text(name)})}}), reply);
    };
    LunaReply flagsReply;
    if (!readSetting("eulaStatus", flagsReply) ||
        !flagsReply.response["settings"]["eulaStatus"].isObject())
        return failure("could not read the consent flags");
    LunaReply documentsReply;
    if (!readSetting("eulaInfoNetwork", documentsReply) ||
        !documentsReply.response["settings"]["eulaInfoNetwork"]["eulaList"].isArray())
        return failure("could not read the agreement documents");

    const service::PrivacyConsentPlan plan = service::planPrivacyConsent(
        key, enabled, flagsReply.response["settings"]["eulaStatus"],
        documentsReply.response["settings"]["eulaInfoNetwork"], groups);
    if (!plan.valid) return failure(plan.error);
    if (!plan.changed) {
        invalidatePrivacyCache();
        return Json::object({{"ok", Json::flag(true)}, {"key", Json::text(key)},
                             {"enabled", Json::flag(enabled)}, {"changed", Json::flag(false)}});
    }

    const CommandPolicySpec write(
        "control.consent", "com.webos.settingsservice/setSystemSettings", "system-settings",
        std::chrono::milliseconds(5000),
        Json::object({{"settings", Json::object({{"eulaInfoNetwork", plan.documents},
                                                 {"eulaStatus", plan.flags}})}}));
    LunaReply writeReply;
    const bool answered = commandPolicy_->submitAndWait(write, controlPolicy(), writeReply);
    invalidatePrivacyCache();
    if (!answered || !javascriptTruthy(writeReply.response["returnValue"])) {
        const std::string error = writeReply.response["errorText"].string();
        return failure(error.empty() ? "the TV refused the change" : error);
    }

    LunaReply verifyReply;
    (void)readSetting("eulaStatus", verifyReply);
    const Json current = verifyReply.response["settings"]["eulaStatus"][key];
    const bool applied = current.isBoolean() && current.boolean() == enabled;
    if (logger_)
        logger_->info("privacy: consent " + key + (enabled ? " enabled" : " disabled") +
                      (applied ? "" : " (accepted but not applied)"));
    if (!applied)
        return failure("the TV accepted the change without applying it");
    return Json::object({{"ok", Json::flag(true)}, {"key", Json::text(key)},
                         {"enabled", Json::flag(enabled)}, {"changed", Json::flag(true)},
                         {"alsoChanged", Json::numeric(plan.alsoChanged)}});
}

void HttpFrontDoor::handle(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    // A write the TV accepted makes the next stats read fresh and drops every
    // cached Luna read. It is done before the answer goes out: a client that
    // reads the stats as soon as the answer arrives would otherwise get the
    // ones from before the write.
    if (request.method != "GET" && request.method != "HEAD" && request.method != "OPTIONS")
        exchange.beforeResponse([this](int status) {
            if (status >= 200 && status < 300) invalidateStatsAfterWrite();
        });
    dispatch(exchange);
}

void HttpFrontDoor::invalidateStatsAfterWrite() const {
    statsWrites_.fetch_add(1, std::memory_order_acq_rel);
    statsCollector()->clearCache();
    statsCollector()->forget({});
}

void HttpFrontDoor::expireStats(const std::string &group) const {
    // The cached reads each live subscription makes stale (tvweb.js LIVE_STALE). A Bluetooth
    // device coming or going moves the volume. LG's Settings is an app: leaving it drops the
    // owner's settings, the network category among them.
    static const std::map<std::string, std::vector<std::string>> stale = {
        {"audio", {"com.webos.audio/", "com.webos.service.audio/", "\"category\":\"sound\"",
                   "bluetooth2/device/getStatus"}},
        {"application", {"getForegroundAppInfo", "\"category\":\"picture\"", "getVRRInfo",
                         "\"category\":\"other\"", "\"category\":\"general\"",
                         "\"category\":\"option\"", "\"category\":\"network\"",
                         "getSystemSettingDesc"}},
        {"picture", {"\"category\":\"picture\""}},
        {"power", {"tvpower/power/getPowerState"}}};
    statsCollector()->expire();
    const auto found = stale.find(group);
    if (found != stale.end()) statsCollector()->forget(found->second);
    // An app installed from LG's store is opened to be used.
    if (group == "application") statsCollector()->forgetInstalledApps();
}

void HttpFrontDoor::dispatch(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    // The server is the TV app's alone, on 127.0.0.1 with no token. A request
    // must come from the TV and name a loopback host, so a web page whose own
    // name has been pointed at 127.0.0.1 is refused as well.
    if (!loopbackRequest(request)) {
        sendJsonError(exchange, 403, "loopback only");
        return;
    }
    if (request.uri == "/api/caps") {
        Json caps = nativeCapabilities(displayVersion(), dataRoot_);
        (void)exchange.respond(200,
                               {{"Content-Type", "application/json"},
                                {"Cache-Control", "no-store"},
                                {"X-Content-Type-Options", "nosniff"},
                                {"Referrer-Policy", "no-referrer"}},
                               caps.dump());
        return;
    }
    if (request.uri == "/api/privacy") {
        sendPrivacyProjection(exchange);
        return;
    }
    if (request.uri == "/api/services" &&
        (request.method == "GET" || request.method == "HEAD")) {
        sendBackgroundServices(exchange);
        return;
    }
    if (request.uri == "/api/services/toggle" && request.method == "POST") {
        setBackgroundService(exchange);
        return;
    }
    if (request.uri == "/api/updates") {
        if (request.method == "GET" || request.method == "HEAD")
            sendUpdateBlock(exchange);
        else if (request.method == "POST")
            setUpdateBlock(exchange);
        else
            sendJsonError(exchange, 405, "method not allowed");
        return;
    }
    if (request.uri == "/api/settings" && request.method == "GET") {
        sendSettings(exchange);
        return;
    }
    if (request.uri == "/api/settings" && request.method == "POST") {
        saveSettings(exchange);
        return;
    }
    if (request.uri == "/api/adblock/export") {
        if (request.method != "GET" && request.method != "HEAD") {
            sendJsonError(exchange, 405, "method not allowed");
            return;
        }
        std::string format;
        std::string tier;
        (void)queryParameter(request.query, "format", format);
        (void)queryParameter(request.query, "tier", tier);
        service::AdBlockStore fallbackStore(dataRoot_, systemRoot_);
        const service::AdBlockStore &store = adBlockManager_ ? adBlockManager_->store()
                                                             : fallbackStore;
        const std::string text = store.exportList(format, tier);
        if (text.empty()) {
            sendJsonError(exchange, 400, "format must be hosts, pihole or adguard");
            return;
        }
        (void)exchange.respond(200,
                               {{"Content-Type", "text/plain; charset=utf-8"},
                                {"Content-Disposition",
                                 "attachment; filename=\"cleantv-blocklist-" + format + ".txt\""},
                                {"Cache-Control", "no-store"},
                                {"X-Content-Type-Options", "nosniff"}},
                               text);
        return;
    }
    if (rejectCrossSitePost(exchange))
        return;
    if (request.uri == "/api/adblock/custom" && request.method == "POST") {
        setAdBlockCustom(exchange);
        return;
    }
    if (request.uri == "/api/control" && request.method == "POST") {
        setControl(exchange);
        return;
    }
    if (staticAssets_.handle(exchange))
        return;
    // Every route in the manifest is answered above.
    sendJsonError(exchange, 404, "not found");
}
} // namespace daemon
} // namespace cleantv
